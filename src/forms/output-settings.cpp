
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
#include <QIcon>
#include <QMessageBox>
#include <QProgressDialog>
#include <QProcess>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QShowEvent>
#include <QStyle>
#include <QToolButton>

static QIcon loadModuleIcon(const char *relative_path)
{
	char *module_path = obs_module_file(relative_path);
	if (!module_path)
		return QIcon();

	const QIcon icon(QString::fromUtf8(module_path));
	bfree(module_path);
	return icon;
}

void OutputSettings::updateThemeIcons()
{
	const bool darkTheme = QApplication::palette().color(QPalette::Window).lightness() < 128;
	auto loadThemeIcon = [darkTheme](const char *light, const char *dark) {
		return loadModuleIcon(darkTheme ? dark : light);
	};
	ui->toolButtonCheckForUpdate->setIcon(loadThemeIcon("icons/update.svg", "icons/update-dark.svg"));
	ui->toolButtonInstallPlugin->setIcon(loadThemeIcon("icons/repair.svg", "icons/repair-dark.svg"));
	ui->toolButtonGetNdi->setIcon(loadThemeIcon("icons/link.svg", "icons/link-dark.svg"));
	ui->toolButtonInstallNdi->setIcon(loadThemeIcon("icons/repair.svg", "icons/repair-dark.svg"));
	ui->toolButtonGithub->setIcon(loadThemeIcon("icons/github.svg", "icons/github-dark.svg"));
}
#include <QAbstractButton>

#include <algorithm>

static constexpr int CanvasUuidRole = Qt::UserRole;
static constexpr int CanvasNameRole = Qt::UserRole + 1;

OutputSettings::OutputSettings(QWidget *parent) : QDialog(parent), ui(new Ui::OutputSettings)
{
	ui->setupUi(this);
	ui->toolButtonNdiDisclaimer->setIcon(QIcon::fromTheme("dialog-information-symbolic",
							      style()->standardIcon(QStyle::SP_MessageBoxInformation)));
	ui->toolButtonNdiDisclaimer->setToolTip(NDI_IS_A_REGISTERED_TRADEMARK_TEXT);
	ui->toolButtonNdiDisclaimer->setAccessibleName(NDI_IS_A_REGISTERED_TRADEMARK_TEXT);
	connect(ui->toolButtonNdiDisclaimer, &QToolButton::clicked, this, [this]() {
		QMessageBox::information(this, QTStr("NDIPlugin.OutputSettings.NdiDisclaimer.Title"),
					 QString::fromUtf8(NDI_IS_A_REGISTERED_TRADEMARK_TEXT));
	});
	ui->toolButtonWiki->setIcon(style()->standardIcon(QStyle::SP_DialogHelpButton));
	ui->toolButtonDiscord->setIcon(loadModuleIcon("icons/discord.svg"));
	ui->toolButtonDonate->setIcon(loadModuleIcon("icons/currency.svg"));
	ui->toolButtonAutoUpdateInfo->setIcon(style()->standardIcon(QStyle::SP_MessageBoxInformation));
	const auto autoUpdatePrivacyText = QTStr("NDIPlugin.OutputSettings.AutoUpdate.Privacy");
	ui->toolButtonAutoUpdateInfo->setToolTip(autoUpdatePrivacyText);
	ui->toolButtonAutoUpdateInfo->setAccessibleName(autoUpdatePrivacyText);
	updateThemeIcons();
	const auto statusCheckIcon = style()->standardIcon(QStyle::SP_DialogApplyButton);
	const auto statusCrossIcon = style()->standardIcon(QStyle::SP_MessageBoxCritical);
	auto statusIcon = [statusCheckIcon, statusCrossIcon](bool ok) {
		return ok ? statusCheckIcon : statusCrossIcon;
	};
	auto updateAutoUpdateState = [this, statusIcon](bool enabled) {
		const auto description = QTStr(enabled ? "NDIPlugin.OutputSettings.AutoUpdate.Enabled"
						       : "NDIPlugin.OutputSettings.AutoUpdate.Disabled");
		ui->toolButtonAutoCheckForUpdates->setIcon(statusIcon(enabled));
		ui->toolButtonAutoCheckForUpdates->setToolTip(description);
		ui->toolButtonAutoCheckForUpdates->setAccessibleName(description);
	};
	ui->toolButtonAutoCheckForUpdates->setStyleSheet(
		"QToolButton:checked, QToolButton:checked:hover, QToolButton:checked:pressed { "
		"background-color: transparent; border: none; }");
	connect(ui->toolButtonAutoCheckForUpdates, &QToolButton::toggled, this, updateAutoUpdateState);
	updateAutoUpdateState(ui->toolButtonAutoCheckForUpdates->isChecked());

	// Qt orders the buttons differently on each OS. Use the Windows order (0) everywhere: Apply at the far right.
	// Without ensurePolished() first, the order is ignored when OBS has a theme stylesheet.
	ui->buttonBox->ensurePolished();
	ui->buttonBox->setStyleSheet("QDialogButtonBox { button-layout: 0; }");

	// Apply saves and keeps the dialog open; Close only closes it.
	QPushButton *applyButton = ui->buttonBox->button(QDialogButtonBox::Apply);
	connect(applyButton, &QPushButton::clicked, this, &OutputSettings::onFormAccepted);
	// Enter must apply. Without an explicit default, Qt could pick Close and the edits would be lost.
	applyButton->setDefault(true);
	auto *closeButton = ui->buttonBox->button(QDialogButtonBox::Close);
	closeButton->setAutoDefault(false);
	closeText = closeButton->text();

	// Both buttons show whether there are unsaved edits.
	for (auto *field : {ui->mainOutputName, ui->mainOutputGroups, ui->previewOutputName, ui->previewOutputGroups,
			    ui->canvasOutputName, ui->canvasOutputGroups})
		connect(field, &QLineEdit::textChanged, this, &OutputSettings::updateButtons);
	for (auto *field : {ui->mainOutputGroupBox, ui->previewOutputGroupBox, ui->canvasOutputGroupBox})
		connect(field, &QGroupBox::toggled, this, &OutputSettings::updateButtons);
	for (auto *field : std::initializer_list<QAbstractButton *>{ui->tallyProgramCheckBox, ui->tallyPreviewCheckBox,
								    ui->toolButtonAutoCheckForUpdates})
		connect(field, &QAbstractButton::toggled, this, &OutputSettings::updateButtons);
	for (auto *field : {ui->canvasOutputCanvas, ui->canvasOutputAudioTrack})
		connect(field, &QComboBox::currentIndexChanged, this, &OutputSettings::updateButtons);

	// Listen for external config changes so the dialog can update while visible.
	connect(ConfigNotifier::instance(), &ConfigNotifier::configChanged, this, &OutputSettings::onConfigChanged);

	// Requirement statuses use icons with localized descriptions for tooltips and accessibility.
	auto applyStatus = [statusIcon](QLabel *label, bool ok, const QString &description) {
		label->setPixmap(statusIcon(ok).pixmap(22, 22));
		label->setToolTip(description);
		label->setAccessibleName(description);
	};

	// OBS Version Check
	auto obsVersion = QString::fromUtf8(obs_get_version_string());
	auto obsVersionDisplay = QString("%1 %2").arg("OBS", QString::fromUtf8(obs_get_version_string()));
	ui->labelReqObsTitle->setText(makeLink("#", QT_TO_UTF8(obsVersion)));
	ui->labelReqObsMinimum->setText(PLUGIN_MIN_OBS_VERSION);
	connect(ui->labelReqObsTitle, &QLabel::linkActivated, [this, obsVersionDisplay](const QString &) {
		QApplication::clipboard()->setText(obsVersionDisplay);
		QMessageBox::information(this, Str("NDIPlugin.OutputSettings.TextCopied"),
					 Str("NDIPlugin.OutputSettings.TextCopiedToClipboard"));
	});

	auto obsVersionCheckResult = is_version_supported(QT_TO_UTF8(obsVersion), PLUGIN_MIN_OBS_VERSION);
	applyStatus(ui->labelReqObsStatus, obsVersionCheckResult,
		    QTStr(obsVersionCheckResult ? "NDIPlugin.OutputSettings.Status.MeetsMinimum"
						: "NDIPlugin.OutputSettings.Status.BelowMinimum"));

	// DistroAV Version Check
	auto pluginVersionText = QString("%1 %2").arg(PLUGIN_DISPLAY_NAME, PLUGIN_VERSION);
	ui->labelReqDistroTitle->setText(makeLink("#", PLUGIN_VERSION));
	ui->labelReqDistroMinimum->setText(QTStr("NDIPlugin.OutputSettings.NotApplicable"));
	connect(ui->labelReqDistroTitle, &QLabel::linkActivated, [this, pluginVersionText](const QString &) {
		QApplication::clipboard()->setText(pluginVersionText);
		QMessageBox::information(this, Str("NDIPlugin.OutputSettings.TextCopied"),
					 Str("NDIPlugin.OutputSettings.TextCopiedToClipboard"));
	});

	applyStatus(ui->labelReqDistroStatus, true, QTStr("NDIPlugin.OutputSettings.Status.Loaded"));

	// NDI Version Check
	QString ndiVersionFull;
	QString ndiVersionShort;
	if (ndiLib) {
		ndiVersionFull = QString(ndiLib->version());
		ndiVersionShort =
			QRegularExpression(R"((\d+\.\d+(\.\d+)?(\.\d+)?$))").match(ndiLib->version()).captured(1);
	} else {
		ndiVersionFull = QTStr("NDIPlugin.OutputSettings.VersionNotDetected");
	}

	const auto ndiVersionDisplay = ndiVersionShort.isEmpty() ? ndiVersionFull : ndiVersionShort;
	ui->labelReqNdiTitle->setText(makeLink("#", QT_TO_UTF8(ndiVersionDisplay)));
	ui->labelReqNdiMinimum->setText(PLUGIN_MIN_NDI_VERSION);
	connect(ui->labelReqNdiTitle, &QLabel::linkActivated, [this, ndiVersionFull](const QString &) {
		QApplication::clipboard()->setText(ndiVersionFull);
		QMessageBox::information(this, Str("NDIPlugin.OutputSettings.TextCopied"),
					 Str("NDIPlugin.OutputSettings.TextCopiedToClipboard"));
	});

	auto ndiVersionCheckResult = !ndiVersionShort.isEmpty() &&
				     is_version_supported(QT_TO_UTF8(ndiVersionShort), PLUGIN_MIN_NDI_VERSION);
	applyStatus(ui->labelReqNdiStatus, ndiVersionCheckResult,
		    ndiVersionShort.isEmpty()
			    ? QTStr("NDIPlugin.OutputSettings.Status.NotDetected")
			    : QTStr(ndiVersionCheckResult ? "NDIPlugin.OutputSettings.Status.MeetsMinimum"
							  : "NDIPlugin.OutputSettings.Status.BelowMinimum"));

	connect(ui->pushButtonNetworkMonitor, &QPushButton::clicked, this, []() { open_network_monitor_dialog(); });

	// DistroAV Section Logic
	// Check For Update Button
	connect(ui->toolButtonCheckForUpdate, &QToolButton::clicked, [this]() {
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
				auto errorText = QTStr("NDIPlugin.Update.CheckingForUpdate.Error.Text");
				if (LOG_LEVEL >= LOG_DEBUG) {
					QString errorData = pluginUpdateInfo.errorData;
					QJsonParseError parseError;
					QJsonDocument jsonDoc =
						QJsonDocument::fromJson(errorData.toUtf8(), &parseError);
					if (parseError.error == QJsonParseError::NoError) {
						QJsonObject jsonObject = jsonDoc.object();
						if (jsonObject.contains("error")) {
							errorData = jsonObject["error"].toString();
						}
					}
					errorText += QString("<pre>%1</pre>").arg(errorData.toHtmlEscaped());
				}

				const bool unsupportedBuild = pluginUpdateInfo.httpStatusCode == 404 ||
							      pluginUpdateInfo.httpStatusCode == 412;
				if (unsupportedBuild) {
					errorText += QString("<br>") +
						     QTStr("NDIPlugin.Update.CheckingForUpdate.Error.UnsupportedBuild");
					if (LOG_LEVEL >= LOG_DEBUG) {
						errorText +=
							QString("<br>") +
							QTStr("NDIPlugin.Update.CheckingForUpdate.Error.LocalBuildHint");
					}
				}

				if (pluginUpdateInfo.httpStatusCode == 400) {
					errorText += QString("<br>") +
						     QTStr("NDIPlugin.Update.CheckingForUpdate.Error.InvalidRequest");
				} else if (pluginUpdateInfo.httpStatusCode == 0) {
					errorText += QString("<br>") +
						     QTStr("NDIPlugin.Update.CheckingForUpdate.Error.NoResponse");
				} else if (!unsupportedBuild) {
					errorText +=
						QString("<br>") +
						QTStr("NDIPlugin.Update.CheckingForUpdate.Error.UnexpectedResponse")
							.arg(pluginUpdateInfo.httpStatusCode);
				}

				QMessageBox errorDialog(QMessageBox::Warning,
							Str("NDIPlugin.Update.CheckingForUpdate.Error.Title"),
							errorText, QMessageBox::Ok, this);
				QPushButton *downloadButton = nullptr;
				if (unsupportedBuild) {
					downloadButton = errorDialog.addButton(
						QTStr("NDIPlugin.Update.CheckingForUpdate.Error.Download"),
						QMessageBox::ActionRole);
				}
				errorDialog.exec();
				if (errorDialog.clickedButton() == downloadButton) {
					QDesktopServices::openUrl(QUrl(rehostUrl(PLUGIN_REDIRECT_DOWNLOAD_URL)));
				}
				return false;
			}

			if (!pluginUpdateInfo.isUpdateAvailable() && Config::UpdateForce < 1) {
				QMessageBox::information(
					this, QTStr("NDIPlugin.Update.NoUpdateAvailable").arg(PLUGIN_DISPLAY_NAME),
					QTStr("NDIPlugin.Update.YouAreUpToDate")
						.arg(PLUGIN_DISPLAY_NAME, PLUGIN_VERSION));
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
		ui->horizontalLayoutDebugFooter->addWidget(testButton);
		connect(testButton, &QPushButton::clicked, [] { showSampleUpdateDialog(); });
	}

	auto confirmAutomatedFix = [this](const QString &command) {
		QMessageBox prompt(QMessageBox::Warning, QTStr("NDIPlugin.OutputSettings.AutoFix.Title"),
				   QTStr("NDIPlugin.OutputSettings.AutoFix.Message").arg(command.toHtmlEscaped()),
				   QMessageBox::NoButton, this);
		prompt.setMaximumWidth(500);
		auto *proceedButton =
			prompt.addButton(QTStr("NDIPlugin.OutputSettings.AutoFix.Proceed"), QMessageBox::AcceptRole);
		prompt.addButton(QTStr("NDIPlugin.OutputSettings.AutoFix.Cancel"), QMessageBox::RejectRole);
		prompt.setDefaultButton(proceedButton);
		prompt.exec();
		return prompt.clickedButton() == proceedButton;
	};

	// Auto re-install DistroAV Plugin Button
	connect(ui->toolButtonInstallPlugin, &QToolButton::clicked, [this, confirmAutomatedFix]() {
		QString command;
#if defined(Q_OS_MACOS)
		command =
			QStringLiteral("brew tap distroav/tap && brew reinstall --cask distroav/tap/distroav && exit");
#elif defined(Q_OS_WIN)
		command = QStringLiteral(
			"winget install -e --id DistroAV.DistroAV --accept-package-agreements --accept-source-agreements --force || pause");
#else
		QMessageBox::information(this, QTStr("NDIPlugin.OutputSettings.AutoFix.Title"),
					 QTStr("NDIPlugin.OutputSettings.AutoFix.UnsupportedPlatform"));
			return;
#endif
		if (!confirmAutomatedFix(command))
			return;

		obs_log(LOG_DEBUG, "Re-Install DistroAV Plugin button clicked");
#if defined(Q_OS_MACOS)
		const auto script = QString("tell application \"Terminal\"\n"
					    "activate\n"
					    "do script \"%1\"\n"
					    "end tell")
					    .arg(command);

		if (!QProcess::startDetached("/usr/bin/osascript", QStringList() << "-e" << script)) {
			QMessageBox::warning(this, QTStr("NDIPlugin.OneclickInstallError.Title"),
					     QTStr("NDIPlugin.OneclickInstallError.Message") + command);
		}
#elif defined(Q_OS_WIN)
		if (!QProcess::startDetached(
				"cmd.exe",
				QStringList()
					<< "/c"
					<< "start"
					<< "cmd.exe"
					<< "/c" << command)) {
			QMessageBox::warning(this, QTStr("NDIPlugin.OneclickInstallError.Title"),
					 QTStr("NDIPlugin.OneclickInstallError.Message") + command);
			obs_log(LOG_DEBUG, "Install DistroAV button: something went wrong");
		}
#endif
	});

	// NDI Library Section Logic
	connect(ui->toolButtonGetNdi, &QToolButton::clicked,
		[]() { QDesktopServices::openUrl(QUrl(rehostUrl(PLUGIN_REDIRECT_NDI_REDIST_URL))); });

	connect(ui->toolButtonInstallNdi, &QToolButton::clicked, [this, confirmAutomatedFix]() {
		QString command;
#if defined(Q_OS_MACOS)
		command = QStringLiteral("brew reinstall libndi && exit");
#elif defined(Q_OS_WIN)
		command = QStringLiteral(
			"winget install -e --id NDI.NDIRuntime --accept-package-agreements --accept-source-agreements --force || pause");
#else
		QMessageBox::information(this, QTStr("NDIPlugin.OutputSettings.AutoFix.Title"),
					 QTStr("NDIPlugin.OutputSettings.AutoFix.UnsupportedPlatform"));
			return;
#endif
		if (!confirmAutomatedFix(command))
			return;

		obs_log(LOG_DEBUG, "Install NDI button clicked");
#if defined(Q_OS_MACOS)
		const auto script = QString("tell application \"Terminal\"\n"
					    "activate\n"
					    "do script \"%1\"\n"
					    "end tell")
					    .arg(command);

		if (!QProcess::startDetached("/usr/bin/osascript", QStringList() << "-e" << script)) {
			QMessageBox::warning(this, QTStr("NDIPlugin.OneclickInstallError.Title"),
					     QTStr("NDIPlugin.OneclickInstallError.Message") + command);
		}
#elif defined(Q_OS_WIN)
		if (!QProcess::startDetached(
				"cmd.exe",
				QStringList()
					<< "/c"
					<< "start"
					<< "cmd.exe"
					<< "/c" << command)) {
			QMessageBox::warning(this, QTStr("NDIPlugin.OneclickInstallError.Title"),
					 QTStr("NDIPlugin.OneclickInstallError.Message") + command);
			obs_log(LOG_DEBUG, "Install NDI button: something went wrong");
		}
#endif
	});

	connect(ui->toolButtonDiscord, &QToolButton::clicked,
		[]() { QDesktopServices::openUrl(QUrl(rehostUrl(PLUGIN_REDIRECT_DISCORD_URL))); });

	connect(ui->toolButtonGithub, &QToolButton::clicked,
		[]() { QDesktopServices::openUrl(QUrl("https://github.com/DistroAV/DistroAV")); });

	connect(ui->toolButtonDonate, &QToolButton::clicked,
		[]() { QDesktopServices::openUrl(QUrl(rehostUrl(PLUGIN_REDIRECT_DONATE_URL))); });
	connect(ui->toolButtonAutoUpdateInfo, &QToolButton::clicked,
		[]() { QDesktopServices::openUrl(QUrl(rehostUrl(PLUGIN_REDIRECT_PRIVACY_URL))); });

	connect(ui->toolButtonWiki, &QToolButton::clicked,
		[]() { QDesktopServices::openUrl(QUrl(rehostUrl(PLUGIN_REDIRECT_HELP_URL))); });

	auto donationText = QTStr("NDIPlugin.Donate");
	donationText.replace(QStringLiteral("DistroAV"), makeLink(PLUGIN_REDIRECT_HOME_URL, "DistroAV"));
	ui->labelDonate->setTextFormat(Qt::RichText);
	ui->labelDonate->setOpenExternalLinks(true);
	ui->labelDonate->setTextInteractionFlags(Qt::LinksAccessibleByKeyboard | Qt::LinksAccessibleByMouse);
	ui->labelDonate->setText(donationText);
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

	const bool auto_check_for_updates = ui->toolButtonAutoCheckForUpdates->isChecked();
	if (last_config.AutoCheckForUpdates() != auto_check_for_updates) {
		obs_log(LOG_INFO, "Automatic update checks changed to %s",
			auto_check_for_updates ? "enabled" : "disabled");
	}
	config->AutoCheckForUpdates(auto_check_for_updates);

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
		canvas_output_stop();
	}

	// After Apply the dialog is still open: show what was saved and any output error.
	if (isVisible())
		refreshUI();
}

void OutputSettings::showEvent(QShowEvent *event)
{
	// A spontaneous event is the window system restoring the window (ex: after minimizing), not a new opening.
	refreshUI(!event->spontaneous());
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

	// This also runs for background events (NDI sources coming and going, output status changes).
	refreshUI(false);
}

// The value a field shows now, comparable to the one in savedValues.
QVariant OutputSettings::fieldValue(QWidget *field) const
{
	if (field == ui->canvasOutputCanvas)
		return ui->canvasOutputCanvas->currentData(CanvasUuidRole).toString();
	if (auto *comboBox = qobject_cast<QComboBox *>(field))
		return comboBox->currentIndex();
	if (auto *lineEdit = qobject_cast<QLineEdit *>(field))
		return lineEdit->text();
	if (auto *groupBox = qobject_cast<QGroupBox *>(field))
		return groupBox->isChecked();
	if (auto *button = qobject_cast<QAbstractButton *>(field))
		return button->isChecked();
	return {};
}

void OutputSettings::updateButtons()
{
	bool edited = false;
	for (auto it = savedValues.cbegin(); it != savedValues.cend() && !edited; ++it)
		edited = fieldValue(it.key()) != it.value();

	ui->buttonBox->button(QDialogButtonBox::Apply)->setEnabled(edited);
	// In a button text, a single & would mark a shortcut key.
	ui->buttonBox->button(QDialogButtonBox::Close)
		->setText(edited ? QTStr("NDIPlugin.OutputSettings.DiscardAndClose").replace("&", "&&") : closeText);
}

// Records the saved value of a field. Returns true if the field must now be set to it.
bool OutputSettings::updateField(QWidget *field, const QVariant &saved, bool reload)
{
	const auto shown = fieldValue(field);
	const auto previous = savedValues.constFind(field);
	const bool edited = previous != savedValues.constEnd() && *previous != shown;
	savedValues.insert(field, saved);
	return (reload || !edited) && shown != saved;
}

void OutputSettings::refreshUI(bool reloadFields)
{
	auto config = Config::Current();
	auto setText = [this, reloadFields](QLineEdit *field, const QString &saved) {
		if (updateField(field, saved, reloadFields))
			field->setText(saved);
	};
	auto setChecked = [this, reloadFields](auto *field, bool saved) {
		if (updateField(field, saved, reloadFields))
			field->setChecked(saved);
	};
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

	setChecked(ui->mainOutputGroupBox, config->OutputEnabled);
	setText(ui->mainOutputName, config->OutputName);
	setText(ui->mainOutputGroups, config->OutputGroups);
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

	setChecked(ui->previewOutputGroupBox, config->PreviewOutputEnabled);
	setText(ui->previewOutputName, config->PreviewOutputName);
	setText(ui->previewOutputGroups, config->PreviewOutputGroups);
	auto previewSendInfo = network_monitor->getSenderInfo("NDI Preview Output");
	applyIndicator(ui->previewOutputSending, previewSendInfo != nullptr);
	applyIndicator(ui->previewOutputDiscoverable, previewSendInfo && previewSendInfo->is_discoverable());
	applyIndicator(ui->previewOutputReceiving, previewSendInfo && previewSendInfo->get_receivers() > 0);

	setChecked(ui->canvasOutputGroupBox, config->CanvasOutputEnabled);
	setText(ui->canvasOutputName, config->CanvasOutputName);
	setText(ui->canvasOutputGroups, config->CanvasOutputGroups);

	// Audio tracks 1-6, labelled with the track names from the OBS profile (Settings > Output > Audio)
	QStringList trackLabels;
	auto profileConfig = obs_frontend_get_profile_config();
	for (int track = 1; track <= MAX_AUDIO_MIXES; track++) {
		auto label = QTStr("NDIPlugin.OutputSettings.Canvas.AudioTrack.Item").arg(track);
		auto key = QString("Track%1Name").arg(track);
		const char *trackName = profileConfig ? config_get_string(profileConfig, "AdvOut", QT_TO_UTF8(key))
						      : nullptr;
		if (trackName && *trackName) {
			label += QString(" (%1)").arg(QString::fromUtf8(trackName));
		}
		trackLabels.append(label);
	}
	auto trackIndex = ui->canvasOutputAudioTrack->currentIndex();
	const auto savedTrackIndex = std::clamp(config->CanvasOutputAudioTrack, 1, MAX_AUDIO_MIXES) - 1;
	if (updateField(ui->canvasOutputAudioTrack, savedTrackIndex, reloadFields))
		trackIndex = savedTrackIndex;
	QStringList shownTrackLabels;
	for (int i = 0; i < ui->canvasOutputAudioTrack->count(); i++)
		shownTrackLabels.append(ui->canvasOutputAudioTrack->itemText(i));
	// Rebuilding the list closes it if the user has it open, so only do it when needed.
	if (shownTrackLabels != trackLabels) {
		ui->canvasOutputAudioTrack->clear();
		ui->canvasOutputAudioTrack->addItems(trackLabels);
	}
	ui->canvasOutputAudioTrack->setCurrentIndex(trackIndex);

	struct CanvasItem {
		QString text, uuid, name;
		bool operator==(const CanvasItem &other) const
		{
			return text == other.text && uuid == other.uuid && name == other.name;
		}
	};
	QList<CanvasItem> canvasItems;
	for (const auto &canvas : canvas_output_list_canvases())
		canvasItems.append({canvas.first, canvas.second, canvas.first});

	auto canvasUuid = ui->canvasOutputCanvas->currentData(CanvasUuidRole).toString();
	const auto canvasName = ui->canvasOutputCanvas->currentData(CanvasNameRole).toString();
	// With no canvas saved, the first one is shown.
	const auto savedCanvasUuid = config->CanvasOutputCanvasUuid.isEmpty() && !canvasItems.isEmpty()
					     ? canvasItems.first().uuid
					     : config->CanvasOutputCanvasUuid;
	// Keep a selection even if the canvas does not exist right now (ex: different scene collection)
	auto addIfMissing = [&canvasItems](const QString &uuid, const QString &name) {
		const bool listed = std::any_of(canvasItems.cbegin(), canvasItems.cend(),
						[&uuid](const CanvasItem &item) { return item.uuid == uuid; });
		if (!uuid.isEmpty() && !listed) {
			canvasItems.append({QString("%1 %2").arg(name, Str("NDIPlugin.OutputSettings.Canvas.Missing")),
					    uuid, name});
		}
	};
	addIfMissing(savedCanvasUuid, config->CanvasOutputCanvasName);
	if (updateField(ui->canvasOutputCanvas, savedCanvasUuid, reloadFields))
		canvasUuid = savedCanvasUuid;
	else
		addIfMissing(canvasUuid, canvasName);

	QList<CanvasItem> shownCanvasItems;
	for (int i = 0; i < ui->canvasOutputCanvas->count(); i++) {
		shownCanvasItems.append({ui->canvasOutputCanvas->itemText(i),
					 ui->canvasOutputCanvas->itemData(i, CanvasUuidRole).toString(),
					 ui->canvasOutputCanvas->itemData(i, CanvasNameRole).toString()});
	}
	if (shownCanvasItems != canvasItems) {
		ui->canvasOutputCanvas->clear();
		for (const auto &item : canvasItems) {
			ui->canvasOutputCanvas->addItem(item.text);
			const auto index = ui->canvasOutputCanvas->count() - 1;
			ui->canvasOutputCanvas->setItemData(index, item.uuid, CanvasUuidRole);
			ui->canvasOutputCanvas->setItemData(index, item.name, CanvasNameRole);
		}
	}
	ui->canvasOutputCanvas->setCurrentIndex(qMax(0, ui->canvasOutputCanvas->findData(canvasUuid, CanvasUuidRole)));

	auto canvasLastError = canvas_output_last_error();
	ui->canvasOutputLastError->setText(canvasLastError);
	if (canvasLastError.isEmpty()) {
		ui->canvasOutputLastError->setFixedHeight(0);
	} else {
		ui->canvasOutputLastError->setFixedHeight(ui->canvasOutputLastError->sizeHint().height());
	}

	setChecked(ui->tallyProgramCheckBox, config->TallyProgramEnabled);
	setChecked(ui->tallyPreviewCheckBox, config->TallyPreviewEnabled);

	setChecked(ui->toolButtonAutoCheckForUpdates, config->AutoCheckForUpdates());

	updateButtons();
}
