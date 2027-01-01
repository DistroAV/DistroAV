// SPDX-License-Identifier: GPL-2.0-or-later
// Assisted-by: Claude:claude-opus-5-6
//
// For the integration tests only: lets them see and use the widgets of OBS and
// its plugins, over obs-websocket (vendor "distroav-ui-driver"). It knows nothing
// of DistroAV, so the plugin under test is the one that is released.
//
// A widget is named by `window`, the object name or title of a window, and
// `widget`, an object name in it. Without `widget` it is the window itself, and
// "box:Apply" is the Apply button of the QDialogButtonBox called box.

#include <obs-module.h>

#include "obs-websocket-vendor.hpp"

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDialogButtonBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMetaEnum>
#include <QPushButton>
#include <QSize>
#include <QWidget>

OBS_DECLARE_MODULE()

namespace {
QJsonObject failure(const QString &message)
{
	return {{"error", "ui_driver"}, {"message", message}};
}

QWidget *find_widget(const QJsonObject &request)
{
	const auto window_name = request["window"].toString();
	const auto name = request["widget"].toString();
	for (auto *window : QApplication::topLevelWidgets()) {
		if (window->objectName() != window_name && window->windowTitle() != window_name)
			continue;
		if (name.isEmpty())
			return window;
		auto *widget = window->findChild<QWidget *>(name.section(':', 0, 0));
		if (!name.contains(':'))
			return widget;
		auto *box = qobject_cast<QDialogButtonBox *>(widget);
		bool known = false;
		const auto button = QMetaEnum::fromType<QDialogButtonBox::StandardButtons>().keyToValue(
			name.section(':', 1).toUtf8().constData(), &known);
		return box && known ? box->button(static_cast<QDialogButtonBox::StandardButton>(button)) : nullptr;
	}
	return nullptr;
}

// Chooses the menu entry with the text `text`, in any menu
QJsonObject trigger_action(const QJsonObject &request)
{
	for (auto *window : QApplication::topLevelWidgets()) {
		for (auto *action : window->findChildren<QAction *>()) {
			if (action->text() == request["text"].toString()) {
				action->trigger();
				return {};
			}
		}
	}
	return failure("no such action: " + request["text"].toString());
}

// Answers with the Qt property `property` of a widget, as `value`
QJsonObject get_property(QWidget *widget, const QJsonObject &request)
{
	const auto name = request["property"].toString();
	const auto value = widget->property(name.toUtf8().constData());
	if (!value.isValid())
		return failure("no such property: " + name);
	if (value.typeId() == QMetaType::QSize) {
		const auto size = value.toSize();
		return {{"value", QJsonObject{{"width", size.width()}, {"height", size.height()}}}};
	}
	return {{"value", QJsonValue::fromVariant(value)}};
}

QJsonObject set_property(QWidget *widget, const QJsonObject &request)
{
	const auto name = request["property"].toString();
	// Also false for a property the widget does not have
	if (!widget->setProperty(name.toUtf8().constData(), request["value"].toVariant()))
		return failure("could not set the property " + name);
	return {};
}

QJsonObject click(QWidget *widget, const QJsonObject &)
{
	auto *button = qobject_cast<QAbstractButton *>(widget);
	// As for a user, nothing happens on a disabled one, but a test should know
	if (!button || !button->isEnabled() || !button->isVisible())
		return failure("not a button that can be clicked");
	button->click();
	return {};
}

QJsonObject press_key(QWidget *widget, const QJsonObject &request)
{
	const auto sequence = QKeySequence::fromString(request["key"].toString());
	if (sequence.isEmpty())
		return failure("no such key: " + request["key"].toString());
	for (const auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
		QKeyEvent event(type, sequence[0].key(), sequence[0].keyboardModifiers());
		QApplication::sendEvent(widget, &event);
	}
	return {};
}

typedef QJsonObject (*widget_request_t)(QWidget *widget, const QJsonObject &request);

// obs-websocket calls on a thread of its own, and widgets are for the UI thread
template<typename Handler> void on_ui_thread(obs_data_t *request_data, obs_data_t *response_data, Handler handler)
{
	const auto request = QJsonDocument::fromJson(obs_data_get_json(request_data)).object();
	QJsonObject response;
	QMetaObject::invokeMethod(qApp, [&]() { response = handler(request); }, Qt::BlockingQueuedConnection);
	obs_data_t *data = obs_data_create_from_json(QJsonDocument(response).toJson().constData());
	obs_data_apply(response_data, data);
	obs_data_release(data);
}

template<widget_request_t handler> void widget_request(obs_data_t *request_data, obs_data_t *response_data, void *)
{
	on_ui_thread(request_data, response_data, [](const QJsonObject &request) {
		auto *widget = find_widget(request);
		return widget ? handler(widget, request)
			      : failure("no widget '" + request["widget"].toString() + "' in a window '" +
					request["window"].toString() + "'");
	});
}

void action_request(obs_data_t *request_data, obs_data_t *response_data, void *)
{
	on_ui_thread(request_data, response_data, trigger_action);
}
} // namespace

bool obs_module_load(void)
{
	return true;
}

void obs_module_post_load(void)
{
	auto *ph = obs_websocket::get_proc_handler();
	auto *vendor = ph ? obs_websocket::register_vendor(ph, "distroav-ui-driver") : nullptr;
	if (!vendor) {
		blog(LOG_WARNING, "[distroav-ui-driver] could not register with obs-websocket");
		return;
	}
	obs_websocket::register_request(ph, vendor, "TriggerAction", action_request);
	obs_websocket::register_request(ph, vendor, "GetProperty", widget_request<get_property>);
	obs_websocket::register_request(ph, vendor, "SetProperty", widget_request<set_property>);
	obs_websocket::register_request(ph, vendor, "Click", widget_request<click>);
	obs_websocket::register_request(ph, vendor, "PressKey", widget_request<press_key>);
	blog(LOG_INFO, "[distroav-ui-driver] loaded, for the integration tests");
}
