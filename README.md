# openTHX

A personal replacement for Razer THX Spatial Audio: a Flutter app and an
engine that host THX's own `RZTHXHPAPO.dll` (your copy, personal use only)
with per-app modes, profiles and EQ. Findings: [FINDINGS.md](FINDINGS.md).

## Linux (Arch + PipeWire)

The engine runs natively on PipeWire and the THX DLL under Wine
([docs/LINUX_PORT.md](docs/LINUX_PORT.md)). Before leaving Windows, run
`packaging\windows\export_for_linux.ps1` and copy its folder over. Then:

```bash
packaging/linux/setup.sh --import ~/openthx-linux
```

`--dry-run` shows what it would do. Install, update, uninstall, the Hyprland
rice (Waybar, rofi, mako, wallust) and troubleshooting:
[docs/LINUX_SETUP.md](docs/LINUX_SETUP.md).
