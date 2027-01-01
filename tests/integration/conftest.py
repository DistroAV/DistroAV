# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>
"""Fixtures that boot one real OBS Studio, with the plugin built from this
checkout loaded, for the whole test session.

OBS runs with an isolated $HOME, so the user's own profile is untouched,
and with obs-websocket enabled by a config file written before launch.
That file and the plugin's own settings are the only things this suite
writes by hand: scenes and sources are made live over obs-websocket, so
the suite does not depend on OBS's scene-collection JSON schema, which
changes between versions.

The plugin is looked for in $DISTROAV_PLUGIN_DIR, or in a build_*/rundir
folder of this checkout: a folder that holds distroav.so and
distroav/locale, which is what the CMake build leaves there. Of those, a
RelWithDebInfo build is taken before a Release one, and a Debug one never is;
and one older than the sources of the checkout stops the run, rather than
test what is no longer there (plugin_build.py). OBS is $DISTROAV_OBS_BINARY,
or the obs on the PATH; on Windows, with no $DISTROAV_OBS_BINARY, it is the
latest release on GitHub, downloaded once into a cache of the suite's own
(obs_provision.py).

On macOS the plugin is a bundle: $DISTROAV_PLUGIN_BUNDLE, or a
build_*/rundir/<config>/distroav.plugin of this checkout, and OBS is
$DISTROAV_OBS_BINARY, or the newest release in /Applications.
"""

import base64
import configparser
import json
import os
import platform
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import uuid
import warnings
from io import BytesIO
from pathlib import Path

import pytest
from obsws import EVENT_INPUT_VOLUME_METERS, Client, ObsWebSocketError, connect_when_ready
from obs_provision import ProvisionError, provision
from PIL import Image, ImageStat
from plugin_build import (PluginBuildError, choose_build, copy_replace, describe_build, find_builds, foreign_plugins,
                          obs_log_version, plugin_load_problem, plugin_log_version, preflight, stale_reason,
                          verify_installed)

REPO_ROOT = Path(__file__).resolve().parents[2]

IS_MAC = platform.system() == "Darwin"
IS_WIN = platform.system() == "Windows"

# What the build calls the plugin
PLUGIN_LIB = "distroav.dll" if IS_WIN else "distroav.so"

# What every OBS this suite starts is given for obs-websocket's password,
# so that one left running by an earlier run can be told from the user's own
STRAY_MARKER = "distroav-it-"

# obs-websocket RequestStatus::NotReady, returned while OBS's frontend is
# still starting up, even after the websocket handshake has completed
OBS_NOT_READY = 207

# The names the plugin gives its outputs
NDI_OUTPUTS = {"NDI Main Output", "NDI Preview Output"}


# What Windows is asked for each program called obs*: no ps there, and tasklist
# does not give the command line, which is where the marker is
_WINDOWS_PS = ("Get-CimInstance Win32_Process | Where-Object { $_.Name -like 'obs*' -and $_.CommandLine } | "
               "ForEach-Object { [pscustomobject]@{ pid = $_.ProcessId; ppid = $_.ParentProcessId; "
               "seconds = [int]((Get-Date) - $_.CreationDate).TotalSeconds; command = $_.CommandLine } } | "
               "ConvertTo-Json -Compress")


def format_elapsed(seconds: int) -> str:
    """How long as ps writes it: [[hh:]mm:]ss"""
    hours, rest = divmod(int(seconds), 3600)
    minutes, secs = divmod(rest, 60)
    return f"{hours}:{minutes:02d}:{secs:02d}" if hours else f"{minutes:02d}:{secs:02d}"


def parse_windows_obs_processes(output: str, own_pid=None):
    """(pid, parent pid, how long it has run, command) of each of the programs
    in PowerShell's JSON that was started by this suite, which is told by the
    marker in its command line. Empty output is no program at all, one is an
    object, not a list of one."""
    if not output.strip():
        return []
    rows = json.loads(output)
    if isinstance(rows, dict):
        rows = [rows]
    return [(int(r["pid"]), int(r["ppid"]), format_elapsed(r["seconds"]), r["command"]) for r in rows
            if STRAY_MARKER in r["command"] and int(r["pid"]) != own_pid]


def windows_obs_processes():
    try:
        out = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", _WINDOWS_PS],
                             capture_output=True, text=True, check=True, timeout=60).stdout
        return parse_windows_obs_processes(out, own_pid=os.getpid())
    except (OSError, subprocess.SubprocessError, ValueError, KeyError):
        return None


def stop_command(pids) -> str:
    """What the user types to end them"""
    if IS_WIN:
        return "taskkill " + " ".join(f"/PID {pid}" for pid in pids) + " /T /F"
    return "kill " + " ".join(str(pid) for pid in pids)


def obs_processes():
    """(pid, parent pid, how long it has run, command) of each OBS this suite
    started on this computer, whoever ran it. None where there is nothing to
    ask."""
    if IS_WIN:
        return windows_obs_processes()
    try:
        out = subprocess.run(["ps", "-eo", "pid=,ppid=,etime=,command="], capture_output=True, text=True,
                             check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return None
    found = []
    for line in out.splitlines():
        fields = line.split(None, 3)
        if len(fields) < 4 or int(fields[0]) == os.getpid():
            continue
        argv = fields[3].split()
        # obs itself, not a shell whose command line mentions it
        if os.path.basename(argv[0]).lower().startswith("obs") and any(a.startswith(STRAY_MARKER) for a in argv):
            found.append((int(fields[0]), int(fields[1]), fields[2], fields[3]))
    return found


# The OBSes there were when the session started, which it didn't start and
# isn't to blame for
_strays = []


def pytest_sessionstart(session):
    """Stop, before booting anything, if an OBS is left over from an earlier
    run. One that is still running holds the NDI names and the ports the
    tests expect, and they then fail in ways that look like nothing at all,
    only some of the time. Set DISTROAV_ALLOW_STRAYS=1 to run anyway."""
    found = obs_processes()
    if not found:
        return
    _strays.extend(pid for pid, *_ in found)
    lines = "\n".join(f"  {pid} (parent {ppid}, running {etime}): {command[:100]}"
                      for pid, ppid, etime, command in found)
    message = (f"{len(found)} OBS left running by an earlier run:\n{lines}\n"
               f"Stop them ({stop_command([pid for pid, *_ in found])}) and run again, "
               "or set DISTROAV_ALLOW_STRAYS=1 to run with them.")
    if os.environ.get("DISTROAV_ALLOW_STRAYS"):
        print(f"\nWARNING: {message}", file=sys.stderr)
    else:
        pytest.exit(message, returncode=3)


def pytest_sessionfinish(session, exitstatus):
    """Say if the session left an OBS running, which the next run is then
    stopped by"""
    left = [f for f in obs_processes() or [] if f[0] not in _strays]
    if left:
        lines = "\n".join(f"  {pid}: {command[:100]}" for pid, _, _, command in left)
        print(f"\nWARNING: this run left {len(left)} OBS running:\n{lines}", file=sys.stderr)


def pytest_collection_modifyitems(config, items):
    """Skip what needs OBS where the suite is not yet written to run it"""
    if platform.system() in ("Linux", "Darwin", "Windows"):
        return
    skip = pytest.mark.skip(reason=f"OBS is launched only on Linux, macOS and Windows, not on {platform.system()}")
    for item in items:
        if "obs_world" in item.fixturenames:
            item.add_marker(skip)


def loaded_plugin_problem(log_text: str):
    """What is wrong if OBS skipped our distroav for another of its name (a
    system-installed one, say), which would have the whole suite test the wrong
    build; None if nothing is."""
    for line in log_text.splitlines():
        if "Skipping plugin" in line and "distroav" in line:
            return line.strip()
    return None


def newest_mac_obs():
    """The newest release OBS in /Applications, not a release candidate or a
    beta: those are built against other Qt libraries than a plugin built from
    the pinned dependencies"""
    apps = [p for p in Path("/Applications").glob("OBS [0-9]*.app")
            if not any(tag in p.name for tag in ("rc", "beta"))]
    apps.sort(key=lambda p: [int(n) for n in p.name.split()[1].removesuffix(".app").split(".") if n.isdigit()])
    return str(apps[-1] / "Contents" / "MacOS" / "OBS") if apps else None


def pytest_report_header(config):
    """Say which plugin the run tests, and what it was made from, so that a
    failure says what it was a failure of"""
    if use_installed_plugin():
        return "distroav plugin under test: the one OBS has installed"
    try:
        return describe_build(locate_plugin(), REPO_ROOT)
    except PluginBuildError as e:
        return f"distroav plugin under test: none ({e})"


# What the OBS of the session says it loaded, for the report at the end
_loaded = {}


def pytest_terminal_summary(terminalreporter):
    if _loaded.get("plugin") or _loaded.get("obs"):
        terminalreporter.write_line(
            f"distroav plugin loaded by OBS {_loaded.get('obs') or '(version unknown)'}: "
            f"version {_loaded.get('plugin') or '(not stated in the log)'}")
    if _loaded.get("foreign"):
        terminalreporter.write_line(
            "WARNING: other plugins are in the OBS folder, and were loaded with the one under test: "
            + ", ".join(_loaded["foreign"]), yellow=True)


def obs_start_timeout() -> float:
    """How long OBS has to start, answer on the websocket and make its NDI
    outputs. It takes 2 to 6 seconds on every machine this was tried on,
    including an emulated x64 Windows, so 30 is generous and a hang is not
    waited out for minutes."""
    return float(os.environ.get("DISTROAV_OBS_START_TIMEOUT", "30"))


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def locate_plugin() -> Path:
    """The plugin to test: the file (distroav.dll, distroav.so) or bundle
    (distroav.plugin) that DISTROAV_PLUGIN_DIR or DISTROAV_PLUGIN_BUNDLE names,
    or else the best build this checkout has: a release one, never a Debug one,
    which is not picked for a run that has not asked for it"""
    if IS_MAC:
        given = os.environ.get("DISTROAV_PLUGIN_BUNDLE")
        if given:
            if not Path(given).is_dir():
                raise PluginBuildError(f"DISTROAV_PLUGIN_BUNDLE={given} is not a distroav.plugin folder.")
            return Path(given)
        return choose_build(find_builds(REPO_ROOT, "distroav.plugin", need_locale=False), "distroav.plugin")
    given = os.environ.get("DISTROAV_PLUGIN_DIR")
    if given:
        if not (Path(given) / PLUGIN_LIB).is_file() or not (Path(given) / "distroav" / "locale").is_dir():
            raise PluginBuildError(f"DISTROAV_PLUGIN_DIR={given} does not hold {PLUGIN_LIB} and distroav/locale "
                                   "(a build_*/rundir/<config> folder does).")
        return Path(given) / PLUGIN_LIB
    return choose_build(find_builds(REPO_ROOT, PLUGIN_LIB, need_locale=True), PLUGIN_LIB)


def checked_plugin() -> Path:
    """locate_plugin(), or a stop of the run if there is none, or it was built
    from sources that are not the ones in the checkout now"""
    try:
        artifact = locate_plugin()
        reason = None if os.environ.get("DISTROAV_ALLOW_STALE") else stale_reason(artifact, REPO_ROOT)
    except PluginBuildError as e:
        pytest.exit(str(e), returncode=4)
    if reason:
        pytest.exit(reason, returncode=4)
    return artifact


def find_plugin_bundle():
    """macOS: the distroav.plugin to test"""
    return checked_plugin()


def use_installed_plugin() -> bool:
    """Test the DistroAV that OBS has installed, rather than a build"""
    return bool(os.environ.get("DISTROAV_INSTALLED_PLUGIN"))


def installed_plugin_bundle(user_root: Path, system_root: Path):
    """macOS: the installed bundle to put in the suite's profile, or None.

    A system-wide install is in a folder every OBS loads from, and needs no
    copy: a second one would be skipped. A per-user one is in the user's own
    profile, which the suite does not use, so it is copied into its own."""
    if (system_root / "distroav.plugin").is_dir():
        return None
    bundle = user_root / "distroav.plugin"
    return bundle if bundle.is_dir() else None


def installed_windows_plugin(plugins_root: Path):
    """Windows: (the dll, the locale folder) of the plugin the installer put
    in %ProgramData%\\obs-studio\\plugins, or None. A portable OBS does not
    look there, so the suite copies these into the install it runs."""
    base = plugins_root / "distroav"
    dll = base / "bin" / "64bit" / PLUGIN_LIB
    locale = base / "data" / "locale"
    return (dll, locale) if dll.is_file() and locale.is_dir() else None


def find_plugin_dir():
    """Windows and Linux: the folder holding the plugin and its locale"""
    return checked_plugin().parent


def obs_config_root(home: Path, system=None) -> Path:
    """Where OBS keeps its profile for a home folder"""
    system = system or platform.system()
    if system == "Darwin":
        return home / "Library" / "Application Support" / "obs-studio"
    if system == "Windows":
        # A portable install keeps its profile in the folder it is in
        return home / "config" / "obs-studio"
    return home / ".config" / "obs-studio"


def portable_home(binary: Path) -> Path:
    """Windows: the folder of the OBS install at `binary` (bin/64bit/obs64.exe),
    made portable and given a profile of its own. OBS uses the user's own
    %APPDATA% however the environment says otherwise, unless portable_mode.txt
    is next to its bin folder, when it keeps everything in a config folder
    there. So the install is one made for testing, and the profile the last
    run left is kept as config.prev for one run, as the one before is gone."""
    home = Path(binary).resolve().parents[2]
    (home / "portable_mode.txt").touch()
    config = home / "config"
    previous = home / "config.prev"
    if config.exists():
        if previous.exists():
            shutil.rmtree(previous)
        config.rename(previous)
    return home


def windows_quit_command(pid: int, force: bool = False):
    """Without /F taskkill asks the program's windows to close, which for OBS
    is a normal quit; with it, it ends the program"""
    return ["taskkill", "/PID", str(pid), "/T"] + (["/F"] if force else [])


def install_plugin_bundle(config_dir: Path, bundle: Path):
    """macOS: a copy of the bundle in the profile's plugin folder, signed
    ad hoc. A build straight from CMake has no signature at all, and an arm64
    Mac will not load code that has none; a copy is signed, rather than the
    build, so that what was built is left as it was."""
    plugins = config_dir / "plugins"
    plugins.mkdir(parents=True, exist_ok=True)
    target = plugins / bundle.name
    shutil.copytree(bundle, target, symlinks=True)
    result = subprocess.run(["codesign", "--force", "--sign", "-", "--options", "runtime", str(target)],
                            capture_output=True, text=True)
    if result.returncode != 0:
        pytest.exit(f"could not sign the plugin bundle: {result.stderr.strip()}", returncode=4)


def install_plugin_windows(install: Path, plugin_dir: Path):
    """Windows: the plugin beside OBS's own, in the install, which is where a
    portable OBS looks: it does not scan the profile's plugin folder. The
    install is one made for testing, and what is there is replaced."""
    dll_dir = install / "obs-plugins" / "64bit"
    data_dir = install / "data" / "obs-plugins" / "distroav"
    dll_dir.mkdir(parents=True, exist_ok=True)
    copy_replace(plugin_dir / PLUGIN_LIB, dll_dir / PLUGIN_LIB)
    verify_installed(plugin_dir / PLUGIN_LIB, dll_dir / PLUGIN_LIB)
    # The symbols, so that a crash in the plugin can be read; the last build's
    # are not left beside this one's code
    pdb = plugin_dir / "distroav.pdb"
    if pdb.is_file():
        copy_replace(pdb, dll_dir / pdb.name)
    else:
        (dll_dir / "distroav.pdb").unlink(missing_ok=True)
    if data_dir.exists():
        shutil.rmtree(data_dir)
    data_dir.mkdir(parents=True)
    shutil.copytree(plugin_dir / "distroav" / "locale", data_dir / "locale")


def install_plugin(config_dir: Path, plugin_dir: Path):
    """Put the build into the isolated profile's own plugin folder, as a real
    copy: OBS's plugin scan skips a symlinked .so"""
    root = config_dir / "plugins" / "distroav"
    (root / "bin" / "64bit").mkdir(parents=True)
    shutil.copy2(plugin_dir / PLUGIN_LIB, root / "bin" / "64bit" / PLUGIN_LIB)
    shutil.copytree(plugin_dir / "distroav" / "locale", root / "data" / "locale")


def find_ui_driver():
    """The newest build of the module the dialog tests use the plugin's dialogs
    with (ui_driver/), or None if it was not built, when those tests are skipped"""
    name = "distroav-ui-driver" + (".plugin" if IS_MAC else ".dll" if IS_WIN else ".so")
    builds = [b for b in REPO_ROOT.glob(f"build_*/ui_driver/*/{name}") if b.parent.name != "Debug"]
    return max(builds, key=lambda b: b.stat().st_mtime, default=None)


def install_ui_driver(config_dir: Path, home: Path):
    driver = find_ui_driver()
    if IS_WIN:
        target = home / "obs-plugins" / "64bit" / "distroav-ui-driver.dll"
        # The OBS folder is kept from run to run: leave no older one in it
        target.unlink(missing_ok=True)
        if driver is not None:
            copy_replace(driver, target)
    elif driver is not None and IS_MAC:
        install_plugin_bundle(config_dir, driver)
    elif driver is not None:
        folder = config_dir / "plugins" / "distroav-ui-driver" / "bin" / "64bit"
        folder.mkdir(parents=True)
        shutil.copy2(driver, folder / driver.name)


def write_obs_config(config_dir: Path, ws_port, ws_password, main_output_name, preview_output_name):
    """Pre-seed obs-websocket's settings, so that it is enabled on first launch,
    and the plugin's, with its Main and Preview Outputs on under names of this
    run's (the Preview Output publishes only while OBS is in studio mode)"""
    config_dir.mkdir(parents=True, exist_ok=True)
    # The plugin's strings are en-US's: the language OBS is in must not be
    # one with a file of its own that takes over
    # On macOS and Windows, OBS opens its first-run wizard, a modal dialog, unless it has
    # run before (FirstRun), and another asking for permissions it will never
    # be given, unless it has shown that already (a dialog version, so set it
    # high enough to cover any a later OBS has)
    (config_dir / "user.ini").write_text("[General]\nLanguage=en-US\n" + ("FirstRun=true\n" if IS_MAC or IS_WIN else ""))
    (config_dir / "global.ini").write_text(
        ("[General]\nMacOSPermissionsDialogLastShown=1000\n\n" if IS_MAC else "")
        + "[OBSWebSocket]\n"
        "FirstLoad=false\n"
        "ServerEnabled=true\n"
        f"ServerPort={ws_port}\n"
        "AlertsEnabled=false\n"
        "AuthRequired=false\n"
        f"ServerPassword={ws_password}\n"
        "\n[NDIPlugin]\n"
        "MainOutputEnabled=true\n"
        f"MainOutputName={main_output_name}\n"
        "PreviewOutputEnabled=true\n"
        f"PreviewOutputName={preview_output_name}\n")


class ObsProcess:
    """One OBS, started on a home folder and stoppable and startable again on
    the same one."""

    def __init__(self, binary, home: Path, log_path: Path, ws_port, ws_password, require_clean_exit=False,
                 config_dir=None):
        self.binary = binary
        self.log_path = log_path
        # Where OBS keeps its own log of each start, which is fuller than what
        # it prints
        self.config_dir = config_dir
        self.ws_port = ws_port
        self.ws_password = ws_password
        self.env = dict(os.environ, HOME=str(home))
        if IS_MAC:
            # OBS asks the system for the account's home, which ignores
            # $HOME; Core Foundation honors this
            self.env["CFFIXED_USER_HOME"] = str(home)
        self.proc = None
        self.ws = None
        self.last_returncode = None
        # Whether quitting with a failure status (a crash on quit) is an unclean
        # quit. Off by default: see DISTROAV_REQUIRE_CLEAN_QUIT in the README.
        self.require_clean_exit = require_clean_exit

    def command(self):
        # --multi: without it OBS asks, in a dialog no one answers, whenever
        # any other OBS is running on the machine, the user's own included
        return [self.binary, "--multi", "--disable-updater", "--disable-shutdown-check", "--websocket_port",
                str(self.ws_port), "--websocket_password", self.ws_password]

    def start(self, timeout=None):
        timeout = obs_start_timeout() if timeout is None else timeout
        with open(self.log_path, "ab") as log:
            # Its own process group, so that whatever OBS starts goes when it does
            # A run started in the background has SIGINT ignored, which a child
            # inherits, and which would make OBS ignore the signal that quits it
            if IS_WIN:
                # OBS finds its data folder from where it is run, not from where it is
                self.proc = subprocess.Popen(self.command(), env=self.env, stdout=log, stderr=subprocess.STDOUT,
                                             cwd=Path(self.binary).parent,
                                             creationflags=subprocess.CREATE_NEW_PROCESS_GROUP)
            else:
                self.proc = subprocess.Popen(self.command(), env=self.env, stdout=log, stderr=subprocess.STDOUT,
                                             start_new_session=True,
                                             preexec_fn=lambda: signal.signal(signal.SIGINT, signal.SIG_DFL))
        deadline = time.time() + timeout
        try:
            self.ws = connect_when_ready(f"ws://127.0.0.1:{self.ws_port}", self.ws_password,
                                         timeout=timeout, alive=lambda: self.proc.poll() is None)
        except Exception as e:
            self.stop()
            raise RuntimeError(f"OBS did not come up: {e}; see {self.log_path}") from e

        # The server answers before the frontend has loaded its scene
        # collection, and refuses requests as not ready until it has
        while time.time() < deadline:
            try:
                self.ws.call("GetSceneList")
                break
            except ObsWebSocketError as e:
                if e.status.get("code") != OBS_NOT_READY:
                    raise
                time.sleep(0.2)
        else:
            self.stop()
            raise RuntimeError(f"OBS's frontend never became ready; see {self.log_path}")

        # The plugin makes its outputs from a call it queues when the frontend
        # has finished loading, so they come a moment after OBS is ready
        while time.time() < deadline:
            listed = {o["outputName"] for o in self.ws.call("GetOutputList")["outputs"]}
            if NDI_OUTPUTS <= listed:
                break
            time.sleep(0.1)
        else:
            self.stop()
            raise RuntimeError(f"the plugin's NDI outputs were never made (is DistroAV "
                               f"installed, and does it load?); see {self.log_path}")

        text = self.log_text()
        problem = loaded_plugin_problem(text) or plugin_load_problem(text)
        if problem:
            self.stop()
            raise RuntimeError(f"OBS is not running the plugin under test: {problem}")
        _loaded.update(plugin=plugin_log_version(text), obs=obs_log_version(text))

    def log_text(self) -> str:
        """What OBS has said: what it printed, and its own log of the last
        start, if it keeps one"""
        parts = [self.log_path.read_text(errors="replace")]
        logs = sorted((self.config_dir / "logs").glob("*.txt"), key=lambda p: p.stat().st_mtime) \
            if self.config_dir is not None and (self.config_dir / "logs").is_dir() else []
        if logs:
            parts.append(logs[-1].read_text(errors="replace"))
        return "\n".join(parts)

    def _ask_to_quit(self):
        # SIGINT where OBS closes its main window on it, which is every version
        # since 23.2; SIGTERM is a normal quit only since 32.1
        if IS_WIN:
            subprocess.run(windows_quit_command(self.proc.pid), capture_output=True)
        else:
            try:
                os.killpg(self.proc.pid, signal.SIGINT if IS_MAC else signal.SIGTERM)
            except ProcessLookupError:
                pass

    def stop(self, timeout=30, retry_every=5):
        """Quits OBS the way a user does, and says whether it exited by itself

        On Windows the request to quit is a close message that is sent once, and
        an OBS that has only just started its outputs has been seen to drop it
        and then sit there until it is killed. So it is asked again every
        `retry_every` seconds until `timeout`. Elsewhere it is asked once.
        """
        if self.ws is not None:
            try:
                self.ws.close()
            except Exception:
                pass
            self.ws = None
        # Not the status of an earlier OBS: None is what a kill leaves
        self.last_returncode = None
        if self.proc is None:
            return True
        deadline = time.monotonic() + timeout
        step = retry_every if IS_WIN else timeout
        try:
            while True:
                self._ask_to_quit()
                try:
                    self.proc.wait(max(0.0, min(step, deadline - time.monotonic())))
                    break
                except subprocess.TimeoutExpired:
                    if time.monotonic() >= deadline:
                        raise
            self.last_returncode = self.proc.returncode
            clean = not self.require_clean_exit or self.proc.returncode == 0
            if self.proc.returncode != 0:
                warnings.warn(f"OBS exited with status {self.proc.returncode} when told to quit "
                              f"(a negative one is the signal that killed it); see {self.log_path}")
        except subprocess.TimeoutExpired:
            clean = False
            if IS_WIN:
                subprocess.run(windows_quit_command(self.proc.pid, force=True), capture_output=True)
            else:
                os.killpg(self.proc.pid, signal.SIGKILL)
            self.proc.wait(10)
        self.proc = None
        return clean


class World:
    """What a test is given: OBS, driven over obs-websocket"""

    def __init__(self, obs: ObsProcess, config_dir: Path, scratch: Path, main_output_name: str,
                 preview_output_name: str):
        self._obs = obs
        self.main_output_name = main_output_name
        self.preview_output_name = preview_output_name
        self.config_dir = config_dir
        self.scratch = scratch
        self._scenes = []
        self._inputs = []

    @property
    def ws(self) -> Client:
        if self._obs.ws is None:
            raise RuntimeError("OBS is not running: an earlier restart of it failed, and that is the failure "
                               "to look at")
        return self._obs.ws

    @property
    def log_path(self) -> Path:
        return self._obs.log_path

    def restart_obs(self, **plugin_config):
        """Quit OBS and start it again on the same profile, with the values of
        `plugin_config` put in the plugin's settings in between"""
        clean = self._obs.stop()
        if plugin_config:
            self._write_plugin_config(plugin_config)
        # Start again whatever the quit was like, so that one bad quit is one
        # failure and not the end of every test after it
        self._obs.start()
        assert clean, (f"OBS did not quit cleanly (exit status {self._obs.last_returncode}; None means "
                       "it had to be killed)")

    def _write_plugin_config(self, values):
        path = self.config_dir / "user.ini"
        lines = [line for line in path.read_text(encoding="utf-8-sig").splitlines()
                 if line.split("=", 1)[0] not in values]
        at = lines.index("[NDIPlugin]") + 1
        lines[at:at] = [f"{key}={value}" for key, value in values.items()]
        path.write_text("\n".join(lines) + "\n", encoding="utf-8")

    def plugin_config(self, key: str):
        """The value of `key` in the plugin's section of OBS's settings as it is
        on disk now, or None if it is not there. The plugin keeps them in
        user.ini from OBS 31; global.ini is where they were, and where the
        fixture writes them first."""
        parser = configparser.RawConfigParser(strict=False)
        parser.optionxform = str  # OBS's keys are case-sensitive
        for name in ("user.ini", "global.ini"):
            try:
                parser.read(self.config_dir / name, encoding="utf-8-sig")
            except (OSError, configparser.Error):
                continue
            value = parser.get("NDIPlugin", key, fallback=None)
            if value is not None:
                return value
        return None

    def wait_for_plugin_config(self, key: str, value: str, timeout=10):
        """Wait until the plugin has saved `key` as `value`. The plugin saves
        when its output reports that it started or stopped, which can be after
        the websocket request for it has returned: quitting OBS before then
        loses the change."""
        try:
            self.wait_for(lambda: self.plugin_config(key) == value, timeout=timeout, interval=0.1)
        except AssertionError:
            raise AssertionError(f"the plugin has not saved {key}={value} in {timeout}s "
                                 f"(global.ini has {self.plugin_config(key)!r})") from None

    def wait_for(self, predicate, timeout=5, interval=0.1):
        """Poll until predicate() is true. One that raises counts as not yet,
        but the last such exception is re-raised at the deadline, so a bug in
        the predicate surfaces instead of a bare timeout."""
        deadline = time.time() + timeout
        last_exc = None
        while time.time() < deadline:
            try:
                if predicate():
                    return
            except Exception as e:
                last_exc = e
            time.sleep(interval)
        if last_exc is not None:
            raise last_exc
        raise AssertionError("condition never became true")

    def new_client(self, event_subscriptions=0) -> Client:
        """A connection of its own, for what the shared one cannot be used for
        (events). The caller closes it."""
        return Client(f"ws://127.0.0.1:{self._obs.ws_port}", password=self._obs.ws_password,
                      event_subscriptions=event_subscriptions)

    def add_ndi_source(self, scene: str, ndi_name: str, **settings) -> str:
        """An ndi_source of that NDI name (`HOST (name)`) in `scene`, which is
        made the program scene, so that the source is active and connects"""
        name = f"it-source-{uuid.uuid4().hex[:8]}"
        self.ws.call("CreateInput", {"sceneName": scene, "inputName": name, "inputKind": "ndi_source",
                                     "inputSettings": {"ndi_source_name": ndi_name, **settings}})
        self._inputs.append(name)
        self.ws.call("SetCurrentProgramScene", {"sceneName": scene})
        return name

    def add_color_source(self, scene: str, colour: int) -> str:
        """A colour source over `scene`'s canvas; `colour` is OBS's 0xAABBGGRR"""
        name = f"it-color-{uuid.uuid4().hex[:8]}"
        self.ws.call("CreateInput", {"sceneName": scene, "inputName": name, "inputKind": "color_source_v3",
                                     "inputSettings": {"color": colour, "width": 1280, "height": 720}})
        self._inputs.append(name)
        return name

    def add_filter(self, source: str, kind: str, **settings) -> str:
        """A filter of `kind` on the source (or scene); its name. OBS removes it
        with the source."""
        name = f"it-filter-{uuid.uuid4().hex[:8]}"
        self.ws.call("CreateSourceFilter", {"sourceName": source, "filterName": name, "filterKind": kind,
                                            "filterSettings": settings})
        return name

    def source_screenshot(self, source: str) -> Image.Image:
        """What OBS has of the source now, at the source's own size"""
        data = self.ws.call("GetSourceScreenshot", {"sourceName": source, "imageFormat": "png"})["imageData"]
        return Image.open(BytesIO(base64.b64decode(data.split(",", 1)[1]))).convert("RGB")

    def source_color(self, source: str):
        """(r, g, b) averaged over the source's picture"""
        return tuple(round(v) for v in ImageStat.Stat(self.source_screenshot(source)).mean)

    def wait_for_color(self, source: str, predicate, timeout=15):
        self.wait_for(lambda: predicate(self.source_color(source)), timeout=timeout, interval=0.25)

    def _meter_peaks(self, source: str, seconds: float):
        """Each peak (linear, 1.0 full scale) OBS meters on the input over
        `seconds`"""
        client = self.new_client(EVENT_INPUT_VOLUME_METERS)
        try:
            deadline = time.time() + seconds
            while time.time() < deadline:
                try:
                    data = client.wait_event("InputVolumeMeters", timeout=max(deadline - time.time(), 0.01))
                except TimeoutError:
                    return
                for item in data.get("inputs", []):
                    if item.get("inputName") == source:
                        yield max((ch[1] for ch in item.get("inputLevelsMul", [])), default=0.0)
        finally:
            client.close()

    def audio_peak(self, source: str, seconds: float = 2) -> float:
        """The loudest peak OBS metered on the input in `seconds`. No reading
        at all is an error, not silence: a meter that never reports would make
        any test of quiet pass."""
        peaks = list(self._meter_peaks(source, seconds))
        assert peaks, f"OBS metered no audio level for {source} in {seconds}s"
        return max(peaks)

    def wait_for_audio(self, source: str, timeout=15, threshold=0.01) -> float:
        """The first peak above `threshold` that OBS meters on the input"""
        for peak in self._meter_peaks(source, timeout):
            if peak > threshold:
                return peak
        raise AssertionError(f"no audio above {threshold} on {source} within {timeout}s")

    def create_scene(self) -> str:
        name = f"it-scene-{uuid.uuid4().hex[:8]}"
        self.ws.call("CreateScene", {"sceneName": name})
        self._scenes.append(name)
        return name

    def cleanup_scenes(self):
        if self._obs.ws is None:
            self._inputs.clear()
            self._scenes.clear()
            return
        for name in self._inputs:
            try:
                self.ws.call("RemoveInput", {"inputName": name})
            except ObsWebSocketError:
                pass
        self._inputs.clear()
        for name in self._scenes:
            try:
                self.ws.call("RemoveScene", {"sceneName": name})
            except ObsWebSocketError:
                pass
        self._scenes.clear()


@pytest.fixture(scope="session")
def obs_world(tmp_path_factory, request):
    if platform.system() == "Linux" and not os.environ.get("DISPLAY"):
        pytest.exit("OBS needs a display: set DISPLAY (xvfb-run works).", returncode=4)
    binary = os.environ.get("DISTROAV_OBS_BINARY")
    if not binary and IS_WIN:
        # The latest OBS release, which the suite downloads and keeps for itself
        try:
            binary = str(provision())
        except ProvisionError as e:
            pytest.exit(str(e), returncode=4)
    binary = binary or (newest_mac_obs() if IS_MAC else shutil.which("obs"))
    if not binary:
        pytest.exit("No OBS found: set DISTROAV_OBS_BINARY.", returncode=4)
    if use_installed_plugin():
        # Windows and Linux: OBS loads it from where it is installed
        plugin = installed_plugin_bundle(
            Path.home() / "Library" / "Application Support" / "obs-studio" / "plugins",
            Path("/Library/Application Support/obs-studio/plugins")) if IS_MAC else None
    else:
        plugin = find_plugin_bundle() if IS_MAC else find_plugin_dir()
        if IS_WIN and not os.environ.get("DISTROAV_SKIP_PREFLIGHT"):
            # Windows says only that a module was not found, if any it needs is
            # not, so look before OBS is started
            try:
                problems = preflight(plugin / PLUGIN_LIB, Path(binary).resolve().parent)
            except PluginBuildError as e:
                problems = [str(e)]
            if problems:
                pytest.exit(f"The plugin in {plugin} cannot load into the OBS at {binary}:\n  - "
                            + "\n  - ".join(problems) + "\nSet DISTROAV_SKIP_PREFLIGHT=1 to try it anyway.",
                            returncode=4)

    # Windows: the OBS install is the home, since that is where a portable
    # one keeps its profile; it is one for testing, and is left in place. One
    # run at a time in it: a second finds the first's OBS, and stops there
    if IS_WIN:
        _loaded["foreign"] = foreign_plugins(Path(binary).resolve().parents[2])
    home = portable_home(Path(binary)) if IS_WIN else Path(tempfile.mkdtemp(prefix="distroav-it-home-"))
    config_dir = obs_config_root(home)
    ws_port = free_port()
    ws_password = STRAY_MARKER + uuid.uuid4().hex[:8]
    main_output_name = f"distroav-it-{uuid.uuid4().hex[:6]}-main"
    preview_output_name = f"distroav-it-{uuid.uuid4().hex[:6]}-preview"
    write_obs_config(config_dir, ws_port, ws_password, main_output_name, preview_output_name)
    if use_installed_plugin():
        if plugin is not None:
            install_plugin_bundle(config_dir, plugin)
        elif IS_WIN and not (home / "obs-plugins" / "64bit" / PLUGIN_LIB).is_file():
            found = installed_windows_plugin(
                Path(os.environ.get("PROGRAMDATA", r"C:\ProgramData")) / "obs-studio" / "plugins")
            if found is None:
                pytest.exit("DistroAV is not installed: not in the OBS folder, nor in "
                            "%ProgramData%\\obs-studio\\plugins.", returncode=4)
            stage = Path(tempfile.mkdtemp(prefix="distroav-it-installed-"))
            (stage / "distroav").mkdir()
            shutil.copy2(found[0], stage / PLUGIN_LIB)
            shutil.copytree(found[1], stage / "distroav" / "locale")
            install_plugin_windows(home, stage)
            shutil.rmtree(stage, ignore_errors=True)
    elif IS_WIN:
        try:
            install_plugin_windows(home, plugin)
        except PluginBuildError as e:
            pytest.exit(str(e), returncode=4)
    else:
        (install_plugin_bundle if IS_MAC else install_plugin)(config_dir, plugin)
    install_ui_driver(config_dir, home)

    scratch = tmp_path_factory.mktemp("world")
    obs = ObsProcess(binary, home, scratch / "obs.log", ws_port, ws_password,
                     require_clean_exit=bool(os.environ.get("DISTROAV_REQUIRE_CLEAN_QUIT")), config_dir=config_dir)

    world = World(obs, config_dir, scratch, main_output_name, preview_output_name)
    try:
        obs.start()
        yield world
    finally:
        clean = obs.stop()
        if os.environ.get("DISTROAV_KEEP_HOME"):
            print(f"\nOBS home kept at {home}, log at {obs.log_path}", file=sys.stderr)
        elif not IS_WIN:
            shutil.rmtree(home, ignore_errors=True)
        assert clean, "OBS had to be killed at the end of the session"


@pytest.fixture
def output_on(obs_world):
    """For a test that stops the main output: puts it back after, and fails
    if it will not come back, rather than leave it off for the tests after"""
    yield
    obs_world.ws.call("StartOutput", {"outputName": "NDI Main Output"}) if not obs_world.ws.call(
        "GetOutputStatus", {"outputName": "NDI Main Output"})["outputActive"] else None
    obs_world.wait_for(
        lambda: obs_world.ws.call("GetOutputStatus", {"outputName": "NDI Main Output"})["outputActive"],
        timeout=15)


@pytest.fixture(autouse=True)
def _cleanup_scenes_between_tests(request):
    yield
    if "obs_world" in request.fixturenames:
        request.getfixturevalue("obs_world").cleanup_scenes()
