# openTHX on macOS: setup

openTHX on macOS runs THX's own `RZTHXHPAPO.dll` under Wine, fed by CoreAudio
process taps (design: [MACOS_PORT.md](MACOS_PORT.md)). Apps play to your
headphones as usual; the engine taps each app there (the tapped original is
muted), runs it through THX in the Wine host and plays the mix on the same
headphones. No virtual device (BlackHole) is needed.
`packaging/macos/setup.sh` checks and installs what is needed; it is safe
to run again and fixes only what is missing.

Personal use only: the DLL, presets and snapshot are Razer/THX files. The
app has no Developer ID signature and is not notarised (it is ad-hoc
signed, so Apple Silicon runs it).

## What you need

- macOS 14.2 or newer (process taps). Apple Silicon works through Rosetta 2
  (Wine is x86_64); the DLL renders the same bits as on Windows there
  (MACOS_PORT.md, M0).
- `openTHX-macos.dmg` (built by `packaging/macos/make_dmg.sh`, below), or
  this repo with the engine built (`engine/macos/build.sh`),
  `engine/openthx-thxhost.exe` from Windows (`engine\build.cmd`) and your
  `thx/RZTHXHPAPO.dll` (SHA-256 `64eebc3c...0ea86c`; the setup refuses any
  other).
- Internet for the downloads (Rosetta, Wine, about 500 MB).

Homebrew and BlackHole are not needed. `setup.sh --with-blackhole` still
installs BlackHole 16ch (through [Homebrew](https://brew.sh)) for the
engine's optional `--sink BlackHole` / `--capture mix`.

## Install from the dmg

1. Open `openTHX-macos.dmg` and drag openTHX to Applications. Open it from
   Applications, not from the dmg (macOS would run a read-only copy).
2. First launch: right-click openTHX.app, Open, Open again in the dialog
   (no Developer ID, so a double-click only says it cannot be checked).
   On macOS 15 and later the first double-click may instead send you to
   System Settings > Privacy & Security > "Open Anyway", then back to the app.
3. In the app: audio tab > system > "check setup". It shows a ✓ / ✗ line per
   requirement (the output of `setup.sh --check`). "fix missing" runs
   `setup.sh install --yes` in Terminal; it asks for your password for
   Rosetta. It also clears the quarantine flag on openTHX.app, so later
   launches need no right-click.
4. Allow System Audio Recording: the first time openTHX captures an app,
   macOS asks once whether openTHX may record system audio. Allow it. If you
   declined, turn openTHX on in System Settings > Privacy & Security >
   Screen & System Audio Recording ("System Audio Recording Only"), then
   restart openTHX. Without it no app is captured.
5. Pick your headphones in the app and play something. The system output
   stays on the headphones.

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
| `--with-blackhole` | also install Homebrew's BlackHole 16ch (optional; needs Homebrew) |
| `--check` | report each requirement (✓ / ✗), change nothing; exit 1 if one is missing |
| `--dry-run` | print, change nothing |
| `--yes` | take the default answer to every question |

What it does, in order:

1. Finds the engine, the host and the DLL under `--root`, checks the DLL
   hash, clears the quarantine flag from the engine and the host when a
   download left it.
2. openTHX.app (the bundle the script runs from, else
   `/Applications/openTHX.app`): clears its quarantine flag
   (`xattr -dr com.apple.quarantine`).
3. Rosetta 2 on Apple Silicon: `softwareupdate --install-rosetta
   --agree-to-license`.
4. Only with `--with-blackhole`: Homebrew must be there (prints the install
   command otherwise), then `brew install --cask blackhole-16ch` (pkg
   installer, asks for your password) and an offer to restart coreaudiod.
5. Wine: Homebrew's `wine-stable` cask is disabled by Gatekeeper, so Gcenx's
   `wine-devel-11.18-osx64.tar.xz` from
   [Gcenx/macOS_Wine_builds](https://github.com/Gcenx/macOS_Wine_builds/releases)
   is downloaded. The version and its SHA-256 are pinned in `setup.sh`; any
   other file is refused. The hash is recorded in
   `~/Library/Application Support/openthx/wine-devel.sha256`, the app
   unpacked to `/Applications/Wine Devel.app` and un-quarantined.
6. Wine prefix `~/Library/Application Support/openthx/wine`: `wineboot -i`
   with no Mono/Gecko (`WINEDLLOVERRIDES="mscoree,mshtml="`), the Wine audio
   and graphics drivers off (the host never opens audio), the DLL in
   `drive_c/windows/system32`.
7. Profiles: copied to `~/Library/Application Support/openthx/profiles` if
   none are there yet; existing ones are kept.
8. LaunchAgent (only with `--login`): `com.openthx.engine.plist` running
   `engine/macos/openthx-engine --profiles <profiles>` with `WINEPREFIX` and
   `PATH` (Wine's bin) set, KeepAlive, loaded with `launchctl bootstrap`.
   Without `--login` the app starts the engine when it opens. The agent's
   engine is not started by the app, so macOS asks for System Audio
   Recording for the engine itself.
9. Check: starts the engine for 3 s and looks for "THX host up".

Every failure ends with what to do next. Exit codes: 0 done, 1 something
failed or (`--check`) is missing, 2 unknown argument.

By hand, the same thing:

```bash
xattr -dr com.apple.quarantine /Applications/openTHX.app
softwareupdate --install-rosetta --agree-to-license
```

```bash
curl -L -o /tmp/wine.tar.xz https://github.com/Gcenx/macOS_Wine_builds/releases/download/11.18/wine-devel-11.18-osx64.tar.xz
shasum -a 256 /tmp/wine.tar.xz   # must be the wine_sha in setup.sh
tar xf /tmp/wine.tar.xz -C /tmp && mv "/tmp/Wine Devel.app" /Applications/ && xattr -dr com.apple.quarantine "/Applications/Wine Devel.app"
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
(`control.token`, `icons/`, `apps/*.pb`), plus an Applications link. The
bundle is ad-hoc signed (`codesign --force --deep -s -`) after the files are
added, since Apple Silicon runs only signed code; there is no Developer ID,
so see "first launch" above. An ad-hoc signature changes with every build:
macOS may ask for System Audio Recording again after an update. Nobody here has a Mac yet; the scripts are
checked on GitHub's macOS runners (`.github/workflows/macos-packaging.yml`).

## Uninstall

```bash
launchctl bootout gui/$(id -u) ~/Library/LaunchAgents/com.openthx.engine.plist; rm ~/Library/LaunchAgents/com.openthx.engine.plist
rm -rf /Applications/openTHX.app ~/Library/Application\ Support/openthx ~/Library/Logs/openthx
rm -rf "/Applications/Wine Devel.app"
brew uninstall --cask blackhole-16ch   # only if you used --with-blackhole
```
