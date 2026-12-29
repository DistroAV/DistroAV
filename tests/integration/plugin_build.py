# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>
"""Which build of the plugin a run tests, and whether that build can be trusted
to be the one the run says it is: the right configuration, built from the
sources as they are now, able to load into the OBS it is given, and the very
file that was copied in. A regression test that runs a stale, or Debug, or
half-installed plugin reports on something other than the change.

None of this starts OBS or needs pytest: a problem is a PluginBuildError, which
the fixtures turn into a stop with one clear message.
"""

import hashlib
import os
import platform
import re
import shutil
import struct
import subprocess
import time
from pathlib import Path
from typing import List, Optional

# Never picked unless asked for by name: it imports debug runtimes that only a
# machine with Visual Studio has, and the Qt that OBS ships is not the debug one
REJECTED_CONFIGS = ("Debug",)
PREFERRED_CONFIGS = ("RelWithDebInfo", "Release", "MinSizeRel")

# What a build is made from, relative to the checkout. A file in any of these
# that is newer than the plugin means it was built from something else
SOURCE_PATHS = ("src", "data/locale", "CMakeLists.txt", "buildspec.json")

# File systems keep time to the second, or two; a build and a checkout in the
# same moment are not stale
STALE_TOLERANCE = 2.0

REBUILD_COMMAND = {
    "Windows": "cmake --build build_x64 --config RelWithDebInfo",
    "Darwin": "cmake --build build_macos --config RelWithDebInfo",
}.get(platform.system(), "cmake --build build_x86_64")

# The runtimes only a Debug build imports: MSVC's and the UCRT's, and Qt's
DEBUG_RUNTIME = re.compile(r"^(msvcp\d+(_\d+)?d|vcruntime\d+(_\d+)?d|concrt\d+d|vcomp\d+d|ucrtbased|qt\d\w*d)\.dll$")


class PluginBuildError(Exception):
    """The plugin under test is not one a run should go on with"""


def _artifact_time(artifact: Path) -> float:
    """When it was built: a bundle is a folder, so the newest file in it"""
    if artifact.is_dir():
        return max((f.stat().st_mtime for f in artifact.rglob("*") if f.is_file()), default=artifact.stat().st_mtime)
    return artifact.stat().st_mtime


def find_builds(repo_root: Path, name: str, need_locale: bool) -> List[Path]:
    """Each `name` (distroav.dll, distroav.so, or the distroav.plugin folder)
    a build of this checkout left in build_*/rundir/<config>, with the locale
    folder beside it that the plugin needs, where it does"""
    found = []
    for artifact in repo_root.glob(f"build_*/rundir/*/{name}"):
        if need_locale and not (artifact.parent / "distroav" / "locale").is_dir():
            continue
        found.append(artifact)
    return found


def choose_build(artifacts: List[Path], name: str) -> Path:
    """The build to test of those a checkout has: RelWithDebInfo before Release
    before any other, the newest of a kind first, and never a Debug one"""
    usable = [a for a in artifacts if a.parent.name not in REJECTED_CONFIGS]
    if not usable:
        if artifacts:
            raise PluginBuildError(
                f"Only a Debug build of the plugin was found ({artifacts[0].parent}), and a Debug build does not load "
                f"into a release OBS. Build a release one with `{REBUILD_COMMAND}`, or set DISTROAV_PLUGIN_DIR "
                "(DISTROAV_PLUGIN_BUNDLE on macOS) to a folder you mean to test.")
        raise PluginBuildError(
            f"No built plugin ({name}) found in a build_*/rundir/<config> folder of this checkout. Build it first "
            f"with `{REBUILD_COMMAND}` (see the README), or set DISTROAV_PLUGIN_DIR "
            "(DISTROAV_PLUGIN_BUNDLE on macOS) to one.")

    def rank(artifact: Path):
        config = artifact.parent.name
        order = PREFERRED_CONFIGS.index(config) if config in PREFERRED_CONFIGS else len(PREFERRED_CONFIGS)
        return order, -_artifact_time(artifact)

    return min(usable, key=rank)


def in_checkout(artifact: Path, repo_root: Path) -> bool:
    """Whether a build is one this checkout made, rather than a build or a
    release from elsewhere that was given by name to compare with"""
    try:
        relative = artifact.resolve().relative_to(repo_root.resolve())
    except ValueError:
        return False
    return relative.parts[0].startswith("build_")


def newest_source(repo_root: Path):
    """(when, path) of the most recently changed file the plugin is built from"""
    newest = (0.0, None)
    for relative in SOURCE_PATHS:
        base = repo_root / relative
        if base.is_file():
            files = [base]
        elif base.is_dir():
            files = (f for f in base.rglob("*") if f.is_file())
        else:
            continue
        for f in files:
            # an editor's own file is not a source
            if f.name.startswith(".") or f.name.endswith("~"):
                continue
            modified = f.stat().st_mtime
            if modified > newest[0]:
                newest = (modified, f)
    return newest


def stale_reason(artifact: Path, repo_root: Path) -> Optional[str]:
    """Why the build is older than the sources in this checkout, or None if it
    is not (or is not from this checkout, and so has no sources here)"""
    if not in_checkout(artifact, repo_root):
        return None
    when, source = newest_source(repo_root)
    built = _artifact_time(artifact)
    if source is None or when <= built + STALE_TOLERANCE:
        return None
    shown = source.relative_to(repo_root).as_posix()
    return (f"The plugin build is stale: {shown} was changed {when - built:.0f}s after {artifact} was built. "
            f"Rebuild it with `{REBUILD_COMMAND}`, or set DISTROAV_ALLOW_STALE=1 to test it as it is.")


def pe_imports(path: Path) -> List[str]:
    """The DLLs a Windows DLL imports at load time, as it names them"""
    data = Path(path).read_bytes()
    try:
        if data[:2] != b"MZ":
            raise ValueError("no MZ header")
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        if data[pe:pe + 4] != b"PE\0\0":
            raise ValueError("no PE signature")
        sections_count, = struct.unpack_from("<H", data, pe + 6)
        optional_size, = struct.unpack_from("<H", data, pe + 20)
        optional = pe + 24
        magic, = struct.unpack_from("<H", data, optional)
        directories = optional + (96 if magic == 0x10B else 112)
        import_rva, _ = struct.unpack_from("<II", data, directories + 8)
        if import_rva == 0:
            return []
        sections = []
        table = optional + optional_size
        for i in range(sections_count):
            size, rva, raw_size, raw_pointer = struct.unpack_from("<IIII", data, table + 40 * i + 8)
            sections.append((rva, max(size, raw_size), raw_pointer))

        def offset(rva):
            for start, length, pointer in sections:
                if start <= rva < start + length:
                    return rva - start + pointer
            raise ValueError(f"RVA {rva:#x} is in no section")

        names = []
        descriptor = offset(import_rva)
        while True:
            name_rva, = struct.unpack_from("<I", data, descriptor + 12)
            if name_rva == 0:
                return names
            start = offset(name_rva)
            names.append(data[start:data.index(b"\0", start)].decode("ascii"))
            descriptor += 20
    except (struct.error, ValueError, IndexError) as e:
        raise PluginBuildError(f"{path} is not a DLL whose imports can be read ({e})") from e


def debug_runtime_imports(imports: List[str]) -> List[str]:
    return [name for name in imports if DEBUG_RUNTIME.match(name.lower())]


def preflight(dll: Path, obs_bin_dir: Path) -> List[str]:
    """What stops the DLL loading into the OBS in `obs_bin_dir` (bin/64bit),
    found without starting it. Windows says only 'the specified module could
    not be found' (126) of any of these, and not which."""
    imports = pe_imports(dll)
    problems = []
    debug = debug_runtime_imports(imports)
    if debug:
        problems.append("it is a Debug build: it imports " + ", ".join(debug) + ", which a release OBS and a "
                        f"machine without Visual Studio do not have. Build a release one with `{REBUILD_COMMAND}`.")
    missing = [name for name in imports
               if name not in debug and name.lower().startswith(("qt", "obs")) and not (obs_bin_dir / name).is_file()]
    if missing:
        problems.append(f"it imports {', '.join(missing)}, which is not in {obs_bin_dir}: is this the OBS it was "
                        "built for (the same Qt)?")
    return problems


def foreign_plugins(obs_home: Path) -> List[str]:
    """The plugins other than ours in an OBS folder's own plugin folder, which
    load into the run and may change what it tests (a PTZ plugin that claims
    the same sources, say). Only where it can be told: from OBS 33 its own
    plugins are in `core`, so everything in `obs-plugins` is an addition; in
    earlier ones they are mixed in with it, and nothing is said."""
    if not (obs_home / "core").is_dir():
        return []
    folder = obs_home / "obs-plugins" / "64bit"
    if not folder.is_dir():
        return []
    return sorted(p.name for p in folder.glob("*.dll") if not p.name.lower().startswith("distroav"))


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def copy_replace(source: Path, target: Path):
    """Copy to a name beside the target and swap it in, so that OBS is never
    given half a file; a target held open by a running OBS is said so"""
    temporary = target.with_name(target.name + ".new")
    try:
        shutil.copy2(source, temporary)
        os.replace(temporary, target)
    except PermissionError as e:
        temporary.unlink(missing_ok=True)
        raise PluginBuildError(f"{target} cannot be replaced: is an OBS still running from it? ({e})") from e


def verify_installed(source: Path, target: Path):
    """The installed file is the built one, byte for byte"""
    if sha256(source) != sha256(target):
        raise PluginBuildError(f"{target} is not the file that was built ({source}) after it was copied")


def git_state(repo_root: Path) -> str:
    """The commit this checkout is on, marked if what the plugin is built from
    has changes that are not committed"""
    def git(*args):
        return subprocess.run(["git", "-C", str(repo_root), *args], capture_output=True, text=True, timeout=15,
                              check=True).stdout.strip()

    try:
        commit = git("rev-parse", "--short", "HEAD")
        changed = git("status", "--porcelain", "--untracked-files=no", "--", *SOURCE_PATHS)
    except (OSError, subprocess.SubprocessError):
        return "unknown"
    return commit + (" (with uncommitted changes to the sources)" if changed else "")


def describe_build(artifact: Path, repo_root: Path) -> List[str]:
    """What a run says it tested: which file, how it was made, and from what"""
    lines = [f"distroav plugin under test: {artifact}"]
    target = artifact if artifact.is_file() else next((f for f in artifact.rglob("*") if f.is_file()), None)
    if target is not None:
        lines.append(f"  sha256: {sha256(target)}")
    lines.append(f"  built: {time.strftime('%Y-%m-%d %H:%M:%S', time.localtime(_artifact_time(artifact)))}, "
                 f"configuration {artifact.parent.name}")
    if in_checkout(artifact, repo_root):
        lines.append(f"  sources: {git_state(repo_root)}")
    else:
        lines.append("  sources: not from this checkout")
    return lines


# What OBS writes to its log about a plugin that did not load
_NOT_LOADED = re.compile(r"Module '[^']*distroav[^']*' not loaded", re.I)
_PLUGIN_VERSION = re.compile(r"\[distroav\][^\n]*plugin loaded[^\n]*\(version ([^)\n]+)\)", re.I)
_OBS_VERSION = re.compile(r"^[\d:.]+:\s+OBS (\S+) \(", re.M)


def plugin_load_problem(log_text: str) -> Optional[str]:
    """The line of OBS's log that says our plugin was not loaded (skipped for
    another of its name, a library it needs not found, or refused), or None"""
    for line in log_text.splitlines():
        if "distroav" not in line.lower():
            continue
        if re.search(r"LoadLibrary failed for|Failed to load module file|Skipping plugin", line, re.I) \
                or _NOT_LOADED.search(line):
            return line.strip()
    return None


def plugin_log_version(log_text: str) -> Optional[str]:
    """The version the plugin says it is, in OBS's log"""
    found = _PLUGIN_VERSION.findall(log_text)
    return found[-1].strip() if found else None


def obs_log_version(log_text: str) -> Optional[str]:
    found = _OBS_VERSION.findall(log_text)
    return found[-1] if found else None
