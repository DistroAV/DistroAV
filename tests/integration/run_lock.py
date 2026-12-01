# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>
"""One run of the suite at a time in an OBS folder.

A portable OBS keeps its profile in its own folder, and each run puts the last
run's profile aside and makes a new one. Two runs in one folder, started
together, take each other's profile and plugin from under them, and fail in
ways that have nothing to do with the plugin. The guard against an OBS left
running cannot see that: neither run has started its OBS yet.

So a run takes a lock in the folder, a file holding its process id. A lock
whose process is gone is left over from a run that died, and is taken over.
"""

import os
import sys
import time
from pathlib import Path


class RunLocked(Exception):
    """Another run holds the folder"""


def pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    if sys.platform == "win32":
        import ctypes

        kernel32 = ctypes.windll.kernel32
        # PROCESS_QUERY_LIMITED_INFORMATION
        handle = kernel32.OpenProcess(0x1000, False, pid)
        if not handle:
            # 5 is access denied: there is such a process, of another user
            return kernel32.GetLastError() == 5
        try:
            code = ctypes.c_ulong()
            # 259 is STILL_ACTIVE: a process that has exited can still be opened
            return bool(kernel32.GetExitCodeProcess(handle, ctypes.byref(code))) and code.value == 259
        finally:
            kernel32.CloseHandle(handle)
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def _holder(path: Path):
    """(pid, when it started) of the run whose lock this is, or None if the
    file is not a lock anyone holds"""
    try:
        pid, started = path.read_text().split()[:2]
        return int(pid), float(started)
    except (OSError, ValueError):
        return None


def acquire(path: Path, pid: int = None) -> int:
    """Take the lock at `path`, or raise RunLocked naming the run that has it"""
    pid = pid or os.getpid()
    for _ in range(3):
        try:
            fd = os.open(path, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
        except FileExistsError:
            holder = _holder(path)
            if holder is not None and holder[0] != pid and pid_alive(holder[0]):
                raise RunLocked(f"process {holder[0]}, which started it {time.time() - holder[1]:.0f}s ago")
            # Left by a run that is gone, or by this one: take it over
            try:
                path.unlink()
            except FileNotFoundError:
                pass
            continue
        with os.fdopen(fd, "w") as f:
            f.write(f"{pid} {time.time()}\n")
        return pid
    raise RunLocked("another run, which keeps taking it")


def release(path: Path, pid: int = None):
    """Give the lock up, if it is still this run's"""
    holder = _holder(path)
    if holder is not None and holder[0] == (pid or os.getpid()):
        try:
            path.unlink()
        except FileNotFoundError:
            pass
