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
# Installed by the openthx package (this script in /opt/openthx, or the
# package there and no ~/.local/opt/openthx), install does only the per-user
# steps (Wine prefix, profiles in ~/.config/openthx, PipeWire drop-ins,
# enabling the unit) and --check checks the package's paths.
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
# The openthx package's folder. OPENTHX_PKG_DIR exists only to test the
# package mode without writing to /opt.
pkg_dir=${OPENTHX_PKG_DIR:-/opt/openthx}
if [ "$repo" = "$pkg_dir" ] || { [ -d "$pkg_dir/engine" ] && [ ! -d "$root" ]; }; then
    # /opt is root's: the package's files are used where they are, and the
    # per-user data lives where /usr/bin/openthx keeps it.
    pkg=1
    repo=$pkg_dir
    root=$HOME/.config/openthx
    unit=/usr/lib/systemd/user/openthx-engine.service
    engine_bin=$pkg_dir/engine/linux/openthx-engine
    host_bin=$pkg_dir/engine/openthx-thxhost.exe
    app_dir=$pkg_dir/app
    ctl=/usr/bin/openthx-ctl
    icon=/usr/share/icons/hicolor/512x512/apps/openthx.png
    setup_cmd=openthx-setup
else
    pkg=0
    engine_bin=$root/engine/openthx-engine
    host_bin=$root/openthx-thxhost.exe
    app_dir=$root/app
    ctl=$HOME/.local/bin/openthx-ctl
    icon=$HOME/.local/share/icons/hicolor/512x512/apps/openthx.png
    setup_cmd=$repo/packaging/linux/setup.sh
fi
reinstall="reinstall the openthx package (makepkg -si next to its PKGBUILD)"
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

# run <command...>: runs it, or prints it in a dry run. A failure stops setup
# naming the command, instead of set -e's silent exit.
run() {
    if ((dry)); then
        local a out=()
        for a in "$@"; do out+=("$(printf '%q' "$a")"); done
        note "[dry-run] ${out[*]}"
    else
        local rc=0
        "$@" || rc=$?
        ((rc == 0)) || die "'$*' failed (exit $rc): fix the cause shown above and run $(printf '%q' "$setup_cmd") again (finished steps are skipped)"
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

# engine_answers <tries>: true once the engine's control port takes a
# connection, trying once a second.
engine_answers() {
    local i
    for ((i = 1; i <= $1; i++)); do
        { exec 3<>/dev/tcp/127.0.0.1/47800; } 2>/dev/null && { exec 3<&- 3>&-; return 0; }
        ((i == $1)) || sleep 1
    done
    return 1
}

# --- install ---------------------------------------------------------------

check_system() {
    [ "$(id -u)" != 0 ] || die "running as root: run it again as your own user (it uses sudo where needed)"
    command -v pacman >/dev/null || die "pacman not found: this script is for Arch Linux (docs/LINUX_SETUP.md)"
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
        die "$dll is not the analysed THX build (SHA-256 must be $dll_sha): copy RZTHXHPAPO.dll from C:\\Windows\\System32 of a Windows machine with Razer THX and pass --dll <file>"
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
            die "wine is needed: enable [multilib] in /etc/pacman.conf and run this again"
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
    elif id -nG "$USER" | tr ' ' '\n' | grep -qx realtime; then
        note "$USER was added to the realtime group: log out and in once"
        relogin=1
    elif ! getent group realtime >/dev/null && ! ((dry)); then
        # Only realtime-privileges makes the group (the package depends on it; the tarball does not).
        note "no realtime group: sudo pacman -S realtime-privileges, then run this again"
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
        restore_profiles "$repo/profiles" "$root/profiles"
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
                (cd "$repo/app" && flutter build linux --release) ||
                    die "flutter build linux failed: fix the error above, or pass --app-bundle <folder> or --no-app"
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
    if ! ((dry)) && [ ! -x "$bundle/openthx" ]; then die "$bundle has no openthx binary: pass --app-bundle with the folder flutter build linux makes (build/linux/x64/release/bundle), or --no-app"; fi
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
    # Icon=openthx in the .desktop file finds this. The cache exists only when
    # the folder has an index.theme; then it must list the new icon.
    if cmp -s "$repo/packaging/linux/openthx.png" "$icon"; then
        note "up to date: $(short "$icon")"
    else
        put 644 "$repo/packaging/linux/openthx.png" "$icon"
        if command -v gtk-update-icon-cache >/dev/null && ! ((dry)); then
            gtk-update-icon-cache -q "$HOME/.local/share/icons/hicolor" 2>/dev/null || true
        fi
    fi
}

step_unit() {
    say "systemd user unit"
    if ((pkg)); then
        [ -f "$unit" ] || die "$unit missing: $reinstall"
        note "$unit (from the package)"
    else
        put_config 644 "$repo/packaging/linux/openthx-engine.service" "$unit"
        if ((changed)); then run systemctl --user daemon-reload; fi
    fi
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
        # The lines name the tarball's openthx-ctl; the package's is $ctl.
        printf '%s\n' "$4" | sed "s|~/.local/bin/openthx-ctl|$(short "$ctl")|g; s/^/       /"
        rice_missing=1
    fi
}

step_rice() {
    say "Hyprland rice"
    # The package has openthx-ctl in /usr/bin, and the app finds this script in
    # /opt/openthx: only the rice entries are left to check.
    if ((!pkg)); then
        put 755 "$repo/packaging/linux/openthx-ctl" "$HOME/.local/bin/openthx-ctl"
        put 755 "$repo/packaging/linux/openthx-icon" "$HOME/.local/bin/openthx-icon"
        # The app's "check setup" button runs this script through this link.
        if [ "$(readlink "$root/setup.sh" 2>/dev/null)" != "$repo/packaging/linux/setup.sh" ]; then
            run mkdir -p "$root"
            run ln -sfn "$repo/packaging/linux/setup.sh" "$root/setup.sh"
        fi
        case ":$PATH:" in *":$HOME/.local/bin:"*) ;; *) note "~/.local/bin is not on PATH (Waybar and the bind use the full path)" ;; esac
    fi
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
    if engine_answers 10; then
        note "engine answers: $("$ctl" bar | jq -r .tooltip | head -1)"
    else
        note "engine not answering on 127.0.0.1:47800: see journalctl --user -u openthx-engine -e, then systemctl --user restart openthx-engine"
        engine_bad=1
    fi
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

# Running setup over an existing install updates it (newer), repairs it (same
# version: whatever differs is installed again, missing factory profiles come
# back) or, after asking, downgrades it. The profiles are never replaced. The
# installed version is $root/VERSION; this one is VERSION next to the
# tarball's or package's files, or the app's pubspec in a repo checkout. A new
# version counts as a change, so the engine restarts on the new files (after a
# pacman upgrade too).
step_version() {
    local num='^[0-9]+(\.[0-9]+)*$' installed=0
    new_version=$(cat "$repo/VERSION" 2>/dev/null || sed -n 's/^version: *\([0-9][0-9.]*\).*/\1/p' "$repo/app/pubspec.yaml" 2>/dev/null || true)
    old_version=$(cat "$root/VERSION" 2>/dev/null || true)
    [[ $new_version =~ $num ]] || new_version=''
    [[ $old_version =~ $num ]] || old_version=''
    if ((pkg)); then [ -d "$root/profiles" ] && installed=1; else [ -e "$engine_bin" ] && installed=1; fi
    if [ -z "$old_version" ] && ((installed)); then
        say "update the installed openTHX to ${new_version:-this version}: your profiles are kept"
        changed=1
    elif [ -z "$old_version" ]; then
        say "install openTHX $new_version"
    elif [ -z "$new_version" ]; then
        say "reinstall openTHX over $old_version: your profiles are kept"
        changed=1
    else
        case $(ver_cmp "$new_version" "$old_version") in
            0) say "repair openTHX $new_version: what differs is installed again, your profiles are kept" ;;
            1) say "update openTHX $old_version -> $new_version: your profiles are kept"; changed=1 ;;
            *)
                say "downgrade openTHX $old_version -> $new_version"
                ask "the installed openTHX $old_version is newer: install the older $new_version anyway?" n ||
                    die "kept openTHX $old_version"
                changed=1
                ;;
        esac
    fi
}

record_version() {
    if [ -z "$new_version" ] || ((dry)); then return 0; fi
    mkdir -p "$root"
    printf '%s\n' "$new_version" >"$root/VERSION"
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
        run cp -a "$f" "$2/"
        n=$((n + 1))
    done
    ((n == 0)) || note "restored $n missing factory profile(s)"
}

install_all() {
    relogin=0 changed=0 engine_bad=0
    check_system
    step_version
    if ((pkg)); then install_package_user; return; fi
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
    record_version
    say "done"
    [ -d "$backup_dir" ] && note "replaced configs are in $(short "$backup_dir")"
    ((relogin)) && note "log out and in once for the realtime group"
    note "open openTHX from the launcher, or $(short "$root/app/openthx")"
    if ((engine_bad)); then die "installed, but the engine does not answer (see the check above)"; fi
}

# The package put the engine, app, unit and openthx-ctl in /opt and /usr,
# which are root's: what is left is per user (only joining the realtime group
# uses sudo).
install_package_user() {
    say "openthx package in $pkg_dir: per-user steps only, the package owns its files"
    find_sources
    step_realtime
    step_wine
    step_profiles
    step_pipewire
    step_unit
    step_rice
    step_check
    record_version
    say "done"
    [ -d "$backup_dir" ] && note "replaced configs are in $(short "$backup_dir")"
    ((relogin)) && note "log out and in once for the realtime group"
    note "open openTHX from the launcher, or run openthx"
    if ((engine_bad)); then die "set up, but the engine does not answer (see the check above)"; fi
}

# --- check -----------------------------------------------------------------

# item <0|1> <name> <detail>: one "✓ name: detail" / "✗ name: detail" line
# (the app shows these).
item() {
    if [ "$1" = 1 ]; then printf '✓ %s: %s\n' "$2" "$3"; else printf '✗ %s: %s\n' "$2" "$3"; bad=1; fi
}

# Reports every requirement and changes nothing; exit 1 when one is missing.
# Each ✗ line ends with what to do about it.
check_all() {
    bad=0
    if ! command -v pacman >/dev/null; then item 0 "arch linux" "pacman not found: this setup is for Arch Linux"; exit 1; fi
    local miss f ok fix
    fix="run $(printf '%q' "$setup_cmd")"

    if pacman -Q wine >/dev/null 2>&1; then item 1 wine "installed"
    elif pacman-conf --repo-list | grep -qx multilib; then item 0 wine "not installed: sudo pacman -S wine"
    else item 0 wine "not installed; [multilib] is off in /etc/pacman.conf: enable it, then sudo pacman -Sy wine"; fi
    miss=$(pkg_missing pipewire wireplumber pipewire-pulse | paste -sd' ')
    if [ -z "$miss" ]; then item 1 pipewire "pipewire, wireplumber, pipewire-pulse"; else item 0 pipewire "missing: $miss: sudo pacman -S $miss"; fi
    # The package needs no build tools; it depends on realtime-privileges
    # (the realtime group line below covers the tarball).
    local others=(base-devel pkgconf realtime-privileges jq libnotify)
    ((pkg)) && others=(jq libnotify)
    miss=$(pkg_missing "${others[@]}" | paste -sd' ')
    if [ -z "$miss" ]; then item 1 "other packages" "$(printf '%s, ' "${others[@]}" | sed 's/, $//')"
    else item 0 "other packages" "missing: $miss: sudo pacman -S $miss"; fi
    if id -nG | tr ' ' '\n' | grep -qx realtime; then item 1 "realtime group" "$USER is in it"
    # Added already, but this login started before that: only a new login has it.
    elif id -nG "$USER" | tr ' ' '\n' | grep -qx realtime; then item 1 "realtime group" "$USER was added: log out and in once"
    elif getent group realtime >/dev/null; then item 0 "realtime group" "$USER is not in it: sudo gpasswd -a $USER realtime, then log in again"
    else item 0 "realtime group" "missing: sudo pacman -S realtime-privileges, sudo gpasswd -a $USER realtime, then log in again"; fi

    if [ ! -f "$prefix/system.reg" ]; then item 0 "wine prefix" "$(short "$prefix") missing: $fix"
    elif [ "$(sha256sum "$prefix/drive_c/windows/system32/RZTHXHPAPO.dll" 2>/dev/null | cut -d' ' -f1)" != "$dll_sha" ]; then
        item 0 "wine prefix" "RZTHXHPAPO.dll missing or a different build: $fix"
    elif ! wine_drivers_off; then item 0 "wine prefix" "audio/graphics drivers not off: $fix"
    else item 1 "wine prefix" "$(short "$prefix") with RZTHXHPAPO.dll"; fi

    if ((pkg)); then
        if [ ! -x "$engine_bin" ] || [ ! -f "$host_bin" ]; then item 0 engine "$(short "$engine_bin") or $(short "$host_bin") missing: $reinstall"
        else item 1 engine "$(short "$engine_bin")"; fi
    else
        local built=$repo/engine/linux/openthx-engine
        if [ ! -x "$engine_bin" ]; then item 0 engine "not installed in $(short "$root/engine"): $fix"
        elif [ ! -f "$host_bin" ]; then item 0 engine "$(short "$host_bin") missing: $fix"
        elif [ -x "$built" ] && newer_than "$built" "${engine_sources[@]}"; then item 0 engine "sources changed since the build: $fix"
        elif [ -x "$built" ] && ! cmp -s "$built" "$engine_bin"; then item 0 engine "installed one differs from the build: $fix"
        else item 1 engine "$(short "$engine_bin")"; fi
    fi

    miss=''
    for f in device.pb spatial.pb; do [ -f "$root/profiles/$f" ] || miss+="${miss:+ }$f"; done
    if [ -z "$miss" ]; then item 1 profiles "$(short "$root/profiles"): device.pb, spatial.pb"
    else item 0 profiles "missing in $(short "$root/profiles"): $miss: $fix"; fi

    ok=1
    for f in client.conf.d pipewire-pulse.conf.d; do
        cmp -s "$repo/engine/linux/conf/openthx-upmix.conf" "$HOME/.config/pipewire/$f/openthx-upmix.conf" || ok=0
    done
    if ((ok)); then item 1 "pipewire drop-ins" "openthx-upmix.conf"; else item 0 "pipewire drop-ins" "openthx-upmix.conf missing or old: $fix"; fi

    if ((!no_app)); then
        local app_fix=$fix icon_fix=$fix
        ((pkg)) && app_fix=$reinstall icon_fix=$reinstall
        if [ -x "$app_dir/openthx" ]; then item 1 app "$(short "$app_dir")"; else item 0 app "not installed in $(short "$app_dir"): $app_fix"; fi
        if [ -f "$icon" ] && { ((pkg)) || cmp -s "$repo/packaging/linux/openthx.png" "$icon"; }; then item 1 icon "$(short "$icon")"
        else item 0 icon "$(short "$icon") missing or old: $icon_fix"; fi
    fi

    if ((pkg)) && [ ! -f "$unit" ]; then item 0 "systemd unit" "$unit missing: $reinstall"
    elif ((!pkg)) && ! cmp -s "$repo/packaging/linux/openthx-engine.service" "$unit"; then item 0 "systemd unit" "$(short "$unit") missing or old: $fix"
    elif ! user_systemd is-enabled --quiet openthx-engine.service; then item 0 "systemd unit" "not enabled: systemctl --user enable --now openthx-engine.service"
    elif engine_active; then item 1 "systemd unit" "enabled, running"
    else item 1 "systemd unit" "enabled"; fi

    # The unit (or the app) may run an engine that does not answer: crashed
    # host, port taken. A few tries cover an engine that is still starting.
    if engine_answers 3; then item 1 "engine answers" "127.0.0.1:47800"
    elif engine_active; then item 0 "engine answers" "unit running but nothing on 127.0.0.1:47800: see journalctl --user -u openthx-engine -e, then systemctl --user restart openthx-engine"
    else item 0 "engine answers" "no engine running: open the app, or systemctl --user start openthx-engine"; fi

    if ((pkg)); then
        if [ -x "$ctl" ]; then item 1 openthx-ctl "$ctl"; else item 0 openthx-ctl "$ctl missing: $reinstall"; fi
    elif cmp -s "$repo/packaging/linux/openthx-ctl" "$ctl"; then item 1 openthx-ctl "$(short "$ctl")"
    else item 0 openthx-ctl "$(short "$ctl") missing or old: $fix"; fi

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
    if command -v rofi >/dev/null; then item 1 rofi "installed"; else item 0 rofi "not installed (openthx-ctl pick needs it): sudo pacman -S rofi"; fi
    exit $bad
}

# --- uninstall -------------------------------------------------------------

uninstall_all() {
    check_system
    if ((pkg)); then
        die "the openthx package owns this install: remove it with sudo pacman -R openthx; your files stay in $(short "$root") and $(short "$prefix") (delete them by hand if you want)"
    fi
    say "engine and unit"
    if [ -f "$unit" ]; then
        # run would stop setup here; a unit that is already gone is fine.
        if ((dry)); then run systemctl --user disable --now openthx-engine.service
        else systemctl --user disable --now openthx-engine.service || true; fi
        run rm -f "$unit"
        run systemctl --user daemon-reload
    fi
    pgrep -x -u "$(id -u)" openthx-engine >/dev/null && note "an engine started by the app is still running: quit it in the app"
    say "files"
    local f
    for f in "$root/engine" "$root/app" "$root/openthx-thxhost.exe" "$root/setup.sh" "$root/VERSION" \
        "$HOME/.local/share/applications/openthx.desktop" "$icon" "$HOME/.local/bin/openthx-ctl" \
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
