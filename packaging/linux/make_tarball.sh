#!/bin/bash
# Builds dist/openTHX-linux-x86_64.tar.gz from the built tree (docs/LINUX_SETUP.md):
# engine, Wine host, Razer's DLL, the Flutter bundle, profiles and the install
# scripts. The PKGBUILD in this folder uses the same tarball. Personal use only:
# the DLL is Razer's, never redistribute the result.
#
#   packaging/linux/make_tarball.sh
set -euo pipefail
repo=$(cd "$(dirname "$(readlink -f "$0")")/../.." && pwd)
cd "$repo"
out=dist/openTHX-linux-x86_64.tar.gz
bundle=app/build/linux/x64/release/bundle

for f in engine/linux/openthx-engine engine/openthx-thxhost.exe thx/RZTHXHPAPO.dll "$bundle/openthx" \
    engine/linux/conf/openthx-upmix.conf packaging/linux/{setup.sh,import_windows.sh,openthx-ctl,openthx-icon,openthx-engine.service,openthx.desktop,openthx.png} \
    docs/LINUX_SETUP.md; do
    [ -e "$f" ] && continue
    case $f in
        engine/linux/openthx-engine) how="build it: sh engine/linux/build.sh" ;;
        engine/openthx-thxhost.exe) how="build it on Windows (engine\\build.cmd) and copy it here" ;;
        thx/RZTHXHPAPO.dll) how="copy it from C:\\Windows\\System32 on the Windows machine with Razer THX" ;;
        "$bundle/openthx") how="build the app: cd app && flutter build linux --release" ;;
        *) how="it is part of the repo: git checkout -- $f" ;;
    esac
    echo "make_tarball: missing $f: $how, then run this again" >&2
    exit 1
done

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
t=$stage/openTHX
install -Dm755 engine/linux/openthx-engine "$t/engine/linux/openthx-engine"
install -Dm644 engine/linux/conf/openthx-upmix.conf "$t/engine/linux/conf/openthx-upmix.conf"
install -Dm644 engine/openthx-thxhost.exe "$t/engine/openthx-thxhost.exe"
install -Dm644 thx/RZTHXHPAPO.dll "$t/thx/RZTHXHPAPO.dll"
mkdir -p "$t/app"
cp -a "$bundle/." "$t/app/"
# Profiles without the control token, app icons and per-app modes (made on the machine).
mkdir -p "$t/profiles"
# Only the factory profiles: not this PC's token, headphone name, app list,
# logos or presets (as the Windows zip and the macOS dmg).
(cd profiles && find . -maxdepth 1 -type f \( -name device.pb -o -name comm.pb -o -name spatial.pb -o -name games.txt \
    -o -name '*_IMM.pb' -o -name '*_COM.pb' \) -print0 | xargs -0 cp -a -t "$t/profiles")
mkdir -p "$t/profiles/apps"
for f in setup.sh import_windows.sh openthx-ctl openthx-icon; do install -Dm755 "packaging/linux/$f" "$t/packaging/linux/$f"; done
for f in openthx-engine.service openthx.desktop openthx.png; do install -Dm644 "packaging/linux/$f" "$t/packaging/linux/$f"; done
install -Dm644 docs/LINUX_SETUP.md "$t/docs/LINUX_SETUP.md"
# The version setup.sh compares with the installed one (update, repair or downgrade).
sed -n 's/^version: *\([0-9][0-9.]*\).*/\1/p' app/pubspec.yaml >"$t/VERSION"
[ -s "$t/VERSION" ] || { echo "make_tarball: no version in app/pubspec.yaml" >&2; exit 1; }
cat >"$t/README.txt" <<'TXT'
openTHX for Linux (Arch + PipeWire). Personal use: contains Razer's
RZTHXHPAPO.dll, do not redistribute.

1. Unpack:   tar xzf openTHX-linux-x86_64.tar.gz
2. Run:      cd openTHX && ./packaging/linux/setup.sh

setup.sh installs the packages, makes the Wine prefix, installs the engine,
profiles, app and systemd unit into ~/.local/opt/openthx. Details:
docs/LINUX_SETUP.md. Use --dry-run to see what it would change.
TXT

mkdir -p dist
tar --owner=0 --group=0 --numeric-owner --sort=name -C "$stage" -czf "$out" openTHX
echo "wrote $out ($(du -h "$out" | cut -f1))"
