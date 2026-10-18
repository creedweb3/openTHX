# Builds the portable Windows package dist\openTHX-windows.zip: the Flutter
# app (flutter build windows --release) plus the engine, the THX DLL, the
# helper tools, the profiles and the setup check, in one openTHX\ folder.
#
#   powershell -ExecutionPolicy Bypass -File packaging\windows\make_zip.ps1 [-App <Release folder>]
#
# -App defaults to app\build\windows\x64\runner\Release.

param([string]$App = '')
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $App) { $App = Join-Path $root 'app\build\windows\x64\runner\Release' }
if (-not (Test-Path (Join-Path $App 'openthx.exe'))) { throw "$App has no openthx.exe: run flutter build windows --release in app\" }

$dist = Join-Path $root 'dist'
$out = Join-Path $dist 'openTHX'
$zip = Join-Path $dist 'openTHX-windows.zip'
if (Test-Path $out) { Remove-Item -Recurse -Force $out }
New-Item -ItemType Directory -Force $out | Out-Null

Copy-Item -Recurse (Join-Path $App '*') $out
# Only what the app runs: not the engine's tests or older builds.
foreach ($f in 'engine\openthx-engine.exe', 'thx\RZTHXHPAPO.dll', 'tools\restart_thx.ps1', 'host\cable_channels.exe',
    'packaging\windows\check_setup.ps1') {
    $src = Join-Path $root $f
    if (-not (Test-Path $src)) { throw "$src not found" }
    New-Item -ItemType Directory -Force (Split-Path -Parent (Join-Path $out $f)) | Out-Null
    Copy-Item $src (Join-Path $out $f)
}
Copy-Item -Recurse (Join-Path $root 'profiles') (Join-Path $out 'profiles')

if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path $out -DestinationPath $zip
Write-Host "Done: $zip (personal use only: it holds the THX DLL)"

# The one-file installer, from the same staged tree (packaging\windows\openthx.iss).
$iscc = 'C:\Program Files (x86)\Inno Setup 6\ISCC.exe', "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe" | Where-Object { Test-Path $_ } | Select-Object -First 1
if ($iscc) {
    & $iscc /Q (Join-Path $PSScriptRoot 'openthx.iss')
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed ($LASTEXITCODE)" }
    Write-Host "Done: $(Join-Path $dist 'openTHX-setup.exe')"
} else {
    Write-Host "No installer: Inno Setup not found. Install it with: winget install JRSoftware.InnoSetup"
}
