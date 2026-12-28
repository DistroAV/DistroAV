/******************************************************************************
	Copyright (C) 2016-2026 DistroAV <contact@distroav.org>
	Assisted-by: Claude:claude-opus-5-6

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

#pragma once

#include <obs-module.h>

// The part of obs-websocket's vendor API the plugin uses: requests of our own,
// which a client makes with CallVendorRequest. obs-websocket offers the API as
// procs, so there is nothing to link to, and nothing happens where it is missing.
// See https://github.com/obsproject/obs-websocket/blob/master/lib/obs-websocket-api.h
namespace obs_websocket {

// Called on one of obs-websocket's own threads, never the UI thread.
typedef void (*request_callback_t)(obs_data_t *request_data, obs_data_t *response_data, void *priv_data);

// obs-websocket reads this struct through a pointer: the layout is its, not ours.
struct request_callback {
	request_callback_t callback;
	void *priv_data;
};

// The procs of obs-websocket, or nullptr if it is not loaded. It is sure to have
// loaded only once every module has, so call this from obs_module_post_load().
inline proc_handler_t *get_proc_handler()
{
	calldata_t cd = {};
	proc_handler_t *ph = nullptr;
	if (proc_handler_call(obs_get_proc_handler(), "obs_websocket_api_get_ph", &cd))
		ph = static_cast<proc_handler_t *>(calldata_ptr(&cd, "ph"));
	calldata_free(&cd);
	return ph;
}

// Returns the vendor, or nullptr if the name is taken.
inline void *register_vendor(proc_handler_t *ph, const char *name)
{
	calldata_t cd = {};
	calldata_set_string(&cd, "name", name);
	proc_handler_call(ph, "vendor_register", &cd);
	void *vendor = calldata_ptr(&cd, "vendor");
	calldata_free(&cd);
	return vendor;
}

inline bool register_request(proc_handler_t *ph, void *vendor, const char *type, request_callback_t callback,
			     void *priv_data = nullptr)
{
	request_callback cb = {callback, priv_data}; // copied by obs-websocket
	calldata_t cd = {};
	calldata_set_ptr(&cd, "vendor", vendor);
	calldata_set_string(&cd, "type", type);
	calldata_set_ptr(&cd, "callback", &cb);
	proc_handler_call(ph, "vendor_request_register", &cd);
	const bool success = calldata_bool(&cd, "success");
	calldata_free(&cd);
	return success;
}

} // namespace obs_websocket
