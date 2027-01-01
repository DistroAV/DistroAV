<#
.SYNOPSIS
  Tests a clean DistroAV installation followed by an upgrade on Windows.

.PARAMETER Installer
  Path to the built installer. Without it, only static template checks run.

.PARAMETER Reset
  Uninstall existing DistroAV and NDI 6 Runtime installations and remove
  the OBS - DistroAV firewall rules before testing. Use only on a disposable VM.

.PARAMETER AllowNdiInstall
  Accept the NDI Runtime license and test its real silent download and install.
  The runtime and the test DistroAV installation remain installed afterwards.

.PARAMETER ExpectNdiDownloadFailure
  Test the non-blocking failure path with the VM disconnected from the network.
  Requires -AllowNdiInstall in case the machine is not actually offline.

.EXAMPLE
  .\tools\test-installer-windows.ps1 -Installer C:\test\DistroAV-Installer.exe -Reset -AllowNdiInstall
#>
[CmdletBinding()]
param(
  [string]$Installer,
  [switch]$Reset,
  [switch]$AllowNdiInstall,
  [switch]$ExpectNdiDownloadFailure
)

$ErrorActionPreference = 'Stop'
$script:Failures = 0
$Template = Join-Path $PSScriptRoot '..\cmake\windows\resources\installer-Windows.iss.in'
$UninstallRoots = @(
  'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*',
  'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*',
  'HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*',
  'HKCU:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*'
)

function Assert-That([bool]$Condition, [string]$Name) {
  if ($Condition) { Write-Host "[PASS] $Name" -ForegroundColor Green }
  else { Write-Host "[FAIL] $Name" -ForegroundColor Red; $script:Failures++ }
}

function Get-TestProducts {
  Get-ItemProperty $UninstallRoots -ErrorAction SilentlyContinue |
    Where-Object { $_.DisplayName -match '^DistroAV(\s|$)' -or $_.DisplayName -match '^NDI 6 Runtime(\s|$)' }
}

function Test-NdiRuntimeInstalled {
  $dir = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager\Environment' -ErrorAction SilentlyContinue).NDI_RUNTIME_DIR_V6
  foreach ($path in @($dir, $env:NDI_RUNTIME_DIR_V6, $env:ProgramFiles, ${env:ProgramFiles(x86)})) {
    if (-not $path) { continue }
    if ((Test-Path (Join-Path $path 'Processing.NDI.Lib.x64.dll')) -or
        (Test-Path (Join-Path $path 'NDI\NDI 6 Runtime\v6\Processing.NDI.Lib.x64.dll'))) {
      return $true
    }
  }
  return $false
}

function Reset-TestMachine {
  foreach ($product in @(Get-TestProducts)) {
    $command = $product.UninstallString
    if (-not $command -or $command -notmatch '^\s*"([^"]*\\unins\d+\.exe)"\s*$') {
      throw "Cannot safely uninstall $($product.DisplayName) automatically. Remove it manually and retry."
    }
    $uninstaller = $Matches[1]
    if (-not (Test-Path -LiteralPath $uninstaller -PathType Leaf)) {
      throw "Uninstaller not found: $uninstaller"
    }
    Write-Host "Uninstalling $($product.DisplayName)..."
    $process = Start-Process -FilePath $uninstaller -ArgumentList '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART' -Wait -PassThru
    if ($process.ExitCode -ne 0) {
      throw "Uninstall failed for $($product.DisplayName), exit code $($process.ExitCode)."
    }
  }

  Get-NetFirewallRule -PolicyStore PersistentStore |
    Where-Object { $_.DisplayName -eq 'OBS - DistroAV' } |
    Remove-NetFirewallRule
}

function Invoke-Installer([string]$Name, [string[]]$ExtraArgs) {
  $log = Join-Path $TestRoot "$Name.log"
  $arguments = @('/VERYSILENT', '/NORESTART', '/SUPPRESSMSGBOXES',
    '/TASKS=installndi', "/DIR=`"$InstallDir`"", "/LOG=`"$log`"") + $ExtraArgs
  $process = Start-Process -FilePath $Installer -ArgumentList $arguments -Wait -PassThru
  if (-not (Test-Path -LiteralPath $log)) { throw "Installer log was not created: $log" }
  [pscustomobject]@{
    ExitCode = $process.ExitCode
    Log = Get-Content -LiteralPath $log -Raw
    LogPath = $log
  }
}

Write-Host "`n== Template checks =="
$src = Get-Content -LiteralPath $Template -Raw
Assert-That ($src -match 'if not WizardSilent and \(CurPageID = wpReady\)') 'interactive download is excluded from silent installs'
Assert-That ($src -match '(?s)function ShouldRunNDIInstaller.*?Result := [^\r\n]*NDIRuntimeDownloaded') 'execution requires a completed download'
$code = ($src -split '\r?\n' | Where-Object { $_ -notmatch '^\s*(//|;)' }) -join "`n"
$foreignUrls = @([regex]::Matches($code, 'https?://[^\s''"]+').Value | Where-Object { $_ -and $_ -notmatch '^https://distroav\.org/' })
Assert-That ($foreignUrls.Count -eq 0) "only distroav.org URLs are used $foreignUrls"
Assert-That ($src -match 'CreateDownloadPage') 'uses built-in CreateDownloadPage'
Assert-That ($src -match 'INSTALLNDI') 'silent runtime install is opt-in'

if ($Installer) {
  if ($ExpectNdiDownloadFailure -and -not $AllowNdiInstall) {
    throw '-ExpectNdiDownloadFailure requires -AllowNdiInstall because the runtime could be downloaded if the VM is online.'
  }
  if (-not [Environment]::Is64BitOperatingSystem -or -not [Environment]::Is64BitProcess) {
    throw 'Runtime tests require 64-bit Windows and 64-bit PowerShell.'
  }
  $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
  $principal = [Security.Principal.WindowsPrincipal]::new($identity)
  if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Runtime tests require an elevated PowerShell session on a disposable VM.'
  }
  $Installer = (Resolve-Path -LiteralPath $Installer).Path
  if ($Reset) { Reset-TestMachine }

  $products = @(Get-TestProducts)
  $rules = @(Get-NetFirewallRule -PolicyStore PersistentStore | Where-Object { $_.DisplayName -eq 'OBS - DistroAV' })
  $defaultPlugin = Join-Path $env:ProgramData 'obs-studio\plugins\distroav\distroav.dll'
  if ($products.Count -ne 0 -or $rules.Count -ne 0 -or (Test-NdiRuntimeInstalled) -or (Test-Path -LiteralPath $defaultPlugin)) {
    throw 'Machine is not clean. Use a disposable VM and -Reset, or remove DistroAV, NDI 6 Runtime, leftover plugin files and OBS - DistroAV firewall rules manually.'
  }

  $TestRoot = Join-Path ([IO.Path]::GetTempPath()) ("distroav-test-" + [guid]::NewGuid().ToString('N'))
  New-Item -ItemType Directory -Path $TestRoot | Out-Null
  $InstallDir = Join-Path $TestRoot 'plugin'
  Write-Host "Test files and logs: $TestRoot"

  Write-Host "`n== Clean install without NDI opt-in =="
  $first = Invoke-Installer 'clean' @()
  Assert-That ($first.ExitCode -eq 0) "clean installer exit code 0 (got $($first.ExitCode))"
  Assert-That ($first.Log -match 'silent install not requested, skipping') 'NDI skip logged'
  Assert-That ($first.Log -notmatch 'NDIRuntimeInstaller\.exe|silent install requested, downloading') 'no runtime download or execution logged'
  Assert-That (-not (Test-NdiRuntimeInstalled)) 'NDI Runtime remains absent'
  Assert-That (Test-Path (Join-Path $InstallDir 'distroav.dll')) 'plugin binary installed'
  Assert-That (@(Get-TestProducts | Where-Object { $_.DisplayName -eq 'DistroAV' }).Count -gt 0) 'DistroAV registered'
  if ($first.ExitCode -ne 0 -or $script:Failures -gt 0) {
    throw "Clean-install checks failed; upgrade not run. See $($first.LogPath)."
  }

  Write-Host "`n== Upgrade over the existing installation =="
  $upgradeArgs = @()
  if ($AllowNdiInstall -or $ExpectNdiDownloadFailure) { $upgradeArgs += '/INSTALLNDI' }
  else { $upgradeArgs += @('/INSTALLNDI', '/SKIPINSTALLNDI') } # skip must win
  $upgrade = Invoke-Installer 'upgrade' $upgradeArgs
  Assert-That ($upgrade.ExitCode -eq 0) "upgrade installer exit code 0 (got $($upgrade.ExitCode))"
  Assert-That (Test-Path (Join-Path $InstallDir 'distroav.dll')) 'plugin binary remains installed'
  Assert-That (@(Get-TestProducts | Where-Object { $_.DisplayName -eq 'DistroAV' }).Count -gt 0) 'DistroAV remains registered'
  if ($ExpectNdiDownloadFailure) {
    Assert-That ($upgrade.Log -match 'NDI Runtime download failed') 'runtime download failure logged'
    Assert-That ($upgrade.Log -notmatch 'Filename: [^\r\n]*\\NDIRuntimeInstaller\.exe') 'failed download was not executed'
    Assert-That (-not (Test-NdiRuntimeInstalled)) 'NDI Runtime remains absent after download failure'
  }
  elseif ($AllowNdiInstall) {
    Assert-That ($upgrade.Log -match 'silent install requested, downloading') 'runtime download requested'
    Assert-That ($upgrade.Log -match 'NDI Runtime: checksum verified\.') 'runtime checksum verified'
    Assert-That ($upgrade.Log -match 'NDI Runtime: signature verified for Vizrt AG\.') 'runtime publisher signature verified'
    Assert-That ($upgrade.Log -match '(?s)Filename: [^\r\n]*\\NDIRuntimeInstaller\.exe.*?Process exit code: 0') 'runtime installer executed successfully'
    Assert-That (Test-NdiRuntimeInstalled) 'NDI Runtime installed'
    if ($upgrade.ExitCode -eq 0 -and (Test-NdiRuntimeInstalled)) {
      $again = Invoke-Installer 'runtime-present' @('/INSTALLNDI')
      Assert-That ($again.ExitCode -eq 0) 'repeat installer exit code 0'
      Assert-That ($again.Log -match 'NDI Runtime: already latest') 'latest runtime detected'
      Assert-That ($again.Log -notmatch 'NDIRuntimeInstaller\.exe|silent install requested, downloading') 'latest runtime not downloaded or executed again'
      $forced = Invoke-Installer 'runtime-forced' @('/FORCEINSTALLNDI')
      Assert-That ($forced.ExitCode -eq 0) 'forced installer exit code 0'
      Assert-That ($forced.Log -match '(?s)Filename: [^\r\n]*\\NDIRuntimeInstaller\.exe.*?Process exit code: 0') 'forced install runs over the latest runtime'
      Assert-That (Test-NdiRuntimeInstalled) 'NDI Runtime remains installed'
    }
  }
  else {
    Assert-That ($upgrade.Log -notmatch 'NDIRuntimeInstaller\.exe|silent install requested, downloading') 'upgrade did not download or run NDI Runtime'
    Write-Host 'Real NDI Runtime installation skipped; use -AllowNdiInstall to accept its license and test it.'
  }
  Write-Host "DistroAV remains installed in $InstallDir; logs remain in $TestRoot."
}
elseif ($Reset -or $AllowNdiInstall -or $ExpectNdiDownloadFailure) {
  throw '-Reset, -AllowNdiInstall and -ExpectNdiDownloadFailure require -Installer.'
}
else {
  Write-Host "`nNo -Installer given: skipping runtime checks."
}

if ($script:Failures -gt 0) { throw "$($script:Failures) check(s) failed." }
Write-Host 'All checks passed.' -ForegroundColor Green
