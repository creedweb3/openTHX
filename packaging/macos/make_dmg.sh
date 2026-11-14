#!/bin/bash
# Builds dist/openTHX-macos.dmg: the Flutter app (flutter build macos --release)
# with the engine, the Wine host, the THX DLL, the profiles, the pinned Wine
# (wine/, installed by setup.sh without a download) and setup.sh
# copied into openTHX.app/Contents/Resources, in the same layout as the repo
# (engine/macos/openthx-engine, engine/openthx-thxhost.exe, thx/, profiles/,
# packaging/macos/setup.sh), so setup.sh and the engine find each other there.
# No Developer ID and not notarised (personal use: it holds the THX DLL);
# the bundle is ad-hoc signed after the files are added (Apple Silicon runs
# only signed code, and the added files break Flutter's own signature). The
# first launch needs right-click > Open, docs/MACOS_SETUP.md.
#
#   packaging/macos/make_dmg.sh [--app <openthx.app>]
#
# --app defaults to app/build/macos/Build/Products/Release/openthx.app.
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd -P)
app=$repo/app/build/macos/Build/Products/Release/openthx.app
while [ $# -gt 0 ]; do
    case $1 in
        --app) app=${2:?--app needs a folder}; shift ;;
        -h | --help) sed -n '2,/^set -euo/p' "$0" | sed '$d; s/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown argument $1 (see --help)" >&2; exit 2 ;;
    esac
    shift
done

die() { printf 'make_dmg: %s\n' "$*" >&2; exit 1; }

[ -x "$app/Contents/MacOS/openthx" ] || die "$app has no Contents/MacOS/openthx: run flutter build macos --release in app/"
for f in engine/macos/openthx-engine engine/openthx-thxhost.exe thx/RZTHXHPAPO.dll packaging/macos/setup.sh profiles/device.pb; do
    [ -f "$repo/$f" ] || die "$repo/$f not found"
done

dist=$repo/dist
stage=$dist/dmg
dmg=$dist/openTHX-macos.dmg
res=$stage/openTHX.app/Contents/Resources
rm -rf "$stage" "$dmg"
mkdir -p "$stage"

cp -R "$app" "$stage/openTHX.app"
# Only what the app runs: not the engine's tests or older builds.
for f in engine/macos/openthx-engine engine/openthx-thxhost.exe thx/RZTHXHPAPO.dll packaging/macos/setup.sh; do
    mkdir -p "$res/$(dirname "$f")"
    cp "$repo/$f" "$res/$f"
done
chmod 755 "$res/engine/macos/openthx-engine" "$res/packaging/macos/setup.sh"
# The version setup.sh compares with the installed one (update, repair or downgrade).
sed -n 's/^version: *\([0-9][0-9.]*\).*/\1/p' "$repo/app/pubspec.yaml" >"$res/VERSION"
[ -s "$res/VERSION" ] || die "no version in app/pubspec.yaml"
# The pinned Wine (setup.sh's version and SHA-256), so setup installs it
# without a download. Fetched once into dist/cache.
wine_version=$(sed -n 's/^wine_version=//p' "$repo/packaging/macos/setup.sh")
wine_sha=$(sed -n 's/^wine_sha=//p' "$repo/packaging/macos/setup.sh")
[[ $wine_version =~ ^[0-9.]+$ && $wine_sha =~ ^[0-9a-f]{64}$ ]] || die "cannot read the pinned Wine from setup.sh"
wine_tar=wine-devel-$wine_version-osx64.tar.xz
mkdir -p "$dist/cache"
if [ "$(shasum -a 256 "$dist/cache/$wine_tar" 2>/dev/null | cut -d' ' -f1)" != "$wine_sha" ]; then
    curl -fL --proto '=https' -o "$dist/cache/$wine_tar" \
        "https://github.com/Gcenx/macOS_Wine_builds/releases/download/$wine_version/$wine_tar" || die "the Wine download failed"
    [ "$(shasum -a 256 "$dist/cache/$wine_tar" | cut -d' ' -f1)" = "$wine_sha" ] || die "$wine_tar is not the pinned Wine (SHA-256)"
fi
mkdir -p "$res/wine"
cp "$dist/cache/$wine_tar" "$res/wine/"
# Only the factory profiles (setup.sh copies them to ~/Library/Application
# Support/openthx/profiles on the first run): not this PC's token, headphone
# name, app list, logos or presets, as the Windows zip.
mkdir -p "$res/profiles"
for f in "$repo"/profiles/device.pb "$repo"/profiles/comm.pb "$repo"/profiles/spatial.pb "$repo"/profiles/games.txt \
    "$repo"/profiles/*_IMM.pb "$repo"/profiles/*_COM.pb; do
    [ -f "$f" ] && cp "$f" "$res/profiles/"
done
# Ad-hoc signature ("-"): the engine first (a Mach-O under Resources is not
# nested code for --deep), then the bundle, keeping its entitlements (not
# sandboxed). Without it the app's seal no longer matches its Resources.
codesign --force -s - "$res/engine/macos/openthx-engine" || die "codesign of the engine failed (Xcode command line tools: xcode-select --install)"
codesign --force --deep --preserve-metadata=entitlements -s - "$stage/openTHX.app" || die "codesign of openTHX.app failed (Xcode command line tools: xcode-select --install)"
codesign --verify --deep --strict "$stage/openTHX.app" || die "the ad-hoc signature of openTHX.app does not verify"
ln -s /Applications "$stage/Applications"

hdiutil create -volname openTHX -srcfolder "$stage" -ov -format UDZO "$dmg" >/dev/null
rm -rf "$stage"
echo "Done: $dmg (personal use only: it holds the THX DLL; ad-hoc signed, no Developer ID: first launch needs right-click > Open)"
