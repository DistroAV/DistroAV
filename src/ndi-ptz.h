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

#pragma once

#include "plugin-main.h"

// PTZ for an NDI source.
//
// The PTZ Device API (below) is answered by a PTZ receiver of its own, a receiver that takes
// metadata only and is kept by a thread of the device's, while the source's PTZ is switched on.
// The commands the API's procs give are sent on it by the thread that called the proc. The
// source's own receiver, and its thread, are not used: they have nothing to do with PTZ.
struct ndi_ptz_t;

ndi_ptz_t *ndi_ptz_create(obs_source_t *source);
void ndi_ptz_destroy(ndi_ptz_t *p);

// PTZ Device API (obs-ptz's ptz-device-api.md), on the source's own
// proc_handler and signal_handler.
#define NDI_PTZ_API_MAJOR 0
#define NDI_PTZ_API_MINOR 12

// Registers the procs and signals on the source. Call once, from create.
void ndi_ptz_register(ndi_ptz_t *p);

// From the source's update(): speed caps, inversion, whether PTZ is on, and the NDI source to
// control.
void ndi_ptz_update_settings(ndi_ptz_t *p, obs_data_t *settings);

// For get_defaults(): the settings of the device the source keeps.
void ndi_ptz_get_defaults(obs_data_t *settings);

// The PTZ receiver's thread: whether the camera can do PTZ has been seen again.
// Announces a change as ptz_state_changed.
void ndi_ptz_set_connected(ndi_ptz_t *p, bool supported);

// True while an enabled PTZ Device filter is on the source: it has priority,
// so the source sends no NDI PTZ and says it can do nothing.
bool ndi_ptz_suppressed(const ndi_ptz_t *p);

// The source was renamed: its state's "source" follows it.
void ndi_ptz_source_renamed(ndi_ptz_t *p);
