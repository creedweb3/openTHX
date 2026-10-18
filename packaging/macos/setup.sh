#!/bin/bash
# openTHX setup for macOS, docs/MACOS_SETUP.md. Checks and installs what the
# engine and the Wine host need: Rosetta 2 (Apple Silicon), Homebrew, the
# BlackHole 16ch virtual device, Wine (Gcenx's macOS build in /Applications),
# the private Wine prefix with your RZTHXHPAPO.dll, the profiles, and with
# --login a LaunchAgent that starts the engine at every login. Safe to run
# again: it fixes only what is missing. The app's "check setup" button runs
# this script from openTHX.app/Contents/Resources.
#
#   packaging/macos/setup.sh [install] [options]
#   packaging/macos/setup.sh --check     report each requirement (✓ / ✗) and
#                                        change nothing; exit 1 if one is missing
#
# Options:
#   --root <dir>   folder holding engine/, thx/ and profiles/ (default: found
#                  from this script: the repo, or openTHX.app/Contents/Resources)
#   --login        install the LaunchAgent (engine at every login)
#   --dry-run      print what would change, change nothing
#   --yes          take the default answer to every question
set -euo pipefail

# <root>/packaging/macos/setup.sh, in the repo and inside Contents/Resources.
root=$(cd "$(dirname "$0")/../.." && pwd -P)
support=$HOME/Library/Application\ Support/openthx
prefix=$support/wine                     # docs/MACOS_PORT.md
profiles=$support/profiles               # the engine writes here (output.txt, apps/)
wine_app=/Applications/Wine\ Devel.app   # Gcenx macOS_Wine_builds, wine-devel-*-osx64.tar.xz
wine_bin=$wine_app/Contents/Resources/wine/bin
wine_sha_file=$support/wine-devel.sha256
agent=$HOME/Library/LaunchAgents/com.openthx.engine.plist
agent_label=com.openthx.engine
log_dir=$HOME/Library/Logs/openthx
dll_sha=64eebc3ce32c592720dfe795f13099d5191e64b435f8409f30cc268e8b0ea86c
blackhole_driver=/Library/Audio/Plug-Ins/HAL/BlackHole16ch.driver

action=install dry=0 yes=0 login=0
while [ $# -gt 0 ]; do
    case $1 in
        install) action=install ;;
        --check) action=check ;;
        --root) root=$(cd "${2:?--root needs a folder}" && pwd -P); shift ;;
        --login) login=1 ;;
        --dry-run) dry=1 ;;
        --yes) yes=1 ;;
        -h | --help) sed -n '2,/^set -euo/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown argument $1 (see --help)" >&2; exit 2 ;;
    esac
    shift
done

engine=$root/engine/macos/openthx-engine
thxhost=$root/engine/openthx-thxhost.exe   # the engine finds it one folder up from itself
dll=$root/thx/RZTHXHPAPO.dll

say() { printf '\033[1m:: %s\033[0m\n' "$*"; }
note() { printf '   %s\n' "$*"; }
die() { printf 'setup: %s\n' "$*" >&2; exit 1; }
short() { printf '%s' "${1/#"$HOME"/\~}"; }
sha256() { shasum -a 256 "$1" 2>/dev/null | cut -d' ' -f1; }

# run <command...>: runs it, or prints it in a dry run.
run() {
    if ((dry)); then
        local a out=()
        for a in "$@"; do out+=("$(printf '%q' "$a")"); done
        note "[dry-run] ${out[*]}"
    else
        "$@"
    fi
}

# ask <question> [y|n]: 0 for yes. --yes takes the default; a dry run says yes
# so every step shows.
ask() {
    local def=${2:-y} ans
    if ((dry)); then note "[dry-run] would ask: $1 (assuming yes)"; return 0; fi
    if ((yes)); then note "$1 -> $def (--yes)"; [ "$def" = y ]; return; fi
    read -r -p "   $1 [$([ "$def" = y ] && echo Y/n || echo y/N)] " ans </dev/tty || ans=''
    [[ ${ans:-$def} == [yY]* ]]
}

# put <mode> <src> <dst>: installs src as dst unless they are equal.
put() {
    if [ -f "$3" ] && cmp -s "$2" "$3"; then note "up to date: $(short "$3")"; return 0; fi
    run mkdir -p "$(dirname "$3")"
    run install -m "$1" "$2" "$3"
    note "installed $(short "$3")"
    changed=1
}

on_arm() { [ "$(uname -m)" = arm64 ]; }
rosetta_ok() { arch -x86_64 /usr/bin/true 2>/dev/null; }
brew_path() {
    command -v brew >/dev/null && return 0
    local b
    for b in /opt/homebrew/bin/brew /usr/local/bin/brew; do
        [ -x "$b" ] && { PATH=$(dirname "$b"):$PATH; return 0; }
    done
    return 1
}
blackhole_ok() { [ -d "$blackhole_driver" ]; }
blackhole_device() {
    # true once coreaudiod shows the device (after a coreaudiod restart or a reboot)
    system_profiler SPAudioDataType 2>/dev/null | grep -q "BlackHole 16ch"
}
wine_ok() { [ -x "$wine_bin/wine" ]; }
wine_path() { wine_ok && case ":$PATH:" in *":$wine_bin:"*) ;; *) PATH=$wine_bin:$PATH ;; esac; return 0; }
wine_env() { env WINEPREFIX="$prefix" WINEDEBUG=-all "$@"; }
wine_drivers_off() {
    grep -qx '"Audio"=""' "$prefix/user.reg" 2>/dev/null && grep -qx '"Graphics"="null"' "$prefix/user.reg" 2>/dev/null
}
agent_loaded() { launchctl print "gui/$(id -u)/$agent_label" >/dev/null 2>&1; }
engine_running() { pgrep -x -u "$(id -u)" openthx-engine >/dev/null; }
quarantined() { xattr -p com.apple.quarantine "$1" >/dev/null 2>&1; }

# --- install ---------------------------------------------------------------

check_system() {
    [ "$(uname -s)" = Darwin ] || die "this script is for macOS"
    [ "$(id -u)" != 0 ] || die "run as your user, not root (it uses sudo where needed)"
    ((dry)) && say "dry run: nothing is changed"
    return 0
}

# The engine is built on a Mac (engine/macos/build.sh) or comes inside the app
# bundle; the host is built on Windows by engine\build.cmd; the DLL is the
# user's own copy (thx_apo.cpp depends on this build's offsets).
find_sources() {
    say "engine, THX host and DLL in $(short "$root")"
    local f missing=0
    for f in "$engine" "$thxhost" "$dll"; do
        if [ -f "$f" ]; then note "found: $(short "$f")"; else note "missing: $(short "$f")"; missing=1; fi
    done
    if [ -f "$dll" ] && [ "$(sha256 "$dll")" != "$dll_sha" ]; then
        die "$dll is not the analysed THX build (SHA-256 must be $dll_sha)"
    fi
    if ((missing)); then
        ((dry)) || die "build the engine (engine/macos/build.sh), copy openthx-thxhost.exe from Windows (engine\\build.cmd) and RZTHXHPAPO.dll (C:\\Windows\\System32) into $root, or pass --root"
        note "[dry-run] continuing without them"
    fi
    # A download or a dmg leaves the quarantine flag; the app's Gatekeeper
    # "open anyway" does not clear it on the engine it spawns.
    for f in "$engine" "$thxhost"; do
        if [ -f "$f" ] && quarantined "$f"; then run xattr -d com.apple.quarantine "$f"; note "quarantine cleared: $(short "$f")"; fi
    done
}

step_rosetta() {
    say "Rosetta 2"
    if ! on_arm; then note "Intel Mac: not needed"
    elif rosetta_ok; then note "installed"
    else
        # Wine's macOS builds are x86_64; Rosetta runs them on Apple Silicon.
        run softwareupdate --install-rosetta --agree-to-license
    fi
}

step_homebrew() {
    say "Homebrew"
    if brew_path; then
        note "$(command -v brew)"
    else
        note "not installed. Homebrew's own installer is interactive; run it first:"
        note '  /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"'
        ((dry)) || die "Homebrew is needed for BlackHole (brew install --cask blackhole-16ch)"
    fi
}

step_blackhole() {
    say "BlackHole 16ch (the virtual output device apps play into)"
    if blackhole_ok; then
        note "installed: $blackhole_driver"
    elif brew_path || ((dry)); then
        # The cask runs a pkg installer: macOS asks for your password.
        run brew install --cask blackhole-16ch
        reboot_note=1
    else
        note "skipped: no Homebrew"
        return 0
    fi
    if blackhole_device; then
        note "device present"
    elif ((dry)) && ! blackhole_ok; then
        note "[dry-run] would offer to restart coreaudiod so the device appears"
    elif ask "restart coreaudiod now so the BlackHole 16ch device appears (audio stops for a moment)?"; then
        run sudo killall coreaudiod
        sleep 2
        blackhole_device && note "device present" || reboot_note=1
    else
        reboot_note=1
    fi
}

# Homebrew's wine-stable cask is disabled (Gatekeeper, 2026-09); Gcenx's
# macOS_Wine_builds ship a notarised "Wine Devel.app" (x86_64).
wine_release() {
    # Prints "<url> <sha256 or ->" for the latest wine-devel-*-osx64.tar.xz.
    # The SHA-256 is the asset's "digest" from the GitHub API (python3 reads
    # the JSON; without it only the URL is found and the hash gets recorded).
    local json url sha=-
    json=$(curl -fsSL https://api.github.com/repos/Gcenx/macOS_Wine_builds/releases/latest) || return 1
    url=$(printf '%s' "$json" | grep -o 'https://[^"]*wine-devel-[^"]*-osx64\.tar\.xz' | head -1)
    [ -n "$url" ] || return 1
    if command -v python3 >/dev/null; then
        sha=$(printf '%s' "$json" | python3 -c '
import json, sys
name = sys.argv[1]
for a in json.load(sys.stdin).get("assets", []):
    if a.get("name") == name and str(a.get("digest", "")).startswith("sha256:"):
        print(a["digest"][len("sha256:"):])
' "$(basename "$url")" 2>/dev/null) || sha=''
    fi
    printf '%s %s\n' "$url" "${sha:--}"
}

step_wine() {
    say "Wine $(short "$wine_app")"
    if wine_ok; then
        note "installed: $("$wine_bin/wine" --version 2>/dev/null || echo "version unknown")"
        return 0
    fi
    local url='' want='' tmp tar got app
    read -r url want < <(wine_release) || true
    if [ -z "$url" ]; then
        ((dry)) || die "could not find the latest wine-devel-*-osx64.tar.xz at github.com/Gcenx/macOS_Wine_builds"
        note "could not query the latest release (api.github.com); would download it"
        return 0
    fi
    note "latest: $url"
    if ((dry)); then
        note "[dry-run] download, verify SHA-256 (${want:--}), extract, move to $wine_app, clear quarantine"
        return 0
    fi
    tmp=$(mktemp -d "${TMPDIR:-/tmp}/openthx-wine.XXXXXX")
    tar=$tmp/$(basename "$url")
    curl -fL --progress-bar -o "$tar" "$url"
    got=$(sha256 "$tar")
    if [ "${want:--}" != - ]; then
        [ "$got" = "$want" ] || die "$(basename "$tar"): SHA-256 $got does not match the release's $want"
        note "SHA-256 matches the release"
    else
        note "the release publishes no SHA-256; recorded $got in $(short "$wine_sha_file")"
    fi
    mkdir -p "$support"
    printf '%s  %s\n' "$got" "$(basename "$tar")" >"$wine_sha_file"
    tar xf "$tar" -C "$tmp"
    app=$(find "$tmp" -maxdepth 2 -name '*.app' -type d | head -1)
    [ -n "$app" ] && [ -x "$app/Contents/Resources/wine/bin/wine" ] || die "no Wine app bundle inside $(basename "$tar")"
    mv "$app" "$wine_app"
    xattr -dr com.apple.quarantine "$wine_app" 2>/dev/null || true
    rm -rf "$tmp"
    note "installed $wine_app"
    changed=1
}

step_prefix() {
    say "Wine prefix $(short "$prefix")"
    if ! wine_ok && ! ((dry)); then note "skipped: no Wine"; return 0; fi
    wine_path   # these commands and the engine find wine on PATH
    if [ -f "$prefix/system.reg" ]; then
        note "exists"
    else
        run mkdir -p "$prefix"
        run env WINEPREFIX="$prefix" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" wineboot -i
    fi
    # No audio or graphics drivers inside the prefix: the host never opens audio.
    if wine_drivers_off; then
        note "audio and graphics drivers off"
    else
        run env WINEPREFIX="$prefix" WINEDEBUG=-all wine reg add 'HKCU\Software\Wine\Drivers' /v Audio /t REG_SZ /d '' /f
        run env WINEPREFIX="$prefix" WINEDEBUG=-all wine reg add 'HKCU\Software\Wine\Drivers' /v Graphics /t REG_SZ /d null /f
        run env WINEPREFIX="$prefix" wineserver -w
    fi
    if [ -f "$dll" ]; then
        put 644 "$dll" "$prefix/drive_c/windows/system32/RZTHXHPAPO.dll"
    else
        note "[dry-run] would install RZTHXHPAPO.dll into drive_c/windows/system32"
    fi
}

step_profiles() {
    say "profiles $(short "$profiles")"
    if [ -d "$profiles" ]; then
        note "kept (yours)"
    elif [ -d "$root/profiles" ]; then
        run mkdir -p "$support"
        run cp -R "$root/profiles" "$profiles"
        note "installed the bundled profiles; pick the headphones in the app"
    else
        note "missing: $(short "$root/profiles")"
    fi
}

agent_plist() {
    cat <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key>
	<string>$agent_label</string>
	<key>ProgramArguments</key>
	<array>
		<string>$engine</string>
		<string>--profiles</string>
		<string>$profiles</string>
	</array>
	<key>EnvironmentVariables</key>
	<dict>
		<key>WINEPREFIX</key>
		<string>$prefix</string>
		<key>WINEDEBUG</key>
		<string>-all</string>
		<key>PATH</key>
		<string>$wine_bin:/usr/bin:/bin:/usr/sbin:/sbin</string>
	</dict>
	<key>RunAtLoad</key>
	<true/>
	<key>KeepAlive</key>
	<true/>
	<key>ThrottleInterval</key>
	<integer>2</integer>
	<key>StandardOutPath</key>
	<string>$log_dir/engine.log</string>
	<key>StandardErrorPath</key>
	<string>$log_dir/engine.log</string>
</dict>
</plist>
EOF
}

step_agent() {
    say "LaunchAgent $(short "$agent")"
    if ! ((login)); then
        if [ -f "$agent" ]; then note "installed (kept; --login refreshes it)"; else note "not installed: the app starts the engine when it opens (--login for every login)"; fi
        return 0
    fi
    local tmp plist_changed=1
    tmp=$(mktemp "${TMPDIR:-/tmp}/openthx-agent.XXXXXX")
    agent_plist >"$tmp"
    if [ -f "$agent" ] && cmp -s "$tmp" "$agent"; then plist_changed=0; fi
    run mkdir -p "$log_dir"
    put 644 "$tmp" "$agent"
    rm -f "$tmp"
    if engine_running && ! agent_loaded; then
        note "an engine started by the app is running: quit it in the app first, or the agent's engine cannot take the control port"
    fi
    if agent_loaded && ! ((plist_changed)); then
        note "loaded and running"
    else
        # bootout + bootstrap re-reads the plist; kickstart alone would not.
        run launchctl bootout "gui/$(id -u)" "$agent" 2>/dev/null || true
        run launchctl bootstrap "gui/$(id -u)" "$agent"
        note "loaded; log in $(short "$log_dir/engine.log")"
    fi
}

step_check() {
    say "check: the engine starts"
    if ((dry)); then note "[dry-run] would run $(short "$engine") for 3 s and look for 'THX host up'"; return 0; fi
    if engine_running; then
        note "an engine is already running (the app's, or the LaunchAgent's): not started again"
        return 0
    fi
    [ -x "$engine" ] && wine_ok || { note "skipped: engine or Wine missing"; return 0; }
    local log pid rc=0
    log=$(mktemp "${TMPDIR:-/tmp}/openthx-check.XXXXXX")
    wine_env "$engine" --profiles "$profiles" >"$log" 2>&1 &
    pid=$!
    sleep 3
    if kill -0 "$pid" 2>/dev/null; then
        kill "$pid" 2>/dev/null; wait "$pid" 2>/dev/null || true
        if grep -q "THX host up" "$log"; then
            note "ok: $(grep -m1 "THX host up" "$log")"
        else
            note "still starting after 3 s (first Wine start is slow); last lines:"
            tail -5 "$log" | sed 's/^/       /'
        fi
    else
        wait "$pid" || rc=$?
        note "engine exited with $rc:"
        tail -8 "$log" | sed 's/^/       /'
        failed=1
    fi
    rm -f "$log"
}

install_all() {
    changed=0 reboot_note=0 failed=0
    check_system
    find_sources
    step_rosetta
    step_homebrew
    step_blackhole
    step_wine
    step_prefix
    step_profiles
    step_agent
    step_check
    say "done"
    ((reboot_note)) && note "BlackHole: restart coreaudiod (sudo killall coreaudiod) or reboot before the device shows up"
    note "per-app sound: macOS asks once for 'audio capture' consent when the engine first taps an app (System Settings > Privacy & Security > Screen & System Audio Recording)"
    note "open openTHX from Applications (first time: right-click > Open, it is not signed)"
    ((failed)) && exit 1
    exit 0
}

# --- check -----------------------------------------------------------------

# item <0|1> <name> <detail>: one "✓ name: detail" / "✗ name: detail" line
# (the app shows these).
item() {
    if [ "$1" = 1 ]; then printf '✓ %s: %s\n' "$2" "$3"; else printf '✗ %s: %s\n' "$2" "$3"; bad=1; fi
}

# Reports every requirement and changes nothing; exit 1 when one is missing.
check_all() {
    bad=0
    if [ "$(uname -s)" != Darwin ]; then item 0 macos "this is $(uname -s), not macOS"; exit 1; fi
    item 1 macos "$(sw_vers -productVersion 2>/dev/null || echo "?") on $(uname -m)"

    if ! on_arm; then item 1 rosetta "Intel Mac: not needed"
    elif rosetta_ok; then item 1 rosetta "installed"
    else item 0 rosetta "not installed (softwareupdate --install-rosetta --agree-to-license)"; fi

    if brew_path; then item 1 homebrew "$(command -v brew)"; else item 0 homebrew "not installed"; fi

    if ! blackhole_ok; then item 0 blackhole "not installed (brew install --cask blackhole-16ch)"
    elif blackhole_device; then item 1 blackhole "BlackHole 16ch device present"
    else item 0 blackhole "installed; device not up yet (sudo killall coreaudiod, or reboot)"; fi

    if wine_ok; then item 1 wine "$(short "$wine_app"), $("$wine_bin/wine" --version 2>/dev/null || echo "?")"
    else item 0 wine "$(short "$wine_app") missing"; fi

    if [ ! -f "$prefix/system.reg" ]; then item 0 "wine prefix" "$(short "$prefix") missing"
    elif [ "$(sha256 "$prefix/drive_c/windows/system32/RZTHXHPAPO.dll")" != "$dll_sha" ]; then
        item 0 "wine prefix" "RZTHXHPAPO.dll missing or a different build"
    elif ! wine_drivers_off; then item 0 "wine prefix" "audio/graphics drivers not off"
    else item 1 "wine prefix" "$(short "$prefix") with RZTHXHPAPO.dll"; fi

    if [ ! -x "$engine" ]; then item 0 engine "$(short "$engine") missing (engine/macos/build.sh)"
    elif [ ! -f "$thxhost" ]; then item 0 engine "$(short "$thxhost") missing (built on Windows by engine\\build.cmd)"
    elif quarantined "$engine" || quarantined "$thxhost"; then item 0 engine "quarantine flag set (setup clears it)"
    else item 1 engine "$(short "$engine")"; fi

    if [ ! -f "$dll" ]; then item 0 "thx dll" "$(short "$dll") missing"
    elif [ "$(sha256 "$dll")" != "$dll_sha" ]; then item 0 "thx dll" "not the analysed build"
    else item 1 "thx dll" "$(short "$dll") (SHA-256 ok)"; fi

    local miss='' f
    for f in device.pb spatial.pb; do [ -f "$profiles/$f" ] || miss+="${miss:+ }$f"; done
    if [ -z "$miss" ]; then item 1 profiles "$(short "$profiles")"; else item 0 profiles "$(short "$profiles"): missing $miss"; fi

    if [ ! -f "$agent" ]; then item 1 "launch agent" "optional: not installed (setup.sh --login)"
    elif agent_loaded; then item 1 "launch agent" "loaded"
    else item 0 "launch agent" "$(short "$agent") installed but not loaded"; fi

    if engine_running; then item 1 "engine running" "pid $(pgrep -x -u "$(id -u)" openthx-engine | head -1)"
    else item 1 "engine running" "no (the app starts it)"; fi
    exit $bad
}

case $action in
    check) check_all ;;
    install) install_all ;;
esac
