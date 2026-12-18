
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

#include "output-settings.h"

#include "plugin-main.h"
#include "canvas-output.h"
#include "main-output.h"
#include "preview-output.h"
#include "../network-monitor-dialog.h"
#include "update.h"
#include "../config-notifier.h"

#include <util/config-file.h>

#include <QClipboard>
#include <QDesktopServices>
#include <QMessageBox>
#include <QProgressDialog>
#include <QProcess>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QAbstractButton>

#include <algorithm>

static constexpr int CanvasUuidRole = Qt::UserRole;
static constexpr int CanvasNameRole = Qt::UserRole + 1;

OutputSettings::OutputSettings(QWidget *parent) : QDialog(parent), ui(new Ui::OutputSettings)
{
	ui->setupUi(this);

	connect(ui->buttonBox, SIGNAL(accepted()), this, SLOT(onFormAccepted()));

	// Add an Apply button that applies changes but keeps the dialog open.
	QAbstractButton *applyButton = ui->buttonBox->addButton(QDialogButtonBox::Apply);
	connect(applyButton, &QAbstractButton::clicked, this, &OutputSettings::onFormAccepted);

	// Listen for external config changes so the dialog can update while visible.
	connect(ConfigNotifier::instance(), &ConfigNotifier::configChanged, this, &OutputSettings::onConfigChanged);

	// Requirements checks and status display
	// Global rules for color based on requirement checks: red for fail, green for pass. Text is set per check below.
	auto applyStatus = [](QLabel *label, bool ok, const QString &message) {
		label->setText(QString::fromUtf8("%1 %2").arg(ok ? "✓" : "✗", message));
		label->setStyleSheet(ok ? "QWidget { color: #2e7d32; }" : "QWidget { color: #c62828; }");
	};

	// OBS Version Check
	auto obsVersion = QString::fromUtf8(obs_get_version_string());
	auto obsVersionDisplay = QString("%1 %2").arg("OBS", QString::fromUtf8(obs_get_version_string()));
	ui->labelReqObsTitle->setText(makeLink("#", QT_TO_UTF8(obsVersionDisplay)));
	connect(ui->labelReqObsTitle, &QLabel::linkActivated, [this, obsVersionDisplay](const QString &) {
		QApplication::clipboard()->setText(obsVersionDisplay);
		QMessageBox::information(this, Str("NDIPlugin.OutputSettings.TextCopied"),
					 Str("NDIPlugin.OutputSettings.TextCopiedToClipboard"));
	});

	auto obsVersionCheckResult = is_version_supported(QT_TO_UTF8(obsVersion), PLUGIN_MIN_OBS_VERSION);
	applyStatus(ui->labelReqObsStatus, obsVersionCheckResult,
		    obsVersionCheckResult ? QString("OK (%1 ≥ %2)").arg(obsVersion, PLUGIN_MIN_OBS_VERSION)
					  : QString("Too old (%1 < %2)").arg(obsVersion, PLUGIN_MIN_OBS_VERSION));

	// DistroAV Version Check
	auto pluginVersionText = QString("%1 %2").arg(PLUGIN_DISPLAY_NAME, PLUGIN_VERSION);
	ui->labelReqDistroTitle->setText(makeLink("#", QT_TO_UTF8(pluginVersionText)));
	connect(ui->labelReqDistroTitle, &QLabel::linkActivated, [this, pluginVersionText](const QString &) {
		QApplication::clipboard()->setText(pluginVersionText);
		QMessageBox::information(this, Str("NDIPlugin.OutputSettings.TextCopied"),
					 Str("NDIPlugin.OutputSettings.TextCopiedToClipboard"));
	});

	applyStatus(ui->labelReqDistroStatus, true, QString("Loaded (%1)").arg(PLUGIN_VERSION));

	// NDI Version Check
	QString ndiVersionFull;
	QString ndiVersionShort;
	if (ndiLib) {
		ndiVersionFull = QString(ndiLib->version());
		ndiVersionShort =
			QRegularExpression(R"((\d+\.\d+(\.\d+)?(\.\d+)?$))").match(ndiLib->version()).captured(1);
	} else {
		ndiVersionFull = "NDI Library not loaded";
	}

	ui->labelReqNdiTitle->setText(makeLink("#", QT_TO_UTF8(ndiVersionFull)));
	connect(ui->labelReqNdiTitle, &QLabel::linkActivated, [this, ndiVersionFull](const QString &) {
		QApplication::clipboard()->setText(ndiVersionFull);
		QMessageBox::information(this, Str("NDIPlugin.OutputSettings.TextCopied"),
					 Str("NDIPlugin.OutputSettings.TextCopiedToClipboard"));
	});

	auto ndiVersionCheckResult = !ndiVersionShort.isEmpty() &&
				     is_version_supported(QT_TO_UTF8(ndiVersionShort), PLUGIN_MIN_NDI_VERSION);
	applyStatus(ui->labelReqNdiStatus, ndiVersionCheckResult,
		    ndiVersionCheckResult
			    ? QString("OK (%1 ≥ %2)").arg(ndiVersionShort, PLUGIN_MIN_NDI_VERSION)
			    : (ndiVersionShort.isEmpty()
				       ? QString("Not loaded (need %1+)").arg(PLUGIN_MIN_NDI_VERSION)
				       : QString("Too old (%1 < %2)").arg(ndiVersionShort, PLUGIN_MIN_NDI_VERSION)));

	auto *networkMonitorButton = new QPushButton(tr("Network Monitor"), this);
	networkMonitorButton->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
	networkMonitorButton->adjustSize();
	networkMonitorButton->setFixedWidth(networkMonitorButton->sizeHint().width());
	ui->horizontalLayoutFooter->insertWidget(0, networkMonitorButton);
	connect(networkMonitorButton, &QPushButton::clicked, this, []() { open_network_monitor_dialog(); });

	// DistroAV Section Logic
	// Check For Update Button
	connect(ui->pushButtonCheckForUpdate, &QPushButton::clicked, [this]() {
		// Whew! QProgressDialog is ugly on Windows!
		// TODO: Write our own.
		QPointer<QProgressDialog> progressDialog =
			new QProgressDialog(QTStr("NDIPlugin.Update.CheckingForUpdate.Text").arg(PLUGIN_DISPLAY_NAME),
					    Str("NDIPlugin.Update.CheckingForUpdate.Cancel"), 0, 0, this);
		progressDialog->setAttribute(Qt::WA_DeleteOnClose, true);
		progressDialog->setWindowModality(Qt::WindowModal);
		connect(progressDialog, &QProgressDialog::canceled, [progressDialog]() {
			updateCheckStop();
			progressDialog->close();
		});
		auto checking = updateCheckStart([this,
						  progressDialog](const PluginUpdateInfo &pluginUpdateInfo) -> bool {
			if (progressDialog != nullptr) {
				progressDialog->close();
			}

			if (!pluginUpdateInfo.errorData.isEmpty()) {
				QString errorData = pluginUpdateInfo.errorData;
				if (LOG_LEVEL >= LOG_DEBUG) {
					QJsonParseError parseError;
					QJsonDocument jsonDoc =
						QJsonDocument::fromJson(errorData.toUtf8(), &parseError);
					if (parseError.error == QJsonParseError::NoError) {
						QJsonObject jsonObject = jsonDoc.object();
						if (jsonObject.contains("error")) {
							errorData = jsonObject["error"].toString();
						}
					}
				}

				auto errorText = QTStr("NDIPlugin.Update.CheckingForUpdate.Error.Text");
				errorText += QString("<pre>%1</pre>").arg(errorData);

				if (pluginUpdateInfo.httpStatusCode == 404    // Not Found
				    || pluginUpdateInfo.httpStatusCode == 412 // Precondition Failed
				) {
					// Only someone building and loading their own plugin should see this.
					// This is effectively just a code comment to them/me in the UI.
					// English only text is OK here, just like it is for all code comments.
					errorText += R"(
The update server says you are not using an official release.<br>
<br>
Update checks are only supported for official releases.
)";
					if (LOG_LEVEL >= LOG_DEBUG) {
						errorText += R"(<br>
<br>
If you are running a local build, don't forget to add your build info to the update server.
)";
					}
				}

				QMessageBox::warning(this, Str("NDIPlugin.Update.CheckingForUpdate.Error.Title"),
						     errorText);
				return false;
			}

			if (pluginUpdateInfo.versionLatest <= pluginUpdateInfo.versionCurrent &&
			    Config::UpdateForce < 1) {
				QMessageBox::information(
					this, QTStr("NDIPlugin.Update.NoUpdateAvailable").arg(PLUGIN_DISPLAY_NAME),
					QTStr("NDIPlugin.Update.YouAreUpToDate")
						.arg(PLUGIN_DISPLAY_NAME, pluginUpdateInfo.versionCurrent.toString()));
				return false;
			}

			return false;
		});
		if (checking) {
			progressDialog->show();
		} else {
			progressDialog->deleteLater();
		}
	});

	if (LOG_LEVEL >= LOG_DEBUG) {
		// Debug-only: stray button that shows the update dialog with a hostile
		// sample `releaseNotes` so the markdown-render HTML-escape in
		// PluginUpdate (see src/forms/update.cpp) can be visually verified
		// without waiting for a real release. Only added when log level is
		// debug or verbose (e.g. `--distroav-debug`).
		auto testButton = new QPushButton("Test Release Notes (debug)", this);
		testButton->setToolTip("Debug: show the update dialog with sample hostile releaseNotes "
				       "(HTML / script injection attempts) to verify the markdown escape.");
		ui->horizontalLayoutDistroAv->addWidget(testButton);
		connect(testButton, &QPushButton::clicked, [] { showSampleUpdateDialog(); });
	}

	// Auto re-install DistroAV Plugin Button
	connect(ui->pushButtonInstallPlugin, &QPushButton::clicked, [this]() {
		obs_log(LOG_DEBUG, "Re-Install DistroAV Plugin button clicked");
#if defined(Q_OS_MACOS)
		const auto script = QString(
			"tell application \"Terminal\"\n"
			"activate\n"
			"do script \"brew tap distroav/tap && brew reinstall --cask distroav/tap/distroav && exit\"\n"
			"end tell");

		if (!QProcess::startDetached("/usr/bin/osascript", QStringList() << "-e" << script)) {
			QMessageBox::warning(this, QTStr("NDIPlugin.OneclickInstallError.Title"),
					     QTStr("NDIPlugin.OneclickInstallError.Message") +
						     QStringLiteral("brew reinstall --cask distroav/tap/distroav"));
		}
#elif defined(Q_OS_WIN)
		if (!QProcess::startDetached(
				"cmd.exe",
				QStringList()
					<< "/c"
					<< "start"
					<< "cmd.exe"
					<< "/c"
					<< "winget install -e --id DistroAV.DistroAV --accept-package-agreements --accept-source-agreements || pause")) {
			QMessageBox::warning(this, QTStr("NDIPlugin.OneclickInstallError.Title"),
						 QTStr("NDIPlugin.OneclickInstallError.Message") + QStringLiteral("winget install -e --id DistroAV.DistroAV"));
			obs_log(LOG_DEBUG, "Install DistroAV button: something went wrong");
		}
#else
			QMessageBox::information(this, "Unsupported platform",
						"Automatic DistroAV installation is currently only supported on Windows and macOS using the default installation methods.");
#endif
	});

	// NDI Library Section Logic
	connect(ui->pushButtonGetNdi, &QPushButton::clicked,
		[]() { QDesktopServices::openUrl(QUrl(rehostUrl(PLUGIN_REDIRECT_NDI_REDIST_URL))); });

	connect(ui->pushButtonInstallNdi, &QPushButton::clicked, [this]() {
		obs_log(LOG_DEBUG, "Install NDI button clicked");
#if defined(Q_OS_MACOS)
		const auto script = QString("tell application \"Terminal\"\n"
					    "activate\n"
					    "do script \"brew reinstall libndi && exit\"\n"
					    "end tell");

		if (!QProcess::startDetached("/usr/bin/osascript", QStringList() << "-e" << script)) {
			QMessageBox::warning(this, QTStr("NDIPlugin.OneclickInstallError.Title"),
					     QTStr("NDIPlugin.OneclickInstallError.Message") +
						     QStringLiteral("brew reinstall libndi"));
		}
#elif defined(Q_OS_WIN)
		if (!QProcess::startDetached(
				"cmd.exe",
				QStringList()
					<< "/c"
					<< "start"
					<< "cmd.exe"
					<< "/c"
					<< "winget install -e --id NDI.NDIRuntime --accept-package-agreements --accept-source-agreements || pause")) {
			QMessageBox::warning(this, QTStr("NDIPlugin.OneclickInstallError.Title"),
						 QTStr("NDIPlugin.OneclickInstallError.Message") + QStringLiteral("winget install -e --id NDI.NDIRuntime"));
			obs_log(LOG_DEBUG, "Install NDI button: something went wrong");
		}
#else
		QMessageBox::information(this, "Unsupported platform",
						 "Automatic NDI installation is currently only supported on Windows and macOS using the default installation methods.");
#endif
	});

	connect(ui->pushButtonDiscord, &QPushButton::clicked,
		[]() { QDesktopServices::openUrl(QUrl(rehostUrl(PLUGIN_REDIRECT_DISCORD_URL))); });

	connect(ui->pushButtonDonate, &QPushButton::clicked,
		[]() { QDesktopServices::openUrl(QUrl(rehostUrl(PLUGIN_REDIRECT_DONATE_URL))); });

	connect(ui->pushButtonWiki, &QPushButton::clicked,
		[]() { QDesktopServices::openUrl(QUrl(rehostUrl(PLUGIN_REDIRECT_HELP_URL))); });

	//Display of NDI registered trademark info with link to NDI website
	ui->labelNdiRegisteredTrademark->setText(QString("%1 - %2").arg(
		NDI_IS_A_REGISTERED_TRADEMARK_TEXT, makeLink(PLUGIN_REDIRECT_NDI_WEB_URL, NDI_OFFICIAL_WEB_URL)));
}
void replace_invalid_filename_chars(QString *s)
{
	if (!s)
		return;
	const QString forbidden = "\\/:*?\"<>|";
	for (QChar &ch : *s) {
		if (forbidden.contains(ch))
			ch = ' ';
	}
}
void OutputSettings::onFormAccepted()
{
	auto config = Config::Current();
	auto last_config = *config;

	config->OutputEnabled = ui->mainOutputGroupBox->isChecked();
	config->OutputName = ui->mainOutputName->text();
	replace_invalid_filename_chars(&config->OutputName);
	config->OutputGroups = ui->mainOutputGroups->text();

	config->PreviewOutputEnabled = ui->previewOutputGroupBox->isChecked();
	config->PreviewOutputName = ui->previewOutputName->text();
	replace_invalid_filename_chars(&config->PreviewOutputName);
	config->PreviewOutputGroups = ui->previewOutputGroups->text();

	config->CanvasOutputEnabled = ui->canvasOutputGroupBox->isChecked();
	config->CanvasOutputName = ui->canvasOutputName->text();
	replace_invalid_filename_chars(&config->CanvasOutputName);
	config->CanvasOutputGroups = ui->canvasOutputGroups->text();
	if (ui->canvasOutputCanvas->currentIndex() >= 0) {
		config->CanvasOutputCanvasUuid = ui->canvasOutputCanvas->currentData(CanvasUuidRole).toString();
		config->CanvasOutputCanvasName = ui->canvasOutputCanvas->currentData(CanvasNameRole).toString();
	}
	config->CanvasOutputAudioTrack = ui->canvasOutputAudioTrack->currentIndex() + 1;

	config->TallyProgramEnabled = ui->tallyProgramCheckBox->isChecked();
	config->TallyPreviewEnabled = ui->tallyPreviewCheckBox->isChecked();

	config->AutoCheckForUpdates(ui->checkBoxAutoCheckForUpdates->isChecked());

	auto mainSupported = ui->mainOutputGroupBox->isEnabled();

	obs_log(LOG_INFO, "Main output supported='%d'", mainSupported);

	// Output settings for debugging & diagnosis
	obs_log(LOG_INFO,
		"Output Settings set to MainEnabled='%d', MainName='%s', MainGroup='%s', PreviewEnabled='%d', PreviewName='%s', PreviewGroup='%s'",
		config->OutputEnabled, config->OutputName.toUtf8().constData(),
		config->OutputGroups.toUtf8().constData(), config->PreviewOutputEnabled,
		config->PreviewOutputName.toUtf8().constData(), config->PreviewOutputGroups.toUtf8().constData());
	obs_log(LOG_INFO,
		"Canvas Output Settings set to CanvasEnabled='%d', CanvasName='%s', CanvasGroup='%s', Canvas='%s' (%s), AudioTrack='%d'",
		config->CanvasOutputEnabled, QT_TO_UTF8(config->CanvasOutputName),
		QT_TO_UTF8(config->CanvasOutputGroups), QT_TO_UTF8(config->CanvasOutputCanvasName),
		QT_TO_UTF8(config->CanvasOutputCanvasUuid), config->CanvasOutputAudioTrack);

	config->Save();

	if (mainSupported && config->OutputEnabled && !config->OutputName.isEmpty()) {
		if ((last_config.OutputEnabled != config->OutputEnabled) ||
		    (last_config.OutputName != config->OutputName) ||
		    (last_config.OutputGroups != config->OutputGroups)) {
			// The Output is supported and enabled, OutputName exists and a Name or GroupName has changed since last form submission
			obs_log(LOG_INFO, "Initializing Main output");
			main_output_init();
		}
	} else {
		main_output_stop();
	}
	if (config->PreviewOutputEnabled && !config->PreviewOutputName.isEmpty()) {
		if ((last_config.PreviewOutputEnabled != config->PreviewOutputEnabled) ||
		    (last_config.PreviewOutputName != config->PreviewOutputName) ||
		    (last_config.PreviewOutputGroups != config->PreviewOutputGroups)) {
			// The Preview Output is enabled, OutputName exists and a Name or GroupName has changed since last form submission
			obs_log(LOG_INFO, "Initializing Preview output");
			preview_output_init();
		}
	} else {
		preview_output_stop();
	}
	if (config->CanvasOutputEnabled && !config->CanvasOutputName.isEmpty()) {
		if ((last_config.CanvasOutputEnabled != config->CanvasOutputEnabled) ||
		    (last_config.CanvasOutputName != config->CanvasOutputName) ||
		    (last_config.CanvasOutputGroups != config->CanvasOutputGroups) ||
		    (last_config.CanvasOutputCanvasUuid != config->CanvasOutputCanvasUuid) ||
		    (last_config.CanvasOutputAudioTrack != config->CanvasOutputAudioTrack)) {
			// The Canvas Output is enabled, OutputName exists and a Name, GroupName, Canvas or Audio Track has changed since last form submission
			obs_log(LOG_INFO, "Initializing Canvas output");
			canvas_output_init();
		}
	} else {
		canvas_output_deinit();
	}
}

void OutputSettings::showEvent(QShowEvent *)
{
	refreshUI();
}

void OutputSettings::toggleShowHide()
{
	setVisible(!isVisible());
}

void OutputSettings::onConfigChanged()
{
	// Only update widgets while dialog is visible to avoid surprising background UI changes.
	if (!isVisible())
		return;

	refreshUI();
}

void OutputSettings::refreshUI()
{
	auto config = Config::Current();
	// S/D/R indicators: green = yes, red = no, grey = unknown (Network Monitor off).
	const bool monitorOn = network_monitor && network_monitor->isEnabled();
	auto applyIndicator = [this, monitorOn](QLabel *label, bool yes) {
		const char *color = !monitorOn ? "#757575" : (yes ? "#2e7d32" : "#c62828");
		label->setStyleSheet(QString("QWidget { color: %1; padding:0; }").arg(color));
		label->setToolTip(monitorOn ? tr("Green S = Sending, D = Discoverable and R = Received.")
					    : tr("Network monitor is off"));
	};

	// Enable Output (Main & Preview) settings as long as Main Output can be supported.

	if (main_output_is_supported()) {
		ui->mainOutputGroupBox->setEnabled(true);
		ui->previewOutputGroupBox->setEnabled(true);
	} else {
		ui->mainOutputGroupBox->setEnabled(false);
		ui->previewOutputGroupBox->setEnabled(false);
	}

	obs_data_t *main_settings = nullptr;
	main_output_get_settings(main_settings);
	if (main_settings) {
		config->OutputName = obs_data_get_string(main_settings, "ndi_name");
		config->OutputGroups = obs_data_get_string(main_settings, "ndi_groups");
		obs_data_release(main_settings);
		config->Save();
	}

	ui->mainOutputGroupBox->setChecked(config->OutputEnabled);
	ui->mainOutputName->setText(config->OutputName);
	ui->mainOutputGroups->setText(config->OutputGroups);
	auto mainSendInfo = network_monitor->getSenderInfo("NDI Main Output");
	applyIndicator(ui->mainOutputSending, mainSendInfo != nullptr);
	applyIndicator(ui->mainOutputDiscoverable, mainSendInfo && mainSendInfo->is_discoverable());
	applyIndicator(ui->mainOutputReceiving, mainSendInfo && mainSendInfo->get_receivers() > 0);

	auto lastError = main_output_last_error();
	ui->mainOutputLastError->setText(lastError);
	if (lastError.isEmpty()) {
		ui->mainOutputLastError->setFixedHeight(0); // don't waste dialog space if error is no longer valid.
	} else {
		ui->mainOutputLastError->setFixedHeight(ui->mainOutputLastError->sizeHint().height());
	}

	obs_data_t *preview_settings = nullptr;
	preview_output_get_settings(preview_settings);
	if (preview_settings) {
		config->PreviewOutputName = obs_data_get_string(preview_settings, "ndi_name");
		config->PreviewOutputGroups = obs_data_get_string(preview_settings, "ndi_groups");
		obs_data_release(preview_settings);
		config->Save();
	}

	ui->previewOutputGroupBox->setChecked(config->PreviewOutputEnabled);
	ui->previewOutputName->setText(config->PreviewOutputName);
	ui->previewOutputGroups->setText(config->PreviewOutputGroups);
	auto previewSendInfo = network_monitor->getSenderInfo("NDI Preview Output");
	applyIndicator(ui->previewOutputSending, previewSendInfo != nullptr);
	applyIndicator(ui->previewOutputDiscoverable, previewSendInfo && previewSendInfo->is_discoverable());
	applyIndicator(ui->previewOutputReceiving, previewSendInfo && previewSendInfo->get_receivers() > 0);

	ui->canvasOutputGroupBox->setChecked(config->CanvasOutputEnabled);
	ui->canvasOutputName->setText(config->CanvasOutputName);
	ui->canvasOutputGroups->setText(config->CanvasOutputGroups);

	// Audio tracks 1-6, labelled with the track names from the OBS profile (Settings > Output > Audio)
	ui->canvasOutputAudioTrack->clear();
	auto profileConfig = obs_frontend_get_profile_config();
	for (int track = 1; track <= MAX_AUDIO_MIXES; track++) {
		auto label = QTStr("NDIPlugin.OutputSettings.Canvas.AudioTrack.Item").arg(track);
		auto key = QString("Track%1Name").arg(track);
		const char *trackName = profileConfig ? config_get_string(profileConfig, "AdvOut", QT_TO_UTF8(key))
						      : nullptr;
		if (trackName && *trackName) {
			label += QString(" (%1)").arg(QString::fromUtf8(trackName));
		}
		ui->canvasOutputAudioTrack->addItem(label);
	}
	ui->canvasOutputAudioTrack->setCurrentIndex(std::clamp(config->CanvasOutputAudioTrack, 1, MAX_AUDIO_MIXES) - 1);

	ui->canvasOutputCanvas->clear();
	for (const auto &canvas : canvas_output_list_canvases()) {
		ui->canvasOutputCanvas->addItem(canvas.first);
		auto index = ui->canvasOutputCanvas->count() - 1;
		ui->canvasOutputCanvas->setItemData(index, canvas.second, CanvasUuidRole);
		ui->canvasOutputCanvas->setItemData(index, canvas.first, CanvasNameRole);
	}
	auto canvasIndex = ui->canvasOutputCanvas->findData(config->CanvasOutputCanvasUuid, CanvasUuidRole);
	if (canvasIndex < 0 && !config->CanvasOutputCanvasUuid.isEmpty()) {
		// Keep the saved selection even if the canvas does not exist right now (ex: different scene collection)
		ui->canvasOutputCanvas->addItem(QString("%1 %2").arg(config->CanvasOutputCanvasName,
								     Str("NDIPlugin.OutputSettings.Canvas.Missing")));
		canvasIndex = ui->canvasOutputCanvas->count() - 1;
		ui->canvasOutputCanvas->setItemData(canvasIndex, config->CanvasOutputCanvasUuid, CanvasUuidRole);
		ui->canvasOutputCanvas->setItemData(canvasIndex, config->CanvasOutputCanvasName, CanvasNameRole);
	}
	ui->canvasOutputCanvas->setCurrentIndex(canvasIndex < 0 ? 0 : canvasIndex);

	auto canvasLastError = canvas_output_last_error();
	ui->canvasOutputLastError->setText(canvasLastError);
	if (canvasLastError.isEmpty()) {
		ui->canvasOutputLastError->setFixedHeight(0);
	} else {
		ui->canvasOutputLastError->setFixedHeight(ui->canvasOutputLastError->sizeHint().height());
	}

	ui->tallyProgramCheckBox->setChecked(config->TallyProgramEnabled);
	ui->tallyPreviewCheckBox->setChecked(config->TallyPreviewEnabled);

	ui->checkBoxAutoCheckForUpdates->setChecked(config->AutoCheckForUpdates());
}
