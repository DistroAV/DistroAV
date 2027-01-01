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
#include <media-io/video-frame.h>

#include <QDesktopServices>
#include <QUrl>

#define TEXFORMAT GS_BGRA
#define FLT_PROP_NAME "ndi_filter_ndiname"
#define FLT_PROP_GROUPS "ndi_filter_ndigroups"
#define FLT_PROP_STATUS "ndi_filter_status"

typedef struct {
	obs_source_t *obs_source;

	// This is used to determine whether to update the NDI source list in the property dialog.
	// Shared with change_notifier, which can outlive the filter.
	std::shared_ptr<std::atomic<bool>> update_properties;
	SenderInfo *sender_info;
	std::shared_ptr<ChangeNotifier> change_notifier;

	// A count of how many property dialogs are currently open. This can be more than one when opening the dialog.
	// But once the dialog is being interacted with, the count shoule be 1. The count is decremented when the dialog is closed.
	std::shared_ptr<std::atomic<unsigned int>> properties_dialog_open;

	NDIlib_send_instance_t ndi_sender;

	pthread_mutex_t ndi_sender_video_mutex;
	pthread_mutex_t ndi_sender_audio_mutex;

	obs_video_info ovi;
	obs_audio_info oai;

	uint32_t known_width;
	uint32_t known_height;
	bool rendered;

	gs_texrender_t *texrender;
	gs_stagesurf_t *stagesurface;
	uint8_t *video_data;
	uint32_t video_linesize;
#ifdef SYNC_DEBUG
	// Time offset to apply to OBS timestamps to synchronize with NDI timestamps
	uint64_t obs_to_ndi_time_offset;
#endif
	video_t *video_output;
	bool is_audioonly;

	uint8_t *audio_conv_buffer;
	size_t audio_conv_buffer_size;
} ndi_filter_t;

const char *ndi_filter_getname(void *)
{
	return obs_module_text("NDIPlugin.FilterName");
}

const char *ndi_audiofilter_getname(void *)
{
	return obs_module_text("NDIPlugin.AudioFilterName");
}

#ifdef SYNC_DEBUG
uint64_t now_ns()
{
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
					     std::chrono::system_clock::now().time_since_epoch())
					     .count());
}
#endif

void ndi_filter_update(void *data, obs_data_t *settings);
void ndi_sender_destroy(ndi_filter_t *filter);
void ndi_sender_create(ndi_filter_t *filter, obs_data_t *settings);

// Callback fired when the parent source is renamed. Recreate the NDI sender to pick up the new name.
void on_renamed(void *data, calldata_t *)
{
	auto f = (ndi_filter_t *)data;
	if (!f)
		return;
	obs_log(LOG_DEBUG, "on_parent_renamed: parent source renamed; recreating NDI sender for filter '%s'",
		obs_source_get_name(f->obs_source));
	// Recreate sender using current settings
	ndi_sender_create(f, nullptr);
}

static void ndi_filter_disconnect_rename_handlers(ndi_filter_t *filter)
{
	if (!filter || !filter->obs_source) {
		return;
	}

	obs_source_t *parent = obs_filter_get_parent(filter->obs_source);
	if (parent) {
		signal_handler_t *parent_sh = obs_source_get_signal_handler(parent);
		if (parent_sh) {
			signal_handler_disconnect(parent_sh, "rename", on_renamed, filter);
		}
	}

	signal_handler_t *filter_sh = obs_source_get_signal_handler(filter->obs_source);
	if (filter_sh) {
		signal_handler_disconnect(filter_sh, "rename", on_renamed, filter);
	}
}

static void filter_property_dialog_destroyed(void *param)
{
	auto *flag = static_cast<std::shared_ptr<std::atomic<unsigned int>> *>(param);
	unsigned int count = flag->get()->load();
	if (count > 0) {
		flag->get()->store(count - 1);
	}
}

obs_properties_t *ndi_filter_getproperties(void *data)
{
	auto f = (ndi_filter_t *)data;

	obs_log(LOG_DEBUG, "+ndi_filter_getproperties(...)");
	obs_properties_t *props = obs_properties_create();
	obs_properties_set_flags(props, OBS_PROPERTIES_DEFER_UPDATE);

	// Set the property dialog open flag to true when the properties are being displayed
	// Increase the counter by one (initialize to0 first if necessary).
	if (f->properties_dialog_open) {
		auto *param = new std::shared_ptr<std::atomic<unsigned int>>(f->properties_dialog_open);
		obs_properties_set_param(props, param, filter_property_dialog_destroyed);
	}

	// Increment the counter to indicate a new property dialog is open.
	f->properties_dialog_open->fetch_add(1u);

	obs_property_t *ndi_name_property = obs_properties_add_text(
		props, FLT_PROP_NAME, obs_module_text("NDIPlugin.FilterProps.NDIName"), OBS_TEXT_DEFAULT);
	obs_property_set_long_description(ndi_name_property,
					  obs_module_text("NDIPlugin.FilterProps.NDIName.Description"));

	obs_properties_add_text(props, FLT_PROP_GROUPS, obs_module_text("NDIPlugin.FilterProps.NDIGroups"),
				OBS_TEXT_DEFAULT);

	obs_properties_add_button2(
		props, "ndi_apply", obs_module_text("NDIPlugin.FilterProps.ApplySettings"),
		[](obs_properties_t *, obs_property_t *, void *private_data) {
			auto s = (ndi_filter_t *)private_data;
			auto settings = obs_source_get_settings(s->obs_source);
			ndi_filter_update(s, settings);
			obs_data_release(settings);
			return true;
		},
		data);

	obs_log(LOG_DEBUG, "-ndi_filter_getproperties(...)");
	return props;
}

void ndi_filter_getdefaults(obs_data_t *defaults)
{
	obs_log(LOG_DEBUG, "+ndi_filter_getdefaults(...)");
	obs_data_set_default_string(defaults, FLT_PROP_NAME, obs_module_text("NDIPlugin.FilterProps.NDIName.Default"));
	obs_data_set_default_string(defaults, FLT_PROP_GROUPS, "");
	obs_data_set_default_string(defaults, FLT_PROP_STATUS, "");
	obs_log(LOG_DEBUG, "-ndi_filter_getdefaults(...)");
}

bool is_filter_valid(ndi_filter_t *filter)
{
	obs_source_t *target = obs_filter_get_target(filter->obs_source);
	obs_source_t *parent = obs_filter_get_parent(filter->obs_source);
	if (!target || !parent) {
		return false;
	}

	uint32_t width = obs_source_get_width(filter->obs_source);
	uint32_t height = obs_source_get_height(filter->obs_source);

	// Valid if parent width/height are nonzero, source is enabled, and parent is showing somewhere in OBS's windows
	bool is_valid = (width != 0) && (height != 0) && obs_source_enabled(filter->obs_source) &&
			obs_source_showing(parent);

	return is_valid;
}

void ndi_filter_raw_video(void *data, video_data *frame)
{
	auto f = (ndi_filter_t *)data;

	uint64_t t0 = os_gettime_ns();

	pthread_mutex_lock(&f->ndi_sender_video_mutex);

	if (!f->ndi_sender) {
		pthread_mutex_unlock(&f->ndi_sender_video_mutex);
		return;
	}

	NDIlib_video_frame_v2_t video_frame = {0};

	// Only fill out the data if we have a valid frame
	if (frame && frame->data[0]) {
		video_frame.xres = f->known_width;
		video_frame.yres = f->known_height;
		video_frame.FourCC = NDIlib_FourCC_type_BGRA;
		video_frame.frame_rate_N = f->ovi.fps_num;
		video_frame.frame_rate_D = f->ovi.fps_den;
		video_frame.picture_aspect_ratio = 0; // square pixels
		video_frame.frame_format_type = NDIlib_frame_format_type_progressive;

		// Convert OBS timestamp in nanoseconds to NDI timestamp in 100-nanosecond intervals
		video_frame.timestamp = (frame->timestamp / 100); // +f->obs_to_ndi_time_offset) / 100;
		video_frame.timecode = NDIlib_send_timecode_synthesize;
		video_frame.p_data = frame->data[0];
		video_frame.line_stride_in_bytes = frame->linesize[0];
	}

	SYNC_DEBUG_LOG_VIDEO_TIME("NDI <- ndi_filter", obs_source_get_name(f->obs_source), video_frame.timestamp * 100,
				  (uint8_t *)video_frame.p_data);

	uint64_t t1 = os_gettime_ns();
	ndiLib->send_send_video_async_v2(f->ndi_sender, &video_frame);
	uint64_t t2 = os_gettime_ns();

	if (f->sender_info)
		f->sender_info->send_video_frame(t0, t1, t2, video_frame, frame);

	pthread_mutex_unlock(&f->ndi_sender_video_mutex);
}

// Frames are sent asynchronously, so NDI may still be reading the last one: have it finish
// before the frames are freed
static void ndi_filter_close_video_output(ndi_filter_t *f)
{
	video_output_stop(f->video_output);

	pthread_mutex_lock(&f->ndi_sender_video_mutex);
	if (f->ndi_sender)
		ndiLib->send_send_video_v2(f->ndi_sender, nullptr);
	pthread_mutex_unlock(&f->ndi_sender_video_mutex);

	video_output_close(f->video_output);
}

void ndi_filter_render_video(void *data, gs_effect_t *)
{
	auto f = (ndi_filter_t *)data;

	if (f->properties_dialog_open && f->properties_dialog_open->load() > 0) {
		if (f->update_properties->exchange(false)) {
			auto settings = obs_source_get_settings(f->obs_source);
			std::string status = network_monitor->getSenderStatus(f->sender_info);
			obs_data_set_string(settings, FLT_PROP_STATUS, status.c_str());
			obs_source_update_properties(f->obs_source);
			obs_data_release(settings);
		}
	}
	obs_source_skip_video_filter(f->obs_source);

	if (f->rendered)
		return;

	obs_source_t *target = obs_filter_get_target(f->obs_source);
	obs_source_t *parent = obs_filter_get_parent(f->obs_source);

	if (!target || !parent) {
		return;
	}

	if (!is_filter_valid(f)) {
		// Send over an empty frame to indicate that the filter is invalid
		ndi_filter_raw_video(data, nullptr);
		return;
	}

	uint32_t width = obs_source_get_width(f->obs_source);
	uint32_t height = obs_source_get_height(f->obs_source);

	if (f->known_width != width || f->known_height != height) {
		gs_stagesurface_destroy(f->stagesurface);
		f->stagesurface = gs_stagesurface_create(width, height, TEXFORMAT);

		video_output_info vi = {0};
		vi.format = VIDEO_FORMAT_BGRA;
		vi.width = width;
		vi.height = height;
		vi.fps_den = f->ovi.fps_den;
		vi.fps_num = f->ovi.fps_num;
		vi.cache_size = 16;
		vi.colorspace = VIDEO_CS_DEFAULT;
		vi.range = VIDEO_RANGE_DEFAULT;
		vi.name = obs_source_get_name(f->obs_source);

		ndi_filter_close_video_output(f);
		video_output_open(&f->video_output, &vi);
		video_output_connect(f->video_output, nullptr, ndi_filter_raw_video, f);

		f->known_width = width;
		f->known_height = height;
	}

	gs_texrender_reset(f->texrender);

	if (gs_texrender_begin(f->texrender, width, height)) {
		vec4 background;
		vec4_zero(&background);

		gs_clear(GS_CLEAR_COLOR, &background, 0.0f, 0);
		gs_ortho(0.0f, (float)width, 0.0f, (float)height, -100.0f, 100.0f);

		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);

		if (target == parent) {
			obs_source_skip_video_filter(f->obs_source);
		} else {
			obs_source_video_render(target);
		}

		gs_blend_state_pop();
		gs_texrender_end(f->texrender);

		gs_stage_texture(f->stagesurface, gs_texrender_get_texture(f->texrender));
		if (gs_stagesurface_map(f->stagesurface, &f->video_data, &f->video_linesize)) {
			video_frame output_frame;
			if (video_output_lock_frame(f->video_output, &output_frame, 1, os_gettime_ns())) {
				uint32_t linesize = output_frame.linesize[0];
				for (uint32_t i = 0; i < f->known_height; ++i) {
					uint32_t dst_offset = linesize * i;
					uint32_t src_offset = f->video_linesize * i;
					memcpy(output_frame.data[0] + dst_offset, f->video_data + src_offset, linesize);
				}

				video_output_unlock_frame(f->video_output);
			}

			gs_stagesurface_unmap(f->stagesurface);
		}
	}

	f->rendered = true;
}

void ndi_sender_destroy(ndi_filter_t *filter)
{
	if (!filter || !filter->ndi_sender) {
		return;
	}

	if (!filter->is_audioonly) {
		pthread_mutex_lock(&filter->ndi_sender_video_mutex);
	}

	network_monitor->unregisterSender(filter->ndi_sender);

	filter->change_notifier.reset();

	pthread_mutex_lock(&filter->ndi_sender_audio_mutex);
	ndiLib->send_destroy(filter->ndi_sender);
	filter->ndi_sender = nullptr;
	pthread_mutex_unlock(&filter->ndi_sender_audio_mutex);

	if (!filter->is_audioonly) {
		pthread_mutex_unlock(&filter->ndi_sender_video_mutex);
	}
}

extern void replace_invalid_filename_chars(QString *s); // defined in forms/output-settings.cpp

void ndi_sender_create(ndi_filter_t *filter, obs_data_t *settings)
{
	bool allocating_settings = false;

	if (!filter || !filter->obs_source) {
		return;
	}

	auto obs_source = filter->obs_source;
	if (!settings) {
		settings = obs_source_get_settings(obs_source);
		allocating_settings = true;
	}

	auto parent_source = obs_filter_get_parent(filter->obs_source);

	if (!parent_source) {
		// Don't create sender if the parent source is not available
		// It will be created in filter_tick
		if (allocating_settings)
			obs_data_release(settings);
		return;
	}

	QString ndi_name = obs_data_get_string(settings, FLT_PROP_NAME);

	// Replace any invalid filename characters in the original NDI name before saving it back to settings
	replace_invalid_filename_chars(&ndi_name);
	obs_data_set_string(settings, FLT_PROP_NAME, ndi_name.toUtf8().constData());

	// Check the original template for tokens before any replacements are made,
	// so injected source/filter names cannot trigger unintended token expansion.
	const bool has_source_token = ndi_name.contains("${source}");
	const bool has_filter_token = ndi_name.contains("${filter}");

	// If the name contains ${source} then replace it with the source name.
	if (has_source_token) {
		auto parent_name = obs_source_get_name(parent_source);
		ndi_name.replace("${source}", QString(parent_name));
		signal_handler_t *sh = obs_source_get_signal_handler(parent_source);
		if (sh) {
			signal_handler_disconnect(sh, "rename", on_renamed, filter);
			signal_handler_connect(sh, "rename", on_renamed, filter);
		}
	}

	// If the name contains ${filter} then replace it with the filter name.
	if (has_filter_token) {
		auto filter_name = obs_source_get_name(filter->obs_source);
		ndi_name.replace("${filter}", QString(filter_name));
		signal_handler_t *sh = obs_source_get_signal_handler(filter->obs_source);
		if (sh) {
			signal_handler_disconnect(sh, "rename", on_renamed, filter);
			signal_handler_connect(sh, "rename", on_renamed, filter);
		}
	}

	// Replace any invalid filename characters in the final NDI name
	replace_invalid_filename_chars(&ndi_name);

	QByteArray ndi_name_utf8 = ndi_name.toUtf8();

	NDIlib_send_create_t send_desc{};
	send_desc.p_ndi_name = ndi_name_utf8.constData();

	auto groups = obs_data_get_string(settings, FLT_PROP_GROUPS);

	if (groups && groups[0])
		send_desc.p_groups = groups;
	else
		send_desc.p_groups = nullptr;
	send_desc.clock_video = false;
	send_desc.clock_audio = false;

	if (filter->ndi_sender) {
		ndi_sender_destroy(filter);
	}

	if (!filter->is_audioonly) {
		pthread_mutex_lock(&filter->ndi_sender_video_mutex);
	}

	pthread_mutex_lock(&filter->ndi_sender_audio_mutex);
	filter->ndi_sender = ndiLib->send_create(&send_desc);

	if (filter->ndi_sender) {
		filter->sender_info = network_monitor->registerSender(filter->ndi_sender);
		filter->sender_info->set_ndi_name(send_desc.p_ndi_name);
		// Create a new ChangeNotifier for this sender and connect it to the filter's update_properties flag.
		// Not before ndi_sender_destroy() above, which lets go of the previous sender's.
		filter->change_notifier =
			ChangeNotifier::createShared([ndi_name_utf8, update_properties = filter->update_properties]() {
				obs_log(LOG_DEBUG, "NDI Filter Output status changed '%s'", ndi_name_utf8.constData());
				update_properties->store(true);
			});
		filter->sender_info->registerChangeNotifier(filter->change_notifier, "ndi-filter");
		obs_log(LOG_INFO, "Dedicated NDI Output sender created: '%s'", send_desc.p_ndi_name);
		obs_log(LOG_DEBUG, "'%s' ndi_sender_create: ndi output started", send_desc.p_ndi_name);
	} else {
		obs_log(LOG_WARNING, "WARN-416 - Dedicated NDI Output sender initialisation failed. '%s'",
			send_desc.p_ndi_name);
		obs_log(LOG_DEBUG, "'%s' ndi_sender_create: ndi sender init failed", send_desc.p_ndi_name);
	}

#ifdef SYNC_DEBUG
	// Video timestamps are in OBS time, so calculate offset to convert to NDI timestamps
	filter->obs_to_ndi_time_offset = now_ns() - os_gettime_ns();
#endif

	pthread_mutex_unlock(&filter->ndi_sender_audio_mutex);

	if (!filter->is_audioonly) {
		pthread_mutex_unlock(&filter->ndi_sender_video_mutex);
	}

	if (allocating_settings) {
		obs_data_release(settings);
	}
}

void ndi_filter_update(void *data, obs_data_t *settings)
{
	auto f = (ndi_filter_t *)data;
	auto obs_source = f->obs_source;
	auto name = obs_source_get_name(obs_source);
	obs_log(LOG_DEBUG, "+ndi_filter_update(name='%s')", name);

	ndi_sender_create(f, settings);

	auto groups = obs_data_get_string(settings, FLT_PROP_GROUPS);

	std::string status = network_monitor->getSenderStatus(f->sender_info);
	obs_log(LOG_DEBUG, "ndi_filter_update: status='%s'", status.c_str());
	obs_data_set_string(settings, FLT_PROP_STATUS, status.c_str());

	obs_log(LOG_INFO, "NDI Filter Updated: '%s'", name);
	obs_log(LOG_DEBUG, "-ndi_filter_update(name='%s', groups='%s')", name, groups);
}

void *ndi_filter_create(obs_data_t *settings, obs_source_t *obs_source)
{
	auto name = obs_data_get_string(settings, FLT_PROP_NAME);
	auto groups = obs_data_get_string(settings, FLT_PROP_GROUPS);
	obs_log(LOG_DEBUG, "+ndi_filter_create(name='%s', groups='%s')", name, groups);

	auto f = (ndi_filter_t *)bzalloc(sizeof(ndi_filter_t));
	f->obs_source = obs_source;

	// Allocate the shared_ptr so property_dialog_destroyed can free the param safely
	f->properties_dialog_open = std::make_shared<std::atomic<unsigned int>>(0u);
	f->update_properties = std::make_shared<std::atomic<bool>>(true);

	f->texrender = gs_texrender_create(TEXFORMAT, GS_ZS_NONE);

	pthread_mutex_init(&f->ndi_sender_video_mutex, NULL);
	pthread_mutex_init(&f->ndi_sender_audio_mutex, NULL);
	obs_get_video_info(&f->ovi);
	obs_get_audio_info(&f->oai);

	ndi_filter_update(f, settings);

	obs_log(LOG_INFO, "NDI Filter Created: '%s'", name);
	obs_log(LOG_DEBUG, "-ndi_filter_create(...)");

	return f;
}

void *ndi_filter_create_audioonly(obs_data_t *settings, obs_source_t *obs_source)
{
	auto name = obs_data_get_string(settings, FLT_PROP_NAME);
	auto groups = obs_data_get_string(settings, FLT_PROP_GROUPS);
	obs_log(LOG_DEBUG, "+ndi_filter_create_audioonly(name='%s', groups='%s')", name, groups);

	auto f = (ndi_filter_t *)bzalloc(sizeof(ndi_filter_t));
	f->is_audioonly = true;

	// Allocate the shared_ptr so property_dialog_destroyed can free the param safely
	f->properties_dialog_open = std::make_shared<std::atomic<unsigned int>>(0u);
	f->update_properties = std::make_shared<std::atomic<bool>>(true);

	f->obs_source = obs_source;
	pthread_mutex_init(&f->ndi_sender_audio_mutex, NULL);
	obs_get_audio_info(&f->oai);

	ndi_filter_update(f, settings);

	obs_log(LOG_INFO, "NDI Audio-Only Filter Created: '%s'", name);
	obs_log(LOG_DEBUG, "-ndi_filter_create_audioonly(...)");

	return f;
}

void ndi_filter_destroy(void *data)
{
	auto f = (ndi_filter_t *)data;
	auto name = obs_source_get_name(f->obs_source);
	obs_log(LOG_DEBUG, "+ndi_filter_destroy('%s'...)", name);

	ndi_filter_disconnect_rename_handlers(f);

	ndi_filter_close_video_output(f);

	ndi_sender_destroy(f);

	gs_stagesurface_unmap(f->stagesurface);
	gs_stagesurface_destroy(f->stagesurface);
	gs_texrender_destroy(f->texrender);

	if (f->audio_conv_buffer) {
		obs_log(LOG_DEBUG, "ndi_filter_destroy: freeing %zu bytes", f->audio_conv_buffer_size);
		bfree(f->audio_conv_buffer);
		f->audio_conv_buffer = nullptr;
	}

	f->update_properties.reset();
	bfree(f);

	obs_log(LOG_INFO, "NDI Filter Destroyed: '%s'", name);
	obs_log(LOG_DEBUG, "-ndi_filter_destroy('%s'...)", name);
}

void ndi_filter_destroy_audioonly(void *data)
{
	auto f = (ndi_filter_t *)data;
	auto name = obs_source_get_name(f->obs_source);
	obs_log(LOG_DEBUG, "+ndi_filter_destroy_audioonly('%s'...)", name);

	ndi_filter_disconnect_rename_handlers(f);
	ndi_sender_destroy(f);

	if (f->audio_conv_buffer) {
		bfree(f->audio_conv_buffer);
		f->audio_conv_buffer = nullptr;
	}

	f->update_properties.reset();
	bfree(f);

	obs_log(LOG_INFO, "NDI Audio-Only Filter Destroyed: '%s'", name);
	obs_log(LOG_DEBUG, "-ndi_filter_destroy_audioonly('%s'...)", name);
}

void ndi_filter_tick(void *data, float)
{
	auto f = (ndi_filter_t *)data;

	obs_get_video_info(&f->ovi);

	f->rendered = false;
}

void ndi_filter_add(void *data, obs_source_t * /* parent */)
{
	auto f = (ndi_filter_t *)data;
	if (!f->ndi_sender)
		ndi_sender_create(f, nullptr);
}

void ndi_filter_remove(void *data, obs_source_t * /* parent */)
{
	auto f = (ndi_filter_t *)data;
	if (!f)
		return;

	// Release the shared_ptr instead of deleting it
	if (f->properties_dialog_open) {
		f->properties_dialog_open.reset();
	}

	ndi_filter_disconnect_rename_handlers(f);
	ndi_sender_destroy(f);
}

obs_audio_data *ndi_filter_asyncaudio(void *data, obs_audio_data *audio_data)
{
	// NOTE: The logic in this function should be similar to
	// ndi-output.cpp/ndi_output_raw_audio(...)
	auto f = (ndi_filter_t *)data;

	uint64_t t0 = os_gettime_ns();

	pthread_mutex_lock(&f->ndi_sender_audio_mutex);

	if (!f->ndi_sender) {
		pthread_mutex_unlock(&f->ndi_sender_audio_mutex);
		return audio_data;
	}

	pthread_mutex_unlock(&f->ndi_sender_audio_mutex);

	obs_get_audio_info(&f->oai);

	NDIlib_audio_frame_v3_t audio_frame = {0};
	audio_frame.sample_rate = f->oai.samples_per_sec;
	audio_frame.no_channels = f->oai.speakers;
#ifdef SYNC_DEBUG
	audio_frame.timestamp = audio_data->timestamp / 100;
#endif
	audio_frame.timecode = NDIlib_send_timecode_synthesize;
	audio_frame.no_samples = audio_data->frames;
	audio_frame.channel_stride_in_bytes =
		audio_frame.no_samples *
		4; // TODO: Check if this correct or should 4 be replaced by number of channels.
	// audio_frame.FourCC = NDIlib_FourCC_audio_type_FLTP;
	// audio_frame.p_data = p_frame;
	audio_frame.p_metadata = NULL; // No metadata support yet!

	const size_t data_size =
		static_cast<size_t>(audio_frame.no_channels) * static_cast<size_t>(audio_frame.channel_stride_in_bytes);

	if (data_size > f->audio_conv_buffer_size) {
		obs_log(LOG_DEBUG, "ndi_filter_asyncaudio: growing audio_conv_buffer from %zu to %zu bytes",
			f->audio_conv_buffer_size, data_size);
		if (f->audio_conv_buffer) {
			obs_log(LOG_DEBUG, "ndi_filter_asyncaudio: freeing %zu bytes", f->audio_conv_buffer_size);
			bfree(f->audio_conv_buffer);
		}
		obs_log(LOG_DEBUG, "ndi_filter_asyncaudio: allocating %zu bytes", data_size);
		f->audio_conv_buffer = (uint8_t *)bmalloc(data_size);
		f->audio_conv_buffer_size = data_size;
	}

	for (int i = 0; i < audio_frame.no_channels; ++i) {
		memcpy(f->audio_conv_buffer + (i * audio_frame.channel_stride_in_bytes), audio_data->data[i],
		       audio_frame.channel_stride_in_bytes);
	}

	audio_frame.p_data = f->audio_conv_buffer;

	pthread_mutex_lock(&f->ndi_sender_audio_mutex);
	SYNC_DEBUG_LOG_AUDIO_TIME("NDI <- ndi_filter", obs_source_get_name(f->obs_source), audio_frame.timestamp * 100,
				  (float *)audio_frame.p_data, audio_frame.no_samples, audio_frame.sample_rate);

	if (f->ndi_sender) {
		uint64_t t1 = os_gettime_ns();
		ndiLib->send_send_audio_v3(f->ndi_sender, &audio_frame);
		uint64_t t2 = os_gettime_ns();

		if (f->sender_info)
			f->sender_info->send_audio_frame(t0, t1, t2, audio_frame, audio_data->timestamp);
	}
	pthread_mutex_unlock(&f->ndi_sender_audio_mutex);
	return audio_data;
}

obs_source_info create_ndi_filter_info()
{
	obs_source_info ndi_filter_info = {};
	ndi_filter_info.id = "ndi_filter";
	ndi_filter_info.type = OBS_SOURCE_TYPE_FILTER;
	ndi_filter_info.output_flags = OBS_SOURCE_VIDEO;

	ndi_filter_info.get_name = ndi_filter_getname;
	ndi_filter_info.get_properties = ndi_filter_getproperties;
	ndi_filter_info.get_defaults = ndi_filter_getdefaults;

	ndi_filter_info.create = ndi_filter_create;
	ndi_filter_info.filter_add = ndi_filter_add;
	ndi_filter_info.filter_remove = ndi_filter_remove;
	ndi_filter_info.destroy = ndi_filter_destroy;
	ndi_filter_info.update = ndi_filter_update;

	ndi_filter_info.video_tick = ndi_filter_tick;
	ndi_filter_info.video_render = ndi_filter_render_video;

	// Audio is available only with async sources
	ndi_filter_info.filter_audio = ndi_filter_asyncaudio;

	return ndi_filter_info;
}

obs_source_info create_ndi_audiofilter_info()
{
	obs_source_info ndi_filter_info = {};
	ndi_filter_info.id = "ndi_audiofilter";
	ndi_filter_info.type = OBS_SOURCE_TYPE_FILTER;
	ndi_filter_info.output_flags = OBS_SOURCE_AUDIO;

	ndi_filter_info.get_name = ndi_audiofilter_getname;
	ndi_filter_info.get_properties = ndi_filter_getproperties;
	ndi_filter_info.get_defaults = ndi_filter_getdefaults;

	ndi_filter_info.create = ndi_filter_create_audioonly;
	ndi_filter_info.filter_add = ndi_filter_add;
	ndi_filter_info.filter_remove = ndi_filter_remove;
	ndi_filter_info.update = ndi_filter_update;
	ndi_filter_info.destroy = ndi_filter_destroy_audioonly;

	ndi_filter_info.filter_audio = ndi_filter_asyncaudio;

	return ndi_filter_info;
}
