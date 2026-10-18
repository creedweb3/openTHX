# openTHX on Arch Linux: setup

openTHX on Linux runs THX's own `RZTHXHPAPO.dll` under Wine, fed by PipeWire
(design: [LINUX_PORT.md](LINUX_PORT.md)). `packaging/linux/setup.sh` installs
and configures everything on an Arch + PipeWire machine, with or without the
Hyprland rice. It is safe to run again: it only changes what differs, backs up
configs it replaces, and asks before system changes.

## What you need

- Arch Linux with PipeWire (pipewire-pulse replaces PulseAudio if you still
  have it; pacman asks).
- This repo, cloned or copied from Windows.
- From Windows, made before leaving it: the folder written by
  `packaging\windows\export_for_linux.ps1` (run it with Razer THX still
  installed). It holds your profiles, the Razer THX snapshot (app modes,
  presets), your `RZTHXHPAPO.dll` and `openthx-thxhost.exe`. Without it the
  setup uses the repo's `thx/RZTHXHPAPO.dll` and `engine/openthx-thxhost.exe`
  (that file is built on Windows by `engine\build.cmd` and is not in git).
- The DLL must be the analysed build (SHA-256 `64eebc3c...0ea86c`); the
  setup refuses any other.

Personal use only: the DLL, presets and snapshot are Razer/THX files.

## Install

```bash
packaging/linux/setup.sh --import ~/openthx-linux
```

Without `--import` the repo's `profiles/` are installed (only if none are
installed yet). Try it first with `--dry-run`: it prints every command it
would run and changes nothing.

| Option | |
|---|---|
| `--import <dir>` | Windows export folder; replaces the installed profiles (old ones kept as `profiles.bak-<date>`) |
| `--dll <file>`, `--thxhost <file>` | take the DLL or the Wine host from somewhere else |
| `--app-bundle <dir>` | use a Flutter bundle built elsewhere (`app/build/linux/x64/release/bundle`) |
| `--no-app` | engine only; Waybar and rofi control still work |
| `--dry-run` | print, change nothing |
| `--yes` | take the default answer to every question |

What it does, in order:

1. Checks the DLL hash and finds the Wine host.
2. Packages: offers to enable `[multilib]` for `wine` (keeps
   `/etc/pacman.conf.openthx-<date>`), then `sudo pacman -S --needed` for the
   missing ones of `wine pipewire wireplumber pipewire-pulse base-devel
   pkgconf realtime-privileges jq libnotify`, plus `clang cmake ninja gtk3` to
   build the app.
3. Offers to add you to the `realtime` group (the engine and the THX thread
   run SCHED_FIFO). Log out and in once afterwards.
4. Builds the engine (`engine/linux/build.sh`, skipped when no source is
   newer than the last build) and installs it to
   `~/.local/opt/openthx/engine/openthx-engine`, the host to
   `~/.local/opt/openthx/openthx-thxhost.exe`.
5. Wine prefix `~/.local/share/openthx/wine` (`wineboot -i`, no Mono/Gecko,
   no audio or graphics driver), DLL in `drive_c/windows/system32`.
6. Profiles in `~/.local/opt/openthx/profiles` (import or repo copy; existing
   ones are kept).
7. PipeWire drop-in `openthx-upmix.conf` in `~/.config/pipewire/client.conf.d`
   and `pipewire-pulse.conf.d` (stereo apps stay stereo on the 7.1 sink);
   offers to restart pipewire-pulse.
8. App: builds it with Flutter (offers `flutter-bin` from the AUR through
   yay or paru when Flutter is missing), or uses `--app-bundle` or a bundle
   built earlier; installs it to `~/.local/opt/openthx/app` and the launcher
   `~/.local/share/applications/openthx.desktop`.
9. systemd user unit `openthx-engine.service`; offers to enable it (engine at
   every login). If already enabled it is restarted when files changed.
10. Rice: installs `~/.local/bin/openthx-ctl` and the link
    `~/.local/opt/openthx/setup.sh` (the app's check button runs it), checks your Waybar,
    Hyprland, mako and wallust configs for the openTHX entries. It does not
    edit them: it prints what is missing. The dotfiles repo (commit 50dcf02)
    has all of them and its `install.sh` links them.
11. Checks that the engine answers on 127.0.0.1:47800.

Replaced configs go to `~/.local/share/openthx/backup-<date>/`, mirroring
their place under `~`.

Then open openTHX from the launcher (or SUPER+A for the rofi picker, the
Waybar module for the playing app's mode) and pick your headphones on the
OUT tab: Windows device names do not match PipeWire's, so the imported
`output.txt` is kept only as `output.windows.txt`.

## Check

```bash
packaging/linux/setup.sh --check
```

Prints one `✓` / `✗` line per requirement (wine and `[multilib]`, PipeWire,
packages, the `realtime` group, the Wine prefix with the DLL, the installed
engine and host, profiles, PipeWire drop-ins, the app, the unit,
`openthx-ctl`, and the rice entries for the configs you have) and changes
nothing; exit code 1 when something is missing. The app's **check setup
(linux)** button in the audio tab's `[ system ]` box shows the same list and,
after one confirm, runs `setup.sh install --yes` in a terminal (kitty, foot,
alacritty, wezterm, konsole or xterm; `$TERMINAL` first) to fix only what is
missing. Rice entries stay manual: setup prints the lines to add.

## Package

Build both from the finished tree (engine, Wine host, DLL and Flutter bundle
built; they contain Razer's DLL, so keep them to yourself). Output goes to
`dist/`.

```sh
packaging/linux/make_tarball.sh      # dist/openTHX-linux-x86_64.tar.gz
```

- **Tarball + setup.sh**: unpack it on the Arch machine and run
  `./packaging/linux/setup.sh` (the same install as above, into
  `~/.local/opt/openthx`, without building anything).
- **Arch package**: put the tarball next to the PKGBUILD and build as a normal
  user: `cp dist/openTHX-linux-x86_64.tar.gz packaging/linux/ &&
  cd packaging/linux && makepkg -si` (or `pacman -U openthx-0.3-1-x86_64.pkg.tar.zst`).
  It installs to `/opt/openthx` with `openthx`, `openthx-ctl`, `openthx-icon`,
  `openthx-setup`, a desktop entry and the systemd user unit. Then, as your
  user, once: `openthx-setup` (the Wine prefix with the DLL), and optionally
  `systemctl --user enable --now openthx-engine`. Your profiles live in
  `~/.config/openthx/profiles` (copied from the package on first start).
  The package does not touch the PipeWire drop-ins or the realtime group:
  run `setup.sh` from the tarball for those.

## Update

```bash
git pull
packaging/linux/setup.sh
```

Rebuilds and reinstalls the engine and the app, restarts the unit, keeps your
profiles and the Wine prefix. A newer `openthx-thxhost.exe` comes from
Windows (`engine\build.cmd`) with `--thxhost`.

## Uninstall

```bash
packaging/linux/setup.sh uninstall
```

Stops and removes the unit, the engine, host, app, launcher, `openthx-ctl`
and the PipeWire drop-ins. Asks before deleting your profiles (default no)
and the Wine prefix (default yes). Packages, the `realtime` group, backups and
the openTHX lines in your rice configs stay; restart pipewire-pulse or log out
to drop the drop-in.

## Troubleshooting

- **Engine log**: `journalctl --user -u openthx-engine -f`. With the app
  starting the engine (unit off), its errors show in the app.
- **"THX host did not start"**: `wine` missing or the prefix broken. Run
  `WINEPREFIX=~/.local/share/openthx/wine wine ~/.local/opt/openthx/openthx-thxhost.exe </dev/null`;
  it should exit at once without errors. Delete the prefix and run the setup
  again to rebuild it.
- **No sound / wrong output**: pick the headphones on the OUT tab. Apps must
  play to the "openTHX" sink, which the engine makes the default; check with
  `wpctl status`.
- **Stereo apps sound thin or wrong**: the upmix drop-in is not active in
  pipewire-pulse. `systemctl --user restart pipewire-pulse`.
- **Crackles, xruns**: check `id -nG` lists `realtime` (log out and in after
  the setup). Bluetooth headphones at 44.1 kHz need Mode B (M5).
- **Waybar shows a dim "thx" / rofi says "busy"**: the openTHX window holds
  the control port (the engine serves one client); close it. "not running":
  `systemctl --user start openthx-engine`.
- **Two engines**: one started by the app and one by the unit fight over port
  47800. Quit the app's engine, or turn STARTS AT LOGIN on so the app uses the
  unit.
- **App does not open**: run `~/.local/opt/openthx/app/openthx` in a terminal
  to see its error. `OPENTHX_ENGINE` overrides the engine binary,
  `OPENTHX_ROOT` the install folder.
- **wine not found after enabling multilib**: `sudo pacman -Syu` and run the
  setup again.

## L7 listening check

L7 (LINUX_PORT.md section 6) needs the headphones and your ears, so it runs
on the Arch machine after the setup:

1. L4 first (`tools/linux_m4/run_l4.sh`, with `L4_KEEP=<dir>`): it proves the
   Linux output equals the Windows renders bit for bit and keeps the Linux
   recordings.
2. Play a Windows render and the matching Linux recording back to back on the
   headphones, openTHX off (bypass) so nothing is processed twice:
   `pw-cat -p --format f32 --rate 48000 --channels 2 <file>.f32`.
3. Then live: the same songs and a game in each mode (stereo, spatial,
   a game's environmental/competitive) against your memory of Windows, or
   against Windows recordings in `captures/`.

Pass: no audible difference. If L4 is bit-exact, L7 can only fail on things
L4 does not cover: device latency, xruns, wrong output device or sample rate.
