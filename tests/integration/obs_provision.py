# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>
"""The OBS the suite runs the plugin in, on Windows: the latest release of OBS
Studio on GitHub, in its portable zip, unpacked into a folder of the suite's
own. Nothing in the repository names a version, so there is none to keep up to
date: the newest release is what a regression is looked for in, and
DISTROAV_OBS_VERSION names another when one is wanted (to bisect a change in
OBS itself, say).

The download is checked against the SHA-256 GitHub states for the file, and is
unpacked beside where it will be kept and renamed into place, so that a
download that was cut short is never taken for an OBS. With no network the
newest OBS already unpacked is used, and the run says so.

No OBS is found this way on macOS or Linux, where OBS is not a zip.
"""

import hashlib
import json
import os
import platform
import shutil
import sys
import urllib.error
import urllib.request
import zipfile
from pathlib import Path
from typing import Callable, Optional

RELEASES = "https://api.github.com/repos/obsproject/obs-studio/releases"
OBS_BINARY = Path("bin") / "64bit" / "obs64.exe"


class ProvisionError(Exception):
    """No OBS can be had for the run"""


def cache_root() -> Path:
    """Where downloaded OBSes are kept: not in the repository, so that a clean
    of it keeps them, and not where the user's own OBS is. Not under
    %LOCALAPPDATA%, either: Python from the Microsoft Store quietly puts what
    it writes there in a folder private to itself, which OBS then cannot find."""
    given = os.environ.get("DISTROAV_IT_CACHE")
    return Path(given) if given else Path.home() / ".distroav-it"


def _get_json(url: str, timeout: float):
    headers = {"Accept": "application/vnd.github+json", "User-Agent": "distroav-integration-tests"}
    token = os.environ.get("GITHUB_TOKEN")
    if token:
        headers["Authorization"] = f"Bearer {token}"
    with urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=timeout) as response:
        return json.load(response)


def fetch_release(tag: Optional[str] = None, timeout: float = 30, get_json: Callable = _get_json) -> dict:
    """The release of that tag, or the latest one"""
    return get_json(f"{RELEASES}/tags/{tag}" if tag else f"{RELEASES}/latest", timeout)


def pick_asset(release: dict, machine: Optional[str] = None) -> dict:
    """The portable zip of the release for this machine: not its installer or
    its debug symbols, which have names of their own"""
    machine = (machine or platform.machine()).lower()
    arch = "arm64" if machine in ("arm64", "aarch64") else "x64"
    wanted = f"OBS-Studio-{release['tag_name']}-Windows-{arch}.zip"
    for asset in release.get("assets", []):
        if asset["name"] == wanted:
            digest = asset.get("digest") or ""
            if not digest.startswith("sha256:"):
                raise ProvisionError(f"GitHub states no SHA-256 for {wanted}, so the download cannot be checked.")
            return {"name": wanted, "size": asset["size"], "sha256": digest.split(":", 1)[1].lower(),
                    "url": asset["browser_download_url"]}
    raise ProvisionError(f"Release {release['tag_name']} of OBS Studio has no {wanted}.")


def unpacked(cache: Path):
    """(tag, folder) of each OBS already unpacked in the cache, newest first"""
    found = []
    for folder in cache.glob("obs-*"):
        if (folder / OBS_BINARY).is_file():
            tag = folder.name.removeprefix("obs-")
            found.append((tuple(int(p) if p.isdigit() else 0 for p in tag.replace("-", ".").split(".")), tag, folder))
    return [(tag, folder) for _, tag, folder in sorted(found, reverse=True)]


def sha256_of(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def download(url: str, target: Path, size: int, say: Callable[[str], None], timeout: float = 60):
    """Fetch `url` into `target`, saying how far it has got"""
    request = urllib.request.Request(url, headers={"User-Agent": "distroav-integration-tests"})
    done = 0
    shown = -1
    with urllib.request.urlopen(request, timeout=timeout) as response, open(target, "wb") as out:
        while True:
            chunk = response.read(1 << 20)
            if not chunk:
                break
            out.write(chunk)
            done += len(chunk)
            percent = done * 100 // size if size else 0
            if percent // 10 != shown:
                shown = percent // 10
                say(f"  downloaded {done >> 20} of {size >> 20} MiB")


def extract(archive: Path, target: Path):
    """Unpack into `target`, refusing a member that would land outside it"""
    root = target.resolve()
    with zipfile.ZipFile(archive) as z:
        for member in z.namelist():
            if not (root / member).resolve().is_relative_to(root):
                raise ProvisionError(f"{archive.name} holds {member!r}, which is outside the folder it is unpacked to.")
        z.extractall(target)


def provision(cache: Optional[Path] = None, version: Optional[str] = None, say: Callable[[str], None] = None,
              get_json: Callable = _get_json, fetch: Callable = download) -> Path:
    """The obs64.exe of the latest OBS release (or of DISTROAV_OBS_VERSION),
    downloaded and unpacked if it is not already"""
    if not platform.system() == "Windows":
        raise ProvisionError("OBS is downloaded only for Windows: set DISTROAV_OBS_BINARY.")
    say = say or (lambda message: print(message, file=sys.stderr, flush=True))
    cache = cache or cache_root()
    version = version or os.environ.get("DISTROAV_OBS_VERSION") or None
    try:
        release = fetch_release(version, get_json=get_json)
    except (urllib.error.URLError, OSError, ValueError) as e:
        # A named version that GitHub does not know is an error, not a reason to use another
        if isinstance(e, urllib.error.HTTPError) and e.code == 404:
            raise ProvisionError(f"OBS Studio has no release {version!r} on GitHub.") from e
        have = unpacked(cache)
        if version:
            have = [(tag, folder) for tag, folder in have if tag == version]
        if not have:
            raise ProvisionError(f"Cannot ask GitHub for the OBS release ({e}), and none is unpacked in {cache}. "
                                 "Set DISTROAV_OBS_BINARY to an OBS to use.") from e
        say(f"WARNING: cannot ask GitHub for the latest OBS ({e}); using OBS {have[0][0]} from {cache}")
        return have[0][1] / OBS_BINARY

    asset = pick_asset(release)
    folder = cache / f"obs-{release['tag_name']}"
    if (folder / OBS_BINARY).is_file():
        return folder / OBS_BINARY

    downloads = cache / "downloads"
    downloads.mkdir(parents=True, exist_ok=True)
    part = downloads / (asset["name"] + ".part")
    say(f"Downloading OBS Studio {release['tag_name']}: {asset['name']} ({asset['size'] >> 20} MiB) from GitHub")
    try:
        fetch(asset["url"], part, asset["size"], say)
        actual = sha256_of(part)
        if actual != asset["sha256"]:
            raise ProvisionError(f"{asset['name']} does not match the SHA-256 GitHub states for it "
                                 f"(got {actual}, expected {asset['sha256']}); it was not used.")
        staging = cache / f"obs-{release['tag_name']}.partial"
        shutil.rmtree(staging, ignore_errors=True)
        say(f"Unpacking into {folder}")
        extract(part, staging)
        if not (staging / OBS_BINARY).is_file():
            raise ProvisionError(f"{asset['name']} holds no {OBS_BINARY.as_posix()}.")
        os.replace(staging, folder)
        say("NOTE: this OBS has not run before, so Windows may ask whether to allow it through the firewall "
            "when it starts: answer it, or the run will time out waiting for OBS.")
    except (urllib.error.URLError, OSError, zipfile.BadZipFile) as e:
        raise ProvisionError(f"Could not get OBS {release['tag_name']}: {e}") from e
    finally:
        part.unlink(missing_ok=True)
        shutil.rmtree(cache / f"obs-{release['tag_name']}.partial", ignore_errors=True)
    return folder / OBS_BINARY
