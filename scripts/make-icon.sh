#!/bin/sh
# Builds resources/AppIcon.icns (macOS) from the TiVo logo. Needs sips + iconutil.
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d)
sips -p 2513 2513 --padColor FFFFFF resources/tivo-logo.png --out "$T/sq.png" >/dev/null
S="$T/AppIcon.iconset"; mkdir "$S"
mk() { sips -z "$1" "$1" "$T/sq.png" --out "$S/$2" >/dev/null; }
mk 16 icon_16x16.png; mk 32 icon_16x16@2x.png; mk 32 icon_32x32.png; mk 64 icon_32x32@2x.png
mk 128 icon_128x128.png; mk 256 icon_128x128@2x.png; mk 256 icon_256x256.png; mk 512 icon_256x256@2x.png
mk 512 icon_512x512.png; mk 1024 icon_512x512@2x.png
iconutil -c icns "$S" -o resources/AppIcon.icns
rm -rf "$T"
