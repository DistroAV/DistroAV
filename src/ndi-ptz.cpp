/******************************************************************************
	Copyright (C) 2016-2024 DistroAV <contact@distroav.org>
	Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>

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

	SPDX-License-Identifier: GPL-2.0-or-later
******************************************************************************/

#include "ndi-ptz.h"

#include <obs.hpp>

#include <QCoreApplication>
#include <QMetaObject>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define NDI_PTZ_PRESET_SLOTS 100
#define NDI_PTZ_RECALL_ARRIVED_MS 3000
// A focus speed of 1.0 goes this much of the focus range in a second, and a step is this often
#define NDI_PTZ_FOCUS_RANGE_PER_SEC 1.0f
#define NDI_PTZ_FOCUS_STEP_MS 50

// What can be said to the camera. Each kind maps onto one recv_ptz_* call
enum class NdiPtzCmdKind {
	PanTiltSpeed,
	PanTiltAbs,
	ZoomSpeed,
	ZoomAbs,
	FocusAbs,
	AutoFocus,
	WbOnepush,
	PresetStore,
	PresetRecall,
	Stop,
};

struct NdiPtzCmd {
	NdiPtzCmdKind kind;
	float a = 0.0f;
	float b = 0.0f;
	int slot = 0;
};

struct ndi_preset_t {
	int slot;
	std::string name;
	std::string thumbnail;
};

struct ndi_ptz_t {
	obs_source_t *source;

	// The PTZ receiver: a receiver of its own that takes metadata only, kept by recv_thread. A
	// command is sent on it by the thread that calls the proc, which NDI allows: its recv calls are
	// thread safe and only queue what they send. Held while one is sent, and while the receiver or
	// the priority changes, so that a command that raced a PTZ Device filter being added cannot
	// land after the stop. Never held while a signal is sent
	std::mutex lock;
	NDIlib_recv_instance_t recv = nullptr;
	// A stop that had no camera to go to, sent when there is one; under lock
	bool stop_owed = false;

	// What recv_thread is asked to keep, under cfg_lock; it waits here until there is a source to
	// connect to. A change of any of it raises cfg_generation
	std::thread thread;
	std::mutex cfg_lock;
	std::condition_variable cfg_cv;
	bool stopping = false;
	unsigned cfg_generation = 0;
	std::string ndi_source_name;
	std::string recv_name;

	// The receiver can do PTZ
	std::atomic<bool> connected{false};

	// The source's PTZ is switched on, by its "ndi_ptz" setting
	std::atomic<bool> enabled{false};
	// OBS has said "remove" of the source: it can be held on to for a while yet, but is not used
	std::atomic<bool> removed{false};
	// This device has said ptz_device_add and not ptz_device_remove; under live_lock
	bool announced = false;

	// A PTZ Device filter is on the source: it has said ptz_device_add and not ptz_device_remove
	std::atomic<bool> suppressed{false};
	std::vector<const obs_source_t *> devices; // Only compared, never used; under lock

	// Settings: speed caps and inversion for pan, tilt, zoom and focus
	std::atomic<float> speed_max[4] = {1.0f, 1.0f, 1.0f, 1.0f};
	std::atomic<bool> invert[4] = {false, false, false, false};

	// Held while the presets change and while a signal is sent, so that the signals go one at a
	// time, in the order the changes happened. A listener may call back in from its own thread
	std::recursive_mutex api_lock;
	// In display order; under api_lock
	std::vector<ndi_preset_t> presets;
	bool presets_loaded = false;

	// A move or a newer recall ends the wait for the last recall to arrive
	std::atomic<unsigned> recall_generation{0};
	std::atomic<bool> af_enabled{false};
	std::atomic<bool> af_known{false};

	// The speed each axis was last asked to move at, in the API's terms, for a move that gives
	// one axis alone
	std::mutex move_lock;
	float speed_now[4] = {0.0f, 0.0f, 0.0f, 0.0f};

	// Focus speed, done as steps of an absolute focus: the camera is not known to take NDI's focus
	// speed, and NDI does not say where its focus is, so the position is worked out here.
	// All under focus_lock, which is also held while a focus is sent, so that what is sent goes in
	// the order of the changes; focus_speed is NDI's (+1.0 is inwards, toward 1.0), and the
	// position is NDI's (0.0 is infinity). focus_gen goes up when a move ends or the position is
	// set, so that the thread starts a move afresh and does not go on from the one before
	std::mutex focus_lock;
	std::condition_variable focus_cv;
	std::thread focus_thread;
	float focus_speed = 0.0f;
	float focus_pos = 0.5f;
	unsigned focus_gen = 0;
	bool focus_stopping = false;

	// The state as last announced, for ptz_get_state from any thread
	std::mutex state_lock;
	obs_data_t *state = nullptr;
	unsigned request_counter = 0;
};

static std::mutex live_lock;
static std::vector<ndi_ptz_t *> live;

static void rebuild_state(ndi_ptz_t *p);
static void announce_presence(ndi_ptz_t *p);
static void queue_announce(ndi_ptz_t *p);
static void devices_changed(ndi_ptz_t *p);
static void recv_thread(ndi_ptz_t *p);
static void focus_thread(ndi_ptz_t *p);
static void on_source_removed(void *data, calldata_t *cd);
static void post_cmd(ndi_ptz_t *p, const NdiPtzCmd &cmd);
static std::string recv_name_for(obs_source_t *source);

// A filter on this source that is a device of the API's major version
static bool is_device_here(const ndi_ptz_t *p, obs_source_t *device)
{
	if (!device || device == p->source)
		return false;
	proc_handler_t *ph = obs_source_get_proc_handler(device);
	if (!ph)
		return false;
	calldata_t cd = {};
	bool ours = proc_handler_call(ph, "ptz_get_api_version", &cd) &&
		    calldata_int(&cd, "major") == NDI_PTZ_API_MAJOR;
	calldata_free(&cd);
	if (!ours)
		return false;
	calldata_t parent = {};
	bool here = proc_handler_call(ph, "ptz_get_parent_source", &parent);
	obs_source_t *on = (obs_source_t *)calldata_ptr(&parent, "return");
	here = here && on == p->source;
	obs_source_release(on);
	calldata_free(&parent);
	return here;
}

// The only way a PTZ Device on this source is learned of: it says it is ready, and says it is gone
static void on_device_added(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	auto device = static_cast<obs_source_t *>(calldata_ptr(cd, "source"));
	if (!is_device_here(p, device))
		return;
	{
		std::lock_guard<std::mutex> guard(p->lock);
		if (std::find(p->devices.begin(), p->devices.end(), device) != p->devices.end())
			return;
		p->devices.push_back(device);
	}
	devices_changed(p);
}

static void on_device_removed(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	auto device = static_cast<obs_source_t *>(calldata_ptr(cd, "source"));
	{
		std::lock_guard<std::mutex> guard(p->lock);
		auto it = std::find(p->devices.begin(), p->devices.end(), device);
		if (it == p->devices.end())
			return;
		p->devices.erase(it);
	}
	devices_changed(p);
}

ndi_ptz_t *ndi_ptz_create(obs_source_t *source)
{
	auto p = new ndi_ptz_t();
	p->source = source;
	p->recv_name = recv_name_for(source);
	ndi_ptz_register(p);
	{
		std::lock_guard<std::mutex> guard(live_lock);
		live.push_back(p);
	}
	signal_handler_t *global = obs_get_signal_handler();
	signal_handler_connect(global, "ptz_device_add", on_device_added, p);
	signal_handler_connect(global, "ptz_device_remove", on_device_removed, p);
	signal_handler_connect(obs_source_get_signal_handler(source), "remove", on_source_removed, p);
	rebuild_state(p);
	queue_announce(p);
	p->thread = std::thread(recv_thread, p);
	p->focus_thread = std::thread(focus_thread, p);
	return p;
}

void ndi_ptz_destroy(ndi_ptz_t *p)
{
	{
		std::lock_guard<std::mutex> guard(live_lock);
		live.erase(std::remove(live.begin(), live.end(), p), live.end());
		// A device that is gone says so; OBS's own "destroy" is not a word it hears
		p->enabled = false;
		announce_presence(p);
	}
	signal_handler_disconnect(obs_get_signal_handler(), "ptz_device_add", on_device_added, p);
	signal_handler_disconnect(obs_get_signal_handler(), "ptz_device_remove", on_device_removed, p);
	signal_handler_disconnect(obs_source_get_signal_handler(p->source), "remove", on_source_removed, p);
	{
		std::lock_guard<std::mutex> guard(p->cfg_lock);
		p->stopping = true;
	}
	p->cfg_cv.notify_all();
	// Not under live_lock: the thread tells of the camera going, which takes it
	{
		std::lock_guard<std::mutex> guard(p->focus_lock);
		p->focus_stopping = true;
	}
	p->focus_cv.notify_all();
	p->focus_thread.join();
	p->thread.join();
	if (p->state)
		obs_data_release(p->state);
	delete p;
}

bool ndi_ptz_suppressed(const ndi_ptz_t *p)
{
	return p->suppressed.load(std::memory_order_relaxed);
}

// Sends one command on the PTZ receiver; with p->lock held and a receiver that does PTZ
static void send_locked(ndi_ptz_t *p, const NdiPtzCmd &c)
{
	NDIlib_recv_instance_t recv = p->recv;
	switch (c.kind) {
	case NdiPtzCmdKind::PanTiltSpeed:
		ndiLib->recv_ptz_pan_tilt_speed(recv, c.a, c.b);
		break;
	case NdiPtzCmdKind::PanTiltAbs:
		ndiLib->recv_ptz_pan_tilt(recv, c.a, c.b);
		break;
	case NdiPtzCmdKind::ZoomSpeed:
		ndiLib->recv_ptz_zoom_speed(recv, c.a);
		break;
	case NdiPtzCmdKind::ZoomAbs:
		ndiLib->recv_ptz_zoom(recv, c.a);
		break;
	case NdiPtzCmdKind::FocusAbs: {
		bool sent = ndiLib->recv_ptz_focus(recv, c.a);
		obs_log(LOG_DEBUG, "'%s' PTZ focus position %f sent=%d", obs_source_get_name(p->source), c.a, sent);
		break;
	}
	case NdiPtzCmdKind::AutoFocus: {
		bool sent = ndiLib->recv_ptz_auto_focus(recv);
		obs_log(LOG_DEBUG, "'%s' PTZ auto focus sent=%d", obs_source_get_name(p->source), sent);
		break;
	}
	case NdiPtzCmdKind::WbOnepush:
		ndiLib->recv_ptz_white_balance_oneshot(recv);
		break;
	case NdiPtzCmdKind::PresetStore:
		ndiLib->recv_ptz_store_preset(recv, c.slot);
		break;
	case NdiPtzCmdKind::PresetRecall:
		ndiLib->recv_ptz_recall_preset(recv, c.slot, 1.0f);
		break;
	case NdiPtzCmdKind::Stop:
		// NDI has no one stop: each of the speeds is set to nothing. Focus is not one of
		// them: it is stepped by focus_thread, which proc_stop has stop
		ndiLib->recv_ptz_pan_tilt_speed(recv, 0.0f, 0.0f);
		ndiLib->recv_ptz_zoom_speed(recv, 0.0f);
		break;
	}
}

static bool can_send_locked(const ndi_ptz_t *p)
{
	return p->recv && p->connected.load();
}

// Any thread. The command goes to the camera now, from this thread
static void post_cmd(ndi_ptz_t *p, const NdiPtzCmd &cmd)
{
	std::lock_guard<std::mutex> guard(p->lock);
	// Decided under the lock that sends the stop when a device arrives
	if (p->suppressed.load())
		return;
	// A device that is off sends nothing but the stop that ends what it did while it was on
	if (!p->enabled.load() && cmd.kind != NdiPtzCmdKind::Stop)
		return;
	if (!can_send_locked(p)) {
		// A move is not worth sending to a camera that is back later, but a stop is
		if (cmd.kind == NdiPtzCmdKind::Stop)
			p->stop_owed = true;
		return;
	}
	send_locked(p, cmd);
}

// Focus speed is done as steps of an absolute focus. The thread is idle until a speed is asked for,
// and goes on for as long as it is held; the camera is sent no speed command at all.
// A step is as long as the time since the last one, so that a speed that changes often (a
// controller's ramp) does not move the focus faster than it is asked to. The lock is held while
// a step is sent: a stop or an absolute focus cannot then come before a step that was worked out
// earlier, and so be undone by it. The lock of the PTZ receiver is taken inside it, and never the
// other way round
static void focus_thread(ndi_ptz_t *p)
{
	using clock = std::chrono::steady_clock;
	const auto step = std::chrono::milliseconds(NDI_PTZ_FOCUS_STEP_MS);
	std::unique_lock<std::mutex> guard(p->focus_lock);
	float moving = 0.0f; // The speed the position has been going at since last, 0.0 for no move
	clock::time_point last;
	unsigned gen = p->focus_gen;
	while (!p->focus_stopping) {
		const float speed = p->focus_speed;
		auto changed = [p, speed, &gen] {
			return p->focus_stopping || p->focus_speed != speed || p->focus_gen != gen;
		};
		if (speed == 0.0f) {
			moving = 0.0f;
			gen = p->focus_gen;
			p->focus_cv.wait(guard, changed);
			continue;
		}
		const auto now = clock::now();
		std::chrono::duration<float> elapsed = step;
		if (moving != 0.0f && gen == p->focus_gen) {
			// The time since the last step, at the speed it had; a long wait is not made up for
			elapsed = std::min<clock::duration>(now - last, 2 * step);
		} else {
			// A move starts: a step at once, so that a short press moves the focus
			gen = p->focus_gen;
			moving = speed;
		}
		float pos =
			std::clamp(p->focus_pos + moving * NDI_PTZ_FOCUS_RANGE_PER_SEC * elapsed.count(), 0.0f, 1.0f);
		moving = speed;
		last = now;
		bool at_end = pos == p->focus_pos;
		p->focus_pos = pos;
		if (at_end) {
			// Nothing to send until the speed changes
			p->focus_cv.wait(guard, changed);
			continue;
		}
		post_cmd(p, {NdiPtzCmdKind::FocusAbs, pos});
		p->focus_cv.wait_for(guard, step, changed);
	}
}

// Sets the focus speed, NDI's, for focus_thread; 0.0 ends the move
static void set_focus_speed(ndi_ptz_t *p, float ndi_speed)
{
	{
		std::lock_guard<std::mutex> guard(p->focus_lock);
		p->focus_speed = ndi_speed;
		// A move that ends is over, whatever comes next
		if (ndi_speed == 0.0f)
			p->focus_gen++;
	}
	p->focus_cv.notify_all();
}

// What was moving is over: the speeds that were asked for, and a focus that is stepping. Not called
// with the lock of the receiver held, as the lock of the focus is taken
static void clear_moves(ndi_ptz_t *p)
{
	{
		std::lock_guard<std::mutex> guard(p->move_lock);
		for (float &s : p->speed_now)
			s = 0.0f;
	}
	set_focus_speed(p, 0.0f);
}

//
// The PTZ receiver
//

static std::string recv_name_for(obs_source_t *source)
{
	return std::string(PLUGIN_NAME) + " '" + obs_source_get_name(source) + "' PTZ";
}

// The thread that keeps the PTZ receiver: it makes one while the PTZ is on and there is a source to
// connect to, follows what the camera says of whether it does PTZ, and lets it go when asked
static void recv_thread(ndi_ptz_t *p)
{
	for (;;) {
		std::string source_name, name;
		unsigned generation;
		{
			std::unique_lock<std::mutex> guard(p->cfg_lock);
			p->cfg_cv.wait(guard, [p]() {
				return p->stopping || (p->enabled.load() && !p->ndi_source_name.empty());
			});
			if (p->stopping)
				return;
			source_name = p->ndi_source_name;
			name = p->recv_name;
			generation = p->cfg_generation;
		}
		// What this thread is to look at again: asked to stop, or to keep another receiver
		auto changed = [p, generation]() {
			std::lock_guard<std::mutex> guard(p->cfg_lock);
			return p->stopping || p->cfg_generation != generation || !p->enabled.load();
		};

		NDIlib_recv_create_v3_t desc;
		desc.source_to_connect_to.p_ndi_name = source_name.c_str();
		desc.p_ndi_recv_name = name.c_str();
		desc.color_format = NDIlib_recv_color_format_fastest;
		desc.bandwidth = NDIlib_recv_bandwidth_metadata_only;
		desc.allow_video_fields = false;
		NDIlib_recv_instance_t recv = ndiLib->recv_create_v3(&desc);
		if (!recv) {
			obs_log(LOG_ERROR, "ERR-407 - Error creating the NDI PTZ Receiver '%s' set for '%s'",
				source_name.c_str(), obs_source_get_name(p->source));
			// Tried again when something changes, or after a while
			std::unique_lock<std::mutex> guard(p->cfg_lock);
			p->cfg_cv.wait_for(guard, std::chrono::seconds(5), [p, generation]() {
				return p->stopping || p->cfg_generation != generation;
			});
			continue;
		}
		obs_log(LOG_DEBUG, "'%s' PTZ receiver: connecting to '%s'", obs_source_get_name(p->source),
			source_name.c_str());
		{
			std::lock_guard<std::mutex> guard(p->lock);
			p->recv = recv;
		}

		bool supported = false;
		bool stopping = false;
		while (!(stopping = changed())) {
			// Metadata only, and nothing here wants it; the wait is for NDI's own status changes
			NDIlib_metadata_frame_t metadata;
			if (ndiLib->recv_capture_v3(recv, nullptr, nullptr, &metadata, 250) ==
			    NDIlib_frame_type_metadata)
				ndiLib->recv_free_metadata(recv, &metadata);

			bool now = ndiLib->recv_get_no_connections(recv) > 0 && ndiLib->recv_ptz_is_supported(recv);
			if (now == supported)
				continue;
			supported = now;
			if (supported) {
				// A stop that came while there was no camera, so it is not left moving. Sent
				// before the device says it is connected: a move that follows is not then
				// undone by it
				std::lock_guard<std::mutex> guard(p->lock);
				if (p->stop_owed && !p->suppressed.load())
					send_locked(p, {NdiPtzCmdKind::Stop});
				p->stop_owed = false;
			}
			ndi_ptz_set_connected(p, supported);
		}

		{
			std::lock_guard<std::mutex> guard(p->lock);
			// The camera is told to stop what it was last told to do, before the receiver is let go:
			// nothing can say it afterwards, and a speed is held until another comes. Not for a PTZ
			// Device that has priority, which sends its own stop
			if (supported && !p->suppressed.load())
				send_locked(p, {NdiPtzCmdKind::Stop});
			p->recv = nullptr;
		}
		// What was sent last goes out on the connection, which dies with the receiver; a stop must not
		// be lost to that
		if (supported)
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		ndiLib->recv_destroy(recv);
		ndi_ptz_set_connected(p, false);
	}
}

//
// The PTZ Device API
//

// The device is off while its PTZ is switched off, or a PTZ Device filter has priority: it answers
// no version, its other procs do nothing and its signals say nothing, as the API has it of a device
// that turns its PTZ off
static bool off(const ndi_ptz_t *p)
{
	return !p->enabled.load(std::memory_order_relaxed) || p->suppressed.load(std::memory_order_relaxed);
}

static bool device_active(const ndi_ptz_t *p)
{
	return p->connected.load(std::memory_order_relaxed) && !off(p);
}

static void fill_features(obs_data_t *features, bool active)
{
	if (!active)
		return;
	for (const char *name : {"pan", "tilt", "zoom", "focus", "pan_abs", "tilt_abs", "zoom_abs", "focus_abs",
				 "autofocus", "wb_onepush", "presets"})
		obs_data_set_bool(features, name, true);
}

static void emit_signal(ndi_ptz_t *p, const char *name, const std::function<void(calldata_t *)> &fill)
{
	if (off(p))
		return;
	std::lock_guard<std::recursive_mutex> guard(p->api_lock);
	calldata_t cd = {};
	calldata_set_ptr(&cd, "source", p->source);
	if (fill)
		fill(&cd);
	signal_handler_signal(obs_source_get_signal_handler(p->source), name, &cd);
	calldata_free(&cd);
}

// ptz_device_add and ptz_device_remove are on OBS's global handler, where a controller declares
// them; with none loaded they are not there, and a signal sent to them is not heard
static void emit_global(ndi_ptz_t *p, const char *name)
{
	std::lock_guard<std::recursive_mutex> guard(p->api_lock);
	obs_source_t *source = p->source;
	calldata_t cd = {};
	calldata_set_ptr(&cd, "source", source);
	signal_handler_signal(obs_get_signal_handler(), name, &cd);
	calldata_free(&cd);
}

static void rebuild_state(ndi_ptz_t *p)
{
	obs_data_t *state = obs_data_create();
	bool connected = p->connected.load();
	obs_data_set_bool(state, "connected", connected);
	obs_data_set_string(state, "source", obs_source_get_name(p->source));
	OBSDataAutoRelease features = obs_data_create();
	fill_features(features, connected);
	obs_data_set_obj(state, "features", features);
	if (p->af_known.load())
		obs_data_set_bool(state, "focus_af_enabled", p->af_enabled.load());

	std::lock_guard<std::mutex> guard(p->state_lock);
	if (p->state)
		obs_data_release(p->state);
	p->state = state;
}

// The copy ptz_get_state gives is made before the signal, so it is never older than one
static void announce(ndi_ptz_t *p, obs_data_t *changed)
{
	std::lock_guard<std::recursive_mutex> guard(p->api_lock);
	rebuild_state(p);
	emit_signal(p, "ptz_state_changed", [&](calldata_t *cd) { calldata_set_ptr(cd, "changed", changed); });
}

void ndi_ptz_set_connected(ndi_ptz_t *p, bool supported)
{
	if (p->connected.exchange(supported) == supported)
		return;
	// Under the live lock, so that it says what is so after any change of priority that came between
	std::lock_guard<std::mutex> guard(live_lock);
	if (std::find(live.begin(), live.end(), p) == live.end())
		return;
	bool connected = p->connected.load();
	OBSDataAutoRelease changed = obs_data_create();
	OBSDataAutoRelease features = obs_data_create();
	fill_features(features, connected);
	obs_data_set_obj(changed, "features", features);
	obs_data_set_bool(changed, "connected", connected);
	announce(p, changed);
}

void ndi_ptz_source_renamed(ndi_ptz_t *p)
{
	std::lock_guard<std::mutex> guard(live_lock);
	if (std::find(live.begin(), live.end(), p) == live.end())
		return;
	{
		// The receiver is named for the source, so it is made again with the new name
		std::lock_guard<std::mutex> cfg(p->cfg_lock);
		p->recv_name = recv_name_for(p->source);
		p->cfg_generation++;
	}
	p->cfg_cv.notify_all();
	OBSDataAutoRelease changed = obs_data_create();
	obs_data_set_string(changed, "source", obs_source_get_name(p->source));
	announce(p, changed);
}

// A device says it is there when it is on, and that it is gone when it is not: OBS can take no proc
// back
static void announce_presence(ndi_ptz_t *p)
{
	bool present = !off(p);
	if (present == p->announced)
		return;
	p->announced = present;
	std::lock_guard<std::recursive_mutex> guard(p->api_lock);
	if (present) {
		rebuild_state(p);
		emit_global(p, "ptz_device_add");
	} else {
		emit_global(p, "ptz_device_remove");
	}
}

static void queue_announce(ndi_ptz_t *p)
{
	// Left until the signal or the call that caused it is let go, which can be with OBS's locks
	// held, and until the source is made, so that it is ready to be asked
	QMetaObject::invokeMethod(
		QCoreApplication::instance(),
		[p]() {
			// Held while it is said: the source is destroyed on another thread, and
			// ndi_ptz_destroy() waits here before it deletes p
			std::lock_guard<std::mutex> guard(live_lock);
			if (std::find(live.begin(), live.end(), p) == live.end())
				return;
			announce_presence(p);
		},
		Qt::QueuedConnection);
}

static float clamp_to(double v, double lo, double hi)
{
	return (float)std::min(hi, std::max(lo, v));
}

enum { AXIS_PAN, AXIS_TILT, AXIS_ZOOM, AXIS_FOCUS };

// A speed asked for, as sent: capped, then reversed if the axis is
static float speed(const ndi_ptz_t *p, double v, int axis)
{
	float limit = p->speed_max[axis].load();
	float s = clamp_to(v, -(double)limit, (double)limit);
	// The API's speed is the way the position goes. NDI's pan speed is -1.0 for right, which is
	// the way the position goes down. Its focus is the API's: 1.0 is near, as the speed goes in
	if (axis == AXIS_PAN)
		s = -s;
	return p->invert[axis].load() ? -s : s;
}

static bool get_float(calldata_t *cd, const char *key, double *v)
{
	return calldata_get_float(cd, key, v);
}

static void proc_stop(void *data, calldata_t *)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	p->recall_generation++;
	clear_moves(p);
	// Even with no PTZ yet: a stop is kept for a camera that is back (see post_cmd())
	post_cmd(p, {NdiPtzCmdKind::Stop});
}

// OBS says "remove" when the source is deleted, but destroys it only when the last hold on it is let
// go, which can be later. The device is gone from then: it stops what moves, says it is gone, and lets
// the camera go, and ndi_ptz_destroy() is left to do no more than it has done
static void on_source_removed(void *data, calldata_t *)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (p->removed.exchange(true))
		return;
	// Before it is off, as a stop is not done of a device that is
	proc_stop(p, nullptr);
	p->enabled = false;
	{
		std::lock_guard<std::mutex> guard(p->cfg_lock);
		p->cfg_generation++;
	}
	p->cfg_cv.notify_all();
	// Left until the signal is let go, which can be with OBS's locks held
	queue_announce(p);
}

static void proc_move(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p) || !device_active(p))
		return;
	static const char *const keys[4] = {"pan", "tilt", "zoom", "focus"};
	std::lock_guard<std::mutex> guard(p->move_lock);
	bool given[4];
	bool moving = false;
	for (int i = 0; i < 4; i++) {
		double v;
		given[i] = get_float(cd, keys[i], &v);
		if (given[i]) {
			p->speed_now[i] = clamp_to(v, -1.0, 1.0);
			moving = moving || p->speed_now[i] != 0.0f;
		}
	}
	if (moving)
		p->recall_generation++;
	// NDI's one command for pan and tilt has both, so an axis left out is sent as it was
	if (given[AXIS_PAN] || given[AXIS_TILT])
		post_cmd(p, {NdiPtzCmdKind::PanTiltSpeed, speed(p, p->speed_now[AXIS_PAN], AXIS_PAN),
			     speed(p, p->speed_now[AXIS_TILT], AXIS_TILT)});
	if (given[AXIS_ZOOM])
		post_cmd(p, {NdiPtzCmdKind::ZoomSpeed, speed(p, p->speed_now[AXIS_ZOOM], AXIS_ZOOM)});
	if (given[AXIS_FOCUS]) {
		float sent = speed(p, p->speed_now[AXIS_FOCUS], AXIS_FOCUS);
		obs_log(LOG_DEBUG, "'%s' ptz_move focus=%f; as NDI focus speed=%f", obs_source_get_name(p->source),
			p->speed_now[AXIS_FOCUS], sent);
		set_focus_speed(p, sent);
	}
}

static void proc_move_abs(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p) || !device_active(p))
		return;
	p->recall_generation++;
	double pan = 0.0, tilt = 0.0, zoom, focus;
	bool has_pan = get_float(cd, "pan", &pan);
	bool has_tilt = get_float(cd, "tilt", &tilt);
	if (has_pan && has_tilt) {
		// The move to a position ends the speeds before it: a later move of one axis is not to
		// send the other at the speed it had. Under the lock of the speeds, as a move is
		std::lock_guard<std::mutex> guard(p->move_lock);
		p->speed_now[AXIS_PAN] = 0.0f;
		p->speed_now[AXIS_TILT] = 0.0f;
		post_cmd(p, {NdiPtzCmdKind::PanTiltAbs, clamp_to(pan, -1.0, 1.0), clamp_to(tilt, -1.0, 1.0)});
	} else if (has_pan || has_tilt)
		// The other axis stays where it is, which the API has a device take from its state,
		// and NDI says nothing of where the camera is: neither moves
		obs_log(LOG_DEBUG, "ptz_move_abs: one of pan and tilt alone, with no position known for the other");
	// NDI's zoom 0.0 is zoomed in where the API's is wide
	if (get_float(cd, "zoom", &zoom)) {
		std::lock_guard<std::mutex> guard(p->move_lock);
		p->speed_now[AXIS_ZOOM] = 0.0f;
		post_cmd(p, {NdiPtzCmdKind::ZoomAbs, 1.0f - clamp_to(zoom, 0.0, 1.0)});
	}
	if (get_float(cd, "focus", &focus)) {
		// NDI's 0.0 is infinity and 1.0 as close as it can: the API's focus is the same
		float pos = clamp_to(focus, 0.0, 1.0);
		{
			// Sent under the lock too, so that a step of the thread cannot come after it
			std::lock_guard<std::mutex> guard(p->focus_lock);
			p->focus_speed = 0.0f;
			p->focus_gen++;
			p->focus_pos = pos;
			post_cmd(p, {NdiPtzCmdKind::FocusAbs, pos});
		}
		p->focus_cv.notify_all();
	}
}

static void proc_trigger(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	const char *name = calldata_string(cd, "name");
	if (name && strcmp(name, "wb_onepush") == 0 && device_active(p))
		post_cmd(p, {NdiPtzCmdKind::WbOnepush});
	else
		obs_log(LOG_DEBUG, "ptz_trigger '%s' is not one this device does", name ? name : "");
}

static void proc_get_api_version(void *data, calldata_t *cd)
{
	// A device that is off gives no version a caller can use
	if (off(static_cast<ndi_ptz_t *>(data)))
		return;
	calldata_set_int(cd, "major", NDI_PTZ_API_MAJOR);
	calldata_set_int(cd, "minor", NDI_PTZ_API_MINOR);
}

static void proc_get_state(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	auto state = static_cast<obs_data_t *>(calldata_ptr(cd, "state"));
	if (!state)
		return;
	// From any thread: the state as last announced
	std::lock_guard<std::mutex> guard(p->state_lock);
	if (p->state)
		obs_data_apply(state, p->state);
}

static void proc_get_statistics(void *, calldata_t *)
{
	// NDI reports none
}

static void proc_get_parent_source(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	calldata_set_ptr(cd, "return", obs_source_get_ref(p->source));
}

static void proc_request_state(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	auto state = static_cast<obs_data_t *>(calldata_ptr(cd, "state"));
	if (!state || !obs_data_has_user_value(state, "focus_af_enabled") || !device_active(p))
		return;
	bool on = obs_data_get_bool(state, "focus_af_enabled");
	// NDI can only turn autofocus on: a manual focus command turns it off
	if (on)
		post_cmd(p, {NdiPtzCmdKind::AutoFocus});
	p->af_enabled = on;
	p->af_known = true;
	OBSDataAutoRelease changed = obs_data_create();
	obs_data_set_bool(changed, "focus_af_enabled", on);
	announce(p, changed);
}

static void proc_get_camera_report(void *data, calldata_t *cd)
{
	if (off(static_cast<ndi_ptz_t *>(data)))
		return;
	calldata_set_string(cd, "report", "");
}

//
// Settings of the device: what a controller shows and edits of it, in place of the settings of the
// source, which has many that are none of the device's
//

static const char *const speed_max_keys[4] = {"pan_speed_max", "tilt_speed_max", "zoom_speed_max", "focus_speed_max"};
static const char *const invert_keys[4] = {"pan_invert", "tilt_invert", "zoom_invert", "focus_invert"};
static const char *const axis_texts[4] = {"NDIPlugin.PTZ.Pan", "NDIPlugin.PTZ.Tilt", "NDIPlugin.PTZ.Zoom",
					  "NDIPlugin.PTZ.Focus"};

static void proc_get_properties(void *data, calldata_t *cd)
{
	if (off(static_cast<ndi_ptz_t *>(data)))
		return;
	obs_properties_t *props = obs_properties_create();
	obs_properties_t *general = obs_properties_create();
	for (int i = 0; i < 4; i++) {
		std::string speed_text =
			std::string(obs_module_text(axis_texts[i])) + " " + obs_module_text("NDIPlugin.PTZ.SpeedMax");
		std::string invert_text =
			std::string(obs_module_text(axis_texts[i])) + " " + obs_module_text("NDIPlugin.PTZ.Invert");
		obs_properties_add_float_slider(general, speed_max_keys[i], speed_text.c_str(), 0.1, 1.0, 1.0 / 1024);
		obs_properties_add_bool(general, invert_keys[i], invert_text.c_str());
	}
	obs_properties_add_group(props, "general", obs_module_text("NDIPlugin.PTZ.CameraSettings"), OBS_GROUP_NORMAL,
				 general);
	// New, and the caller's to destroy
	calldata_set_ptr(cd, "return", props);
}

static void proc_get_settings(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	obs_data_t *settings = obs_data_create();
	for (int i = 0; i < 4; i++) {
		obs_data_set_double(settings, speed_max_keys[i], p->speed_max[i].load());
		obs_data_set_bool(settings, invert_keys[i], p->invert[i].load());
	}
	// A new reference, which the caller releases
	calldata_set_ptr(cd, "return", settings);
}

static void proc_update_settings(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	auto changes = static_cast<obs_data_t *>(calldata_ptr(cd, "settings"));
	if (!changes)
		return;
	// Only the device's own: the rest is the source's. They are kept in its settings, and
	// ndi_ptz_update_settings() applies them when the source updates, as it does for any change
	OBSDataAutoRelease own = obs_data_create();
	bool any = false;
	for (int i = 0; i < 4; i++) {
		if (obs_data_has_user_value(changes, speed_max_keys[i])) {
			obs_data_set_double(own, speed_max_keys[i], obs_data_get_double(changes, speed_max_keys[i]));
			any = true;
		}
		if (obs_data_has_user_value(changes, invert_keys[i])) {
			obs_data_set_bool(own, invert_keys[i], obs_data_get_bool(changes, invert_keys[i]));
			any = true;
		}
	}
	if (any)
		obs_source_update(p->source, own);
}

//
// Presets, all of the camera store: the slots NDI keeps, numbered from 0
//

static std::string preset_id(int slot)
{
	return "camera:" + std::to_string(slot);
}

// -1 for an id that is not of this device's store
static int preset_slot(const char *id)
{
	if (!id || strncmp(id, "camera:", 7) != 0)
		return -1;
	char *end = nullptr;
	long n = strtol(id + 7, &end, 10);
	if (!end || *end || n < 0 || n >= NDI_PTZ_PRESET_SLOTS)
		return -1;
	return (int)n;
}

static ndi_preset_t *find_preset(ndi_ptz_t *p, int slot)
{
	for (auto &pr : p->presets)
		if (pr.slot == slot)
			return &pr;
	return nullptr;
}

// The presets the source was saved with, read once, the first time they are wanted, with api_lock
// held: update() can come from other threads, and from the graphics thread for a video source
static void ensure_presets_loaded(ndi_ptz_t *p)
{
	if (p->presets_loaded)
		return;
	p->presets_loaded = true;
	OBSDataAutoRelease settings = obs_source_get_settings(p->source);
	OBSDataArrayAutoRelease saved = obs_data_get_array(settings, "presets");
	if (!saved) {
		p->presets.clear();
		return;
	}
	std::vector<ndi_preset_t> presets;
	size_t n = obs_data_array_count(saved);
	for (size_t i = 0; i < n; i++) {
		OBSDataAutoRelease item = obs_data_array_item(saved, i);
		int slot = preset_slot(obs_data_get_string(item, "id"));
		if (slot < 0)
			continue;
		presets.push_back({slot, obs_data_get_string(item, "name"), obs_data_get_string(item, "thumbnail")});
	}
	OBSDataArrayAutoRelease order = obs_data_get_array(settings, "preset_order");
	if (order) {
		std::vector<ndi_preset_t> ordered;
		size_t m = obs_data_array_count(order);
		for (size_t i = 0; i < m; i++) {
			OBSDataAutoRelease item = obs_data_array_item(order, i);
			int slot = preset_slot(obs_data_get_string(item, "id"));
			auto it = std::find_if(presets.begin(), presets.end(),
					       [slot](auto &pr) { return pr.slot == slot; });
			if (it != presets.end()) {
				ordered.push_back(*it);
				presets.erase(it);
			}
		}
		ordered.insert(ordered.end(), presets.begin(), presets.end());
		presets = std::move(ordered);
	}
	p->presets = std::move(presets);
}

//
// Priority: a PTZ Device filter on the same source wins
//

static void devices_changed(ndi_ptz_t *p)
{
	bool active;
	{
		std::lock_guard<std::mutex> guard(p->lock);
		active = !p->devices.empty();
		if (p->suppressed.exchange(active) == active)
			return;
		if (active) {
			// Stop what is moving once, so the camera does not drift; nothing is waiting to be
			// sent after it, as commands are sent when posted
			if (can_send_locked(p))
				send_locked(p, {NdiPtzCmdKind::Stop});
		}
	}
	// Not under the lock of the receiver. Nothing is sent from now, so a step in the way is dropped;
	// this ends the moves, so that none is back when the priority is
	if (active)
		clear_moves(p);
	obs_log(LOG_INFO, "'%s' PTZ device filter %s; NDI PTZ %s", obs_source_get_name(p->source),
		active ? "is on the source" : "is gone", active ? "stopped" : "resumed");
	queue_announce(p);
}

static void persist_presets(ndi_ptz_t *p)
{
	OBSDataAutoRelease settings = obs_data_create();
	OBSDataArrayAutoRelease presets = obs_data_array_create();
	OBSDataArrayAutoRelease order = obs_data_array_create();
	for (auto &pr : p->presets) {
		OBSDataAutoRelease item = obs_data_create();
		obs_data_set_string(item, "id", preset_id(pr.slot).c_str());
		obs_data_set_string(item, "name", pr.name.c_str());
		obs_data_set_string(item, "thumbnail", pr.thumbnail.c_str());
		obs_data_array_push_back(presets, item);
		OBSDataAutoRelease ordered = obs_data_create();
		obs_data_set_string(ordered, "id", preset_id(pr.slot).c_str());
		obs_data_array_push_back(order, ordered);
	}
	obs_data_set_array(settings, "presets", presets);
	obs_data_set_array(settings, "preset_order", order);
	obs_source_update(p->source, settings);
}

static void proc_preset_get_list(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	std::lock_guard<std::recursive_mutex> guard(p->api_lock);
	ensure_presets_loaded(p);
	obs_data_t *list = obs_data_create();
	OBSDataAutoRelease presets = obs_data_create();
	OBSDataArrayAutoRelease order = obs_data_array_create();
	for (auto &pr : p->presets) {
		std::string id = preset_id(pr.slot);
		OBSDataAutoRelease item = obs_data_create();
		obs_data_set_string(item, "id", id.c_str());
		obs_data_set_string(item, "store", "camera");
		obs_data_set_string(item, "name", pr.name.c_str());
		obs_data_set_string(item, "camera_name", "");
		obs_data_set_string(item, "thumbnail", pr.thumbnail.c_str());
		obs_data_set_obj(presets, id.c_str(), item);
		OBSDataAutoRelease ordered = obs_data_create();
		obs_data_set_string(ordered, "id", id.c_str());
		obs_data_array_push_back(order, ordered);
	}
	obs_data_set_obj(list, "presets", presets);
	obs_data_set_array(list, "order", order);
	OBSDataAutoRelease stores = obs_data_create();
	obs_data_set_bool(stores, "camera", true);
	obs_data_set_obj(list, "stores", stores);
	obs_data_set_bool(list, "names_on_camera", false);
	obs_data_set_bool(list, "enumerable", false);
	OBSDataAutoRelease value_keys = obs_data_create();
	obs_data_set_obj(list, "value_keys", value_keys);
	calldata_set_ptr(cd, "return", list);
}

static void proc_preset_save(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	int slot = preset_slot(calldata_string(cd, "id"));
	if (slot < 0 || !device_active(p))
		return;
	post_cmd(p, {NdiPtzCmdKind::PresetStore, 0.0f, 0.0f, slot});
}

static void proc_preset_recall(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	int slot = preset_slot(calldata_string(cd, "id"));
	if (slot < 0 || !device_active(p))
		return;
	// The speeds before it are over, as for a move to a position: a later move of one axis is not
	// to send the other at the speed it had, and a focus that is stepping is not to go on and move
	// the camera from the preset. Before it is sent, so that no step can come after it
	clear_moves(p);
	post_cmd(p, {NdiPtzCmdKind::PresetRecall, 0.0f, 0.0f, slot});

	// NDI says nothing of the camera arriving, so, as the API says of a device without
	// move_completion, it is taken to have after a fixed time, unless a newer recall or a
	// move came first
	unsigned generation = ++p->recall_generation;
	std::string id = preset_id(slot);
	QTimer::singleShot(NDI_PTZ_RECALL_ARRIVED_MS, QCoreApplication::instance(), [p, generation, id]() {
		std::lock_guard<std::mutex> guard(live_lock);
		if (std::find(live.begin(), live.end(), p) == live.end() || p->recall_generation.load() != generation)
			return;
		emit_signal(p, "ptz_preset_recalled", [&](calldata_t *c) { calldata_set_string(c, "id", id.c_str()); });
	});
}

static void proc_preset_capture_thumbnail(void *data, calldata_t *)
{
	// Thumbnails are not made by this device: its presets have none to replace
	(void)data;
	obs_log(LOG_DEBUG, "ptz_preset_capture_thumbnail: this device makes no thumbnails");
}

static void proc_preset_get_thumbnail(void *data, calldata_t *cd)
{
	if (off(static_cast<ndi_ptz_t *>(data)))
		return;
	// Its presets have none
	calldata_set_string(cd, "mime", "");
	calldata_set_string(cd, "data", "");
}

static void proc_preset_create(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	calldata_set_string(cd, "return", "");
	std::lock_guard<std::recursive_mutex> guard(p->api_lock);
	ensure_presets_loaded(p);
	const char *store = calldata_string(cd, "store");
	if (!store || strcmp(store, "camera") != 0 || !device_active(p))
		return;
	int slot = 0;
	while (slot < NDI_PTZ_PRESET_SLOTS && find_preset(p, slot))
		slot++;
	if (slot == NDI_PTZ_PRESET_SLOTS)
		return;

	const char *name = calldata_string(cd, "name");
	p->presets.push_back({slot, name ? name : "", ""});
	post_cmd(p, {NdiPtzCmdKind::PresetStore, 0.0f, 0.0f, slot});
	persist_presets(p);

	std::string id = preset_id(slot);
	std::string request = "ndi-" + std::to_string(++p->request_counter);
	emit_signal(p, "ptz_preset_added", [&](calldata_t *c) { calldata_set_string(c, "id", id.c_str()); });
	// The request is over after this has returned
	QTimer::singleShot(0, QCoreApplication::instance(), [p, request, id]() {
		std::lock_guard<std::mutex> guard(live_lock);
		if (std::find(live.begin(), live.end(), p) == live.end())
			return;
		emit_signal(p, "ptz_preset_create_done", [&](calldata_t *c) {
			calldata_set_string(c, "request", request.c_str());
			calldata_set_string(c, "id", id.c_str());
		});
	});
	calldata_set_string(cd, "return", request.c_str());
}

static void proc_preset_delete(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	std::lock_guard<std::recursive_mutex> guard(p->api_lock);
	ensure_presets_loaded(p);
	const char *id = calldata_string(cd, "id");
	int slot = preset_slot(id);
	auto it = std::find_if(p->presets.begin(), p->presets.end(), [slot](auto &pr) { return pr.slot == slot; });
	if (it == p->presets.end())
		return;
	p->presets.erase(it);
	persist_presets(p);
	std::string removed = id;
	emit_signal(p, "ptz_preset_removed", [&](calldata_t *c) { calldata_set_string(c, "id", removed.c_str()); });
}

static void proc_preset_update(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	std::lock_guard<std::recursive_mutex> guard(p->api_lock);
	ensure_presets_loaded(p);
	const char *id = calldata_string(cd, "id");
	auto changes = static_cast<obs_data_t *>(calldata_ptr(cd, "changes"));
	ndi_preset_t *pr = find_preset(p, preset_slot(id));
	if (!pr || !changes)
		return;
	OBSDataAutoRelease changed = obs_data_create();
	if (obs_data_has_user_value(changes, "name")) {
		pr->name = obs_data_get_string(changes, "name");
		obs_data_set_string(changed, "name", pr->name.c_str());
	}
	if (obs_data_has_user_value(changes, "thumbnail")) {
		pr->thumbnail = obs_data_get_string(changes, "thumbnail");
		obs_data_set_string(changed, "thumbnail", pr->thumbnail.c_str());
	}
	persist_presets(p);
	std::string changed_id = id;
	emit_signal(p, "ptz_preset_changed", [&](calldata_t *c) {
		calldata_set_string(c, "id", changed_id.c_str());
		calldata_set_ptr(c, "changed", changed);
	});
}

static void proc_preset_move(void *data, calldata_t *cd)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	std::lock_guard<std::recursive_mutex> guard(p->api_lock);
	ensure_presets_loaded(p);
	int slot = preset_slot(calldata_string(cd, "id"));
	auto it = std::find_if(p->presets.begin(), p->presets.end(), [slot](auto &pr) { return pr.slot == slot; });
	if (it == p->presets.end())
		return;
	ndi_preset_t moved = *it;
	p->presets.erase(it);
	long long index = calldata_int(cd, "index");
	index = std::min<long long>(std::max<long long>(index, 0), (long long)p->presets.size());
	p->presets.insert(p->presets.begin() + index, moved);
	persist_presets(p);
	emit_signal(p, "ptz_preset_order_changed", nullptr);
}

static void proc_preset_refresh(void *data, calldata_t *)
{
	auto p = static_cast<ndi_ptz_t *>(data);
	if (off(p))
		return;
	emit_signal(p, "ptz_preset_list_reset", nullptr);
}

struct proc_def_t {
	const char *decl;
	proc_handler_proc_t fn;
	const char *thread; // every proc is "any": the device does its own locking
	const char *access; // "read", "control" or "none"
};

static const std::vector<proc_def_t> &proc_defs();

static const char *const signal_decls[] = {
	"void ptz_state_changed(ptr source, ptr changed)",
	"void ptz_preset_added(ptr source, string id)",
	"void ptz_preset_removed(ptr source, string id)",
	"void ptz_preset_order_changed(ptr source)",
	"void ptz_preset_changed(ptr source, string id, ptr changed)",
	"void ptz_preset_recalled(ptr source, string id)",
	"void ptz_preset_list_reset(ptr source)",
	"void ptz_preset_create_done(ptr source, string request, string id)",
	"void ptz_settings_changed(ptr source)",
};

// "void ptz_preset_recall(string id)" is named "ptz_preset_recall"
static std::string decl_name(const std::string &decl)
{
	size_t start = decl.find("ptz_");
	size_t end = decl.find('(');
	return decl.substr(start, end - start);
}

static void proc_get_api_info(void *data, calldata_t *cd)
{
	if (off(static_cast<ndi_ptz_t *>(data)))
		return;
	obs_data_t *info = obs_data_create();
	OBSDataArrayAutoRelease procs = obs_data_array_create();
	for (auto &def : proc_defs()) {
		OBSDataAutoRelease item = obs_data_create();
		obs_data_set_string(item, "name", decl_name(def.decl).c_str());
		obs_data_set_string(item, "decl", def.decl);
		obs_data_set_string(item, "thread", def.thread);
		obs_data_set_string(item, "access", def.access);
		obs_data_array_push_back(procs, item);
	}
	obs_data_set_array(info, "procs", procs);
	OBSDataArrayAutoRelease sigs = obs_data_array_create();
	for (const char *decl : signal_decls) {
		OBSDataAutoRelease item = obs_data_create();
		obs_data_set_string(item, "name", decl_name(decl).c_str());
		obs_data_set_string(item, "decl", decl);
		obs_data_array_push_back(sigs, item);
	}
	obs_data_set_array(info, "signals", sigs);
	calldata_set_ptr(cd, "return", info);
}

// What a device has: it has no home, relative moves or thumbnails to make, and so no procs for them
static const std::vector<proc_def_t> &proc_defs()
{
	static const std::vector<proc_def_t> defs = {
		{"void ptz_get_api_version(out int major, out int minor)", proc_get_api_version, "any", "read"},
		{"ptr ptz_get_api_info()", proc_get_api_info, "any", "read"},
		{"void ptz_stop()", proc_stop, "any", "control"},
		{"void ptz_move(float pan, float tilt, float zoom, float focus)", proc_move, "any", "control"},
		{"void ptz_move_abs(float pan, float tilt, float zoom, float focus)", proc_move_abs, "any", "control"},
		{"ptr ptz_get_state(ptr state)", proc_get_state, "any", "read"},
		{"ptr ptz_get_statistics(ptr statistics)", proc_get_statistics, "any", "read"},
		{"ptr ptz_get_parent_source()", proc_get_parent_source, "any", "none"},
		{"void ptz_request_state(ptr state)", proc_request_state, "any", "control"},
		{"void ptz_trigger(string name)", proc_trigger, "any", "control"},
		{"void ptz_get_camera_report(out string report)", proc_get_camera_report, "any", "read"},
		{"ptr ptz_preset_get_list()", proc_preset_get_list, "any", "read"},
		{"void ptz_preset_save(string id)", proc_preset_save, "any", "control"},
		{"void ptz_preset_recall(string id)", proc_preset_recall, "any", "control"},
		{"void ptz_preset_get_thumbnail(string id, out string mime, out string data)",
		 proc_preset_get_thumbnail, "any", "read"},
		{"void ptz_preset_capture_thumbnail(string id, bool if_arrived)", proc_preset_capture_thumbnail, "any",
		 "control"},
		{"string ptz_preset_create(string name, string store)", proc_preset_create, "any", "control"},
		{"void ptz_preset_delete(string id)", proc_preset_delete, "any", "control"},
		{"void ptz_preset_update(string id, ptr changes)", proc_preset_update, "any", "control"},
		{"void ptz_preset_move(string id, int index)", proc_preset_move, "any", "control"},
		{"void ptz_preset_refresh()", proc_preset_refresh, "any", "control"},
		{"ptr ptz_get_properties()", proc_get_properties, "any", "read"},
		{"ptr ptz_get_settings()", proc_get_settings, "any", "read"},
		{"void ptz_update_settings(ptr settings)", proc_update_settings, "any", "control"},
	};
	return defs;
}

void ndi_ptz_register(ndi_ptz_t *p)
{
	proc_handler_t *ph = obs_source_get_proc_handler(p->source);
	signal_handler_t *sh = obs_source_get_signal_handler(p->source);
	if (!ph || !sh) {
		obs_log(LOG_ERROR, "could not register the PTZ device API: no proc or signal handler");
		return;
	}

	for (auto &def : proc_defs()) {
		proc_handler_add(ph, def.decl, def.fn, p);
		obs_log(LOG_DEBUG, "ptz device proc: %s", def.decl);
	}
	for (const char *decl : signal_decls) {
		signal_handler_add(sh, decl);
		obs_log(LOG_DEBUG, "ptz device signal: %s", decl);
	}
}

void ndi_ptz_get_defaults(obs_data_t *settings)
{
	for (const char *key : {"pan_speed_max", "tilt_speed_max", "zoom_speed_max", "focus_speed_max"})
		obs_data_set_default_double(settings, key, 1.0);
	for (const char *key : {"pan_invert", "tilt_invert", "zoom_invert", "focus_invert"})
		obs_data_set_default_bool(settings, key, false);
	obs_data_set_default_string(settings, "type", "ndi");
}

void ndi_ptz_update_settings(ndi_ptz_t *p, obs_data_t *settings)
{
	bool changed = false;
	for (int i = 0; i < 4; i++) {
		double cap = obs_data_get_double(settings, speed_max_keys[i]);
		// The one cap of pan and tilt of an older version is both caps, when neither is set
		if ((i == AXIS_PAN || i == AXIS_TILT) && obs_data_has_user_value(settings, "pantilt_speed_max") &&
		    !obs_data_has_user_value(settings, speed_max_keys[i]))
			cap = obs_data_get_double(settings, "pantilt_speed_max");
		float new_cap = clamp_to(cap, 0.1, 1.0);
		if (p->speed_max[i].exchange(new_cap) != new_cap)
			changed = true;
		bool invert = obs_data_get_bool(settings, invert_keys[i]);
		if (p->invert[i].exchange(invert) != invert)
			changed = true;
	}

	// A source that is removed stays off, whatever it is updated with
	bool enabled = obs_data_get_bool(settings, "ndi_ptz") && !p->removed.load();
	std::string source_name = obs_data_get_string(settings, "ndi_source_name");
	bool enabled_changed = p->enabled.exchange(enabled) != enabled;
	// What was moving is stopped, so the camera does not drift. Before the receiver is let go
	if (enabled_changed && !enabled) {
		clear_moves(p);
		post_cmd(p, {NdiPtzCmdKind::Stop});
	}
	{
		std::lock_guard<std::mutex> guard(p->cfg_lock);
		if (enabled_changed || source_name != p->ndi_source_name)
			p->cfg_generation++;
		p->ndi_source_name = source_name;
	}
	p->cfg_cv.notify_all();
	if (enabled_changed)
		queue_announce(p);
	// Not for the other settings of the source, which a preset's saving and a rename change as well
	if (changed)
		emit_signal(p, "ptz_settings_changed", nullptr);
}
