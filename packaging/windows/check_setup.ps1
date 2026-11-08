# Checks everything openTHX needs on Windows and, with -Fix, fixes only what
# is missing or wrong. Called by the app (audio tab, [ system ] box); works on
# its own too. Prints one JSON line: a list of
#   { id, name, ok, detail, fix, needs }
# where fix says what -Fix would do ("" when it cannot) and needs lists
# "admin", "download" and/or "reboot". Exit code 0 when everything is ok.
#
#   powershell -ExecutionPolicy Bypass -File packaging\windows\check_setup.ps1 [-Fix [-Only cable,dll]]
#
# -Root and -Cable point the checks elsewhere (tests: a copied folder with
# files removed, a cable name that does not exist).
param(
    [switch]$Fix,
    [string]$Only = '',  # comma-separated ids
    [string]$Root = '',
    [string]$Cable = 'VB-Audio Virtual Cable'  # the driver's name, after every cable endpoint's own
)
$ErrorActionPreference = 'Stop'
$onlyIds = @($Only -split ',' | Where-Object { $_ })

# The openTHX folder: the one holding engine\ (this script is in
# packaging\windows\ both in the repo and in the portable zip).
if (-not $Root) { $Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot) }
$dllSha = '64eebc3ce32c592720dfe795f13099d5191e64b435f8409f30cc268e8b0ea86c'
$vbUrl = 'https://download.vb-audio.com/Download_CABLE/VBCABLE_Driver_Pack45.zip'
$razerKey = 'HKLM:\SOFTWARE\RAZER\THX Spatial\Settings\Devices'
$profiles = Join-Path $Root 'profiles'

# Active audio endpoints from the registry: name as Windows shows it
# ("Headphones (Px7 S3)") and channel count of the shared-mode format.
function Get-Endpoints([string]$flow) {
    $key = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\$flow"
    foreach ($d in Get-ChildItem $key) {
        if ((Get-ItemProperty $d.PSPath).DeviceState -ne 1) { continue }
        $p = Get-ItemProperty (Join-Path $d.PSPath 'Properties') -ErrorAction SilentlyContinue
        if (-not $p) { continue }
        $fmt = $p.'{f19f064d-082c-4e27-bc73-6882a1bb8e4c},0'
        [pscustomobject]@{
            Name     = '{0} ({1})' -f $p.'{a45c254e-df1c-4efd-8020-67d146a850e0},2', $p.'{b3f8fa53-0004-438e-9003-51a46e139bfc},6'
            Channels = if ($fmt) { [int]$fmt[10] } else { 0 }  # WAVEFORMATEX.nChannels after the 8-byte header
        }
    }
}

function Get-Sha([string]$path) {
    if (Test-Path $path) { (Get-FileHash -Algorithm SHA256 $path).Hash.ToLower() } else { '' }
}

function Item($id, $name, $ok, $detail, $fix = '', $needs = @()) {
    [pscustomobject]@{ id = $id; name = $name; ok = [bool]$ok; detail = $detail; fix = $fix; needs = @($needs) }
}

# Headphones openTHX plays to: real devices only, the Px7 first.
function Get-Outputs($render) {
    $real = @($render | Where-Object { $_.Name -notlike "*VB-Audio*" -and $_.Name -notlike '*THX Spatial*' -and $_.Name -notlike '*Hands-Free*' })
    @($real | Where-Object { $_.Name -like '*Px7*' } | Sort-Object { $_.Name.Length }) + @($real | Where-Object { $_.Name -notlike '*Px7*' })
}

function Test-All {
    $render = @(Get-Endpoints 'Render')
    $capture = @(Get-Endpoints 'Capture')
    # Found by the driver's name: setup renames the two ends "openTHX" and "openTHX Loopback".
    $in = $render | Where-Object { $_.Name -like "* ($Cable)" -and $_.Name -notlike 'CABLE In 16ch (*' } | Select-Object -First 1
    $out = $capture | Where-Object { $_.Name -like "* ($Cable)" } | Select-Object -First 1

    if ($in -and $out) { Item cable 'vb-cable' $true 'its input and output found' }
    else {
        Item cable 'vb-cable' $false 'not installed (no cable input/output devices)' `
            'download vb-audio''s official installer (vb-audio.com), install it as admin; a reboot may be needed' @('download', 'admin', 'reboot')
    }

    if (-not $in) { Item cable71 'cable at 7.1' $false 'needs vb-cable first' 'set after vb-cable is installed' }
    elseif ($in.Channels -ne 8) { Item cable71 'cable at 7.1' $false "$($in.Channels) channels" 'set the cable to 7.1 (8 channels, 24-bit)' }
    # Newer VB-Cable adds a second input openTHX does not use.
    elseif ($render | Where-Object { $_.Name -like "CABLE In 16ch ($Cable)" }) {
        Item cable71 'cable at 7.1' $false 'cable in 16ch is on: it can be picked by mistake' 'set the cable to 7.1, name it openthx and turn cable in 16ch off'
    }
    elseif ($in.Name -notlike 'openTHX (*' -or $out.Name -notlike 'openTHX Loopback (*') {
        Item cable71 'cable at 7.1' $false "named $($in.Name.ToLower())" 'set the cable to 7.1 and name it openthx and openthx loopback'
    }
    else { Item cable71 'cable at 7.1' $true '8 channels' }

    $engine = Join-Path $Root 'engine\openthx-engine.exe'
    if (Test-Path $engine) { Item engine 'engine' $true 'engine\openthx-engine.exe' }
    else { Item engine 'engine' $false 'engine\openthx-engine.exe missing' }

    $dll = Join-Path $Root 'thx\RZTHXHPAPO.dll'
    $sys = Join-Path $env:WINDIR 'System32\RZTHXHPAPO.dll'
    if ((Get-Sha $dll) -eq $dllSha) { Item dll 'thx dll' $true 'thx\RZTHXHPAPO.dll (sha-256 ok)' }
    else {
        $why = if (Test-Path $dll) { 'thx\RZTHXHPAPO.dll is a different build' } else { 'thx\RZTHXHPAPO.dll missing' }
        if ((Get-Sha $sys) -eq $dllSha) { Item dll 'thx dll' $false $why 'copy it from razer thx in system32' }
        else { Item dll 'thx dll' $false "$why; razer thx's copy is not there either" }
    }

    $razer = [bool](Get-ItemProperty $razerKey -Name HP_22AD -ErrorAction SilentlyContinue)
    $missing = @('device.pb', 'spatial.pb') | Where-Object { -not (Test-Path (Join-Path $profiles $_)) }
    if (-not $missing) { Item profiles 'profiles' $true 'device.pb and spatial.pb' }
    elseif ($missing -notcontains 'device.pb') { Item profiles 'profiles' $false 'spatial.pb missing' 'the engine builds it from device.pb when it restarts' }
    elseif ($razer) { Item profiles 'profiles' $false "$($missing -join ', ') missing" 'import them from razer thx' }
    else { Item profiles 'profiles' $false "$($missing -join ', ') missing and razer thx is not installed" }

    $file = Join-Path $profiles 'output.txt'
    $saved = if (Test-Path $file) { "$(Get-Content -TotalCount 1 $file)".Trim() } else { '' }
    $choices = @(Get-Outputs $render)
    $match = if ($saved) { $render | Where-Object { $_.Name -like "*$saved*" } | Select-Object -First 1 }
    if ($match) { Item output 'output device' $true $saved.ToLower() }
    # Chosen but switched off: kept (no fix), so setup never replaces it.
    elseif ($saved) { Item output 'output device' $false "$saved is not connected" }
    elseif ($choices) { Item output 'output device' $false 'none chosen' "play to $($choices[0].Name)" }
    else { Item output 'output device' $false 'no headphones or speakers connected' }
}

function Repair($item) {
    switch ($item.id) {
        'cable' {
            $dir = Join-Path $env:TEMP 'openthx-vbcable'
            if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
            New-Item -ItemType Directory $dir | Out-Null
            $zip = Join-Path $dir 'vbcable.zip'
            Invoke-WebRequest -UseBasicParsing -Uri $vbUrl -OutFile $zip
            Expand-Archive $zip (Join-Path $dir 'pack')
            $setup = Join-Path $dir 'pack\VBCABLE_Setup_x64.exe'
            # Held open read-only from the check to the end of the install, so
            # the file that was checked is the file that runs elevated.
            $lock = [IO.File]::Open($setup, 'Open', 'Read', 'Read')
            try {
                # Only VB-Audio's own signed installer gets the admin prompt.
                $sig = Get-AuthenticodeSignature $setup
                if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Subject -notmatch '(^|, )CN="?(VB-Audio|Vincent Burel)') {
                    throw "the downloaded vb-cable installer is not signed by VB-Audio ($($sig.Status)); not installing it"
                }
                # -i -h: VB-Audio's silent install. The UAC prompt is the admin step.
                $p = Start-Process $setup -ArgumentList '-i', '-h' -Verb RunAs -Wait -PassThru
                if ($p.ExitCode -ne 0) { throw "vb-cable setup failed (exit $($p.ExitCode))" }
            } finally { $lock.Close() }
        }
        'cable71' {
            & (Join-Path $Root 'host\cable_channels.exe') 8 24 | Out-Null
            if ($LASTEXITCODE -ne 0) { throw "windows did not accept the 7.1 format (exit $LASTEXITCODE)" }
        }
        'dll' {
            New-Item -ItemType Directory -Force (Join-Path $Root 'thx') | Out-Null
            Copy-Item -Force (Join-Path $env:WINDIR 'System32\RZTHXHPAPO.dll') (Join-Path $Root 'thx\RZTHXHPAPO.dll')
        }
        'profiles' {
            # spatial.pb alone: the engine builds it at its next start.
            if (Test-Path (Join-Path $profiles 'device.pb')) { return }
            $tmp = Join-Path $env:TEMP 'openthx-razer-export'
            if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
            # The engine reports on stderr, which 'Stop' would turn into an error.
            $ErrorActionPreference = 'Continue'
            & (Join-Path $Root 'engine\openthx-engine.exe') --export-razer $tmp 2>$null
            $ErrorActionPreference = 'Stop'
            if ($LASTEXITCODE -ne 0) { throw 'could not read razer thx settings' }
            New-Item -ItemType Directory -Force $profiles | Out-Null
            Copy-Item (Join-Path $tmp 'Devices\HP_22AD.pb') (Join-Path $profiles 'device.pb')
            $comm = Join-Path $tmp 'Devices\COM_22AD.pb'
            if ((Test-Path $comm) -and -not (Test-Path (Join-Path $profiles 'comm.pb'))) { Copy-Item $comm (Join-Path $profiles 'comm.pb') }
            Remove-Item -Recurse -Force $tmp
        }
        'output' {
            $pick = @(Get-Outputs @(Get-Endpoints 'Render'))[0].Name
            New-Item -ItemType Directory -Force $profiles | Out-Null
            [IO.File]::WriteAllText((Join-Path $profiles 'output.txt'), $pick)
        }
    }
}

$items = @(Test-All)
if ($Fix) {
    $errors = @{}
    $repaired = @{}
    foreach ($i in $items) {
        if ($i.ok -or -not $i.fix -or ($onlyIds -and $onlyIds -notcontains $i.id)) { continue }
        # The 7.1 format needs the cable installed in this same run.
        if ($i.id -eq 'cable71' -and -not (@(Test-All) | Where-Object { $_.id -eq 'cable' -and $_.ok })) { continue }
        try { Repair $i; $repaired[$i.id] = $true } catch { $errors[$i.id] = "$($_.Exception.Message)".ToLower() }
    }
    $items = @(Test-All)
    foreach ($i in $items) {
        if ($errors[$i.id]) { $i.detail = "fix failed: $($errors[$i.id])" }
        # A driver install that went through but is not there yet: Windows
        # loads new audio drivers only after a restart.
        elseif ($repaired[$i.id] -and -not $i.ok -and $i.id -in 'cable', 'cable71') {
            $i.detail = 'installed: restart windows, then run the check again'
            $i.needs = @('reboot')
        }
    }
}
ConvertTo-Json -Compress -Depth 3 @($items)
if ($items | Where-Object { -not $_.ok }) { exit 1 }
