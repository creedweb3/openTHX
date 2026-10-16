# Collects what openTHX on Linux needs from this Windows install into one
# folder (docs/LINUX_PORT.md sections 4 and 5): the profiles folder and a
# snapshot of Razer THX's own settings and app modes in profiles\razer,
# written by `openthx-engine --export-razer`. Run it before leaving Windows,
# with Razer THX still installed, then copy the folder to the Linux machine
# and run packaging/linux/setup.sh --import <folder> (or import_windows.sh) on it.
#
#   powershell -ExecutionPolicy Bypass -File packaging\windows\export_for_linux.ps1 [-Out D:\openthx-linux]

param([string]$Out = "$env:USERPROFILE\Desktop\openthx-linux")
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$engine = Join-Path $root 'engine\openthx-engine.exe'
if (-not (Test-Path $engine)) { throw "$engine not found" }

$profiles = Join-Path $Out 'profiles'
New-Item -ItemType Directory -Force $profiles | Out-Null
Copy-Item -Recurse -Force (Join-Path $root 'profiles\*') $profiles

# A fresh snapshot replaces any older one.
$razer = Join-Path $profiles 'razer'
if (Test-Path $razer) { Remove-Item -Recurse -Force $razer }
& $engine --export-razer $razer
if ($LASTEXITCODE -ne 0) { throw "openthx-engine --export-razer failed (exit $LASTEXITCODE)" }

# The Linux setup (packaging/linux/setup.sh --import) also takes the THX DLL
# and the Wine host from here: the host is built on Windows by engine\build.cmd.
Copy-Item -Force (Join-Path $root 'thx\RZTHXHPAPO.dll') $Out
$thxhost = Join-Path $root 'engine\openthx-thxhost.exe'
if (Test-Path $thxhost) { Copy-Item -Force $thxhost $Out }
else { Write-Warning "$thxhost not found: run engine\build.cmd, or the Linux setup needs --thxhost" }

Write-Host "Done: $Out (personal use only: it holds Razer/THX files)"

