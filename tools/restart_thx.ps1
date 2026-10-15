# Restart Razer THX Spatial's service. With -Full, also restart Windows Audio so
# the THX effect is loaded again into every audio stream; that breaks streams
# that are playing, so apps need pause/play afterwards. Needs elevation.
param([switch]$Full)
$ErrorActionPreference = 'Stop'

Write-Host 'Restarting THX service (RzThxSrv)...'
Restart-Service -Name RzThxSrv -Force

if ($Full) {
    Write-Host 'Restarting Windows Audio (Audiosrv)...'
    Restart-Service -Name Audiosrv -Force
}

Get-Service RzThxSrv, Audiosrv | Format-Table Name, Status -AutoSize
