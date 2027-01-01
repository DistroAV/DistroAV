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

#include "ui_update.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QVersionNumber>

#define DEFAULT_UI_DELAY_MILLIS 1000
#define DEFAULT_MIN_AUTO_UPDATE_CHECK_INTERVAL_SECONDS (24 * 60 * 60)

class PluginUpdateInfo {
public:
	PluginUpdateInfo(const int httpStatusCode, const QString &responseData, const QString &errorData);

	int httpStatusCode = -1;
	QString responseData;
	QString errorData;

	QJsonDocument jsonDocument;
	QJsonObject jsonObject;

	int infoVersion = -1;
	QString releaseTag;
	QString releaseName;
	QString releaseUrl;
	QString releaseDate;
	QString releaseNotes;
	int uiDelayMillis = DEFAULT_UI_DELAY_MILLIS;
	int minAutoUpdateCheckIntervalSeconds = DEFAULT_MIN_AUTO_UPDATE_CHECK_INTERVAL_SECONDS;

	bool fakeVersionLatest = false;
	QVersionNumber versionLatest;
	QVersionNumber versionCurrent;
	bool isCurrentPrerelease = false;

	/**
	 * versionLatest and versionCurrent only hold the numbers, so a pre-release
	 * ("6.3.0-rc1") is told apart from its final release ("6.3.0") here.
	 */
	bool isUpdateAvailable() const;
};

/**
 * @return true if the callback handled the update check response, otherwise false
 */
typedef std::function<bool(const PluginUpdateInfo &pluginUpdateInfo)> UserRequestCallback;

void updateCheckStop();
bool updateCheckStart(UserRequestCallback userRequestCallback = nullptr);

/**
 * Dev-only: show the PluginUpdate dialog populated with a hostile sample
 * `releaseNotes` string (raw HTML, script tags, javascript: links, etc.)
 * so the markdown-render HTML-escape can be visually verified without
 * waiting for a real release.
 *
 * Wired to a debug-only button in OutputSettings (see
 * src/forms/output-settings.cpp); this function itself does no gating.
 */
void showSampleUpdateDialog();
