#!/bin/sh
# Imports the folder written on Windows by packaging/windows/export_for_linux.ps1
# into the Linux install (docs/LINUX_PORT.md section 4): profiles, app modes
# and the Razer THX snapshot in profiles/razer, which the engine reads for
# IMPORT FROM RAZER THX. An existing profiles folder is kept as
# profiles.bak-<date>.
#
#   sh import_windows.sh <exported folder> [openTHX folder, default ~/.local/opt/openthx]
#
# Stop the engine first (systemctl --user stop openthx-engine, or quit the
# app's engine), as it rewrites its files while running.
set -eu

src=${1:?usage: import_windows.sh <exported folder> [openTHX folder]}
root=${2:-$HOME/.local/opt/openthx}

if [ ! -f "$src/profiles/razer/Devices/HP_22AD.pb" ]; then
    echo "no Razer THX snapshot in $src/profiles/razer (run export_for_linux.ps1 on Windows)" >&2
    exit 1
fi

mkdir -p "$root"
if [ -d "$root/profiles" ]; then
    bak="$root/profiles.bak-$(date +%Y%m%d-%H%M%S)"
    mv "$root/profiles" "$bak"
    echo "kept the old profiles in $bak"
fi
cp -R "$src/profiles" "$root/profiles"

# output.txt names a Windows device, which PipeWire does not know: the engine
# then plays to the default output until the headphones are picked in the app.
if [ -f "$root/profiles/output.txt" ]; then
    mv "$root/profiles/output.txt" "$root/profiles/output.windows.txt"
fi

echo "imported $(ls "$root/profiles/razer/Apps" 2>/dev/null | wc -l) Razer app modes and the profiles into $root/profiles"
