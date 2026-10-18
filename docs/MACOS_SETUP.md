# openTHX on macOS: setup

openTHX on macOS runs THX's own `RZTHXHPAPO.dll` under Wine, fed by CoreAudio
process taps (design: [MACOS_PORT.md](MACOS_PORT.md)). Apps play into a
virtual output device (BlackHole 16ch until openTHX ships its own driver),
the engine taps each app, runs it through THX in the Wine host and plays the
mix on your headphones. `packaging/macos/setup.sh` checks and installs what
is needed; it is safe to run again and fixes only what is missing.

Personal use only: the DLL, presets and snapshot are Razer/THX files. The
app is not signed or notarised.

## What you need

- macOS 14 or newer. Apple Silicon works through Rosetta 2 (Wine is x86_64);
  the DLL renders the same bits as on Windows there (MACOS_PORT.md, M0).
- `openTHX-macos.dmg` (built by `packaging/macos/make_dmg.sh`, below), or
  this repo with the engine built (`engine/macos/build.sh`),
  `engine/openthx-thxhost.exe` from Windows (`engine\build.cmd`) and your
  `thx/RZTHXHPAPO.dll` (SHA-256 `64eebc3c...0ea86c`; the setup refuses any
  other).
- [Homebrew](https://brew.sh), for BlackHole. The setup prints Homebrew's
  install command when it is missing; it does not run it (interactive).
- Internet for the downloads (Rosetta, BlackHole, Wine, about 500 MB).

## Install from the dmg

1. Open `openTHX-macos.dmg` and drag openTHX to Applications.
2. First launch: right-click openTHX.app, Open, Open again in the dialog
   (the app is unsigned, so a double-click only says it cannot be checked).
   On macOS 15 and later the first double-click may instead send you to
   System Settings > Privacy & Security > "Open Anyway", then back to the app.
3. In the app: audio tab > system > "check setup". It shows a ✓ / ✗ line per
   requirement (the output of `setup.sh --check`). "fix missing" runs
   `setup.sh install --yes` in Terminal; it asks for your password for the
   BlackHole installer and for Rosetta.
4. BlackHole: the device appears after coreaudiod restarts. The setup offers
   `sudo killall coreaudiod` (audio stops for a moment); declining it means
   a reboot before "BlackHole 16ch" shows up in Sound settings.
5. Per-app sound: the first time the engine taps an app, macOS asks once for
   "audio capture" consent (System Settings > Privacy & Security > Screen &
   System Audio Recording). Without it the engine falls back to
   `--capture mix` (BlackHole's input side as one app: no per-app THX modes).
6. Set the system output to "BlackHole 16ch" and pick your headphones in the
   app. The engine plays the processed mix on them.

The app's bundle holds everything under `openTHX.app/Contents/Resources` in
the repo's layout (`engine/`, `thx/`, `profiles/`, `packaging/macos/setup.sh`).
Your working copies live in `~/Library/Application Support/openthx/`:
`wine/` (the Wine prefix) and `profiles/` (copied from the bundle on the
first run and kept afterwards; the engine writes `output.txt` and `apps/`
there). Logs of the LaunchAgent: `~/Library/Logs/openthx/engine.log`.

## Manual commands

From the repo (after `engine/macos/build.sh`), or from the bundle with
`--root /Applications/openTHX.app/Contents/Resources`:

```bash
packaging/macos/setup.sh --dry-run
```

prints every command it would run and changes nothing. Then:

```bash
packaging/macos/setup.sh
```

| Option | |
|---|---|
| `--root <dir>` | folder holding `engine/`, `thx/`, `profiles/` (default: found from the script's location, repo or bundle) |
| `--login` | install the LaunchAgent: the engine at every login (`~/Library/LaunchAgents/com.openthx.engine.plist`) |
| `--check` | report each requirement (✓ / ✗), change nothing; exit 1 if one is missing |
| `--dry-run` | print, change nothing |
| `--yes` | take the default answer to every question |

What it does, in order:

1. Finds the engine, the host and the DLL under `--root`, checks the DLL
   hash, clears the quarantine flag from the engine and the host when a
   download left it.
2. Rosetta 2 on Apple Silicon: `softwareupdate --install-rosetta
   --agree-to-license`.
3. Homebrew: must be there (prints the install command otherwise).
4. BlackHole 16ch: `brew install --cask blackhole-16ch` (pkg installer, asks
   for your password), then offers to restart coreaudiod.
5. Wine: Homebrew's `wine-stable` cask is disabled by Gatekeeper, so the
   latest `wine-devel-<version>-osx64.tar.xz` from
   [Gcenx/macOS_Wine_builds](https://github.com/Gcenx/macOS_Wine_builds/releases)
   is downloaded, its SHA-256 checked against the release's digest (when the
   GitHub API gives one; otherwise the hash seen is recorded in
   `~/Library/Application Support/openthx/wine-devel.sha256`), unpacked to
   `/Applications/Wine Devel.app` and un-quarantined.
6. Wine prefix `~/Library/Application Support/openthx/wine`: `wineboot -i`
   with no Mono/Gecko (`WINEDLLOVERRIDES="mscoree,mshtml="`), the Wine audio
   and graphics drivers off (the host never opens audio), the DLL in
   `drive_c/windows/system32`.
7. Profiles: copied to `~/Library/Application Support/openthx/profiles` if
   none are there yet; existing ones are kept.
8. LaunchAgent (only with `--login`): `com.openthx.engine.plist` running
   `engine/macos/openthx-engine --profiles <profiles>` with `WINEPREFIX` and
   `PATH` (Wine's bin) set, KeepAlive, loaded with `launchctl bootstrap`.
   Without `--login` the app starts the engine when it opens.
9. Check: starts the engine for 3 s and looks for "THX host up".

By hand, the same thing:

```bash
softwareupdate --install-rosetta --agree-to-license
brew install --cask blackhole-16ch && sudo killall coreaudiod
```

```bash
url=$(curl -s https://api.github.com/repos/Gcenx/macOS_Wine_builds/releases/latest | grep -o 'https://[^"]*wine-devel-[^"]*-osx64.tar.xz' | head -1)
curl -L -o /tmp/wine.tar.xz "$url" && tar xf /tmp/wine.tar.xz -C /tmp && mv "/tmp/Wine Devel.app" /Applications/ && xattr -dr com.apple.quarantine "/Applications/Wine Devel.app"
```

```bash
export PATH="/Applications/Wine Devel.app/Contents/Resources/wine/bin:$PATH" WINEPREFIX="$HOME/Library/Application Support/openthx/wine" WINEDEBUG=-all
WINEDLLOVERRIDES="mscoree,mshtml=" wineboot -i
wine reg add 'HKCU\Software\Wine\Drivers' /v Audio /t REG_SZ /d '' /f
wine reg add 'HKCU\Software\Wine\Drivers' /v Graphics /t REG_SZ /d null /f
cp thx/RZTHXHPAPO.dll "$WINEPREFIX/drive_c/windows/system32/"
engine/macos/openthx-engine --profiles "$HOME/Library/Application Support/openthx/profiles"
```

## Build the dmg

On a Mac with Flutter and the Xcode command line tools, from the repo with
`engine/openthx-thxhost.exe` (built on Windows) and `thx/RZTHXHPAPO.dll`:

```bash
engine/macos/build.sh && (cd app && flutter build macos --release) && packaging/macos/make_dmg.sh
```

`dist/openTHX-macos.dmg` holds `openTHX.app` with the engine, the host, the
DLL, `setup.sh` and the repo's profiles without this PC's state
(`control.token`, `icons/`, `apps/*.pb`), plus an Applications link. No code
signing: see "first launch" above. Nobody here has a Mac yet; the scripts are
checked on GitHub's macOS runners (`.github/workflows/macos-packaging.yml`).

## Uninstall

```bash
launchctl bootout gui/$(id -u) ~/Library/LaunchAgents/com.openthx.engine.plist; rm ~/Library/LaunchAgents/com.openthx.engine.plist
rm -rf /Applications/openTHX.app ~/Library/Application\ Support/openthx ~/Library/Logs/openthx
brew uninstall --cask blackhole-16ch; rm -rf "/Applications/Wine Devel.app"
```
