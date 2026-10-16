# openTHX

A personal replacement for Razer THX Spatial Audio: a Flutter app and an
engine that host THX's own `RZTHXHPAPO.dll` (your copy, personal use only)
with per-app modes, profiles and EQ. Findings: [FINDINGS.md](FINDINGS.md).

## Windows

Unzip `openTHX-windows.zip` (built by `packaging\windows\make_zip.ps1`) and
run `openthx.exe`. In the audio tab, `[ system ]` › **check setup (windows)**
lists what openTHX needs (VB-Cable, cable at 7.1, engine, THX DLL, profiles,
output device, Windows output on the cable) and fixes only what is missing,
asking first before admin rights, a download or a reboot. The same check from
a shell: `packaging\windows\check_setup.ps1 [-Fix]`.

## Linux (Arch + PipeWire)

The engine runs natively on PipeWire and the THX DLL under Wine
([docs/LINUX_PORT.md](docs/LINUX_PORT.md)). Before leaving Windows, run
`packaging\windows\export_for_linux.ps1` and copy its folder over. Then:

```bash
packaging/linux/setup.sh --import ~/openthx-linux
```

`--dry-run` shows what it would do, `--check` what is missing (the app's
**check setup (linux)** button runs it). Install, update, uninstall, the Hyprland
rice (Waybar, rofi, mako, wallust) and troubleshooting:
[docs/LINUX_SETUP.md](docs/LINUX_SETUP.md).
