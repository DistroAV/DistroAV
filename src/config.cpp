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

#include "config.h"

#include "plugin-main.h"

#include <util/config-file.h>

#include <QCoreApplication>
#include "config-notifier.h"

#define SECTION_NAME "NDIPlugin"

// User Settings
#define PARAM_MAIN_OUTPUT_ENABLED "MainOutputEnabled"
#define PARAM_MAIN_OUTPUT_NAME "MainOutputName"
#define PARAM_MAIN_OUTPUT_GROUPS "MainOutputGroups"
#define PARAM_PREVIEW_OUTPUT_ENABLED "PreviewOutputEnabled"
#define PARAM_PREVIEW_OUTPUT_NAME "PreviewOutputName"
#define PARAM_PREVIEW_OUTPUT_GROUPS "PreviewOutputGroups"
#define PARAM_CANVAS_OUTPUT_ENABLED "CanvasOutputEnabled"
#define PARAM_CANVAS_OUTPUT_NAME "CanvasOutputName"
#define PARAM_CANVAS_OUTPUT_GROUPS "CanvasOutputGroups"
#define PARAM_CANVAS_OUTPUT_CANVAS_UUID "CanvasOutputCanvasUuid"
#define PARAM_CANVAS_OUTPUT_CANVAS_NAME "CanvasOutputCanvasName"
#define PARAM_CANVAS_OUTPUT_AUDIO_TRACK "CanvasOutputAudioTrack"
#define PARAM_TALLY_PROGRAM_ENABLED "TallyProgramEnabled"
#define PARAM_TALLY_PREVIEW_ENABLED "TallyPreviewEnabled"
#define PARAM_SKIP_UPDATE_VERSION "SkipUpdateVersion"
#define PARAM_NETWORK_MONITOR_UP "NetworkMonitorUp"
#define PARAM_NETWORK_MONITOR_ENABLED "NetworkMonitorEnabled"
#define PARAM_NETWORK_MONITOR_LOC_X "NetworkMonitorLocX"
#define PARAM_NETWORK_MONITOR_LOC_Y "NetworkMonitorLocY"
#define PARAM_NETWORK_MONITOR_WIDTH "NetworkMonitorWidth"
#define PARAM_NETWORK_MONITOR_HEIGHT "NetworkMonitorHeight"
#define PARAM_NETWORK_MONITOR_ACTIVE_TAB "NetworkMonitorActiveTab"
#define PARAM_NETWORK_MONITOR_ADAPTER_COLUMNS "NetworkMonitorAdapterColumns"
#define PARAM_NETWORK_MONITOR_SENDER_COLUMNS "NetworkMonitorSenderColumns"
#define PARAM_NETWORK_MONITOR_RECEIVER_COLUMNS "NetworkMonitorReceiverColumns"

// App Settings
#define PARAM_AUTO_CHECK_FOR_UPDATES "AutoCheckForUpdates"
#define PARAM_LAST_UPDATE_CHECK "LastUpdateCheck"
#define PARAM_AUTO_CHECK_VERSION "AutoCheckVersion"
#define PARAM_MIN_AUTO_UPDATE_CHECK_INTERVAL_SECONDS "MinAutoUpdateCheckIntervalSeconds"

Config *Config::_instance = nullptr;

// Execution parameters (not stored in any config file)
int Config::UpdateForce = 0;
int Config::UpdateLocalPort = 0;
bool Config::UpdateLastCheckIgnore = false;
bool Config::CheckNdiLibForceFail = false;
bool Config::CheckObsForceFail = false;
bool Config::CheckNdiLibBypass = false;
bool Config::CheckObsBypass = false;
int Config::DetectObsNdiForce = 0;

enum ObsConfigType { OBS_CONFIG_STRING, OBS_CONFIG_BOOL };

std::map<std::string, enum ObsConfigType> ConfigTypeMap{
	{PARAM_MAIN_OUTPUT_ENABLED, OBS_CONFIG_BOOL},   {PARAM_MAIN_OUTPUT_NAME, OBS_CONFIG_STRING},
	{PARAM_MAIN_OUTPUT_GROUPS, OBS_CONFIG_STRING},  {PARAM_PREVIEW_OUTPUT_ENABLED, OBS_CONFIG_BOOL},
	{PARAM_PREVIEW_OUTPUT_NAME, OBS_CONFIG_STRING}, {PARAM_PREVIEW_OUTPUT_GROUPS, OBS_CONFIG_STRING},
	{PARAM_TALLY_PROGRAM_ENABLED, OBS_CONFIG_BOOL}, {PARAM_TALLY_PREVIEW_ENABLED, OBS_CONFIG_BOOL},
	{PARAM_SKIP_UPDATE_VERSION, OBS_CONFIG_STRING}};

void ProcessCommandLine()
{
	auto arguments = QCoreApplication::arguments();
	for (int i = 0; i < arguments.size(); i++) {
		auto argument = arguments.at(i).toLower();

		//
		// Logging
		//
		if (argument == "--distroav-debug") {
			obs_log(LOG_INFO, "config: DistroAV log level set to `debug`");
			LOG_LEVEL = LOG_DEBUG;
			continue;
		}
		if (argument == "--distroav-verbose") {
			obs_log(LOG_INFO, "config: DistroAV log level set to `verbose`");
			LOG_LEVEL = LOG_VERBOSE;
			continue;
		}
		if (argument.startsWith("--distroav-log")) {
			auto parts = argument.split("=");
			if (parts.size() > 1) {
				auto level = parts.at(1).toLower();
				if (level == "error") {
					obs_log(LOG_INFO, "config: DistroAV log level set to `error`");
					LOG_LEVEL = LOG_ERROR;
				} else if (level == "warning") {
					obs_log(LOG_INFO, "config: DistroAV log level set to `warning`");
					LOG_LEVEL = LOG_WARNING;
				} else if (level == "info") {
					obs_log(LOG_INFO, "config: DistroAV log level set to `info`");
					LOG_LEVEL = LOG_INFO;
				} else if (level == "debug") {
					obs_log(LOG_INFO, "config: DistroAV log level set to `debug`");
					LOG_LEVEL = LOG_DEBUG;
				} else if (level == "verbose") {
					obs_log(LOG_INFO, "config: DistroAV log level set to `verbose`");
					LOG_LEVEL = LOG_VERBOSE;
				}
			}
			obs_log(LOG_DEBUG, "config: DistroAV log level set to %d", LOG_LEVEL);
			continue;
		}

		//
		// Update
		//
		if (argument.startsWith("--distroav-update-force")) {
			auto parts = argument.split("=");
			if (parts.size() > 1) {
				Config::UpdateForce = parts.at(1).toInt();
				obs_log(LOG_INFO, "config: DistroAV update force set to %d", Config::UpdateForce);
			}
			continue;
		}
		if (argument == "--distroav-update-last-check-ignore") {
			obs_log(LOG_INFO, "config: DistroAV update last check ignore enabled");
			Config::UpdateLastCheckIgnore = true;
		}
		if (argument.startsWith("--distroav-update-local")) {
			obs_log(LOG_INFO, "config: DistroAV update host set to Local");
			Config::UpdateLocalPort = DEFAULT_UPDATE_LOCAL_PORT;
			auto parts = argument.split("=");
			if (parts.size() > 1) {
				auto port = parts.at(1).toInt();
				if (port > 0 && port < 65536) {
					Config::UpdateLocalPort = port;
				}
			}
			if (Config::UpdateLocalPort != DEFAULT_UPDATE_LOCAL_PORT) {
				obs_log(LOG_INFO, "config: DistroAV update port set to %d", Config::UpdateLocalPort);
			} else {
				obs_log(LOG_INFO, "config: DistroAV update port using default %d",
					Config::UpdateLocalPort);
			}
			continue;
		}

		//
		// Plugin's Requirement Checks - Force-fail (for automated testing)
		//
		if (argument == "--distroav-check-ndilib-forcefail") {
			obs_log(LOG_INFO, "config: Force DistroAV requirement check for NDI library version to fail");
			Config::CheckNdiLibForceFail = true;
			continue;
		}
		if (argument == "--distroav-check-obs-forcefail") {
			obs_log(LOG_INFO, "config: Force DistroAV requirement check for OBS version to fail");
			Config::CheckObsForceFail = true;
			continue;
		}

		//
		// Plugin's Requirement Checks Bypass (for advanced users only - not recommended)
		//
		if (argument == "--distroav-check-ndilib-ignore") {
			obs_log(LOG_INFO, "config: Ignore DistroAV requirement check for NDI library version");
			Config::CheckNdiLibBypass = true;
			continue;
		}
		if (argument == "--distroav-check-obs-ignore") {
			obs_log(LOG_INFO, "config: Ignore DistroAV requirement check for OBS version");
			Config::CheckObsBypass = true;
			continue;
		}

		//
		// OBS-NDI Detection
		//
		if (argument.startsWith("--distroav-detect-obsndi-force")) {
			auto parts = argument.split("=");
			if (parts.size() > 1) {
				auto force = parts.at(1).toLower();
				if (force == "off") {
					obs_log(LOG_INFO, "config: DistroAV detect OBS-NDI force off");
					Config::DetectObsNdiForce = -1;
				} else if (force == "on") {
					obs_log(LOG_INFO, "config: DistroAV detect OBS-NDI force on");
					Config::DetectObsNdiForce = 1;
				}
			}
		}
	}
}

void MigrateSetting(config_t *from, config_t *to, const char *section, const char *name)
{
	if (!config_has_user_value(from, section, name))
		return;

	if (ConfigTypeMap.count(name) == 0)
		return;

	const enum ObsConfigType type = ConfigTypeMap[name];

	switch (type) {
	case OBS_CONFIG_STRING:
		config_set_string(to, section, name, config_get_string(from, section, name));

		break;
	case OBS_CONFIG_BOOL:
		config_set_bool(to, section, name, config_get_bool(from, section, name));
		break;
	}
	config_remove_value(from, section, name);
	obs_log(LOG_INFO, "config: migrated configuration setting %s", name);
}

Config::Config()
	: OutputEnabled(false),
	  OutputName("OBS PGM"),
	  OutputGroups(""),
	  PreviewOutputEnabled(false),
	  PreviewOutputName("OBS Preview"),
	  PreviewOutputGroups(""),
	  CanvasOutputEnabled(false),
	  CanvasOutputName("OBS Canvas"),
	  CanvasOutputGroups(""),
	  CanvasOutputCanvasUuid(""),
	  CanvasOutputCanvasName(""),
	  CanvasOutputAudioTrack(1),
	  TallyProgramEnabled(true),
	  TallyPreviewEnabled(true)
{
	ProcessCommandLine();
	SetDefaultsToAppStore();
	SetDefaultsToUserStore();
	GlobalToUserMigration();
}

void Config::SetDefaultsToUserStore()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		config_set_default_bool(obs_config, SECTION_NAME, PARAM_MAIN_OUTPUT_ENABLED, OutputEnabled);
		config_set_default_string(obs_config, SECTION_NAME, PARAM_MAIN_OUTPUT_NAME, QT_TO_UTF8(OutputName));
		config_set_default_string(obs_config, SECTION_NAME, PARAM_MAIN_OUTPUT_GROUPS, QT_TO_UTF8(OutputGroups));

		config_set_default_bool(obs_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_ENABLED, PreviewOutputEnabled);
		config_set_default_string(obs_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_NAME,
					  QT_TO_UTF8(PreviewOutputName));
		config_set_default_string(obs_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_GROUPS,
					  QT_TO_UTF8(PreviewOutputGroups));

		config_set_default_bool(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_ENABLED, CanvasOutputEnabled);
		config_set_default_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_NAME,
					  QT_TO_UTF8(CanvasOutputName));
		config_set_default_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_GROUPS,
					  QT_TO_UTF8(CanvasOutputGroups));
		config_set_default_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_CANVAS_UUID,
					  QT_TO_UTF8(CanvasOutputCanvasUuid));
		config_set_default_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_CANVAS_NAME,
					  QT_TO_UTF8(CanvasOutputCanvasName));
		config_set_default_int(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_AUDIO_TRACK,
				       CanvasOutputAudioTrack);

		config_set_default_bool(obs_config, SECTION_NAME, PARAM_TALLY_PROGRAM_ENABLED, TallyProgramEnabled);
		config_set_default_bool(obs_config, SECTION_NAME, PARAM_TALLY_PREVIEW_ENABLED, TallyPreviewEnabled);

		config_set_default_bool(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_UP, false);
		config_set_default_bool(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_ENABLED, true);
		config_set_default_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_LOC_X, -1);
		config_set_default_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_LOC_Y, -1);
		config_set_default_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_WIDTH, -1);
		config_set_default_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_HEIGHT, -1);
		config_set_default_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_ACTIVE_TAB, 0);
		config_set_default_string(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_ADAPTER_COLUMNS, "");
		config_set_default_string(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_SENDER_COLUMNS, "");
		config_set_default_string(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_RECEIVER_COLUMNS, "");
	}
}

void Config::SetDefaultsToAppStore()
{
	auto app_config = GetAppConfig();
	if (app_config) {
		config_set_default_bool(app_config, SECTION_NAME, PARAM_AUTO_CHECK_FOR_UPDATES, true);

		const char *installed_version = config_get_string(app_config, SECTION_NAME, PARAM_AUTO_CHECK_VERSION);
		if (!installed_version || std::strcmp(installed_version, PLUGIN_VERSION) != 0) {
			config_set_bool(app_config, SECTION_NAME, PARAM_AUTO_CHECK_FOR_UPDATES, true);
			config_set_string(app_config, SECTION_NAME, PARAM_AUTO_CHECK_VERSION, PLUGIN_VERSION);
			config_save(app_config);
		}
	}
}

void Config::GlobalToUserMigration()
{
	auto app_config = GetAppConfig();
	auto user_config = GetUserConfig();

	if (app_config && user_config) {
		MigrateSetting(app_config, user_config, SECTION_NAME, PARAM_MAIN_OUTPUT_ENABLED);
		MigrateSetting(app_config, user_config, SECTION_NAME, PARAM_MAIN_OUTPUT_NAME);
		MigrateSetting(app_config, user_config, SECTION_NAME, PARAM_MAIN_OUTPUT_GROUPS);

		MigrateSetting(app_config, user_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_ENABLED);
		MigrateSetting(app_config, user_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_NAME);
		MigrateSetting(app_config, user_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_GROUPS);

		MigrateSetting(app_config, user_config, SECTION_NAME, PARAM_TALLY_PROGRAM_ENABLED);
		MigrateSetting(app_config, user_config, SECTION_NAME, PARAM_TALLY_PREVIEW_ENABLED);

		MigrateSetting(app_config, user_config, SECTION_NAME, PARAM_SKIP_UPDATE_VERSION);

		config_save(app_config);
		config_save(user_config);
	}
}

void Config::Load()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		OutputEnabled = config_get_bool(obs_config, SECTION_NAME, PARAM_MAIN_OUTPUT_ENABLED);
		OutputName = config_get_string(obs_config, SECTION_NAME, PARAM_MAIN_OUTPUT_NAME);
		OutputGroups = config_get_string(obs_config, SECTION_NAME, PARAM_MAIN_OUTPUT_GROUPS);

		PreviewOutputEnabled = config_get_bool(obs_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_ENABLED);
		PreviewOutputName = config_get_string(obs_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_NAME);
		PreviewOutputGroups = config_get_string(obs_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_GROUPS);

		CanvasOutputEnabled = config_get_bool(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_ENABLED);
		CanvasOutputName = config_get_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_NAME);
		CanvasOutputGroups = config_get_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_GROUPS);
		CanvasOutputCanvasUuid = config_get_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_CANVAS_UUID);
		CanvasOutputCanvasName = config_get_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_CANVAS_NAME);
		CanvasOutputAudioTrack = (int)config_get_int(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_AUDIO_TRACK);

		TallyProgramEnabled = config_get_bool(obs_config, SECTION_NAME, PARAM_TALLY_PROGRAM_ENABLED);
		TallyPreviewEnabled = config_get_bool(obs_config, SECTION_NAME, PARAM_TALLY_PREVIEW_ENABLED);
	}
}

void Config::Save()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		config_set_bool(obs_config, SECTION_NAME, PARAM_MAIN_OUTPUT_ENABLED, OutputEnabled);
		config_set_string(obs_config, SECTION_NAME, PARAM_MAIN_OUTPUT_NAME, QT_TO_UTF8(OutputName));
		config_set_string(obs_config, SECTION_NAME, PARAM_MAIN_OUTPUT_GROUPS, QT_TO_UTF8(OutputGroups));

		config_set_bool(obs_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_ENABLED, PreviewOutputEnabled);
		config_set_string(obs_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_NAME, QT_TO_UTF8(PreviewOutputName));
		config_set_string(obs_config, SECTION_NAME, PARAM_PREVIEW_OUTPUT_GROUPS,
				  QT_TO_UTF8(PreviewOutputGroups));

		config_set_bool(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_ENABLED, CanvasOutputEnabled);
		config_set_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_NAME, QT_TO_UTF8(CanvasOutputName));
		config_set_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_GROUPS, QT_TO_UTF8(CanvasOutputGroups));
		config_set_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_CANVAS_UUID,
				  QT_TO_UTF8(CanvasOutputCanvasUuid));
		config_set_string(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_CANVAS_NAME,
				  QT_TO_UTF8(CanvasOutputCanvasName));
		config_set_int(obs_config, SECTION_NAME, PARAM_CANVAS_OUTPUT_AUDIO_TRACK, CanvasOutputAudioTrack);

		config_set_bool(obs_config, SECTION_NAME, PARAM_TALLY_PROGRAM_ENABLED, TallyProgramEnabled);
		config_set_bool(obs_config, SECTION_NAME, PARAM_TALLY_PREVIEW_ENABLED, TallyPreviewEnabled);

		config_save(obs_config);

		// Notify any Qt UI/listeners that the configuration has changed so they can refresh.
		ConfigNotifier::instance();
		emit ConfigNotifier::instance() -> configChanged();
	}
}

QString Config::GetInstallGUID()
{
	auto obs_config = GetAppConfig();
	if (obs_config) {
		return config_get_string(obs_config, "General", "InstallGUID");
	}
	return 0;
}

bool Config::AutoCheckForUpdates()
{
	auto obs_config = GetAppConfig();
	if (obs_config) {
		return config_get_bool(obs_config, SECTION_NAME, PARAM_AUTO_CHECK_FOR_UPDATES);
	}
	return false;
}

void Config::AutoCheckForUpdates(bool value)
{
	auto obs_config = GetAppConfig();
	if (obs_config) {
		config_set_bool(obs_config, SECTION_NAME, PARAM_AUTO_CHECK_FOR_UPDATES, value);
		config_save(obs_config);
	}
}

void Config::SkipUpdateVersion(const QVersionNumber &version)
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		config_set_string(obs_config, SECTION_NAME, PARAM_SKIP_UPDATE_VERSION, QT_TO_UTF8(version.toString()));
		config_save(obs_config);
	}
}

QVersionNumber Config::SkipUpdateVersion()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		auto version = config_get_string(obs_config, SECTION_NAME, PARAM_SKIP_UPDATE_VERSION);
		if (version) {
			return QVersionNumber::fromString(version);
		}
	}
	return QVersionNumber();
}

QDateTime Config::LastUpdateCheck()
{
	auto obs_config = GetAppConfig();
	if (obs_config) {
		auto lastCheck = config_get_int(obs_config, SECTION_NAME, PARAM_LAST_UPDATE_CHECK);
		return QDateTime::fromSecsSinceEpoch(lastCheck);
	}
	return QDateTime();
}

void Config::LastUpdateCheck(const QDateTime &dateTime)
{
	auto obs_config = GetAppConfig();
	if (obs_config) {
		config_set_int(obs_config, SECTION_NAME, PARAM_LAST_UPDATE_CHECK, dateTime.toSecsSinceEpoch());
		config_save(obs_config);
	}
}

int Config::MinAutoUpdateCheckIntervalSeconds()
{
	auto obs_config = GetAppConfig();
	if (obs_config) {
		return (int)config_get_int(obs_config, SECTION_NAME, PARAM_MIN_AUTO_UPDATE_CHECK_INTERVAL_SECONDS);
	}
	return 0;
}

void Config::MinAutoUpdateCheckIntervalSeconds(int seconds)
{
	auto obs_config = GetAppConfig();
	if (obs_config) {
		config_set_int(obs_config, SECTION_NAME, PARAM_MIN_AUTO_UPDATE_CHECK_INTERVAL_SECONDS, seconds);
		config_save(obs_config);
	}
}

bool Config::NetworkMonitorUp()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		return config_get_bool(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_UP);
	}
	return false;
}

void Config::NetworkMonitorUp(bool value)
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		config_set_bool(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_UP, value);
		config_save(obs_config);
	}
}

bool Config::NetworkMonitorEnabled()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		return config_get_bool(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_ENABLED);
	}
	return true;
}

void Config::NetworkMonitorEnabled(bool value)
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		config_set_bool(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_ENABLED, value);
		config_save(obs_config);
	}
}

int Config::NetworkMonitorLocX()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		return (int)config_get_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_LOC_X);
	}
	return -1;
}

int Config::NetworkMonitorLocY()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		return (int)config_get_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_LOC_Y);
	}
	return -1;
}

int Config::NetworkMonitorWidth()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		return (int)config_get_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_WIDTH);
	}
	return -1;
}

int Config::NetworkMonitorHeight()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		return (int)config_get_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_HEIGHT);
	}
	return -1;
}

void Config::SetNetworkMonitorGeometry(int x, int y, int width, int height)
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		config_set_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_LOC_X, x);
		config_set_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_LOC_Y, y);
		config_set_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_WIDTH, width);
		config_set_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_HEIGHT, height);
		config_save(obs_config);
	}
}

int Config::NetworkMonitorActiveTab()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		return (int)config_get_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_ACTIVE_TAB);
	}
	return 0;
}

void Config::NetworkMonitorActiveTab(int index)
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		config_set_int(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_ACTIVE_TAB, index);
		config_save(obs_config);
	}
}

QString Config::NetworkMonitorAdapterColumns()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		return config_get_string(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_ADAPTER_COLUMNS);
	}
	return QString();
}

void Config::NetworkMonitorAdapterColumns(const QString &value)
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		config_set_string(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_ADAPTER_COLUMNS, QT_TO_UTF8(value));
		config_save(obs_config);
	}
}

QString Config::NetworkMonitorSenderColumns()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		return config_get_string(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_SENDER_COLUMNS);
	}
	return QString();
}

void Config::NetworkMonitorSenderColumns(const QString &value)
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		config_set_string(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_SENDER_COLUMNS, QT_TO_UTF8(value));
		config_save(obs_config);
	}
}

QString Config::NetworkMonitorReceiverColumns()
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		return config_get_string(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_RECEIVER_COLUMNS);
	}
	return QString();
}

void Config::NetworkMonitorReceiverColumns(const QString &value)
{
	auto obs_config = GetUserConfig();
	if (obs_config) {
		config_set_string(obs_config, SECTION_NAME, PARAM_NETWORK_MONITOR_RECEIVER_COLUMNS, QT_TO_UTF8(value));
		config_save(obs_config);
	}
}

void Config::Initialize()
{
	if (!_instance) {
		_instance = new Config();
		_instance->Load();
	}
}

Config *Config::Current(bool load)
{
	if (!_instance) {
		Initialize();
	} else if (load) {
		_instance->Load();
	}
	return _instance;
}

void Config::Destroy()
{
	if (_instance) {
		delete _instance;
		_instance = nullptr;
	}
}
