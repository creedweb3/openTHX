# Record the THX APO's own trace log from the real audio engine (audiodg).
# Starts an ETW session for DysonicsTraceLoggingProvider, waits until
# <dir>\trace.stop exists (or 90 s pass), then stops it and converts to XML.
# The APO only logs when HKLM\Software\RAZER\THX Spatial\Settings\EnableLogging
# is non-zero, so that value is set for the duration and restored afterwards.
# Needs an elevated PowerShell.
param([string]$Dir = $PSScriptRoot)

$ErrorActionPreference = 'Stop'
$provider = '{094B0643-10F9-44BC-8526-856D1DD7B670}'  # DysonicsTraceLoggingProvider in RZTHXHPAPO.dll
$key = 'HKLM:\Software\RAZER\THX Spatial\Settings'
$etl = Join-Path $Dir 'thx_real.etl'
$stopFile = Join-Path $Dir 'trace.stop'
Remove-Item $etl, $stopFile, (Join-Path $Dir 'thx_real.xml') -ErrorAction SilentlyContinue

$previous = (Get-ItemProperty $key -Name EnableLogging -ErrorAction SilentlyContinue).EnableLogging
Set-ItemProperty $key -Name EnableLogging -Value 1 -Type DWord
logman create trace openthx_apo -p $provider 0xffffffffffffffff 5 -o $etl -ets | Out-Null
Set-Content (Join-Path $Dir 'trace.started') 'ok'
try {
    $deadline = (Get-Date).AddSeconds(90)
    while (-not (Test-Path $stopFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
} finally {
    logman stop openthx_apo -ets | Out-Null
    if ($null -eq $previous) { Remove-ItemProperty $key -Name EnableLogging }
    else { Set-ItemProperty $key -Name EnableLogging -Value $previous -Type DWord }
}
tracerpt $etl -o (Join-Path $Dir 'thx_real.xml') -of XML -y | Out-Null
Set-Content (Join-Path $Dir 'trace.done') 'ok'
