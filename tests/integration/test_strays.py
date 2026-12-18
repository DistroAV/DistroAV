# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>
"""Covers the session refusing to start while an OBS from an earlier run is
still running, which would hold the ports and NDI names the tests expect.
"""

import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

import pytest
from conftest import IS_WIN, format_elapsed, obs_processes, parse_windows_obs_processes, stop_command

REPO_ROOT = Path(__file__).resolve().parents[2]


def run_smoke_with_strays_refused():
    """A pytest run of the suite as a user starts it, with no leave to run
    beside a stray"""
    env = {k: v for k, v in os.environ.items() if k != "DISTROAV_ALLOW_STRAYS"}
    return subprocess.run(
        [sys.executable, "-m", "pytest", "tests/integration/test_smoke.py", "-p", "no:cacheprovider"],
        cwd=REPO_ROOT, env=env, capture_output=True, text=True, timeout=120)


@pytest.mark.skipif(not IS_WIN, reason="a Windows program stands in for the OBS")
def test_session_refuses_to_start_with_a_stray_obs_on_windows(tmp_path):
    # A program called obs*.exe with the marker in its command line: cmd, which
    # waits a minute by pinging, and is told apart by what it is called
    fake_exe = tmp_path / "obs-fake.exe"
    shutil.copy2(Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" / "cmd.exe", fake_exe)
    fake = subprocess.Popen([str(fake_exe), "/c", "ping -n 60 127.0.0.1 >nul & rem distroav-it-fake"])
    try:
        deadline = time.time() + 30
        while fake.pid not in [pid for pid, *_ in obs_processes() or []]:
            assert time.time() < deadline, "the stray was never seen by obs_processes()"
            time.sleep(0.5)
        result = run_smoke_with_strays_refused()
    finally:
        subprocess.run(["taskkill", "/PID", str(fake.pid), "/T", "/F"], capture_output=True)
        fake.wait()

    output = result.stdout + result.stderr
    assert result.returncode == 3, output
    assert str(fake.pid) in output
    # Says how to stop it, in Windows' own words. In a whole run the OBS of that
    # run is up as well, and is listed with it
    assert "taskkill " in output and f"/PID {fake.pid}" in output and "/T /F" in output


def test_windows_programs_are_the_suites_only_by_the_marker_in_their_command_line():
    rows = [{"pid": 10, "ppid": 1, "seconds": 5, "command": r"C:\obs\obs64.exe --websocket_password distroav-it-ab12"},
            {"pid": 11, "ppid": 1, "seconds": 3700, "command": r"C:\obs\obs64.exe"},  # the user's own
            {"pid": 12, "ppid": 1, "seconds": 9, "command": r"C:\obs\obs64.exe --websocket_password distroav-it-x"}]

    found = parse_windows_obs_processes(json.dumps(rows), own_pid=12)

    assert [pid for pid, *_ in found] == [10]
    assert found[0][2] == "00:05"


def test_one_windows_program_comes_from_powershell_as_an_object_and_none_as_nothing():
    one = {"pid": 7, "ppid": 1, "seconds": 61, "command": "obs64.exe distroav-it-q"}

    assert [pid for pid, *_ in parse_windows_obs_processes(json.dumps(one))] == [7]
    assert parse_windows_obs_processes("") == []
    assert parse_windows_obs_processes("\r\n") == []


def test_how_long_a_program_has_run_is_written_as_ps_does():
    assert format_elapsed(5) == "00:05"
    assert format_elapsed(125) == "02:05"
    assert format_elapsed(3725) == "1:02:05"


def test_the_stop_command_is_the_platforms_own():
    assert stop_command([4, 5]) == ("taskkill /PID 4 /PID 5 /T /F" if IS_WIN else "kill 4 5")


@pytest.mark.skipif(IS_WIN or obs_processes() is None, reason="no ps to find another OBS with")
def test_session_refuses_to_start_with_a_stray_obs():
    # Looks to ps like an OBS this suite started: called obs, with its marker.
    # Not a Python: a framework Python on macOS starts itself again, as itself.
    # (the `; :` keeps the inner bash from exec'ing sleep, and losing its arguments)
    fake = subprocess.Popen(["bash", "-c", 'exec -a obs bash -c "sleep 60; :" distroav-it-fake'])
    try:
        time.sleep(0.5)
        env = {k: v for k, v in os.environ.items() if k != "DISTROAV_ALLOW_STRAYS"}
        result = subprocess.run(
            [sys.executable, "-m", "pytest", "tests/integration/test_smoke.py", "-p", "no:cacheprovider"],
            cwd=REPO_ROOT, env=env, capture_output=True, text=True, timeout=60)
    finally:
        fake.kill()
        fake.wait()

    assert result.returncode == 3, result.stdout + result.stderr
    assert str(fake.pid) in result.stdout + result.stderr
