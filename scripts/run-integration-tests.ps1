# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>
# Run the integration suite in tests/integration against a built plugin.
#
#   DISTROAV_OBS_BINARY   the obs64.exe to run (default: the latest OBS release,
#                         downloaded from GitHub and kept for the suite). One
#                         named is made portable and its folder is where the
#                         suite's profile goes, so it must be a copy for testing
#   DISTROAV_PLUGIN_DIR   folder holding distroav.dll and distroav\locale
#                         (default: a build_*\rundir\<config> of this checkout)
#   NDI_RUNTIME_DIR_V6    folder holding Processing.NDI.Lib.x64.dll, if the NDI
#                         runtime is not installed
#   DISTROAV_PYTHON       the python to make the virtualenv with (default: python)
#   DISTROAV_IT_VENV      where to keep the virtualenv
#
# Arguments go to pytest. See tests/integration/README.md.
$ErrorActionPreference = 'Stop'

$repo = Split-Path -Parent $PSScriptRoot
$python = if ($env:DISTROAV_PYTHON) { $env:DISTROAV_PYTHON } else { 'python' }
$venv = if ($env:DISTROAV_IT_VENV) { $env:DISTROAV_IT_VENV } else { Join-Path $env:TEMP 'distroav-integration-venv' }
$venvPython = Join-Path $venv 'Scripts\python.exe'

# Whether the virtualenv works: its python runs, with pip. One that was cut off
# while it was made (or had a pip upgrade fail in it) has a python and nothing
# else, and is not told from a good one by the python existing.
function Test-Python([string[]]$Code) {
    if (-not (Test-Path $venvPython)) { return $false }
    try {
        & $venvPython -c ($Code -join '; ') 2>$null
        return ($LASTEXITCODE -eq 0)
    } catch { return $false }
}
function New-Venv {
    & $python -m venv --clear $venv
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
$requirements = Join-Path $repo 'tests\integration\requirements.txt'
$imports = 'import pip, pytest, websockets, cyndilib, PIL'

if (-not (Test-Python 'import pip')) {
    if (Test-Path $venv) { Write-Warning "The virtualenv at ${venv} is broken: making it again" }
    New-Venv
}
& $venvPython -m pip install --quiet -r $requirements
if ($LASTEXITCODE -ne 0) {
    if (Test-Python $imports) {
        # Not able to reach the index, say: what is installed is what was asked for
        Write-Warning 'Could not install the requirements; using those already installed'
    } else {
        Write-Warning "The requirements did not install into ${venv}: making it again"
        New-Venv
        & $venvPython -m pip install --quiet -r $requirements
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
}

Set-Location $repo
& $venvPython -m pytest tests/integration @args
exit $LASTEXITCODE
