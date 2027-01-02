/******************************************************************************
	Copyright (C) 2016-2024 DistroAV <contact@distroav.org>

	This program is free software; you can redistribute it and/or
	modify it under the terms of the GNU General Public License
	as published by the Free Software Foundation; either version 2
	of the License, or (at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program; if not, see <https://www.gnu.org/licenses/>.
******************************************************************************/

#include "plugin-main.h"
#include "sync-debug.h"
#include "config-notifier.h"
#include <util/platform.h>
#include <util/threading.h>
#include <chrono>
#include <cstring>

// #include "plugin-support.h"

static FORCE_INLINE uint32_t min_uint32(uint32_t a, uint32_t b)
{
	return a < b ? a : b;
}

typedef void (*uyvy_conv_function)(uint8_t *input[], uint32_t in_linesize[], uint32_t start_y, uint32_t end_y,
				   uint8_t *output, uint32_t out_linesize);

static void convert_i444_to_uyvy(uint8_t *input[], uint32_t in_linesize[], uint32_t start_y, uint32_t end_y,
				 uint8_t *output, uint32_t out_linesize)
{
	uint8_t *_Y;
	uint8_t *_U;
	uint8_t *_V;
	uint8_t *_out;
	uint32_t width = min_uint32(in_linesize[0], out_linesize);
	for (uint32_t y = start_y; y < end_y; ++y) {
		_Y = input[0] + ((size_t)y * (size_t)in_linesize[0]);
		_U = input[1] + ((size_t)y * (size_t)in_linesize[1]);
		_V = input[2] + ((size_t)y * (size_t)in_linesize[2]);

		_out = output + ((size_t)y * (size_t)out_linesize);

		for (uint32_t x = 0; x < width; x += 2) {
			// Quality loss here. Some chroma samples are ignored.
			*(_out++) = *(_U++);
			_U++;
			*(_out++) = *(_Y++);
			*(_out++) = *(_V++);
			_V++;
			*(_out++) = *(_Y++);
		}
	}
}

typedef struct {
	obs_output_t *output;
	char *ndi_name;
	char *ndi_groups;
	bool uses_video;
	bool uses_audio;

	// Both change only with the sender mutexes held. Starting: OBS has yet to begin the capture.
	bool starting;
	bool started;

	// One settings change at a time. Never held while OBS calls signal handlers.
	pthread_mutex_t update_mutex;

	NDIlib_send_instance_t ndi_sender;
	SenderInfo *ndi_sender_info;
	std::shared_ptr<ChangeNotifier> ndi_sender_change_notifier;
	// Each is held for a whole send. To change the sender, take both with lock_sender().
	// Frame callbacks only try them: OBS's threads must not wait for a sender to change.
	pthread_mutex_t ndi_sender_video_mutex;
	pthread_mutex_t ndi_sender_audio_mutex;

	uint32_t frame_width;
	uint32_t frame_height;
	NDIlib_FourCC_video_type_e frame_fourcc;
	double video_framerate;

	size_t audio_channels;
	uint32_t audio_samplerate;

	uint8_t *conv_buffer; // Two frames: NDI can still be reading the last one sent
	bool conv_second_half;
	uint32_t conv_linesize;
	uyvy_conv_function conv_function;

	uint8_t *audio_conv_buffer;
	size_t audio_conv_buffer_size;
} ndi_output_t;

const char *ndi_output_getname(void *)
{
	return obs_module_text("NDIPlugin.OutputName");
}

obs_properties_t *ndi_output_getproperties(void *)
{
	obs_log(LOG_DEBUG, "+ndi_output_getproperties()");

	obs_properties_t *props = obs_properties_create();
	obs_properties_set_flags(props, OBS_PROPERTIES_DEFER_UPDATE);

	obs_properties_add_text(props, "ndi_name", obs_module_text("NDIPlugin.OutputProps.NDIName"), OBS_TEXT_DEFAULT);
	obs_properties_add_text(props, "ndi_groups", obs_module_text("NDIPlugin.OutputProps.NDIGroups"),
				OBS_TEXT_DEFAULT);

	obs_log(LOG_DEBUG, "-ndi_output_getproperties()");

	return props;
}

void ndi_output_getdefaults(obs_data_t *settings)
{
	obs_log(LOG_DEBUG, "+ndi_output_getdefaults()");
	obs_data_set_default_string(settings, "ndi_name", "DistroAV output (changeme)");
	obs_data_set_default_string(settings, "ndi_groups", "DistroAV output (changeme)");
	obs_data_set_default_bool(settings, "uses_video", true);
	obs_data_set_default_bool(settings, "uses_audio", true);
	obs_log(LOG_DEBUG, "-ndi_output_getdefaults()");
}

void ndi_output_update(void *data, obs_data_t *settings);

void *ndi_output_create(obs_data_t *settings, obs_output_t *output)
{
	auto name = obs_data_get_string(settings, "ndi_name");
	auto groups = obs_data_get_string(settings, "ndi_groups");
	obs_log(LOG_DEBUG, "+ndi_output_create(name='%s', groups='%s', ...)", name, groups);
	auto o = (ndi_output_t *)bzalloc(sizeof(ndi_output_t));
	o->output = output;
	pthread_mutex_init(&o->update_mutex, NULL);
	pthread_mutex_init(&o->ndi_sender_video_mutex, NULL);
	pthread_mutex_init(&o->ndi_sender_audio_mutex, NULL);
	ndi_output_update(o, settings);

	obs_log(LOG_DEBUG, "-ndi_output_create(name='%s', groups='%s', ...)", name, groups);
	return o;
}

static const std::map<video_format, std::string> video_to_color_format_map = {{VIDEO_FORMAT_P010, "P010"},
									      {VIDEO_FORMAT_I010, "I010"},
									      {VIDEO_FORMAT_P216, "P216"},
									      {VIDEO_FORMAT_P416, "P416"}};

static void lock_sender(ndi_output_t *o)
{
	pthread_mutex_lock(&o->ndi_sender_video_mutex);
	pthread_mutex_lock(&o->ndi_sender_audio_mutex);
}

static void unlock_sender(ndi_output_t *o)
{
	pthread_mutex_unlock(&o->ndi_sender_audio_mutex);
	pthread_mutex_unlock(&o->ndi_sender_video_mutex);
}

// Call with both sender mutexes held.
static void ndi_output_close_sender(ndi_output_t *o)
{
	if (o->ndi_sender) {
		obs_log(LOG_DEBUG, "ndi_output_close_sender: +ndiLib->send_destroy(o->ndi_sender)");
		o->ndi_sender_info = nullptr;
		network_monitor->unregisterSender(o->ndi_sender);
		o->ndi_sender_change_notifier.reset();

		ndiLib->send_destroy(o->ndi_sender);
		obs_log(LOG_DEBUG, "ndi_output_close_sender: -ndiLib->send_destroy(o->ndi_sender)");
		o->ndi_sender = nullptr;
	}

	if (o->conv_buffer) {
		delete[] o->conv_buffer;
		o->conv_buffer = nullptr;
		o->conv_function = nullptr;
	}

	o->frame_width = 0;
	o->frame_height = 0;
	o->video_framerate = 0.0;
	o->audio_channels = 0;
	o->audio_samplerate = 0;
}

// Creates the NDI sender from the current settings and the OBS formats.
// Call with both sender mutexes held, and close the sender if this fails.
static bool ndi_output_open_sender(ndi_output_t *o)
{
	auto name = o->ndi_name;
	auto groups = o->ndi_groups;

	video_t *video = obs_output_video(o->output);
	audio_t *audio = obs_output_audio(o->output);
	obs_output_set_last_error(o->output, "");

	if (!video && !audio) {
		obs_log(LOG_WARNING, "WARN-413 - NDI Output could not start. No Audio/Video data available. ('%s')",
			name);
		obs_output_set_last_error(o->output,
					  "WARN-413 - NDI Output could not start. No Audio/Video data available.");
		obs_log(LOG_DEBUG, "'%s'('%s') ndi_output_open_sender: no video nor audio available", name, groups);
		return false;
	}

	if (o->uses_video && video) {
		video_format format = video_output_get_format(video);
		uint32_t width = video_output_get_width(video);
		uint32_t height = video_output_get_height(video);

		switch (format) {
		case VIDEO_FORMAT_I444:
			o->conv_function = convert_i444_to_uyvy;
			o->frame_fourcc = NDIlib_FourCC_video_type_UYVY;
			// Pixels are converted in pairs: an odd width needs room for one more.
			o->conv_linesize = ((width + 1) & ~1u) * 2;
			o->conv_buffer = new uint8_t[(size_t)height * (size_t)o->conv_linesize * 2]();
			break;

		case VIDEO_FORMAT_NV12:
			o->frame_fourcc = NDIlib_FourCC_video_type_NV12;
			break;

		case VIDEO_FORMAT_I420:
			o->frame_fourcc = NDIlib_FourCC_video_type_I420;
			break;

		case VIDEO_FORMAT_RGBA:
			o->frame_fourcc = NDIlib_FourCC_video_type_RGBA;
			break;

		case VIDEO_FORMAT_BGRA:
			o->frame_fourcc = NDIlib_FourCC_video_type_BGRA;
			break;

		case VIDEO_FORMAT_BGRX:
			o->frame_fourcc = NDIlib_FourCC_video_type_BGRX;
			break;

		default:
			obs_log(LOG_ERROR, "ERR-410 - NDI Output cannot start : Unsupported pixel format %d. ('%s')",
				format, name);
			auto error_string = obs_module_text("NDIPlugin.OutputSettings.LastError") +
					    video_to_color_format_map.at(format);
			obs_output_set_last_error(o->output, error_string.c_str());
			return false;
		}

		o->frame_width = width;
		o->frame_height = height;
		o->video_framerate = video_output_get_frame_rate(video);
	}

	if (o->uses_audio && audio) {
		o->audio_samplerate = audio_output_get_sample_rate(audio);
		o->audio_channels = audio_output_get_channels(audio);
	}

	NDIlib_send_create_t send_desc{};
	send_desc.p_ndi_name = name;
	if (groups && groups[0])
		send_desc.p_groups = groups;
	else
		send_desc.p_groups = nullptr;
	send_desc.clock_video = false;
	send_desc.clock_audio = false;

	o->ndi_sender = ndiLib->send_create(&send_desc);
	if (!o->ndi_sender) {
		obs_log(LOG_WARNING, "WARN-416 - NDI Sender initialisation failed. '%s'", name);
		obs_output_set_last_error(o->output, "WARN-416 - NDI Sender initialisation failed.");
		obs_log(LOG_DEBUG, "'%s' ndi_output_open_sender: ndi sender init failed", name);
		return false;
	}

	o->ndi_sender_change_notifier = ChangeNotifier::createShared([ndi_name = std::string(name)]() {
		obs_log(LOG_DEBUG, "NDI Output status changed - '%s'", ndi_name.c_str());
		// Notify any Qt UI/listeners that the configuration has changed so they can refresh.
		ConfigNotifier::instance();
		emit ConfigNotifier::instance() -> configChanged();
	});
	o->ndi_sender_info = network_monitor->registerSender(o->ndi_sender, obs_output_get_name(o->output));
	o->ndi_sender_info->set_ndi_name(name);
	o->ndi_sender_info->registerChangeNotifier(o->ndi_sender_change_notifier, "ndi-output");
	return true;
}

bool ndi_output_start(void *data)
{
	auto o = (ndi_output_t *)data;

	lock_sender(o);
	obs_log(LOG_DEBUG, "+ndi_output_start(name='%s', groups='%s', ...)", o->ndi_name, o->ndi_groups);
	if (o->starting || o->started) {
		obs_log(LOG_WARNING, "WARN-433 - Start refused: the NDI Output is already started or starting. '%s'",
			o->ndi_name);
		obs_output_set_last_error(o->output,
					  "WARN-433 - Start refused: the NDI Output is already started or starting.");
		obs_log(LOG_DEBUG, "-ndi_output_start(name='%s', groups='%s', ...)", o->ndi_name, o->ndi_groups);
		unlock_sender(o);
		return false;
	}
	o->starting = ndi_output_open_sender(o);
	if (!o->starting) {
		ndi_output_close_sender(o);
		obs_log(LOG_DEBUG, "-ndi_output_start(name='%s', groups='%s', ...)", o->ndi_name, o->ndi_groups);
		unlock_sender(o);
		return false;
	}
	unlock_sender(o);

	// Not under the locks: OBS calls signal handlers here, and they may update or stop this output.
	bool capturing = obs_output_begin_data_capture(o->output, 0);

	lock_sender(o);
	// A stop, or a settings change that failed, has removed the sender.
	bool started = capturing && o->ndi_sender;
	o->starting = false;
	o->started = started;
	if (started) {
		obs_log(LOG_INFO, "NDI Output started successfully. '%s'", o->ndi_name);
		obs_log(LOG_DEBUG, "'%s' ndi_output_start: ndi output started", o->ndi_name);
	} else if (capturing) {
		obs_log(LOG_WARNING, "WARN-434 - NDI Output was stopped, or lost its NDI sender, while starting. '%s'",
			o->ndi_name);
		obs_output_set_last_error(o->output,
					  "WARN-434 - NDI Output was stopped, or lost its NDI sender, while starting.");
	} else {
		obs_log(LOG_WARNING, "WARN-415 - NDI Sender data capture failed. '%s'", o->ndi_name);
		obs_output_set_last_error(o->output, "WARN-415 - NDI Sender data capture failed.");
		obs_log(LOG_DEBUG, "'%s' ndi_output_start: data capture start failed", o->ndi_name);
	}
	if (!started)
		ndi_output_close_sender(o);

	obs_log(LOG_DEBUG, "-ndi_output_start(name='%s', groups='%s'...)", o->ndi_name, o->ndi_groups);
	unlock_sender(o);

	if (capturing && !started)
		obs_output_end_data_capture(o->output);

	return started;
}

void ndi_output_stop(void *data, uint64_t);

void replace_invalid_filename_chars(QString *s);

void ndi_output_update(void *data, obs_data_t *settings)
{
	auto o = (ndi_output_t *)data;

	bool concurrent = pthread_mutex_trylock(&o->update_mutex) != 0;
	if (concurrent)
		pthread_mutex_lock(&o->update_mutex);

	// Own copies: OBS frees the strings of the settings when they change.
	// Replace invalid filename characters in the provided name and persist back to settings.
	QString qname = QString::fromUtf8(obs_data_get_string(settings, "ndi_name"));
	const QString requested_name = qname;
	replace_invalid_filename_chars(&qname);
	if (qname != requested_name)
		obs_data_set_string(settings, "ndi_name", QT_TO_UTF8(qname));
	const std::string name = qname.toStdString();
	const std::string groups = obs_data_get_string(settings, "ndi_groups");
	obs_log(LOG_DEBUG, "ndi_output_update(name='%s', groups='%s', ...)", name.c_str(), groups.c_str());

	auto uses_video = obs_data_get_bool(settings, "uses_video");
	auto uses_audio = obs_data_get_bool(settings, "uses_audio");

	lock_sender(o);
	// Replace only the NDI sender of a running output: OBS ends a capture on another
	// thread, and refuses to start the output again until that is done.
	bool replace_sender = o->ndi_sender && (name != o->ndi_name || groups != o->ndi_groups ||
						o->uses_video != uses_video || o->uses_audio != uses_audio);
	if (replace_sender) {
		obs_log(LOG_DEBUG, "ndi_output_update: settings changed, replacing the NDI sender to apply changes");
		ndi_output_close_sender(o);
	}

	bfree(o->ndi_name);
	bfree(o->ndi_groups);
	o->ndi_name = bstrdup(name.c_str());
	o->ndi_groups = bstrdup(groups.c_str());
	o->uses_video = uses_video;
	o->uses_audio = uses_audio;

	bool failed = replace_sender && !ndi_output_open_sender(o);
	if (concurrent && !failed) {
		obs_log(LOG_WARNING,
			"WARN-435 - NDI Output settings were changed by two callers at once. Check the result. '%s'",
			o->ndi_name);
		obs_output_set_last_error(
			o->output,
			"WARN-435 - NDI Output settings were changed by two callers at once. Check the result.");
	}
	unlock_sender(o);

	auto outputName = obs_output_get_name(o->output);
	if (outputName && std::strcmp(outputName, "NDI Main Output") == 0) {
		auto config = Config::Current();
		config->OutputName = name.c_str();
		config->OutputGroups = groups.c_str();
		config->Save();
	} else if (outputName && std::strcmp(outputName, "NDI Preview Output") == 0) {
		auto config = Config::Current();
		config->PreviewOutputName = name.c_str();
		config->PreviewOutputGroups = groups.c_str();
		config->Save();
	} else if (outputName && std::strcmp(outputName, "NDI Canvas Output") == 0) {
		auto config = Config::Current();
		config->CanvasOutputName = name.c_str();
		config->CanvasOutputGroups = groups.c_str();
		config->Save();
	}

	pthread_mutex_unlock(&o->update_mutex);

	if (failed)
		ndi_output_stop(o, 0);

	obs_log(LOG_INFO, "NDI Output Updated. '%s'", name.c_str());
	obs_log(LOG_DEBUG, "ndi_output_update(name='%s', groups='%s', uses_video='%s', uses_audio='%s')", name.c_str(),
		groups.c_str(), uses_video ? "true" : "false", uses_audio ? "true" : "false");
}

void ndi_output_stop(void *data, uint64_t)
{
	auto o = (ndi_output_t *)data;

	// The sender goes first, so that a start made while OBS ends the capture never finds it.
	lock_sender(o);
	// Own copies for the last log: an update can free these once the sender is unlocked.
	const std::string name = o->ndi_name;
	const std::string groups = o->ndi_groups;
	obs_log(LOG_DEBUG, "+ndi_output_stop(name='%s', groups='%s', ...)", name.c_str(), groups.c_str());
	bool was_started = o->started;
	o->started = false;
	ndi_output_close_sender(o);
	if (was_started)
		obs_log(LOG_INFO, "NDI Output Stopped. '%s'", o->ndi_name);
	unlock_sender(o);

	// Frame callbacks can still run after this returns. A start in progress ends its own capture.
	if (was_started)
		obs_output_end_data_capture(o->output);

	obs_log(LOG_DEBUG, "-ndi_output_stop(name='%s', groups='%s', ...)", name.c_str(), groups.c_str());
}

void ndi_output_destroy(void *data)
{
	auto o = (ndi_output_t *)data;
	auto name = o->ndi_name;
	auto groups = o->ndi_groups;

	pthread_mutex_destroy(&o->update_mutex);
	pthread_mutex_destroy(&o->ndi_sender_video_mutex);
	pthread_mutex_destroy(&o->ndi_sender_audio_mutex);

	obs_log(LOG_DEBUG, "+ndi_output_destroy(name='%s', groups='%s', ...)", name, groups);

	if (o->audio_conv_buffer) {
		obs_log(LOG_DEBUG, "ndi_output_destroy: freeing %zu bytes", o->audio_conv_buffer_size);
		bfree(o->audio_conv_buffer);
		o->audio_conv_buffer = nullptr;
	}
	obs_log(LOG_DEBUG, "-ndi_output_destroy(name='%s', groups='%s', ...)", name, groups);
	bfree(o->ndi_name);
	bfree(o->ndi_groups);
	bfree(o);
}

void ndi_output_rawvideo(void *data, video_data *frame)
{
	auto o = (ndi_output_t *)data;

	uint64_t t0 = os_gettime_ns();

	if (pthread_mutex_trylock(&o->ndi_sender_video_mutex) != 0)
		return;
	if (!o->ndi_sender || !o->frame_width || !o->frame_height) {
		pthread_mutex_unlock(&o->ndi_sender_video_mutex);
		return;
	}

	uint32_t width = o->frame_width;
	uint32_t height = o->frame_height;

	NDIlib_video_frame_v2_t video_frame = {0};
	video_frame.xres = width;
	video_frame.yres = height;
	video_frame.frame_rate_N = (int)(o->video_framerate * 100);
	// TODO fixme: broken on fractional framerates
	video_frame.frame_rate_D =
		100; // TODO : investigate if there is a better way to get both _D & _N set to the proper framerate from OBS output.
	video_frame.frame_format_type = NDIlib_frame_format_type_progressive;
	video_frame.timestamp = frame->timestamp / 100;

	video_frame.timecode = NDIlib_send_timecode_synthesize;
	video_frame.FourCC = o->frame_fourcc;

	if (video_frame.FourCC == NDIlib_FourCC_type_UYVY) {
		uint8_t *output = o->conv_buffer;
		if (o->conv_second_half)
			output += (size_t)height * (size_t)o->conv_linesize;
		o->conv_second_half = !o->conv_second_half;
		o->conv_function(frame->data, frame->linesize, 0, height, output, o->conv_linesize);
		video_frame.p_data = output;
		video_frame.line_stride_in_bytes = o->conv_linesize;
	} else {
		video_frame.p_data = frame->data[0];
		video_frame.line_stride_in_bytes = frame->linesize[0];
	}
	SYNC_DEBUG_LOG_VIDEO_TIME("NDI <- ndi_output", o->ndi_name, video_frame.timestamp * 100,
				  (uint8_t *)video_frame.p_data);

	uint64_t t1 = os_gettime_ns();
	ndiLib->send_send_video_async_v2(o->ndi_sender, &video_frame);
	uint64_t t2 = os_gettime_ns();

	o->ndi_sender_info->send_video_frame(t0, t1, t2, video_frame, frame);
	pthread_mutex_unlock(&o->ndi_sender_video_mutex);
}

void ndi_output_rawaudio(void *data, audio_data *frame)
{
	// NOTE: The logic in this function should be similar to
	// ndi-filter.cpp/ndi_filter_asyncaudio(...)
	auto o = (ndi_output_t *)data;

	uint64_t t0 = os_gettime_ns();

	if (pthread_mutex_trylock(&o->ndi_sender_audio_mutex) != 0)
		return;
	if (!o->ndi_sender || !o->audio_samplerate || !o->audio_channels) {
		pthread_mutex_unlock(&o->ndi_sender_audio_mutex);
		return;
	}

	NDIlib_audio_frame_v3_t audio_frame = {0};
	audio_frame.sample_rate = o->audio_samplerate;
	audio_frame.no_channels = (int)o->audio_channels;
	audio_frame.timestamp = frame->timestamp / 100;
	audio_frame.timecode = NDIlib_send_timecode_synthesize;
	audio_frame.no_samples = frame->frames;
	audio_frame.channel_stride_in_bytes = frame->frames * 4;
	audio_frame.FourCC = NDIlib_FourCC_audio_type_FLTP;

	const size_t data_size = (size_t)audio_frame.no_channels * (size_t)audio_frame.channel_stride_in_bytes;

	if (data_size > o->audio_conv_buffer_size) {
		obs_log(LOG_DEBUG, "ndi_output_rawaudio('%s'): growing audio_conv_buffer from %zu to %zu bytes",
			o->ndi_name, o->audio_conv_buffer_size, data_size);
		if (o->audio_conv_buffer) {
			obs_log(LOG_DEBUG, "ndi_output_rawaudio('%s'): freeing %zu bytes", o->ndi_name,
				o->audio_conv_buffer_size);
			bfree(o->audio_conv_buffer);
		}
		obs_log(LOG_DEBUG, "ndi_output_rawaudio('%s'): allocating %zu bytes", o->ndi_name, data_size);
		o->audio_conv_buffer = (uint8_t *)bmalloc(data_size);
		o->audio_conv_buffer_size = data_size;
	}

	for (int i = 0; i < audio_frame.no_channels; ++i) {
		memcpy(o->audio_conv_buffer + (i * audio_frame.channel_stride_in_bytes), frame->data[i],
		       audio_frame.channel_stride_in_bytes);
	}

	audio_frame.p_data = o->audio_conv_buffer;
	SYNC_DEBUG_LOG_AUDIO_TIME("NDI <- ndi_output", o->ndi_name, audio_frame.timestamp * 100,
				  (float *)audio_frame.p_data, audio_frame.no_samples, audio_frame.sample_rate);

	uint64_t t1 = os_gettime_ns();
	ndiLib->send_send_audio_v3(o->ndi_sender, &audio_frame);
	uint64_t t2 = os_gettime_ns();

	o->ndi_sender_info->send_audio_frame(t0, t1, t2, audio_frame, frame->timestamp);
	pthread_mutex_unlock(&o->ndi_sender_audio_mutex);
}

obs_output_info create_ndi_output_info()
{
	obs_output_info ndi_output_info = {};
	ndi_output_info.id = "ndi_output";
	ndi_output_info.flags = OBS_OUTPUT_AV;

	ndi_output_info.get_name = ndi_output_getname;
	ndi_output_info.get_properties = ndi_output_getproperties;
	ndi_output_info.get_defaults = ndi_output_getdefaults;

	ndi_output_info.create = ndi_output_create;
	ndi_output_info.start = ndi_output_start;
	ndi_output_info.update = ndi_output_update;
	ndi_output_info.stop = ndi_output_stop;
	ndi_output_info.destroy = ndi_output_destroy;

	ndi_output_info.raw_video = ndi_output_rawvideo;
	ndi_output_info.raw_audio = ndi_output_rawaudio;

	return ndi_output_info;
}
