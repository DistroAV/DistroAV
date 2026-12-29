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

#pragma once

#include <QDateTime>
#include <QString>
#include <QVersionNumber>

#define DEFAULT_UPDATE_LOCAL_PORT 5002

/**
 * Loads and Saves configuration settings from/to:
 * Linux: ~/.config/obs-studio/global.ini
 * MacOS: ~/Library/Application Support/obs-studio/global.ini
 * Windows: %APPDATA%\obs-studio\global.ini
 *
 * Example:
 * ```
 * [NDIPlugin]
 * MainOutputEnabled=true
 * MainOutputName=OBS PGM
 * PreviewOutputEnabled=false
 * PreviewOutputName=OBS Preview
 * TallyProgramEnabled=false
 * TallyPreviewEnabled=false
 * CheckForUpdates=true
 * AutoCheckForUpdates=true
 * MainOutputGroups=
 * PreviewOutputGroups=
 * CanvasOutputEnabled=false
 * CanvasOutputName=OBS Canvas
 * CanvasOutputGroups=
 * CanvasOutputCanvasUuid=
 * CanvasOutputCanvasName=
 * CanvasOutputAudioTrack=1
 * ```
 */
class Config {
public:
	static void Initialize();
	static Config *Current(bool load = true);
	static void Destroy();

	/**
	 * -1 = `--DistroAV-update-force=-1` : force update less than current version
	 * 0 = update normally
	 * 1= `--DistroAV-update-force=1` : force update greater than current version
	 */
	static int UpdateForce;
	/**
	 * Default: DEFAULT_UPDATE_LOCAL_PORT
	 * `--DistroAV-update-local`
	 * `--DistroAV-update-local=5000`
	 */
	static int UpdateLocalPort;
	static bool UpdateLastCheckIgnore;
	/**
	 * Force DistroAV requirement checks to fail (for automated testing)
	 */
	static bool CheckNdiLibForceFail;
	static bool CheckObsForceFail;
	/**
	 * Skip/Bypass DistroAV requirement checks (for advanced users only - not recommended)
	 * 
	 */
	static bool CheckNdiLibBypass;
	static bool CheckObsBypass;
	/**
	 * -1 = `--DistroAV-detect-obsndi-force=off` : force OBS-NDI not detected
	 *  0 = detect normally
	 *  1 = `--DistroAV-detect-obsndi-force=on` : force OBS-NDI detected
	 */
	static int DetectObsNdiForce;

	bool OutputEnabled;
	QString OutputName;
	QString OutputGroups;
	bool PreviewOutputEnabled;
	QString PreviewOutputName;
	QString PreviewOutputGroups;
	bool CanvasOutputEnabled;
	QString CanvasOutputName;
	QString CanvasOutputGroups;
	QString CanvasOutputCanvasUuid;
	QString CanvasOutputCanvasName;
	int CanvasOutputAudioTrack; // 1-6, the OBS audio track sent over NDI
	bool TallyProgramEnabled;
	bool TallyPreviewEnabled;

	QString GetInstallGUID();
	bool AutoCheckForUpdates();
	void AutoCheckForUpdates(bool value);
	void SkipUpdateVersion(const QVersionNumber &version);
	QVersionNumber SkipUpdateVersion();
	void LastUpdateCheck(const QDateTime &dateTime);
	QDateTime LastUpdateCheck();
	int MinAutoUpdateCheckIntervalSeconds();
	void MinAutoUpdateCheckIntervalSeconds(int seconds);

	// Network Monitor dialog state, persisted so it can be restored across
	// restarts: whether it was open, and its last known screen geometry.
	// LocX/LocY/Width/Height default to -1, meaning "never saved" - callers
	// should leave the dialog's Qt-computed placement/size alone in that case.
	bool NetworkMonitorUp();
	void NetworkMonitorUp(bool value);
	// Whether the Network Monitor's "Monitor" checkbox is on, i.e. statistics are
	// recorded and the monitor thread runs (independently of the dialog being
	// open). Defaults to true.
	bool NetworkMonitorEnabled();
	void NetworkMonitorEnabled(bool value);
	int NetworkMonitorLocX();
	int NetworkMonitorLocY();
	int NetworkMonitorWidth();
	int NetworkMonitorHeight();
	void SetNetworkMonitorGeometry(int x, int y, int width, int height);
	int NetworkMonitorActiveTab();
	void NetworkMonitorActiveTab(int index);

	// Per-table column state (show/hide, sort column/direction, width - and
	// order, since Qt bundles all of it into one QHeaderView::saveState()
	// blob) for each of the Network Monitor's three tables, base64-encoded
	// since the config file only stores strings/bools/ints/doubles. Empty
	// string means "never saved" - callers should leave the header's default
	// layout alone in that case.
	QString NetworkMonitorAdapterColumns();
	void NetworkMonitorAdapterColumns(const QString &value);
	QString NetworkMonitorSenderColumns();
	void NetworkMonitorSenderColumns(const QString &value);
	QString NetworkMonitorReceiverColumns();
	void NetworkMonitorReceiverColumns(const QString &value);

	void Save();

private:
	void Load();
	void SetDefaultsToAppStore();
	void GlobalToUserMigration();
	void SetDefaultsToUserStore();
	Config();
	static Config *_instance;
};
