# SPDX-License-Identifier: GPL-2.0-or-later
"""Covers the Network Monitor's obs-websocket requests: reading whether it is
on, switching it on and off, and writing its report to OBS's log. See
docs/websockets.md.
"""

import re
import time
from collections import Counter

import pytest
from obsws import ObsWebSocketError

VENDOR = "distroav"
SAVED = "NetworkMonitorEnabled"
FORMAT_LINE = "NDI Network Monitor Report format: "


def switch(obs_world, enabled):
    return obs_world.ws.vendor(VENDOR, "SetNetworkMonitorEnabled", {"enabled": enabled}, timeout=20)


def state(obs_world):
    return obs_world.ws.vendor(VENDOR, "GetNetworkMonitorEnabled")


def dump(obs_world):
    return obs_world.ws.vendor(VENDOR, "DumpNetworkMonitorToLog", timeout=20)


@pytest.fixture
def monitor_on(obs_world):
    """Monitoring on, as it is by default, before the test and after it"""
    switch(obs_world, True)
    yield
    switch(obs_world, True)


def test_switching_answers_with_the_state_and_saves_it(obs_world, monitor_on):
    assert state(obs_world) == {"enabled": True}
    assert switch(obs_world, False) == {"enabled": False}
    assert state(obs_world) == {"enabled": False}
    obs_world.wait_for_plugin_config(SAVED, "false")
    # Asking for what it is already is not an error
    assert switch(obs_world, False) == {"enabled": False}

    assert switch(obs_world, True) == {"enabled": True}
    assert state(obs_world) == {"enabled": True}
    obs_world.wait_for_plugin_config(SAVED, "true")


def test_switched_off_stays_off_after_a_restart(obs_world, monitor_on):
    switch(obs_world, False)
    obs_world.restart_obs()
    assert state(obs_world) == {"enabled": False}
    with pytest.raises(ObsWebSocketError) as refused:
        dump(obs_world)
    assert refused.value.status["error"] == "monitor_off"


@pytest.mark.parametrize("data", [{}, {"enabled": "false"}, {"enabled": 0}])
def test_a_switch_without_true_or_false_is_refused(obs_world, monitor_on, data):
    with pytest.raises(ObsWebSocketError) as refused:
        obs_world.ws.vendor(VENDOR, "SetNetworkMonitorEnabled", data)
    assert refused.value.status["error"] == "invalid_request"
    assert state(obs_world) == {"enabled": True}


def test_dump_writes_every_report_to_the_log(obs_world, monitor_on):
    source = obs_world.add_ndi_source(obs_world.create_scene(), "NOWHERE (no-such-sender)")
    before = Counter(obs_world._obs.log_text().splitlines())

    def written(report, text):
        """Whether a dump of this test, not of one before it, has the text in a line of the report"""
        lines = Counter(obs_world._obs.log_text().splitlines()) - before
        return any(f"NDI {report} Report" in line and text in line for line in lines)

    def dumped_with_source():
        dump(obs_world)
        return written("Receiver", source)

    # What is written is as of the monitor's last pass, one a second: the source
    # is not named until there has been one
    obs_world.wait_for(dumped_with_source, timeout=15, interval=1)
    assert written("Sender", obs_world.main_output_name)
    assert written("Adapter", "mDNS bind OK")
    # From the UI thread, after the answer
    obs_world.wait_for(lambda: written("Config", "Allowed Adapter"))


def dumped_lines(obs_world):
    """Dumps, and returns the lines of that dump: (report, name or None, label, value)"""
    before = obs_world._obs.log_text().count(FORMAT_LINE)
    dump(obs_world)
    obs_world.wait_for(lambda: obs_world._obs.log_text().count(FORMAT_LINE) > before)
    text = obs_world._obs.log_text()
    text = text[text.rindex(FORMAT_LINE):]
    assert text.startswith(FORMAT_LINE + "1\n")
    return [m.groups() for m in re.finditer(
        r"NDI (Sender|Receiver|Adapter) Report (?:'(.*)' )?([^':\n]+): (.*)", text)]


def test_dumped_percentages_are_percentages(obs_world, monitor_on):
    """Not fractions: the deficit is checked against the frame rates it is worked out from"""
    values = {}

    def main_output_dumped():
        values.clear()
        values.update({label: value for report, name, label, value in dumped_lines(obs_world)
                       if report == "Sender" and name and obs_world.main_output_name in name})
        return "@" in values["Format"] and values["FPS"] != "0.00 fps"

    # There are no figures until the monitor has had a pass or two
    obs_world.wait_for(main_output_dumped, timeout=20, interval=1)
    percentages = {label: value for label, value in values.items() if label.endswith("%")}
    assert len(percentages) == 6, values
    for label, value in percentages.items():
        assert re.fullmatch(r"-?\d+\.\d\d", value) and value != "-0.00", (label, value)

    # 1920x1080@59.94[UYVY]
    target = float(re.search(r"@([\d.]+)", values["Format"]).group(1))
    fps = float(values["FPS"].removesuffix(" fps"))
    # Both rates are rounded to two decimals in the log
    assert float(values["FPS Deficit %"]) == pytest.approx((target - fps) / target * 100, abs=0.05), values


def test_dumped_adapters_tell_untested_from_failed(obs_world, monitor_on):
    lines = [line for line in dumped_lines(obs_world) if line[0] == "Adapter"]
    report = {label: value for _, name, label, value in lines if name is None}
    # The port is only found to be in use when it cannot be bound
    if report["mDNS bind OK"] == "Yes":
        assert report["mDNS port not in use"] == "Yes"
    assert report["Avahi Running"]

    # Names are not unique (one entry for each address), but "NDI" starts each entry
    adapters = []
    for _, name, label, value in lines:
        if name is None:
            continue
        if label == "NDI":
            adapters.append({})
        adapters[-1][label] = value
    assert adapters
    for adapter in adapters:
        tested = adapter["Up"] == "Yes" and adapter["Multi"] == "Yes" and adapter["Virt"] == "No"
        assert (adapter["Multicast Join"] != "N/A") == tested, adapter
        assert (adapter["Multicast Round Trip"] != "N/A") == (adapter["Multicast Join"] == "Yes"), adapter
        assert (adapter["Firewall Enabled"] == "N/A") == (adapter["Network Category"] == "Unknown"), adapter


def test_switching_off_is_prompt_wherever_the_monitor_is(obs_world, monitor_on):
    """A pass takes about two seconds, most of it waiting for NDI discovery, and
    then the monitor sleeps for one: switch off at points all through that."""
    took = []
    for after in (0, 0.1, 0.4, 0.8, 1.2, 1.6, 2.0, 2.4):
        switch(obs_world, True)
        time.sleep(after)
        start = time.monotonic()
        switch(obs_world, False)
        took.append(round(time.monotonic() - start, 2))
    # Waiting for the pass to finish took up to 1.9 s
    assert max(took) < 1, took

    switch(obs_world, True)
    dump(obs_world)
