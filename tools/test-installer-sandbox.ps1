<#
.SYNOPSIS
  Tests the Windows installer in a new Windows Sandbox. Run it on the host, not in the sandbox.

.DESCRIPTION
  Opens Windows Sandbox, runs test-installer-windows.ps1 in it, prints the result and copies the
  logs to the host. The host itself is not modified, apart from a log folder.
  Requires the Windows Sandbox feature. Without -Installer, also requires git and a signed-in gh.

.PARAMETER Installer
  Path to the installer to test, with the test files of the working tree. By default, downloads the
  one GitHub Actions built for the checked-out commit, and uses the test files of that commit.

.PARAMETER AllowNdiInstall
  Accept the NDI Runtime license and test its real installation.

.PARAMETER Wizard
  Test the interactive wizard instead: click through it twice, then the logs are checked.

.PARAMETER KeepOpen
  Leave the sandbox open at the end, to look around.

.EXAMPLE
  .\tools\test-installer-sandbox.ps1 -AllowNdiInstall

.EXAMPLE
  .\tools\test-installer-sandbox.ps1 -Wizard
#>
[CmdletBinding()]
param(
  [string]$Installer,
  [switch]$AllowNdiInstall,
  [switch]$Wizard,
  [switch]$KeepOpen,
  [int]$TimeoutMinutes = 20
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$testFiles = 'tools/test-installer-windows.ps1', 'cmake/windows/resources/installer-Windows.iss.in'

$sandboxExe = Join-Path $env:WINDIR 'System32\WindowsSandbox.exe'
if (-not (Test-Path -LiteralPath $sandboxExe)) {
  throw 'Windows Sandbox is not enabled. Turn on "Windows Sandbox" in Windows Features and restart.'
}
if (Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue) {
  throw 'Windows Sandbox is already running. Close it and retry.'
}

$work = Join-Path $env:LOCALAPPDATA ('DistroAV-installer-test\' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
$payload = Join-Path $work 'payload'
$logs = Join-Path $work 'logs'
New-Item -ItemType Directory -Path $payload, $logs | Out-Null

if ($Installer) {
  Copy-Item -LiteralPath $Installer -Destination (Join-Path $payload 'installer.exe')
  foreach ($file in $testFiles) {
    $target = Join-Path $payload $file
    New-Item -ItemType Directory -Path (Split-Path $target) -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $repo $file) -Destination $target
  }
}
else {
  Push-Location $repo
  try {
    $commit = git rev-parse HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Could not read the current commit with git.' }
    $json = gh api 'repos/{owner}/{repo}/actions/artifacts?per_page=100'
    if ($LASTEXITCODE -ne 0) { throw 'Could not list the build artifacts. Run "gh auth login" first.' }
    $artifact = ($json -join "`n" | ConvertFrom-Json).artifacts |
      Where-Object { $_.workflow_run.head_sha -eq $commit -and $_.name -like '*-windows-x64-installer-*' -and -not $_.expired } |
      Select-Object -First 1
    if (-not $artifact) {
      throw "No Windows installer found on GitHub for commit $commit. Pull the latest commit, wait for its build, or pass -Installer."
    }
    Write-Host "Downloading $($artifact.name)..."
    $download = Join-Path $work 'download'
    gh run download $artifact.workflow_run.id --name $artifact.name --dir $download
    if ($LASTEXITCODE -ne 0) { throw 'Could not download the installer.' }
    $exe = @(Get-ChildItem -LiteralPath $download -Recurse -Filter '*.exe')
    if ($exe.Count -ne 1) { throw "Expected one installer in the artifact, found $($exe.Count)." }
    Copy-Item -LiteralPath $exe[0].FullName -Destination (Join-Path $payload 'installer.exe')

    # From the same commit as the installer, not from the working tree
    $zip = Join-Path $work 'testfiles.zip'
    git archive --format=zip -o $zip HEAD $testFiles
    if ($LASTEXITCODE -ne 0) { throw 'Could not export the test files with git.' }
    Expand-Archive -LiteralPath $zip -DestinationPath $payload
  }
  finally { Pop-Location }
}
Get-ChildItem -LiteralPath $payload -Recurse -File | Unblock-File

# Runs inside the sandbox. result.txt is written last: the host waits for it.
$guest = @'
param([switch]$AllowNdiInstall, [switch]$Wizard, [switch]$KeepOpen)
$ErrorActionPreference = 'Stop'
$principal = [Security.Principal.WindowsPrincipal]::new([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
  $self = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`""
  foreach ($name in $PSBoundParameters.Keys) { $self += " -$name" }
  Start-Process powershell.exe -Verb RunAs -ArgumentList $self
  exit
}

function Invoke-Wizard([string]$Name, [string]$Expected) {
  Start-Process C:\payload\installer.exe -ArgumentList "/LOG=C:\logs\$Name.log" -Wait
  if (-not (Select-String -LiteralPath "C:\logs\$Name.log" -Pattern $Expected -Quiet)) {
    throw "$Name.log does not contain: $Expected"
  }
  Write-Host "[PASS] $Name"
}

Start-Transcript C:\logs\output.txt | Out-Null
$result = 'PASS'
try {
  if ($Wizard) {
    Write-Host 'Wizard 1 of 2: leave the NDI option ticked, and complete both installers.'
    Invoke-Wizard 'wizard-first' '\\NDIRuntimeInstaller\.exe'
    if (-not (Select-String -LiteralPath C:\logs\wizard-first.log -Pattern 'signature verified for Vizrt AG' -Quiet)) {
      throw 'wizard-first.log does not show a verified signature.'
    }
    Write-Host 'Wizard 2 of 2: leave the NDI option ticked. The NDI installer must not open.'
    Invoke-Wizard 'wizard-second' 'NDI Runtime: already latest'
  }
  else {
    & C:\payload\tools\test-installer-windows.ps1 -Installer C:\payload\installer.exe -AllowNdiInstall:$AllowNdiInstall
  }
}
catch {
  $result = "FAIL: $_"
  Write-Host $result
}
Copy-Item "$env:TEMP\distroav-test-*\*.log" C:\logs -ErrorAction SilentlyContinue
Stop-Transcript | Out-Null
Set-Content -LiteralPath C:\logs\result.txt -Value $result
if (-not $KeepOpen) {
  Start-Sleep -Seconds 5
  Stop-Computer -Force
}
'@
Set-Content -LiteralPath (Join-Path $payload 'run.ps1') -Value $guest -Encoding ASCII

$guestArgs = ''
foreach ($name in 'AllowNdiInstall', 'Wizard', 'KeepOpen') {
  if ((Get-Variable $name -ValueOnly)) { $guestArgs += " -$name" }
}
# "start" gives the script its own visible window
$config = @"
<Configuration>
  <Networking>Enable</Networking>
  <MappedFolders>
    <MappedFolder>
      <HostFolder>$([Security.SecurityElement]::Escape($payload))</HostFolder>
      <SandboxFolder>C:\payload</SandboxFolder>
      <ReadOnly>true</ReadOnly>
    </MappedFolder>
    <MappedFolder>
      <HostFolder>$([Security.SecurityElement]::Escape($logs))</HostFolder>
      <SandboxFolder>C:\logs</SandboxFolder>
      <ReadOnly>false</ReadOnly>
    </MappedFolder>
  </MappedFolders>
  <LogonCommand>
    <Command>cmd.exe /c start powershell.exe -NoProfile -ExecutionPolicy Bypass -File C:\payload\run.ps1$guestArgs</Command>
  </LogonCommand>
</Configuration>
"@
$wsb = Join-Path $work 'test.wsb'
Set-Content -LiteralPath $wsb -Value $config -Encoding UTF8

Write-Host "Starting Windows Sandbox. Logs: $logs"
Start-Process -FilePath $sandboxExe -ArgumentList "`"$wsb`""
$resultFile = Join-Path $logs 'result.txt'
$deadline = (Get-Date).AddMinutes($TimeoutMinutes)
$result = $null
while (-not $result) {
  if ((Get-Date) -gt $deadline) {
    throw "No result after $TimeoutMinutes minutes. The sandbox is still open; look there, or in $logs."
  }
  Start-Sleep -Seconds 2
  $result = Get-Content -LiteralPath $resultFile -ErrorAction SilentlyContinue | Select-Object -First 1
}

Get-Content -LiteralPath (Join-Path $logs 'output.txt') -ErrorAction SilentlyContinue
Write-Host "`nLogs: $logs"
if ($result -ne 'PASS') { throw "Installer test failed. $result" }
Write-Host 'Installer test passed.' -ForegroundColor Green
