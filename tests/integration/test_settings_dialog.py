# SPDX-License-Identifier: GPL-2.0-or-later
# Assisted-by: Claude:claude-opus-5-6
"""Covers the plugin's settings dialog: that an edit is kept until it is applied
or discarded, what Apply and Close do and say, and the Network Monitor button.

The dialog is used through the module in ui_driver/, which has to be built
(-DENABLE_UI_TEST_DRIVER=ON); these tests are skipped without it.
"""

import pytest
from conftest import find_ui_driver
from ndi_helpers import SourceWatcher, TestReceiver
from obsws import ObsWebSocketError

OUTPUT = "NDI Main Output"
WINDOW = "OutputSettings"
MENU_ENTRY = "DistroAV NDI Settings"
MONITOR_WINDOW = "Network Monitor"
APPLY, CLOSE = "buttonBox:Apply", "buttonBox:Close"
DISCARD = "Discard edits && close"  # a button shows && as &

# A field of each kind, and another value for it
EDITS = [
    ("mainOutputName", "text", "edited"),
    ("mainOutputGroups", "text", "edited"),
    ("previewOutputName", "text", "edited"),
    ("previewOutputGroups", "text", "edited"),
    ("canvasOutputName", "text", "edited"),
    ("canvasOutputGroups", "text", "edited"),
    ("mainOutputGroupBox", "checked", False),
    ("previewOutputGroupBox", "checked", False),
    ("canvasOutputGroupBox", "checked", True),
    ("tallyProgramCheckBox", "checked", None),
    ("tallyPreviewCheckBox", "checked", None),
    ("toolButtonAutoCheckForUpdates", "checked", None),
    ("canvasOutputAudioTrack", "currentIndex", 3),
]


class Dialog:
    """The settings dialog, as the user has it"""

    def __init__(self, world):
        self.world = world

    def _ask(self, request, **data):
        return self.world.ws.vendor("distroav-ui-driver", request, data)

    def get(self, widget, name, window=WINDOW):
        return self._ask("GetProperty", window=window, widget=widget, property=name)["value"]

    def set(self, widget, name, value, window=WINDOW):
        self._ask("SetProperty", window=window, widget=widget, property=name, value=value)

    def click(self, widget, window=WINDOW):
        self._ask("Click", window=window, widget=widget)

    def press(self, widget, key):
        self._ask("PressKey", window=WINDOW, widget=widget, key=key)

    @property
    def visible(self):
        return self.get("", "visible")

    def open(self):
        if not self.visible:
            self._ask("TriggerAction", text=MENU_ENTRY)
        assert self.visible

    def close(self):
        """However the test left it, and without applying"""
        if self.visible:
            self.set("", "visible", False)

    def buttons(self):
        """(whether Apply can be clicked, what Close says)"""
        return self.get(APPLY, "enabled"), self.get(CLOSE, "text")


NOTHING_TO_SAVE = (False, "Close")
UNSAVED_EDITS = (True, DISCARD)


@pytest.fixture
def dialog(obs_world):
    """The dialog, open; closed after, with the output names the run began with"""
    if find_ui_driver() is None:
        pytest.skip("the UI test driver is not built: configure with -DENABLE_UI_TEST_DRIVER=ON (see the README)")
    dialog = Dialog(obs_world)
    dialog.open()
    yield dialog
    dialog.close()
    dialog.open()
    for widget, name, value in [("mainOutputGroupBox", "checked", True),
                                ("mainOutputName", "text", obs_world.main_output_name),
                                ("canvasOutputGroupBox", "checked", False)]:
        dialog.set(widget, name, value)
    if dialog.get(APPLY, "enabled"):
        dialog.click(APPLY)
    dialog.close()


@pytest.fixture
def monitor_on(obs_world):
    """Monitoring on after, for a test that switches it off"""
    yield
    obs_world.ws.vendor("distroav", "SetNetworkMonitorEnabled", {"enabled": True}, timeout=20)


def test_it_opens_with_nothing_to_save(obs_world, dialog):
    assert dialog.get("mainOutputName", "text") == obs_world.main_output_name
    assert dialog.buttons() == NOTHING_TO_SAVE


@pytest.mark.parametrize("widget, name, value", EDITS, ids=[e[0] for e in EDITS])
def test_the_buttons_say_if_there_are_unsaved_edits(dialog, widget, name, value):
    saved = dialog.get(widget, name)
    value = (not saved) if value is None else value
    assert value != saved
    dialog.set(widget, name, value)
    assert dialog.buttons() == UNSAVED_EDITS
    dialog.set(widget, name, saved)
    assert dialog.buttons() == NOTHING_TO_SAVE


def test_edits_are_kept_when_the_network_monitor_is_switched(obs_world, dialog, monitor_on):
    edits = [e for e in EDITS if e[2] is not None]
    for widget, name, value in edits:
        dialog.set(widget, name, value)
    obs_world.ws.vendor("distroav", "SetNetworkMonitorEnabled", {"enabled": False}, timeout=20)
    # The dialog has followed the switch, and not only been left alone
    obs_world.wait_for(lambda: dialog.get("mainOutputSending", "toolTip") == "Network monitor is off")
    assert {w: dialog.get(w, n) for w, n, _ in edits} == {w: v for w, _, v in edits}
    assert dialog.buttons() == UNSAVED_EDITS


def test_an_output_stopped_elsewhere_shows_and_leaves_edits_alone(obs_world, dialog, output_on):
    dialog.set("previewOutputName", "text", "edited")
    obs_world.ws.call("StopOutput", {"outputName": OUTPUT})
    obs_world.wait_for(lambda: dialog.get("mainOutputGroupBox", "checked") is False, timeout=10)
    assert dialog.get("previewOutputName", "text") == "edited"


def test_apply_saves_and_renames_the_live_output(obs_world, dialog):
    renamed = obs_world.main_output_name + "-renamed"
    with SourceWatcher(obs_world.main_output_name) as old:
        # A name cannot have a colon: the dialog shows the one that was saved
        dialog.set("mainOutputName", "text", renamed + ":x")
        dialog.click(APPLY)
        assert dialog.visible
        assert dialog.get("mainOutputName", "text") == renamed + " x"
        assert dialog.buttons() == NOTHING_TO_SAVE
        obs_world.wait_for_plugin_config("MainOutputName", renamed + " x")
        old.wait_gone()
    with TestReceiver(renamed + " x") as rx:
        rx.connect(timeout=20)


def test_apply_shows_why_an_output_did_not_start(obs_world, dialog):
    # A canvas of another scene collection, say
    obs_world.restart_obs(CanvasOutputCanvasUuid="no-such-canvas", CanvasOutputCanvasName="Elsewhere")
    dialog.open()
    assert dialog.get("canvasOutputCanvas", "currentText") == "Elsewhere (missing)"
    dialog.set("canvasOutputGroupBox", "checked", True)
    dialog.click(APPLY)
    try:
        assert dialog.get("canvasOutputLastError", "text") == "Canvas 'Elsewhere' not found"
    finally:
        # OBS's own canvas, for the tests after
        dialog.set("canvasOutputCanvas", "currentIndex", 0)


def test_enter_applies_and_keeps_the_dialog_open(obs_world, dialog):
    dialog.set("mainOutputGroups", "text", "public")
    dialog.press("mainOutputGroups", "Return")
    assert dialog.visible
    obs_world.wait_for_plugin_config("MainOutputGroups", "public")
    assert dialog.buttons() == NOTHING_TO_SAVE
    # With nothing to save it does nothing: not close, above all
    dialog.press("mainOutputGroups", "Return")
    assert dialog.visible

    dialog.set("mainOutputGroups", "text", "")
    dialog.click(APPLY)


def test_close_discards_edits_but_not_what_was_applied(obs_world, dialog):
    dialog.set("canvasOutputName", "text", "applied")
    dialog.click(APPLY)
    dialog.set("canvasOutputName", "text", "discarded")
    dialog.click(CLOSE)
    assert not dialog.visible
    assert obs_world.plugin_config("CanvasOutputName") == "applied"

    dialog.open()
    assert dialog.get("canvasOutputName", "text") == "applied"
    assert dialog.buttons() == NOTHING_TO_SAVE


def test_network_monitor_button(obs_world, dialog):
    # A section of its own, below the requirements and above the links
    order = [dialog.get(w, "y") for w in ("labelReqObsTitle", "lineNetworkMonitorSeparator",
                                          "pushButtonNetworkMonitor", "line2", "toolButtonWiki")]
    assert order == sorted(set(order)), order

    # Its label fits also in a font larger than the one it was made with
    dialog.set("pushButtonNetworkMonitor", "styleSheet", "font-size: 30px")
    try:
        obs_world.wait_for(lambda: dialog.get("pushButtonNetworkMonitor", "width")
                           >= dialog.get("pushButtonNetworkMonitor", "sizeHint")["width"] > 200)
    finally:
        dialog.set("pushButtonNetworkMonitor", "styleSheet", "")

    dialog.click("pushButtonNetworkMonitor")
    assert dialog.get("", "visible", window=MONITOR_WINDOW)
    # Closing it deletes it, and it must not be open when OBS next starts
    dialog._ask("PressKey", window=MONITOR_WINDOW, widget="", key="Esc")

    def closed():
        try:
            return not dialog.get("", "visible", window=MONITOR_WINDOW)
        except ObsWebSocketError:
            return True
    obs_world.wait_for(closed)
