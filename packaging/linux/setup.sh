#!/bin/bash
# openTHX setup for Arch Linux + PipeWire (+ Hyprland rice), docs/LINUX_SETUP.md.
# Installs what the engine, the Wine host and the app need, builds the engine,
# makes the private Wine prefix with your RZTHXHPAPO.dll, installs the profiles
# (or imports the Windows export), the PipeWire drop-ins, the systemd user
# unit, the app and openthx-ctl, and checks the rice config for the openTHX
# entries. Safe to run again: it only changes what differs, backs up configs
# it replaces and asks before system changes.
#
#   packaging/linux/setup.sh [install] [options]
#   packaging/linux/setup.sh uninstall [--dry-run] [--yes]
#   packaging/linux/setup.sh --prefix-only   only the per-user Wine prefix with the
#                                        DLL (what the openthx package needs)
#   packaging/linux/setup.sh --check     report each requirement (✓ / ✗) and
#                                        change nothing; exit 1 if one is missing
#
# Options:
#   --import <dir>       folder from packaging/windows/export_for_linux.ps1
#                        (profiles, Razer snapshot, DLL and host); replaces the
#                        installed profiles (old ones kept as profiles.bak-<date>)
#   --dll <file>         RZTHXHPAPO.dll (default: <import>/, then thx/)
#   --thxhost <file>     openthx-thxhost.exe (default: <import>/, then engine/)
#   --app-bundle <dir>   prebuilt Flutter bundle (build/linux/x64/release/bundle)
#   --no-app             engine only (Waybar/rofi control still works)
#   --dry-run            print what would change, change nothing
#   --yes                take the default answer to every question
set -euo pipefail

# Also through the link install leaves at ~/.local/opt/openthx/setup.sh.
repo=$(cd "$(dirname "$(readlink -f "$0")")/../.." && pwd)
root=$HOME/.local/opt/openthx           # same as packaging/linux/openthx-engine.service
prefix=$HOME/.local/share/openthx/wine  # docs/LINUX_PORT.md 3.6
unit=$HOME/.config/systemd/user/openthx-engine.service
dll_sha=64eebc3ce32c592720dfe795f13099d5191e64b435f8409f30cc268e8b0ea86c
stamp=$(date +%Y%m%d-%H%M%S)
backup_dir=$HOME/.local/share/openthx/backup-$stamp

action=install dry=0 yes=0 no_app=0 import='' dll='' thxhost='' bundle=''
while [ $# -gt 0 ]; do
    case $1 in
        install | uninstall) action=$1 ;;
        --check) action=check ;;
        --prefix-only) action=prefix ;;
        --import) import=${2:?--import needs a folder}; shift ;;
        --dll) dll=${2:?--dll needs a file}; shift ;;
        --thxhost) thxhost=${2:?--thxhost needs a file}; shift ;;
        --app-bundle) bundle=${2:?--app-bundle needs a folder}; shift ;;
        --no-app) no_app=1 ;;
        --dry-run) dry=1 ;;
        --yes) yes=1 ;;
        -h | --help) sed -n '2,/^set -euo/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown argument $1 (see --help)" >&2; exit 2 ;;
    esac
    shift
done

# Unpacked tarball or package: the Flutter bundle is app/ (openthx inside).
[ -n "$bundle" ] || [ ! -x "$repo/app/openthx" ] || bundle=$repo/app

say() { printf '\033[1m:: %s\033[0m\n' "$*"; }
note() { printf '   %s\n' "$*"; }
die() { printf 'setup: %s\n' "$*" >&2; exit 1; }
short() { printf '%s' "${1/#"$HOME"/\~}"; }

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

# backup <path>: copies it under $backup_dir before it is replaced.
backup() {
    [ -e "$1" ] || return 0
    local dst=$backup_dir${1#"$HOME"}
    run mkdir -p "$(dirname "$dst")"
    run cp -a "$1" "$dst"
    note "backed up $(short "$1") to $(short "$backup_dir")"
}

# put <mode> <src> <dst>: installs src as dst unless they are equal.
# put_config also backs up a different dst first.
put() {
    if [ -f "$3" ] && cmp -s "$2" "$3"; then note "up to date: $(short "$3")"; return 0; fi
    run install -Dm"$1" "$2" "$3"
    note "installed $(short "$3")"
    changed=1
}
put_config() {
    if [ -f "$3" ] && ! cmp -s "$2" "$3"; then backup "$3"; fi
    put "$@"
}

user_systemd() { systemctl --user "$@" 2>/dev/null; }
engine_active() { user_systemd is-active --quiet openthx-engine.service; }
pkg_missing() { pacman -T "$@" 2>/dev/null || true; }  # prints the missing ones

# --- install ---------------------------------------------------------------

check_system() {
    [ "$(id -u)" != 0 ] || die "run as your user, not root (it uses sudo where needed)"
    command -v pacman >/dev/null || die "pacman not found: this script is for Arch Linux"
    ((dry)) && say "dry run: nothing is changed"
    return 0
}

# The DLL and the Wine host come from the Windows side: the DLL is the user's
# own copy (checked against the analysed build, thx_apo.cpp depends on its
# offsets), the host is built by engine\build.cmd with llvm-mingw.
# first_file <name> <repo folder>: <import>/<name> if there, else the repo's.
first_file() {
    if [ -n "$import" ] && [ -f "$import/$1" ]; then echo "$import/$1"; else echo "$2/$1"; fi
}

find_sources() {
    say "THX DLL and Wine host"
    [ -n "$dll" ] || dll=$(first_file RZTHXHPAPO.dll "$repo/thx")
    [ -f "$dll" ] || die "RZTHXHPAPO.dll not found: pass --dll <file> (copy it from Windows, C:\\Windows\\System32)"
    [ "$(sha256sum "$dll" | cut -d' ' -f1)" = "$dll_sha" ] ||
        die "$dll is not the analysed THX build (SHA-256 must be $dll_sha)"
    note "DLL: $(short "$dll") (SHA-256 ok)"

    [ -n "$thxhost" ] || thxhost=$(first_file openthx-thxhost.exe "$repo/engine")
    [ -f "$thxhost" ] || die "openthx-thxhost.exe not found: build it on Windows (engine\\build.cmd) and pass --thxhost <file>, or use --import with a folder from export_for_linux.ps1"
    note "host: $(short "$thxhost")"
}

step_packages() {
    say "packages"
    # wine lives in [multilib] on Arch.
    if ! pacman -Q wine >/dev/null 2>&1 && ! pacman-conf --repo-list | grep -qx multilib; then
        note "wine needs the [multilib] repository, which is off in /etc/pacman.conf"
        if ask "enable [multilib] in /etc/pacman.conf (a copy is kept as /etc/pacman.conf.openthx-$stamp)?"; then
            run sudo cp -a /etc/pacman.conf "/etc/pacman.conf.openthx-$stamp"
            run sudo sed -i '/^#\[multilib\]$/{s/^#//;n;s/^#//}' /etc/pacman.conf
            run sudo pacman -Sy
        else
            die "wine is needed: enable [multilib] and run this again"
        fi
    fi

    local want=(wine pipewire wireplumber pipewire-pulse base-devel pkgconf realtime-privileges jq libnotify)
    ((no_app)) || [ -n "$bundle" ] || want+=(clang cmake ninja gtk3)
    local missing
    read -r -a missing <<<"$(pkg_missing "${want[@]}" | tr '\n' ' ')"
    if [ ${#missing[@]} -eq 0 ]; then
        note "all installed"
    else
        note "missing: ${missing[*]}"
        # No --noconfirm: pacman asks itself, e.g. to replace pulseaudio with pipewire-pulse.
        run sudo pacman -S --needed "${missing[@]}"
    fi
}

# The engine raises its worker and the host's THX thread to SCHED_FIFO; on
# Arch that needs the realtime group (realtime-privileges).
step_realtime() {
    say "real-time scheduling"
    if id -nG | tr ' ' '\n' | grep -qx realtime; then
        note "$USER is in the realtime group"
    elif ask "add $USER to the realtime group (takes effect at the next login)?"; then
        run sudo gpasswd -a "$USER" realtime
        relogin=1
    else
        note "skipped: the engine runs without real-time priority (more xruns)"
    fi
}

# newer_than <file> <path...>: true when file is missing or a source file
# under the paths is newer than it.
newer_than() {
    local f=$1
    shift
    [ -e "$f" ] || return 0
    [ -n "$(find "$@" -type f \( -name '*.cpp' -o -name '*.h' -o -name '*.dart' -o -name '*.yaml' -o -name '*.txt' \) \
        -newer "$f" -print -quit 2>/dev/null)" ]
}
engine_sources=("$repo/engine/core" "$repo/engine/linux" "$repo/engine/thx_apo.cpp" "$repo/engine/thx_apo.h" "$repo/engine/thx_mfx_resampler.h")

step_engine() {
    say "engine"
    if newer_than "$repo/engine/linux/openthx-engine" "${engine_sources[@]}"; then
        run sh "$repo/engine/linux/build.sh"
    else
        note "build up to date"
    fi
    put 755 "$repo/engine/linux/openthx-engine" "$root/engine/openthx-engine"
    # engine/openthx-engine finds the host one folder up (engine/linux/main.cpp).
    put 644 "$thxhost" "$root/openthx-thxhost.exe"
}

wine_drivers_off() {
    grep -qx '"Audio"=""' "$prefix/user.reg" 2>/dev/null && grep -qx '"Graphics"="null"' "$prefix/user.reg" 2>/dev/null
}

step_wine() {
    say "Wine prefix $(short "$prefix")"
    if [ -f "$prefix/system.reg" ]; then
        note "exists"
    else
        run mkdir -p "$prefix"
        run env WINEPREFIX="$prefix" WINEDEBUG=-all WINEDLLOVERRIDES="mscoree,mshtml=" wineboot -i
    fi
    # No audio or graphics drivers inside the prefix (docs/LINUX_PORT.md 3.6).
    if wine_drivers_off; then
        note "audio and graphics drivers off"
    else
        run env WINEPREFIX="$prefix" WINEDEBUG=-all wine reg add 'HKCU\Software\Wine\Drivers' /v Audio /t REG_SZ /d '' /f
        run env WINEPREFIX="$prefix" WINEDEBUG=-all wine reg add 'HKCU\Software\Wine\Drivers' /v Graphics /t REG_SZ /d null /f
        run env WINEPREFIX="$prefix" wineserver -w
    fi
    put 644 "$dll" "$prefix/drive_c/windows/system32/RZTHXHPAPO.dll"
}

step_profiles() {
    say "profiles $(short "$root/profiles")"
    if [ -n "$import" ]; then
        if ask "replace the installed profiles with the Windows export in $(short "$import")?"; then
            if engine_active; then run systemctl --user stop openthx-engine.service; fi
            run sh "$repo/packaging/linux/import_windows.sh" "$import" "$root"
        fi
    elif [ -d "$root/profiles" ]; then
        note "kept (yours; --import replaces them)"
    else
        run mkdir -p "$root"
        run cp -R "$repo/profiles" "$root/profiles"
        note "installed the repo's profiles; pick the headphones in the app"
    fi
}

step_pipewire() {
    say "PipeWire drop-ins"
    local conf=$repo/engine/linux/conf/openthx-upmix.conf before
    before=$(cat "$HOME/.config/pipewire/pipewire-pulse.conf.d/openthx-upmix.conf" 2>/dev/null || true)
    put_config 644 "$conf" "$HOME/.config/pipewire/client.conf.d/openthx-upmix.conf"
    put_config 644 "$conf" "$HOME/.config/pipewire/pipewire-pulse.conf.d/openthx-upmix.conf"
    if [ "$before" != "$(cat "$conf")" ] && user_systemd is-active --quiet pipewire-pulse.service; then
        if ask "restart pipewire-pulse now so PulseAudio apps keep their channel layout (audio stops for a moment)?"; then
            run systemctl --user restart pipewire-pulse.service
        else
            note "takes effect at the next login"
        fi
    fi
}

step_app() {
    say "app"
    if ((no_app)); then note "skipped (--no-app)"; return 0; fi
    local built=$repo/app/build/linux/x64/release/bundle
    if [ -z "$bundle" ]; then
        if ! command -v flutter >/dev/null; then
            local aur=''
            for h in yay paru; do command -v "$h" >/dev/null && { aur=$h; break; }; done
            if [ -n "$aur" ] && ask "install Flutter from the AUR with $aur (flutter-bin) to build the app?"; then
                run "$aur" -S --needed flutter-bin
                [ -d /opt/flutter/bin ] && PATH=/opt/flutter/bin:$PATH
            fi
        fi
        if ! newer_than "$built/openthx" "$repo/app/lib" "$repo/app/linux" "$repo/app/pubspec.yaml"; then
            note "build up to date"
            bundle=$built
        elif command -v flutter >/dev/null || ((dry)); then
            if ((dry)); then
                note "[dry-run] (cd $(short "$repo/app") && flutter build linux --release)"
            else
                (cd "$repo/app" && flutter build linux --release)
            fi
            bundle=$built
        elif [ -x "$built/openthx" ]; then
            note "no Flutter: using the bundle built earlier in $(short "$built")"
            bundle=$built
        else
            note "skipped: no Flutter and no --app-bundle (the engine and openthx-ctl still work)"
            return 0
        fi
    fi
    if ! ((dry)) && [ ! -x "$bundle/openthx" ]; then die "$bundle has no openthx binary"; fi
    if [ -d "$root/app" ] && diff -rq "$bundle" "$root/app" >/dev/null 2>&1; then
        note "up to date: $(short "$root/app")"
    else
        run rm -rf "$root/app"
        run mkdir -p "$root"
        run cp -R "$bundle" "$root/app"
        note "installed $(short "$root/app")"
        changed=1
    fi
    put 644 "$repo/packaging/linux/openthx.desktop" "$HOME/.local/share/applications/openthx.desktop"
}

step_unit() {
    say "systemd user unit"
    put_config 644 "$repo/packaging/linux/openthx-engine.service" "$unit"
    if ((changed)); then run systemctl --user daemon-reload; fi
    if pgrep -x -u "$(id -u)" openthx-engine >/dev/null && ! engine_active; then
        note "an engine started by the app is running: quit it in the app first, or the unit's engine cannot take the control port"
    fi
    if user_systemd is-enabled --quiet openthx-engine.service; then
        if ((changed)) || ! engine_active; then
            run systemctl --user restart openthx-engine.service
            note "enabled; restarted with the new files"
        else
            note "enabled and running"
        fi
    elif ask "start the engine now and at every login?"; then
        run systemctl --user enable --now openthx-engine.service
    else
        note "not enabled: the app starts the engine when it opens"
    fi
}

# rice_check <file> <pattern> <what> <snippet>: reports a missing openTHX entry.
rice_check() {
    if [ ! -e "$1" ]; then return 0; fi
    rice_seen=1
    if grep -q -- "$2" "$1"; then
        note "ok: $3 ($(short "$1"))"
    else
        note "missing: $3 in $(short "$1"). Add:"
        printf '%s\n' "$4" | sed 's/^/       /'
        rice_missing=1
    fi
}

step_rice() {
    say "Hyprland rice"
    put 755 "$repo/packaging/linux/openthx-ctl" "$HOME/.local/bin/openthx-ctl"
    put 755 "$repo/packaging/linux/openthx-icon" "$HOME/.local/bin/openthx-icon"
    # The app's "check setup" button runs this script through this link.
    if [ "$(readlink "$root/setup.sh" 2>/dev/null)" != "$repo/packaging/linux/setup.sh" ]; then
        run mkdir -p "$root"
        run ln -sfn "$repo/packaging/linux/setup.sh" "$root/setup.sh"
    fi
    case ":$PATH:" in *":$HOME/.local/bin:"*) ;; *) note "~/.local/bin is not on PATH (Waybar and the bind use the full path)" ;; esac
    rice_seen=0 rice_missing=0
    local waybar=$HOME/.config/waybar/config.jsonc
    [ -e "$waybar" ] || waybar=$HOME/.config/waybar/config
    rice_check "$waybar" 'custom/openthx' "Waybar module" \
        '"custom/openthx" in "modules-right", and:
"custom/openthx": { "exec": "~/.local/bin/openthx-ctl bar", "return-type": "json", "interval": 5, "signal": 9, "on-click": "~/.local/bin/openthx-ctl cycle", "on-click-right": "~/.local/bin/openthx-ctl pick", "on-click-middle": "~/.local/bin/openthx-ctl toggle" },'
    rice_check "$HOME/.config/hypr/hyprland.conf" 'openthx-ctl pick' "rofi picker bind" \
        'bind = $mod, A, exec, ~/.local/bin/openthx-ctl pick
windowrule = float on, match:class ^(dev\.openthx\.openthx)$'
    local mako=$HOME/.config/wallust/templates/mako
    [ -e "$mako" ] || mako=$HOME/.config/mako/config
    rice_check "$mako" 'app-name=openthx' "mako rule" \
        '[app-name=openthx]
default-timeout=2500'
    rice_check "$HOME/.config/wallust/wallust.toml" 'openthx' "wallust colours for the app" \
        'openthx = { template = "openthx.json", target = "~/.config/openthx/colors.json" }
(templates/openthx.json: {"background": "{{background}}", "foreground": "{{foreground}}", "accent": "{{color4}}", "warn": "{{color1}}"})'
    if ((!rice_seen)); then
        note "no Waybar, Hyprland, mako or wallust config found: skipped"
    elif ((rice_missing)); then
        note "the dotfiles repo (commit 50dcf02) has all of these; its install.sh links them"
    fi
    for c in rofi notify-send; do command -v "$c" >/dev/null || note "$c not installed (openthx-ctl pick/notifications need it)"; done
}

step_check() {
    say "check"
    if ((dry)); then note "[dry-run] would check the engine on 127.0.0.1:47800"; return 0; fi
    if ! engine_active; then note "engine unit not running (start the app, or: systemctl --user start openthx-engine)"; return 0; fi
    local i
    for i in 1 2 3 4 5 6 7 8 9 10; do
        { exec 3<>/dev/tcp/127.0.0.1/47800; } 2>/dev/null && { exec 3<&- 3>&-; break; }
        sleep 1
    done
    if [ "$i" = 10 ]; then
        note "engine not answering on 127.0.0.1:47800: journalctl --user -u openthx-engine -e"
    else
        note "engine answers: $("$HOME/.local/bin/openthx-ctl" bar | jq -r .tooltip | head -1)"
    fi
}

install_all() {
    relogin=0 changed=0
    check_system
    find_sources
    step_packages
    step_realtime
    step_engine
    step_wine
    step_profiles
    step_pipewire
    step_app
    step_unit
    step_rice
    step_check
    say "done"
    [ -d "$backup_dir" ] && note "replaced configs are in $(short "$backup_dir")"
    ((relogin)) && note "log out and in once for the realtime group"
    note "open openTHX from the launcher, or $(short "$root/app/openthx")"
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
    if ! command -v pacman >/dev/null; then item 0 "arch linux" "pacman not found"; exit 1; fi
    local miss f ok

    if pacman -Q wine >/dev/null 2>&1; then item 1 wine "installed"
    elif pacman-conf --repo-list | grep -qx multilib; then item 0 wine "not installed"
    else item 0 wine "not installed; [multilib] is off in /etc/pacman.conf"; fi
    miss=$(pkg_missing pipewire wireplumber pipewire-pulse | paste -sd' ')
    if [ -z "$miss" ]; then item 1 pipewire "pipewire, wireplumber, pipewire-pulse"; else item 0 pipewire "missing: $miss"; fi
    miss=$(pkg_missing base-devel pkgconf realtime-privileges jq libnotify | paste -sd' ')
    if [ -z "$miss" ]; then item 1 "other packages" "base-devel, pkgconf, realtime-privileges, jq, libnotify"
    else item 0 "other packages" "missing: $miss"; fi
    if id -nG | tr ' ' '\n' | grep -qx realtime; then item 1 "realtime group" "$USER is in it"
    else item 0 "realtime group" "$USER is not in it"; fi

    if [ ! -f "$prefix/system.reg" ]; then item 0 "wine prefix" "$(short "$prefix") missing"
    elif [ "$(sha256sum "$prefix/drive_c/windows/system32/RZTHXHPAPO.dll" 2>/dev/null | cut -d' ' -f1)" != "$dll_sha" ]; then
        item 0 "wine prefix" "RZTHXHPAPO.dll missing or a different build"
    elif ! wine_drivers_off; then item 0 "wine prefix" "audio/graphics drivers not off"
    else item 1 "wine prefix" "$(short "$prefix") with RZTHXHPAPO.dll"; fi

    local built=$repo/engine/linux/openthx-engine
    if [ ! -x "$root/engine/openthx-engine" ]; then item 0 engine "not installed in $(short "$root/engine")"
    elif [ ! -f "$root/openthx-thxhost.exe" ]; then item 0 engine "openthx-thxhost.exe missing"
    elif [ -x "$built" ] && newer_than "$built" "${engine_sources[@]}"; then item 0 engine "sources changed since the build"
    elif [ -x "$built" ] && ! cmp -s "$built" "$root/engine/openthx-engine"; then item 0 engine "installed one differs from the build"
    else item 1 engine "$(short "$root/engine/openthx-engine")"; fi

    miss=''
    for f in device.pb spatial.pb; do [ -f "$root/profiles/$f" ] || miss+="${miss:+ }$f"; done
    if [ -z "$miss" ]; then item 1 profiles "device.pb, spatial.pb"; else item 0 profiles "missing: $miss"; fi

    ok=1
    for f in client.conf.d pipewire-pulse.conf.d; do
        cmp -s "$repo/engine/linux/conf/openthx-upmix.conf" "$HOME/.config/pipewire/$f/openthx-upmix.conf" || ok=0
    done
    if ((ok)); then item 1 "pipewire drop-ins" "openthx-upmix.conf"; else item 0 "pipewire drop-ins" "openthx-upmix.conf missing or old"; fi

    if ((!no_app)); then
        if [ -x "$root/app/openthx" ]; then item 1 app "$(short "$root/app")"; else item 0 app "not installed in $(short "$root/app")"; fi
    fi

    if ! cmp -s "$repo/packaging/linux/openthx-engine.service" "$unit"; then item 0 "systemd unit" "$(short "$unit") missing or old"
    elif ! user_systemd is-enabled --quiet openthx-engine.service; then item 0 "systemd unit" "not enabled"
    elif engine_active; then item 1 "systemd unit" "enabled, running"
    else item 1 "systemd unit" "enabled"; fi

    if cmp -s "$repo/packaging/linux/openthx-ctl" "$HOME/.local/bin/openthx-ctl"; then item 1 openthx-ctl "$(short "$HOME/.local/bin/openthx-ctl")"
    else item 0 openthx-ctl "$(short "$HOME/.local/bin/openthx-ctl") missing or old"; fi

    # Rice entries, only for the configs this machine has (as step_rice).
    local waybar=$HOME/.config/waybar/config.jsonc mako=$HOME/.config/wallust/templates/mako entry name file pat
    [ -e "$waybar" ] || waybar=$HOME/.config/waybar/config
    [ -e "$mako" ] || mako=$HOME/.config/mako/config
    for entry in "waybar|$waybar|custom/openthx" "hyprland bind|$HOME/.config/hypr/hyprland.conf|openthx-ctl pick" \
        "mako rule|$mako|app-name=openthx" "wallust|$HOME/.config/wallust/wallust.toml|openthx"; do
        IFS='|' read -r name file pat <<<"$entry"
        [ -e "$file" ] || continue
        if grep -q -- "$pat" "$file"; then item 1 "$name" "$(short "$file")"
        else item 0 "$name" "no openthx entry in $(short "$file") (setup prints the lines to add)"; fi
    done
    if command -v rofi >/dev/null; then item 1 rofi "installed"; else item 0 rofi "not installed (openthx-ctl pick needs it)"; fi
    exit $bad
}

# --- uninstall -------------------------------------------------------------

uninstall_all() {
    check_system
    say "engine and unit"
    if [ -f "$unit" ]; then
        run systemctl --user disable --now openthx-engine.service || true
        run rm -f "$unit"
        run systemctl --user daemon-reload
    fi
    pgrep -x -u "$(id -u)" openthx-engine >/dev/null && note "an engine started by the app is still running: quit it in the app"
    say "files"
    local f
    for f in "$root/engine" "$root/app" "$root/openthx-thxhost.exe" "$root/setup.sh" \
        "$HOME/.local/share/applications/openthx.desktop" "$HOME/.local/bin/openthx-ctl" \
        "$HOME/.config/pipewire/client.conf.d/openthx-upmix.conf" \
        "$HOME/.config/pipewire/pipewire-pulse.conf.d/openthx-upmix.conf"; do
        [ -e "$f" ] && { run rm -rf "$f"; note "removed $(short "$f")"; }
    done
    if [ -d "$root/profiles" ] && ask "delete your profiles and app modes in $(short "$root/profiles")?" n; then
        run rm -rf "$root/profiles"
    fi
    if [ -d "$prefix" ] && ask "delete the Wine prefix $(short "$prefix") (only openTHX uses it)?" y; then
        run rm -rf "$prefix"
    fi
    [ -d "$root" ] && run rmdir --ignore-fail-on-non-empty "$root"
    say "left in place"
    note "packages (wine, pipewire-pulse, realtime-privileges, ...) and the realtime group"
    note "backups in $(short "$HOME/.local/share/openthx")/backup-*, the profiles.bak-* folders"
    note "the openTHX entries in your Waybar, Hyprland, mako and wallust configs"
    note "restart pipewire-pulse (or log out) to drop the upmix drop-in"
}

prefix_only() {
    changed=0
    check_system
    find_sources
    step_wine
    say "done"
}

case $action in
    check) check_all ;;
    prefix) prefix_only ;;
    install) install_all ;;
    uninstall) uninstall_all ;;
esac
