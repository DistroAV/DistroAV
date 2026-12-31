/******************************************************************************
	Copyright (C) 2016-2026 DistroAV <contact@distroav.org>
	Assisted-by: Claude:claude-sonnet-5.5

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
#include <obs-properties.h>

// Opens the "Network report" dialog showing the adapter, sender, and receiver
// tables from the NetworkMonitor singleton.
bool open_network_monitor_dialog();
void close_network_monitor_dialog();

// Writes the NDI configuration, read afresh from its file, to the OBS log.
// Whether or not the dialog is open; UI thread only.
void dump_ndi_config_to_log();
