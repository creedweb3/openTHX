#!/bin/bash
# Render packaging/icon/openthx.svg into every platform's icon files:
#   Windows  app/windows/runner/resources/app_icon.ico (16-256)
#   macOS    app/macos/Runner/Assets.xcassets/AppIcon.appiconset/app_icon_*.png
#   Linux    packaging/linux/openthx.png (512) and app/linux/openthx.png
# Needs rsvg-convert and ImageMagick (magick). Run from anywhere.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
repo="$here/../.."
svg="$here/openthx.svg"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
for s in 16 24 32 48 64 128 256 512 1024; do rsvg-convert -w "$s" -h "$s" "$svg" -o "$tmp/$s.png"; done
magick "$tmp/16.png" "$tmp/24.png" "$tmp/32.png" "$tmp/48.png" "$tmp/64.png" "$tmp/128.png" "$tmp/256.png" \
    "$repo/app/windows/runner/resources/app_icon.ico"
set_dir="$repo/app/macos/Runner/Assets.xcassets/AppIcon.appiconset"
for s in 16 32 64 128 256 512 1024; do cp "$tmp/$s.png" "$set_dir/app_icon_$s.png"; done
cp "$tmp/512.png" "$repo/packaging/linux/openthx.png"
echo "icons written"
