<!-- Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca> -->

# DistroAV integration tests

These tests boot a real OBS Studio with the DistroAV plugin loaded, and check
what the plugin does with NDI streams.
They are strictly external: nothing under `src/` is built differently for them.
OBS is driven only through obs-websocket and the OBS sources, outputs and
filters API, and the plugin's dialogs through a module made for it (see
"Dialogs").
NDI senders and receivers written for the tests (cyndilib) stand in for the
network.

## Quickstart

This tests the plugin built from your checkout, so it is the code you changed
that is under test.

You need Python 3.10 or later (on Windows an x64 Python, as cyndilib has no
wheel for arm64), OBS Studio, the NDI runtime, and the build tools DistroAV
itself needs.
Build the plugin, then run the suite, from the checkout:

**macOS**

```bash
cmake --preset macos -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build build_macos --config RelWithDebInfo
scripts/run-integration-tests.sh
```

It uses the newest OBS release in `/Applications`, and the
`build_macos/rundir/RelWithDebInfo/distroav.plugin` just built.

**Linux**

```bash
cmake --preset ubuntu-x86_64
cmake --build build_x86_64
scripts/run-integration-tests.sh
```

Run it from a logged-in desktop session, as OBS shows a window.
It uses the `obs` on your `PATH`, and the plugin in the `build_*/rundir` folder
of the build.

**Windows (PowerShell)**

```powershell
cmake --preset windows-x64
cmake --build build_x64 --config RelWithDebInfo
scripts\run-integration-tests.ps1
```

With no `DISTROAV_OBS_BINARY` set, the first run downloads the latest OBS Studio
release from GitHub (`OBS-Studio-<version>-Windows-x64.zip`, about 225 MiB),
checks it against the SHA-256 GitHub states for it, and unpacks it into
`%USERPROFILE%\.distroav-it\obs-<version>`.
That is a portable OBS of the suite's own, with no plugins but OBS's, so
nothing else you have installed (obs-ptz, say) is loaded into it, and your own
OBS and its profile are never touched.
When a newer release comes out the next run downloads it too, and the older
one is left where it is: delete it if you want the space back.
The first time a downloaded OBS starts, Windows may ask whether to allow it
through the firewall.
Answer it: the run times out waiting for OBS until you do (30 seconds, as set
by `DISTROAV_OBS_START_TIMEOUT`), and an OBS left running by that run has to
be stopped before the next.
With no network the newest one already there is used, and the run says so.
To use a different OBS, say an older one to find where a change in OBS itself
broke something, set `DISTROAV_OBS_VERSION` to its tag (`32.2.2`), or
`DISTROAV_OBS_BINARY` to an `obs64.exe`.
The suite makes any OBS it runs portable and keeps its profile in its folder,
so one you name has to be a copy (`robocopy "C:\Program Files\obs-studio"
C:\obs-test /E`), not the OBS you use.
It puts the plugin you built into that OBS.
If the NDI runtime is not installed, set `NDI_RUNTIME_DIR_V6` to a folder with
`Processing.NDI.Lib.x64.dll`.

The first run makes a virtualenv and installs the requirements, which needs the
network.
A run takes a couple of minutes, and OBS windows come and go while it does.
Arguments after the script go to pytest: `-k smoke` runs part of it, `-v` lists
each test.

### Output and logs

Without `-v` the run prints a dot per test and a summary.
With `-v` it lists each test with its result, and, for a failure, the
traceback and what the test printed.
That is the output to keep: on Windows, `scripts\run-integration-tests.ps1 -v |
Tee-Object $env:TEMP\it-run.txt` shows it and saves it.
`--log-file` only records Python logging at warning level or above, which the
suite does not write, so it stays empty.

What OBS and the plugin did is in OBS's own log, one file for each time the
suite starts OBS (it restarts it in some tests), in `config\obs-studio\logs`
in the OBS folder (`%USERPROFILE%\.distroav-it\obs-<version>` on Windows), and
what OBS printed is in `obs.log` in the run's temporary folder
(`pytest-current\world0` under `pytest-of-<user>` in the temporary folder).

Your own OBS profile is not read or changed: the suite runs OBS on a profile of
its own.

If it does not pass:

- "the plugin's NDI outputs were never made": OBS started but DistroAV did not
  load.
  The error says which log to read.
- A test of behavior an older DistroAV does not have fails.
  Persistence over obs-websocket needs a DistroAV with #1472, for example.
  That is a finding, not a fault of the suite.
- "OBS left running by an earlier run": stop the OBS the message names, with
  the command it gives, or set `DISTROAV_ALLOW_STRAYS=1`.

### Which build is tested

The suite does not build the plugin; you do, as above, and it takes the
newest build in a `build_*/rundir/<config>` folder of the checkout:
`RelWithDebInfo` before `Release`, and never `Debug`, which imports debug
runtimes (`MSVCP140D.dll`, `Qt6Cored.dll`, ...) that a release OBS does not
have.
Before it starts OBS it checks that the build:

- is not older than the sources it is made from (`src/`, `data/locale/`,
  `CMakeLists.txt`, `buildspec.json`).
  If it is, the run stops and says to rebuild: it never builds for you.
  A checkout that touched a source without changing it can look stale; set
  `DISTROAV_ALLOW_STALE=1` to run anyway.
- on Windows, can load into the OBS it is given: its imports are read, and a
  debug runtime, or a Qt or OBS library the OBS folder lacks, is named.
  Windows itself only says "the specified module could not be found" (126).
  Set `DISTROAV_SKIP_PREFLIGHT=1` to try it anyway.

The plugin is copied into OBS under a temporary name and renamed, along with
its `.pdb` where there is one, and the copy is compared to the build byte for
byte.
The top of the report says what is under test (the file, its SHA-256, when and
how it was built, the commit), and the end says the version the plugin and OBS
state in OBS's own log, once OBS has loaded it.
A plugin OBS skipped, or could not load, stops the run.

To test another build, such as a release to compare with (run it, then run
your build, and compare the two results), set `DISTROAV_PLUGIN_DIR` to a
folder with `distroav.dll` (`distroav.so`) and `distroav/locale`
(`DISTROAV_PLUGIN_BUNDLE` to a `distroav.plugin` on macOS).
A build you name is tested as it is, and not checked against the sources.
The suite does not compare the two runs itself.

### Testing the installed DistroAV instead

To test the DistroAV a machine already has, with nothing built, set
`DISTROAV_INSTALLED_PLUGIN=1`:

```bash
DISTROAV_INSTALLED_PLUGIN=1 scripts/run-integration-tests.sh
```

On Linux OBS loads the plugin from where the package put it.
On macOS the suite uses the one in
`~/Library/Application Support/obs-studio/plugins` or in
`/Library/Application Support/obs-studio/plugins`.
On Windows set `$env:DISTROAV_INSTALLED_PLUGIN = "1"` before the PowerShell
steps above, minus the build: the plugin is taken from
`%ProgramData%\obs-studio\plugins`, where its installer puts it, if the OBS
copy does not have it already.

## Running

Build the plugin first, then:

```bash
scripts/run-integration-tests.sh
```

Arguments go to pytest, so `scripts/run-integration-tests.sh -k smoke -v` runs
part of it.
The script keeps a virtualenv in `$DISTROAV_IT_VENV` (default: a temporary
folder) and installs `requirements.txt` into it.

| Variable | Meaning |
|---|---|
| `DISTROAV_OBS_BINARY` | The OBS to run. Default: on Windows the latest release from GitHub, downloaded and kept (see above); on Linux the `obs` on the `PATH`; on macOS the newest release in `/Applications` (not a release candidate). |
| `DISTROAV_OBS_VERSION` | Windows: the OBS release (a GitHub tag, like `33.0.3`) to download and run instead of the latest. |
| `DISTROAV_IT_CACHE` | Windows: where downloaded OBSes are kept. Default `%USERPROFILE%\.distroav-it`, not under `%LOCALAPPDATA%`, which Python from the Microsoft Store redirects to a folder of its own. |
| `GITHUB_TOKEN` | Windows: sent when asking GitHub for the release, if the unauthenticated limit has been hit. |
| `DISTROAV_INSTALLED_PLUGIN` | Set to test the DistroAV that is installed, not a build. |
| `DISTROAV_PLUGIN_DIR` | Windows and Linux: the folder holding `distroav.dll` or `distroav.so`, and `distroav/locale`. Default: the best `build_*/rundir/<config>` of this checkout (never `Debug`). |
| `DISTROAV_ALLOW_STALE` | Set to test a build older than the sources of the checkout. |
| `DISTROAV_SKIP_PREFLIGHT` | Windows: set to start OBS although the plugin's imports say it cannot load. |
| `NDI_RUNTIME_DIR_V6` | Windows: the folder holding `Processing.NDI.Lib.x64.dll`, if the NDI runtime is not installed (cyndilib ships one, in its `wrapper\bin`). |
| `DISTROAV_PLUGIN_BUNDLE` | macOS: the `distroav.plugin` to test. Default: a `build_*/rundir/<config>/distroav.plugin` of this checkout. |
| `DISTROAV_IT_VENV` | Where the virtualenv lives. |
| `DISTROAV_OBS_START_TIMEOUT` | Seconds OBS has to start and come up (default 30; it takes 2 to 6). |
| `DISTROAV_KEEP_HOME` | Set to keep OBS's isolated home and log after the run. |
| `DISTROAV_ALLOW_STRAYS` | Set to run although an OBS from an earlier run is still alive. |
| `DISTROAV_REQUIRE_CLEAN_QUIT` | Set to fail a run in which OBS exits with a failure status when it quits. |

The plugin needs the NDI runtime installed, as it does for any use.
The tests themselves use cyndilib, which brings its own copy.
On Linux OBS needs a display, so `DISPLAY` must be set.

## How it works

1. `conftest.py` makes an isolated `$HOME`, writes obs-websocket's settings into
   it, copies the built plugin into its plugin folder, and starts OBS on it.
   This is the only config the suite writes by hand.
   Scenes and sources are made live over obs-websocket, so the suite does not
   depend on OBS's scene-collection format.
2. Each test uses `obsws.py` (a minimal obs-websocket v5 client) through the
   `obs_world` fixture.
3. OBS is started once per session, and the scenes a test made are removed after
   it.

## NDI test sender and receiver

`ndi_helpers.py` has `TestSender`, which sends a solid colour and, once asked, a
sine tone, and `TestReceiver`, which reports the size, colour and audio of what
it receives.
Their own tests (`test_ndi_helpers.py`) need no OBS.
Every name carries a per-run prefix from `unique_name()`, so a test cannot find
a source from the LAN or from another run.
A receiver finds a source by its full `HOST (name)` form or by its bare name.
`SourceWatcher` is opened on a source before what is to make it go, since a
finder made afterwards cannot tell a source that has gone from one that was
never there.

Two things about cyndilib shape them.
A frame cannot be altered while it is on a sender, so
`TestSender.set_resolution()` makes a new sender under the same name; the stream
goes away and comes back.
Audio is read on a receiver of its own, because cyndilib's frame sync returns
silence where its plain receiver returns what was sent.

## What the tests look at

A source's picture is read with obs-websocket's `GetSourceScreenshot`
(`World.source_color()`, `World.wait_for_color()`).
Its audio is read as the level OBS meters on the input, through obs-websocket's
`InputVolumeMeters` events on a connection of its own (`World.audio_peak()`,
`World.wait_for_audio()`).
An input with no meter reading at all is an error, not silence, so a test of
"quiet" cannot pass because the meter never spoke.
Both are polled to a deadline, not waited for with a sleep.

## The plugin's own settings

The fixture writes the `[NDIPlugin]` section of OBS's `global.ini` before
launch, with the Main Output on under a name made for the run
(`World.main_output_name`).
The output is then published as soon as OBS has loaded, and can be stopped and
started over obs-websocket as "NDI Main Output".
`World.add_color_source()` gives a scene a known picture to publish.

The plugin saves that the output started or stopped when the output reports it,
which can be after the obs-websocket request has returned.
A test that quits OBS right after changing the output therefore waits first
for the change to be in `user.ini`, where the plugin keeps its settings from
OBS 31 (`World.wait_for_plugin_config()`):
otherwise OBS can quit before it is saved, and the output comes back on the
next start as it was.

## Filters

`World.add_filter()` puts an `ndi_filter` or `ndi_audiofilter` on a source and
names its NDI output, with the plugin's `ndi_filter_ndiname` setting.
The video filter test stacks a red source over a green one and puts the filter
on the green: the filter's output is green while the program mix is red, which
shows it publishes its source alone.
An audio filter's stream has no picture, so a receiver connects to it with
`wait_for_video=False`.

## Dialogs

obs-websocket cannot reach a dialog, so the tests of one use `ui_driver/`, a
small OBS module that reads, sets and clicks widgets when asked over
obs-websocket.
It is for the tests only: it is built when asked for, apart from the plugin, and
is never installed or packaged.
To build it along with the plugin, add `-DENABLE_UI_TEST_DRIVER=ON` when
configuring, for example on macOS:

```bash
cmake --preset macos -DENABLE_UI_TEST_DRIVER=ON
cmake --build build_macos --config RelWithDebInfo
```

The suite finds it in `build_*/ui_driver/<config>` and puts it in the OBS it
runs.
Without it, the tests in `test_settings_dialog.py` are skipped.

## What is covered

| Module | Covers |
|---|---|
| `test_smoke.py` | The plugin loads and registers its source and filter kinds; OBS restarts on the same profile. |
| `test_source_receive.py` | An NDI source shows what a sender sends, at its size, and follows a change of both. |
| `test_source_audio.py` | A source carries the sender's audio, and is silent when there is none. |
| `test_source_behavior.py` | Keeping or clearing the last frame when the sender goes (`ndi_behavior_timeout`), and recovering when it returns. |
| `test_main_output.py` | The Main Output is published, follows the program scene, stops and starts, and OBS quits cleanly with it on. |
| `test_filter_output.py` | `ndi_filter` publishes its source alone; `ndi_audiofilter` publishes audio; removing the filter ends the stream. |
| `test_preview_output.py` | In studio mode the Preview Output publishes the preview scene. |
| `test_settings_persistence.py` | Source settings and the main output's on/off, also when set over obs-websocket, survive a restart. |
| `test_network_monitor_websocket.py` | The Network Monitor's obs-websocket requests: reading and switching its state, which survives a restart; refusing a switch without true or false; writing every report to the log, with real percentages and `N/A` for what was not tested; and switching off in under a second. |
| `test_settings_dialog.py` | The settings dialog: an edit is kept when something else refreshes the dialog; Apply and Enter save, rename the live output, show why an output did not start, and keep the dialog open; Close discards only what was not applied; both buttons say if there are unsaved edits; the Network Monitor button. Needs the UI driver (see "Dialogs"). |
| `test_ndi_helpers.py`, `test_strays.py` | The suite's own helpers and guard, with no OBS. |

`websocket_requests.html` is not a test: it is a page to send the plugin's
obs-websocket requests by hand (see [docs/websockets.md](../../docs/websockets.md)).
Open it in a browser and connect it to an OBS with the plugin.

Not covered: the `ndi_behavior` setting (what the source does while not
visible), the dialogs other than the settings one, the update check, and PTZ and tally.
Nothing here asserts latency or dropped frames: those are timing properties and
noisy on shared hosts.

## Quitting

OBS is told to quit with SIGTERM, which it handles as a normal quit, and it has
to exit within 30 seconds or it is killed and the test fails.
Its exit status is recorded, and a failure status is warned of.
It is an error only with `DISTROAV_REQUIRE_CLEAN_QUIT=1`, because the OBS 32.1.0
package on Ubuntu 26.04 aarch64 segfaults on quit with no plugin loaded at all
(measured: nine of nine runs, with and without DistroAV).
Where OBS quits with status 0, set it, and a crash on quit while an output is
active fails the run.

## Stray OBS processes

An OBS left running by an earlier run still holds the ports and NDI names the
tests expect.
The tests then fail only some of the time, in ways that look like nothing.
So the session refuses to start while there is one, and lists them with the
command that stops them (`kill` on Linux and macOS, `taskkill` on Windows).
It also says if the run itself left one behind.
An OBS is the suite's if it is called `obs*` and has the suite's marker in its
command line (the websocket password starts `distroav-it-`), so your own OBS is
never listed.
A run that is interrupted, or times out waiting for OBS (while Windows asks
about the firewall, say), is the usual way to leave one.

## One run at a time

Run the suite once at a time: each run puts the profile of the last aside and
makes a new one, so two in the same OBS folder would take each other's.
A second run does not start while the first's OBS is running: it is listed as
above, but it is not a stray, so do not stop it while that run is going.
Another test suite for another plugin (obs-ptz's, say) should have an OBS folder
of its own too, and not this one's.

If OBS's folder has plugins in it besides DistroAV, the end of the run says so,
as they load into the run and may change what it tests.
That is said only of OBS 33 and later, whose own plugins are not in that folder.

## The virtualenv

The scripts keep the virtualenv in `$DISTROAV_IT_VENV`, by default
`distroav-integration-venv` in the temporary folder.
One that is broken (a `python` and no `pip`, as when it was made and cut short)
is made again, with a warning, and one whose requirements will not install is
used if what it has already imports.

## Platforms

Linux, macOS and Windows.

### macOS

Build the plugin first, from this checkout, so that it is the code under test:

```bash
cmake --preset macos -DCMAKE_OSX_ARCHITECTURES=arm64
cmake --build build_macos --config RelWithDebInfo
```

Then `scripts/run-integration-tests.sh` finds
`build_macos/rundir/RelWithDebInfo/distroav.plugin` by itself.
A build older than a fix the suite tests fails that test, which is the suite
working: the persistence tests need #1472.

Four things are particular to macOS, and handled by the fixture:

- OBS finds its profile through a system call that ignores `$HOME`, so the
  fixture sets `CFFIXED_USER_HOME`, which it does honor.
  A run never reads or changes your own profile.
- A build straight from CMake has no code signature, and an arm64 Mac will not
  load code without one.
  The fixture copies the bundle into the temporary profile and signs the copy ad
  hoc, so that the build is left as it was.
- OBS asks for a first run wizard and for permissions, in modal dialogs no one
  answers, so the profile says both were done.
- OBS is told to quit with SIGINT, which is a normal quit in every version since
  23.2; SIGTERM only is since 32.1.

OBS's own colour source is not as bright on every platform: white comes out as
113 in OBS 32.2's own screenshot of the scene on macOS.
The tests that look at a picture OBS drew therefore compare which colour it is
(`dominant_channel()`), not how bright.

### Windows

`scripts/run-integration-tests.ps1` runs the suite; arguments go to pytest.

- **A copy of OBS made for testing.**
  A portable OBS keeps its profile in the folder it is in, which is the only way
  to give a run a profile of its own on Windows, as OBS uses your own
  `%APPDATA%` otherwise.
  Unzip an OBS release somewhere (not the one you use), and point
  `DISTROAV_OBS_BINARY` at its `bin\64bit\obs64.exe`.
  The suite makes it portable, keeps the last run's profile as `config.prev`,
  and puts the plugin beside OBS's own in `obs-plugins\64bit`, since a portable
  OBS does not scan the profile for plugins.
- **The plugin and the NDI runtime.**
  Build with `cmake --preset windows-x64`, then
  `cmake --build build_x64 --config RelWithDebInfo`.
  The plugin needs the NDI runtime, installed or in `NDI_RUNTIME_DIR_V6`.
- **The architecture is one.**
  OBS, the plugin and the Python that runs the tests are all x64, or all arm64:
  Windows arm64 runs x64 programs, and cyndilib has a wheel only for x64, so on
  an arm64 machine use an x64 Python and x64 OBS.
- **The session has a desktop.**
  OBS shows a window, so the suite runs in a logged-in session, not from a
  service.

OBS is asked to close, with `taskkill`, and ended with `taskkill /F` if it has
not in 30 seconds.

