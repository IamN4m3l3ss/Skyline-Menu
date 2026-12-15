#!/bin/sh
# Installs Skyline after ./build.sh. Close the game first.
#   ./install.sh <LARP mods folder> <GTA VI game folder>
# The loader (skyline.dll) goes into LARP's mods folder, everything else into <game folder>/skyline/.
set -e
[ $# = 2 ] && [ -d "$2" ] || { echo "usage: ./install.sh <LARP mods folder> <GTA VI game folder>"; exit 1; }
mkdir -p "$1" "$2/skyline/db"
MODS=$(cd "$1" && pwd); HOME_DIR=$(cd "$2/skyline" && pwd); cd "$(dirname "$0")"
[ -f build/out/skyline.dll ] && [ -f build/out/skyline.core.dll ] || { echo "build first: ./build.sh"; exit 1; }
put() { cp "$1" "$2.tmp" && mv -f "$2.tmp" "$2"; }   # never overwrites a loaded file in place
put build/out/skyline.dll "$MODS/skyline.dll"
put build/out/skyline.core.dll "$HOME_DIR/skyline.core.dll"
for f in db/*; do put "$f" "$HOME_DIR/$f"; done
printf '[Paths]\r\nHome=Z:%s\\\r\n' "$(printf %s "$HOME_DIR" | tr / '\\')" > "$MODS/skyline.ini"
echo "loader -> $MODS/skyline.dll"; echo "core   -> $HOME_DIR/skyline.core.dll"
