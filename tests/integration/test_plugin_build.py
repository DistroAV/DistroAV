# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>
"""Covers how the suite picks, checks and installs the plugin it tests, with no
OBS: a run that tests a stale or Debug build, or a copy that is not what was
built, reports on something other than the change.
"""

import os
import sys

import pytest
import plugin_build
from conftest import IS_WIN, PLUGIN_LIB
from plugin_build import (PluginBuildError, choose_build, debug_runtime_imports, describe_build, find_builds,
                          foreign_plugins, obs_log_version, pe_imports, plugin_load_problem, plugin_log_version,
                          preflight, stale_reason)


def make_build(repo, config, build="build_x64", when=None, name=PLUGIN_LIB):
    """A build_*/rundir/<config> folder as CMake leaves it; its plugin's path"""
    folder = repo / build / "rundir" / config
    (folder / "distroav" / "locale").mkdir(parents=True)
    artifact = folder / name
    artifact.write_text(config)
    if when is not None:
        os.utime(artifact, (when, when))
    return artifact


def touch(path, when, text="x"):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)
    os.utime(path, (when, when))


def test_a_release_build_is_taken_before_a_debug_one_whatever_the_names_sort_as(tmp_path):
    make_build(tmp_path, "Debug")
    release = make_build(tmp_path, "RelWithDebInfo")

    assert choose_build(find_builds(tmp_path, PLUGIN_LIB, True), PLUGIN_LIB) == release


def test_relwithdebinfo_is_taken_before_release_and_the_newest_of_a_kind_first(tmp_path):
    make_build(tmp_path, "Release", when=3000)
    assert choose_build(find_builds(tmp_path, PLUGIN_LIB, True), PLUGIN_LIB).parent.name == "Release"
    older = make_build(tmp_path, "RelWithDebInfo", build="build_a", when=1000)
    newer = make_build(tmp_path, "RelWithDebInfo", build="build_b", when=2000)

    assert older.exists()
    assert choose_build(find_builds(tmp_path, PLUGIN_LIB, True), PLUGIN_LIB) == newer


def test_a_checkout_with_only_a_debug_build_is_stopped_and_told_how_to_build(tmp_path):
    make_build(tmp_path, "Debug")

    with pytest.raises(PluginBuildError, match="Only a Debug build") as stopped:
        choose_build(find_builds(tmp_path, PLUGIN_LIB, True), PLUGIN_LIB)
    assert "cmake --build" in str(stopped.value)


def test_a_checkout_with_no_build_is_stopped_and_told_how_to_build(tmp_path):
    with pytest.raises(PluginBuildError, match="No built plugin") as stopped:
        choose_build(find_builds(tmp_path, PLUGIN_LIB, True), PLUGIN_LIB)
    assert "cmake --build" in str(stopped.value)


def test_a_build_without_its_locale_folder_is_not_a_build(tmp_path):
    folder = tmp_path / "build_x64" / "rundir" / "RelWithDebInfo"
    folder.mkdir(parents=True)
    (folder / PLUGIN_LIB).write_text("dll")

    assert find_builds(tmp_path, PLUGIN_LIB, need_locale=True) == []
    assert find_builds(tmp_path, PLUGIN_LIB, need_locale=False) == [folder / PLUGIN_LIB]


def test_a_build_older_than_a_source_is_stale_and_names_the_source(tmp_path):
    built = make_build(tmp_path, "RelWithDebInfo", when=1000)
    touch(tmp_path / "src" / "ndi-source.cpp", 5000)

    reason = stale_reason(built, tmp_path)

    assert "stale" in reason and "src/ndi-source.cpp" in reason and "4000s" in reason
    assert "DISTROAV_ALLOW_STALE" in reason


@pytest.mark.parametrize("source", ["src/forms/x.ui", "data/locale/en-US.ini", "CMakeLists.txt", "buildspec.json"])
def test_each_thing_a_build_is_made_from_makes_it_stale(tmp_path, source):
    built = make_build(tmp_path, "RelWithDebInfo", when=1000)
    touch(tmp_path / source, 5000)

    assert source in stale_reason(built, tmp_path)


def test_a_build_newer_than_every_source_is_not_stale(tmp_path):
    built = make_build(tmp_path, "RelWithDebInfo", when=5000)
    touch(tmp_path / "src" / "a.cpp", 4000)
    touch(tmp_path / "CMakeLists.txt", 4000)

    assert stale_reason(built, tmp_path) is None


def test_a_source_changed_in_the_same_moment_as_the_build_is_not_stale(tmp_path):
    built = make_build(tmp_path, "RelWithDebInfo", when=1000)
    touch(tmp_path / "src" / "a.cpp", 1001)

    assert stale_reason(built, tmp_path) is None


def test_an_editors_own_files_do_not_make_a_build_stale(tmp_path):
    built = make_build(tmp_path, "RelWithDebInfo", when=1000)
    touch(tmp_path / "src" / ".a.cpp.swp", 5000)
    touch(tmp_path / "src" / "a.cpp~", 5000)

    assert stale_reason(built, tmp_path) is None


def test_a_build_from_elsewhere_has_no_sources_here_to_be_stale_against(tmp_path):
    repo = tmp_path / "repo"
    touch(repo / "src" / "a.cpp", 5000)
    elsewhere = tmp_path / "release" / PLUGIN_LIB
    touch(elsewhere, 1000)

    assert stale_reason(elsewhere, repo) is None


def test_debug_runtimes_are_told_from_the_release_ones():
    imports = ["KERNEL32.dll", "MSVCP140D.dll", "VCRUNTIME140D.dll", "VCRUNTIME140_1D.dll", "ucrtbased.dll",
               "Qt6Cored.dll", "Qt6Widgetsd.dll", "Qt6Core.dll", "MSVCP140.dll", "obs.dll", "VCRUNTIME140_1.dll"]

    assert debug_runtime_imports(imports) == ["MSVCP140D.dll", "VCRUNTIME140D.dll", "VCRUNTIME140_1D.dll",
                                              "ucrtbased.dll", "Qt6Cored.dll", "Qt6Widgetsd.dll"]


def test_a_debug_plugin_is_said_to_be_one_before_obs_is_asked_to_load_it(tmp_path, monkeypatch):
    monkeypatch.setattr(plugin_build, "pe_imports", lambda path: ["KERNEL32.dll", "Qt6Cored.dll", "MSVCP140D.dll"])

    problems = preflight(tmp_path / PLUGIN_LIB, tmp_path)

    assert len(problems) == 1
    assert "Debug build" in problems[0] and "Qt6Cored.dll" in problems[0] and "MSVCP140D.dll" in problems[0]


def test_a_qt_or_obs_library_that_the_obs_folder_lacks_is_named(tmp_path, monkeypatch):
    (tmp_path / "Qt6Core.dll").touch()
    monkeypatch.setattr(plugin_build, "pe_imports",
                        lambda path: ["KERNEL32.dll", "Qt6Core.dll", "Qt6Widgets.dll", "obs-frontend-api.dll"])

    problems = preflight(tmp_path / PLUGIN_LIB, tmp_path)

    assert len(problems) == 1
    assert "Qt6Widgets.dll" in problems[0] and "obs-frontend-api.dll" in problems[0]
    assert "Qt6Core.dll" not in problems[0]


def test_a_plugin_that_can_load_has_no_problems(tmp_path, monkeypatch):
    for name in ("Qt6Core.dll", "obs.dll"):
        (tmp_path / name).touch()
    monkeypatch.setattr(plugin_build, "pe_imports", lambda path: ["KERNEL32.dll", "Qt6Core.dll", "obs.dll"])

    assert preflight(tmp_path / PLUGIN_LIB, tmp_path) == []


def test_something_that_is_not_a_dll_is_said_not_to_be_one(tmp_path):
    (tmp_path / PLUGIN_LIB).write_text("not a dll")

    with pytest.raises(PluginBuildError, match="not a DLL"):
        pe_imports(tmp_path / PLUGIN_LIB)


@pytest.mark.skipif(not IS_WIN, reason="reads the imports of a Windows program")
def test_the_imports_of_a_real_windows_program_are_read():
    imports = [name.lower() for name in pe_imports(sys.executable)]

    assert "kernel32.dll" in imports


def test_the_log_line_that_says_the_plugin_did_not_load_is_found():
    assert "126" in plugin_load_problem("12:00:00.000: LoadLibrary failed for 'distroav.dll': not found (126)\n")
    assert "not loaded" in plugin_load_problem("12:00:00.000: Module 'distroav.dll' not loaded\n")
    assert "Skipping plugin" in plugin_load_problem("12:00:00.000: Skipping plugin 'distroav.so' at '/x'\n")


def test_a_log_that_blames_another_library_is_no_problem_of_the_plugins():
    log = ("17:28:19.549: LoadLibrary failed for 'nvEncodeAPI64.dll': The specified module could not be found.\n"
           "17:28:20.129: [distroav] obs_module_load: you can haz DistroAV (Version 6.2.1)\n")

    assert plugin_load_problem(log) is None


def test_the_versions_of_the_plugin_and_of_obs_are_read_from_its_log():
    log = ("17:28:19.123: OBS 33.0.3 (64-bit, windows)\n"
           "17:28:20.146: [distroav] plugin loaded (full NDI features) (version 6.2.1)\n")

    assert plugin_log_version(log) == "6.2.1"
    assert obs_log_version(log) == "33.0.3"
    assert plugin_log_version(log.replace("6.2.1", "6.3.0-rc1")) == "6.3.0-rc1"
    assert plugin_log_version("nothing") is None and obs_log_version("nothing") is None


def test_the_installed_plugin_is_the_built_one_and_its_symbols_come_with_it(tmp_path):
    from conftest import install_plugin_windows

    build = tmp_path / "build"
    (build / "distroav" / "locale").mkdir(parents=True)
    (build / PLUGIN_LIB).write_bytes(b"new code")
    (build / "distroav.pdb").write_bytes(b"new symbols")
    (build / "distroav" / "locale" / "en-US.ini").write_text("x")
    install = tmp_path / "obs"
    dll_dir = install / "obs-plugins" / "64bit"
    dll_dir.mkdir(parents=True)
    (dll_dir / PLUGIN_LIB).write_bytes(b"old code")
    (dll_dir / "distroav.pdb").write_bytes(b"old symbols")

    install_plugin_windows(install, build)

    assert (dll_dir / PLUGIN_LIB).read_bytes() == b"new code"
    assert (dll_dir / "distroav.pdb").read_bytes() == b"new symbols"
    assert not list(dll_dir.glob("*.new"))


def test_symbols_of_an_earlier_build_are_not_left_beside_the_code_of_this_one(tmp_path):
    from conftest import install_plugin_windows

    build = tmp_path / "build"
    (build / "distroav" / "locale").mkdir(parents=True)
    (build / PLUGIN_LIB).write_bytes(b"new code")
    install = tmp_path / "obs"
    dll_dir = install / "obs-plugins" / "64bit"
    dll_dir.mkdir(parents=True)
    (dll_dir / "distroav.pdb").write_bytes(b"old symbols")

    install_plugin_windows(install, build)

    assert not (dll_dir / "distroav.pdb").exists()


def test_an_install_that_is_not_what_was_built_is_caught(tmp_path):
    built = tmp_path / "built"
    installed = tmp_path / "installed"
    built.write_bytes(b"a")
    installed.write_bytes(b"b")

    with pytest.raises(PluginBuildError, match="not the file that was built"):
        plugin_build.verify_installed(built, installed)


def test_what_a_run_says_it_tested_names_the_file_its_hash_and_its_configuration(tmp_path):
    built = make_build(tmp_path, "RelWithDebInfo")
    built.write_bytes(b"abc")

    text = "\n".join(describe_build(built, tmp_path))

    assert str(built) in text
    assert "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" in text  # sha256 of "abc"
    assert "configuration RelWithDebInfo" in text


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
