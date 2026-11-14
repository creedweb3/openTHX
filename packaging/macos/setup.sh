#!/bin/bash
# openTHX setup for macOS, docs/MACOS_SETUP.md. Checks and installs what the
# engine and the Wine host need: Rosetta 2 (Apple Silicon), Wine (Gcenx's
# macOS build in /Applications), the private Wine prefix with your
# RZTHXHPAPO.dll, the profiles, no quarantine flag on openTHX.app and the
# engine, and with --login a LaunchAgent that starts the engine at every
# login. The engine captures each app on the headphones themselves (CoreAudio
# process taps, macOS 14.2+), so no virtual device is needed; BlackHole 16ch
# (and Homebrew to install it) only with --with-blackhole. Safe to run again:
# it fixes only what is missing. The app's "check setup" button runs this
# script from openTHX.app/Contents/Resources.
#
#   packaging/macos/setup.sh [install] [options]
#   packaging/macos/setup.sh --check     report each requirement (✓ / ✗) and
#                                        change nothing; exit 1 if one is missing
#
# Options:
#   --root <dir>       folder holding engine/, thx/ and profiles/ (default: found
#                      from this script: the repo, or openTHX.app/Contents/Resources)
#   --login            install the LaunchAgent (engine at every login)
#   --with-blackhole   also install Homebrew's BlackHole 16ch (optional: only for
#                      the engine's --sink BlackHole / --capture mix)
#   --dry-run          print what would change, change nothing
#   --yes              take the default answer to every question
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

action=install dry=0 yes=0 login=0 blackhole=0
while [ $# -gt 0 ]; do
    case $1 in
        install) action=install ;;
        --check) action=check ;;
        --root) root=$(cd "${2:?--root needs a folder}" && pwd -P); shift ;;
        --login) login=1 ;;
        --with-blackhole) blackhole=1 ;;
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
short() { local t='~'; printf '%s' "${1/#"$HOME"/$t}"; }   # macOS bash 3.2 keeps a \~ literally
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
# Process taps (the engine's per-app capture) need macOS 14.2.
taps_ok() {
    local maj min
    IFS=. read -r maj min _ <<<"$(sw_vers -productVersion 2>/dev/null || echo 0)"
    ((maj > 14 || (maj == 14 && ${min:-0} >= 2)))
}
# The openTHX.app this setup belongs to: the bundle it runs from, else
# /Applications/openTHX.app; nothing when neither (a run from the repo).
# A quarantined app opened from the dmg or Downloads runs from a read-only
# copy (App Translocation): that one is not it.
app_bundle() {
    case $root in
        */AppTranslocation/*) ;;
        *.app/Contents/Resources) printf '%s' "${root%/Contents/Resources}"; return 0 ;;
    esac
    if [ -d /Applications/openTHX.app ]; then printf '%s' /Applications/openTHX.app; fi
}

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
        die "$dll is not the analysed THX build (SHA-256 must be $dll_sha): copy RZTHXHPAPO.dll from C:\\Windows\\System32 of a PC with Razer's THX Spatial Audio, then run setup again"
    fi
    if ((missing)); then
        ((dry)) || die "build the engine (engine/macos/build.sh), copy openthx-thxhost.exe from Windows (engine\\build.cmd) and RZTHXHPAPO.dll (C:\\Windows\\System32) into $root, or pass --root"
        note "[dry-run] continuing without them"
    fi
    # A download or a dmg leaves the quarantine flag; the app's Gatekeeper
    # "open anyway" does not clear it on the engine it spawns.
    for f in "$engine" "$thxhost"; do
        if [ -f "$f" ] && quarantined "$f"; then
            run xattr -d com.apple.quarantine "$f" || die "cannot clear the quarantine flag on $f: drag openTHX to Applications, open it from there and run setup again"
            note "quarantine cleared: $(short "$f")"
        fi
    done
}

# An unsigned app from a dmg or a download keeps the quarantine flag: every
# launch goes through Gatekeeper and macOS may run it from a read-only copy.
step_app() {
    say "openTHX.app"
    local app
    app=$(app_bundle)
    case $root in
        */AppTranslocation/*) note "macOS runs this openTHX from a read-only copy: drag it to Applications, open it from there, run setup again" ;;
    esac
    if [ -z "$app" ]; then note "not in /Applications (fine when running from the repo)"; return 0; fi
    case $app in
        /Volumes/*) note "runs from the dmg: drag openTHX to Applications, open it from there, run setup again"; return 0 ;;
    esac
    if quarantined "$app"; then
        run xattr -dr com.apple.quarantine "$app" || die "cannot clear the quarantine flag: run  xattr -dr com.apple.quarantine \"$app\"  in Terminal"
        note "quarantine cleared: $(short "$app")"
        changed=1
    else
        note "not quarantined: $(short "$app")"
    fi
}

step_rosetta() {
    say "Rosetta 2"
    if ! on_arm; then note "Intel Mac: not needed"
    elif rosetta_ok; then note "installed"
    else
        # Wine's macOS builds are x86_64; Rosetta runs them on Apple Silicon.
        run softwareupdate --install-rosetta --agree-to-license || die "Rosetta 2 did not install: run  softwareupdate --install-rosetta --agree-to-license  in Terminal, then setup again"
    fi
}

# Homebrew and BlackHole: only with --with-blackhole. The engine taps each app
# on the headphones themselves; a virtual device is needed only for its
# --sink BlackHole or --capture mix.
step_homebrew() {
    say "Homebrew (for BlackHole only)"
    if brew_path; then
        note "$(command -v brew)"
    else
        note "not installed. Homebrew's own installer is interactive; run it first:"
        note '  /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"'
        ((dry)) || die "--with-blackhole needs Homebrew: install it with the line above, then run setup again (or leave out --with-blackhole: openTHX does not need BlackHole)"
    fi
}

step_blackhole() {
    say "BlackHole 16ch (optional virtual output device)"
    if blackhole_ok; then
        note "installed: $blackhole_driver"
    elif brew_path || ((dry)); then
        # The cask runs a pkg installer: macOS asks for your password.
        run brew install --cask blackhole-16ch || die "brew install --cask blackhole-16ch failed: see brew's message above, fix it and run setup again"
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
        if run sudo killall coreaudiod; then
            sleep 2
            blackhole_device && note "device present" || reboot_note=1
        else
            reboot_note=1
        fi
    else
        reboot_note=1
    fi
}

# Homebrew's wine-stable cask is disabled (Gatekeeper, 2026-09); Gcenx's
# macOS_Wine_builds ship a notarised "Wine Devel.app" (x86_64).
# The version openTHX was tested with, and its SHA-256, fixed here: a newer
# or changed download is never installed unseen. To move to another
# version, change both lines (the hash is the release asset's "digest").
wine_version=11.18
wine_sha=aa0ea4c82e636ae7bca2076387cb0a5affa26509ad13f119ecd0d62bd7ba6f82
wine_release() {
    printf '%s %s\n' "https://github.com/Gcenx/macOS_Wine_builds/releases/download/$wine_version/wine-devel-$wine_version-osx64.tar.xz" "$wine_sha"
}

step_wine() {
    say "Wine $(short "$wine_app")"
    if wine_ok; then
        note "installed: $("$wine_bin/wine" --version 2>/dev/null || echo "version unknown")"
        return 0
    fi
    local url='' want='' tmp tar got app
    read -r url want < <(wine_release) || true
    note "Wine $wine_version"
    if ((dry)); then
        note "[dry-run] download, verify SHA-256 ($want), extract, move to $wine_app, clear quarantine"
        return 0
    fi
    tmp=$(mktemp -d "${TMPDIR:-/tmp}/openthx-wine.XXXXXX")
    tar=$tmp/$(basename "$url")
    if [ -f "$root/wine/$(basename "$url")" ]; then  # the dmg carries it (make_dmg.sh): no download
        note "from the app: $(basename "$url")"
        cp "$root/wine/$(basename "$url")" "$tar" || { rm -rf "$tmp"; die "cannot copy Wine out of the app (disk full?): free space and run setup again"; }
    else
        note "downloading $url"
        curl -fL --proto '=https' --progress-bar -o "$tar" "$url" || { rm -rf "$tmp"; die "the Wine download failed: check the internet connection and run setup again"; }
    fi
    got=$(sha256 "$tar")
    # Quarantine is cleared below only because the file is exactly the pinned one.
    [ "$got" = "$want" ] || { rm -rf "$tmp"; die "$(basename "$tar"): SHA-256 $got is not the pinned $want; not installing it"; }
    note "SHA-256 matches the pinned Wine $wine_version"
    mkdir -p "$support"
    printf '%s  %s\n' "$got" "$(basename "$tar")" >"$wine_sha_file"
    tar xf "$tar" -C "$tmp" || { rm -rf "$tmp"; die "cannot unpack $(basename "$tar") (disk full?): free space and run setup again"; }
    app=$(find "$tmp" -maxdepth 2 -name '*.app' -type d | head -1)
    [ -n "$app" ] && [ -x "$app/Contents/Resources/wine/bin/wine" ] || die "no Wine app bundle inside $(basename "$tar"): report it; the pinned release changed"
    mv "$app" "$wine_app" || { rm -rf "$tmp"; die "cannot move Wine to $wine_app: check that /Applications is writable for your user (an admin account) and run setup again"; }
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
        run env WINEPREFIX="$prefix" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" wineboot -i || die "wineboot failed (the messages above say why): delete $(short "$prefix") and run setup again"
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
        restore_profiles "$root/profiles" "$profiles"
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
    # Paths go into XML: & < > escaped (a folder name may hold them).
    x() { printf '%s' "$1" | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g'; }
    # Local copies, escaped (the right-hand side still reads the global value).
    local agent_label="$(x "$agent_label")" engine="$(x "$engine")" profiles="$(x "$profiles")"
    local prefix="$(x "$prefix")" wine_bin="$(x "$wine_bin")" log_dir="$(x "$log_dir")"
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
        run launchctl bootstrap "gui/$(id -u)" "$agent" || die "launchctl bootstrap failed: log out and in (the agent loads at login), or run setup without --login"
        note "loaded; log in $(short "$log_dir/engine.log")"
        note "its engine asks macOS itself for System Audio Recording (System Settings > Privacy & Security > Screen & System Audio Recording)"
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
        note "fix what the lines above name, then run setup.sh --check"
        failed=1
    fi
    rm -f "$log"
}

# --- version: install, update or repair ---------------------------------------

# ver_cmp <a> <b>: prints 1, 0 or -1 as version a is newer, the same or older.
ver_cmp() {
    local IFS=. i a b
    a=($1) b=($2)
    for i in 0 1 2 3; do
        if ((10#${a[i]:-0} > 10#${b[i]:-0})); then echo 1; return 0; fi
        if ((10#${a[i]:-0} < 10#${b[i]:-0})); then echo -1; return 0; fi
    done
    echo 0
}

# A new openTHX.app dragged over the old one updates it (Finder replaces the
# app); setup then tells an update, a repair (same version: missing factory
# profiles come back) and a downgrade (asked first) apart and restarts the
# engine, which still runs the old binary. The profiles are never replaced.
# The installed version is $support/VERSION; this one is VERSION in
# Contents/Resources, or the app's pubspec in a repo checkout.
step_version() {
    local num='^[0-9]+(\.[0-9]+)*$'
    new_version=$(cat "$root/VERSION" 2>/dev/null || sed -n 's/^version: *\([0-9][0-9.]*\).*/\1/p' "$root/app/pubspec.yaml" 2>/dev/null || true)
    old_version=$(cat "$support/VERSION" 2>/dev/null || true)
    [[ $new_version =~ $num ]] || new_version=''
    [[ $old_version =~ $num ]] || old_version=''
    version_changed=0
    if [ -z "$old_version" ] && [ -d "$profiles" ]; then
        say "update the installed openTHX to ${new_version:-this version}: your profiles are kept"
        version_changed=1
    elif [ -z "$old_version" ]; then
        say "install openTHX $new_version"
    elif [ -z "$new_version" ]; then
        say "reinstall openTHX over $old_version: your profiles are kept"
        version_changed=1
    else
        case $(ver_cmp "$new_version" "$old_version") in
            0) say "repair openTHX $new_version: what is missing is installed again, your profiles are kept" ;;
            1) say "update openTHX $old_version -> $new_version: your profiles are kept"; version_changed=1 ;;
            *)
                say "downgrade openTHX $old_version -> $new_version"
                ask "the installed openTHX $old_version is newer: install the older $new_version anyway?" n ||
                    die "kept openTHX $old_version"
                version_changed=1
                ;;
        esac
    fi
}

# After an update the running engine is still the old binary.
step_restart() {
    ((version_changed)) || return 0
    say "engine on the new version"
    if agent_loaded; then
        run launchctl kickstart -k "gui/$(id -u)/$agent_label"
        note "restarted the LaunchAgent's engine"
    elif engine_running; then
        note "an engine started by the app runs the old files: quit openTHX and open it again"
    else
        note "not running: it starts with the app"
    fi
}

record_version() {
    if [ -z "$new_version" ] || ((dry)); then return 0; fi
    mkdir -p "$support"
    printf '%s\n' "$new_version" >"$support/VERSION"
    # The app's marker (app/lib/main.dart): setup ran for this version, so the
    # app does not run it again at its next start.
    local marker=${XDG_CONFIG_HOME:-$HOME/.config}/openthx/setup-started
    mkdir -p "$(dirname "$marker")"
    printf '%s' "$new_version" >"$marker"
}

# restore_profiles <from> <to>: copies the factory profiles missing in <to>
# (a repair); never replaces one that is there.
restore_profiles() {
    local f n=0
    for f in "$1"/device.pb "$1"/comm.pb "$1"/spatial.pb "$1"/games.txt "$1"/*_IMM.pb "$1"/*_COM.pb; do
        [ -f "$f" ] && [ ! -e "$2/${f##*/}" ] || continue
        run cp -p "$f" "$2/"
        n=$((n + 1))
    done
    ((n == 0)) || note "restored $n missing factory profile(s)"
}

install_all() {
    changed=0 reboot_note=0 failed=0
    check_system
    step_version
    find_sources
    step_app
    step_rosetta
    if ((blackhole)); then
        step_homebrew
        step_blackhole
    else
        say "BlackHole 16ch"
        note "not needed: openTHX captures apps on the headphones directly (--with-blackhole installs it anyway)"
    fi
    step_wine
    step_prefix
    step_profiles
    step_agent
    step_restart
    step_check
    record_version
    say "done"
    taps_ok || note "macOS $(sw_vers -productVersion 2>/dev/null || echo "?"): per-app capture needs macOS 14.2 or newer; update macOS (Software Update)"
    ((reboot_note)) && note "BlackHole: restart coreaudiod (sudo killall coreaudiod) or reboot before the device shows up"
    note "per-app sound: when openTHX first captures an app, macOS asks once to allow System Audio Recording; allow it (System Settings > Privacy & Security > Screen & System Audio Recording)"
    note "open openTHX from Applications (first time: right-click > Open, it has no Developer ID)"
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
    if taps_ok; then item 1 macos "$(sw_vers -productVersion 2>/dev/null || echo "?") on $(uname -m)"
    else item 0 macos "$(sw_vers -productVersion 2>/dev/null || echo "?"): per-app capture needs macOS 14.2 or newer (Software Update)"; fi

    local app
    app=$(app_bundle)
    case $root in
        */AppTranslocation/*) item 0 app "runs from a read-only copy macOS made: drag openTHX to Applications and open it from there" ;;
    esac
    if [ -z "$app" ]; then item 1 app "not in /Applications (fine when running from the repo)"
    else case $app in
        /Volumes/*) item 0 app "runs from the dmg: drag openTHX to Applications and open it from there" ;;
        *) if quarantined "$app"; then item 0 app "$(short "$app") quarantined (setup clears it)"
           else item 1 app "$(short "$app"), not quarantined"; fi ;;
    esac; fi

    if ! on_arm; then item 1 rosetta "Intel Mac: not needed"
    elif rosetta_ok; then item 1 rosetta "installed"
    else item 0 rosetta "not installed (setup installs it; or softwareupdate --install-rosetta --agree-to-license)"; fi

    # Optional: openTHX taps apps on the headphones; BlackHole only for --sink BlackHole / --capture mix.
    if ! blackhole_ok; then item 1 blackhole "not needed: openTHX captures apps on the headphones directly"
    elif blackhole_device; then item 1 blackhole "installed (optional; used only with the engine's --sink BlackHole)"
    else item 1 blackhole "installed (optional); device not up yet (sudo killall coreaudiod, or reboot)"; fi

    if wine_ok; then item 1 wine "$(short "$wine_app"), $("$wine_bin/wine" --version 2>/dev/null || echo "?")"
    else item 0 wine "$(short "$wine_app") missing (setup installs Wine $wine_version)"; fi

    if [ ! -f "$prefix/system.reg" ]; then item 0 "wine prefix" "$(short "$prefix") missing (setup creates it)"
    elif [ "$(sha256 "$prefix/drive_c/windows/system32/RZTHXHPAPO.dll")" != "$dll_sha" ]; then
        item 0 "wine prefix" "RZTHXHPAPO.dll missing or a different build (setup copies it)"
    elif ! wine_drivers_off; then item 0 "wine prefix" "audio/graphics drivers not off (setup turns them off)"
    else item 1 "wine prefix" "$(short "$prefix") with RZTHXHPAPO.dll"; fi

    if [ ! -x "$engine" ]; then item 0 engine "$(short "$engine") missing (engine/macos/build.sh)"
    elif [ ! -f "$thxhost" ]; then item 0 engine "$(short "$thxhost") missing (built on Windows by engine\\build.cmd)"
    elif quarantined "$engine" || quarantined "$thxhost"; then item 0 engine "quarantine flag set (setup clears it)"
    else item 1 engine "$(short "$engine")"; fi

    if [ ! -f "$dll" ]; then item 0 "thx dll" "$(short "$dll") missing (copy it from C:\\Windows\\System32 of a PC with Razer's THX Spatial Audio)"
    elif [ "$(sha256 "$dll")" != "$dll_sha" ]; then item 0 "thx dll" "not the analysed build (needs SHA-256 ${dll_sha:0:8}...)"
    else item 1 "thx dll" "$(short "$dll") (SHA-256 ok)"; fi

    local miss='' f
    for f in device.pb spatial.pb; do [ -f "$profiles/$f" ] || miss+="${miss:+ }$f"; done
    if [ -z "$miss" ]; then item 1 profiles "$(short "$profiles")"
    elif [ -d "$profiles" ]; then item 0 profiles "$(short "$profiles"): missing $miss (copy them from $(short "$root/profiles"))"
    else item 0 profiles "$(short "$profiles") missing (setup copies the bundled ones)"; fi

    if [ ! -f "$agent" ]; then item 1 "launch agent" "optional: not installed (setup.sh --login)"
    elif agent_loaded; then item 1 "launch agent" "loaded"
    else item 0 "launch agent" "$(short "$agent") installed but not loaded (setup.sh --login loads it)"; fi

    if engine_running; then item 1 "engine running" "pid $(pgrep -x -u "$(id -u)" openthx-engine | head -1)"
    else item 1 "engine running" "no (the app starts it)"; fi
    exit $bad
}

case $action in
    check) check_all ;;
    install) install_all ;;
esac
