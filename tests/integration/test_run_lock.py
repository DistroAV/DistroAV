# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>
"""Covers one run at a time in an OBS folder, and noticing other plugins in
it, with no OBS: two runs in a folder take each other's profile, and another
plugin there changes what the run tests.
"""

import os
import subprocess
import sys

import pytest
from plugin_build import foreign_plugins
from run_lock import RunLocked, acquire, pid_alive, release


def dead_pid():
    """The id of a process that has run and gone"""
    process = subprocess.Popen([sys.executable, "-c", "pass"])
    process.wait()
    return process.pid


def test_a_run_that_takes_the_lock_holds_it_until_it_gives_it_up(tmp_path):
    lock = tmp_path / "distroav-it.lock"

    acquire(lock)
    assert lock.exists()
    release(lock)

    assert not lock.exists()


def test_a_second_run_is_refused_while_the_first_is_alive_and_says_whose_it_is(tmp_path):
    lock = tmp_path / "distroav-it.lock"
    other = os.getppid()  # a process that is alive, and is not this one
    acquire(lock, pid=other)

    with pytest.raises(RunLocked, match=f"process {other}"):
        acquire(lock)

    assert lock.read_text().split()[0] == str(other)  # the first run still has it


def test_a_lock_left_by_a_run_that_died_is_taken_over(tmp_path):
    lock = tmp_path / "distroav-it.lock"
    acquire(lock, pid=dead_pid())

    acquire(lock)

    assert lock.read_text().split()[0] == str(os.getpid())


def test_a_lock_file_that_is_not_one_is_taken_over(tmp_path):
    lock = tmp_path / "distroav-it.lock"
    lock.write_text("garbage")

    acquire(lock)

    assert lock.read_text().split()[0] == str(os.getpid())


def test_a_run_does_not_give_up_a_lock_that_is_not_its_own(tmp_path):
    lock = tmp_path / "distroav-it.lock"
    acquire(lock, pid=os.getppid())

    release(lock)

    assert lock.exists()


def test_a_process_is_alive_until_it_exits():
    assert pid_alive(os.getpid())
    assert not pid_alive(dead_pid())
    assert not pid_alive(0)


def test_what_else_is_in_the_plugin_folder_of_a_current_obs_is_named(tmp_path):
    (tmp_path / "core").mkdir()
    folder = tmp_path / "obs-plugins" / "64bit"
    folder.mkdir(parents=True)
    for name in ("distroav.dll", "obs-ptz.dll", "distroav.pdb", "other.dll"):
        (folder / name).touch()

    assert foreign_plugins(tmp_path) == ["obs-ptz.dll", "other.dll"]


def test_nothing_is_said_of_an_older_obs_whose_own_plugins_are_in_that_folder(tmp_path):
    folder = tmp_path / "obs-plugins" / "64bit"
    folder.mkdir(parents=True)
    (folder / "win-capture.dll").touch()

    assert foreign_plugins(tmp_path) == []


def test_an_obs_with_no_plugin_folder_has_no_foreign_plugins(tmp_path):
    (tmp_path / "core").mkdir()

    assert foreign_plugins(tmp_path) == []
