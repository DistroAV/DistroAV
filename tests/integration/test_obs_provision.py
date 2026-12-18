# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>
"""Covers how the suite gets the OBS it runs, with no network and no OBS: the
release it picks, that what it downloads is checked, and that a download that
failed is never taken for an OBS.
"""

import hashlib
import io
import urllib.error
import zipfile

import obs_provision
import pytest
from obs_provision import OBS_BINARY, ProvisionError, extract, pick_asset, provision, unpacked

TAG = "33.0.3"


def make_zip(path, members=None):
    members = members if members is not None else {"bin/64bit/obs64.exe": b"obs", "data/x.txt": b"x"}
    with zipfile.ZipFile(path, "w") as z:
        for name, data in members.items():
            z.writestr(name, data)
    return path


def release(tag=TAG, digest="sha256:" + "0" * 64):
    names = [f"OBS-Studio-{tag}-Windows-x64.zip", f"OBS-Studio-{tag}-Windows-arm64.zip",
             f"OBS-Studio-{tag}-Windows-x64-Installer.exe", f"OBS-Studio-{tag}-Windows-x64-PDBs.zip"]
    return {"tag_name": tag,
            "assets": [{"name": n, "size": 10, "digest": digest, "browser_download_url": f"https://x/{n}"}
                       for n in names]}


@pytest.fixture(autouse=True)
def on_windows(monkeypatch):
    monkeypatch.setattr(obs_provision.platform, "system", lambda: "Windows")
    monkeypatch.delenv("DISTROAV_OBS_VERSION", raising=False)


def serving(tmp_path, tag=TAG, members=None, digest=None):
    """get_json and fetch, in place of GitHub's: the release names the zip of
    `members`, with its true digest unless one is given"""
    archive = make_zip(tmp_path / "served.zip", members)
    true = hashlib.sha256(archive.read_bytes()).hexdigest()
    calls = []

    def get_json(url, timeout):
        calls.append(url)
        return release(tag, digest or f"sha256:{true}")

    def fetch(url, target, size, say):
        calls.append(url)
        target.write_bytes(archive.read_bytes())

    return get_json, fetch, calls


def test_the_portable_zip_is_the_asset_not_the_installer_or_the_symbols():
    assert pick_asset(release(), "AMD64")["name"] == "OBS-Studio-33.0.3-Windows-x64.zip"
    assert pick_asset(release(), "ARM64")["name"] == "OBS-Studio-33.0.3-Windows-arm64.zip"


def test_the_digest_github_states_is_the_one_the_download_is_checked_against():
    assert pick_asset(release(digest="sha256:ABCD"), "AMD64")["sha256"] == "abcd"


def test_a_release_with_no_stated_digest_is_not_downloaded_unchecked():
    with pytest.raises(ProvisionError, match="no SHA-256"):
        pick_asset(release(digest=""), "AMD64")


def test_a_release_without_the_zip_is_said_to_be_without_it():
    with pytest.raises(ProvisionError, match="has no OBS-Studio-1.0-Windows-x64.zip"):
        pick_asset({"tag_name": "1.0", "assets": []}, "AMD64")


def test_the_latest_release_is_downloaded_unpacked_and_its_binary_returned(tmp_path):
    get_json, fetch, calls = serving(tmp_path)
    cache = tmp_path / "cache"

    binary = provision(cache, say=lambda m: None, get_json=get_json, fetch=fetch)

    assert binary == cache / f"obs-{TAG}" / OBS_BINARY
    assert binary.read_bytes() == b"obs"
    assert calls[0].endswith("/releases/latest")
    assert not list((cache / "downloads").glob("*"))  # nothing half-downloaded is kept
    assert not list(cache.glob("*.partial"))


def test_an_obs_already_unpacked_is_not_downloaded_again(tmp_path):
    get_json, fetch, calls = serving(tmp_path)
    cache = tmp_path / "cache"
    provision(cache, say=lambda m: None, get_json=get_json, fetch=fetch)
    calls.clear()

    provision(cache, say=lambda m: None, get_json=get_json, fetch=fetch)

    assert calls == [f"{obs_provision.RELEASES}/latest"]  # asked what is latest, and nothing else


def test_a_named_version_is_asked_for_by_its_tag(tmp_path, monkeypatch):
    monkeypatch.setenv("DISTROAV_OBS_VERSION", "32.2.2")
    get_json, fetch, calls = serving(tmp_path, tag="32.2.2")

    binary = provision(tmp_path / "cache", say=lambda m: None, get_json=get_json, fetch=fetch)

    assert calls[0].endswith("/releases/tags/32.2.2")
    assert binary.parent.parent.parent.name == "obs-32.2.2"


def test_a_download_that_does_not_match_its_digest_is_refused_and_leaves_nothing(tmp_path):
    get_json, fetch, _ = serving(tmp_path, digest="sha256:" + "f" * 64)
    cache = tmp_path / "cache"

    with pytest.raises(ProvisionError, match="does not match the SHA-256"):
        provision(cache, say=lambda m: None, get_json=get_json, fetch=fetch)

    assert not list(cache.glob("obs-*"))
    assert not list((cache / "downloads").glob("*"))


def test_a_zip_without_an_obs_in_it_is_refused_and_leaves_nothing(tmp_path):
    get_json, fetch, _ = serving(tmp_path, members={"readme.txt": b"x"})
    cache = tmp_path / "cache"

    with pytest.raises(ProvisionError, match="holds no bin/64bit/obs64.exe"):
        provision(cache, say=lambda m: None, get_json=get_json, fetch=fetch)

    assert not list(cache.glob("obs-*"))


def test_a_download_that_fails_half_way_leaves_nothing(tmp_path):
    get_json, _, _ = serving(tmp_path)
    cache = tmp_path / "cache"

    def fetch(url, target, size, say):
        target.write_bytes(b"half")
        raise urllib.error.URLError("connection reset")

    with pytest.raises(ProvisionError, match="Could not get OBS"):
        provision(cache, say=lambda m: None, get_json=get_json, fetch=fetch)

    assert not list(cache.glob("obs-*"))
    assert not list((cache / "downloads").glob("*"))


def test_a_zip_that_would_write_outside_its_folder_is_refused(tmp_path):
    archive = make_zip(tmp_path / "evil.zip", {"../escaped.txt": b"x"})

    with pytest.raises(ProvisionError, match="outside the folder"):
        extract(archive, tmp_path / "out")

    assert not (tmp_path / "escaped.txt").exists()


def offline(url, timeout):
    raise urllib.error.URLError("no network")


def cached(cache, tag):
    binary = cache / f"obs-{tag}" / OBS_BINARY
    binary.parent.mkdir(parents=True)
    binary.write_bytes(b"obs")
    return binary


def test_with_no_network_the_newest_unpacked_obs_is_used_and_the_run_says_so(tmp_path):
    cache = tmp_path / "cache"
    cached(cache, "33.0.9")
    newest = cached(cache, "33.0.10")
    said = []

    binary = provision(cache, say=said.append, get_json=offline)

    assert binary == newest
    assert "WARNING" in said[0] and "33.0.10" in said[0]


def test_with_no_network_and_nothing_unpacked_there_is_no_obs(tmp_path):
    with pytest.raises(ProvisionError, match="Cannot ask GitHub"):
        provision(tmp_path / "cache", say=lambda m: None, get_json=offline)


def test_with_no_network_a_named_version_is_not_replaced_by_another(tmp_path, monkeypatch):
    cache = tmp_path / "cache"
    cached(cache, "33.0.3")
    monkeypatch.setenv("DISTROAV_OBS_VERSION", "32.2.2")

    with pytest.raises(ProvisionError, match="Cannot ask GitHub"):
        provision(cache, say=lambda m: None, get_json=offline)


def test_a_version_github_does_not_have_is_an_error_even_with_others_unpacked(tmp_path, monkeypatch):
    cache = tmp_path / "cache"
    cached(cache, "33.0.3")
    monkeypatch.setenv("DISTROAV_OBS_VERSION", "1.2.3")

    def not_found(url, timeout):
        raise urllib.error.HTTPError(url, 404, "Not Found", {}, io.BytesIO())

    with pytest.raises(ProvisionError, match="no release '1.2.3'"):
        provision(cache, say=lambda m: None, get_json=not_found)


def test_unpacked_versions_are_ordered_by_number_not_by_text(tmp_path):
    for tag in ("33.0.9", "33.0.10", "32.2.2"):
        cached(tmp_path, tag)

    assert [tag for tag, _ in unpacked(tmp_path)] == ["33.0.10", "33.0.9", "32.2.2"]


def test_obs_is_not_downloaded_off_windows(tmp_path, monkeypatch):
    monkeypatch.setattr(obs_provision.platform, "system", lambda: "Linux")

    with pytest.raises(ProvisionError, match="only for Windows"):
        provision(tmp_path)
