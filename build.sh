#!/bin/sh
# Builds Skyline with mingw-w64.
#   ./build.sh          debug:  build/out/skyline.dll + skyline.core.dll (hot reload, MCP server, GPU snapshots)
#   ./build.sh stable   stable: build-stable/out/skyline.dll (the menu only)
#   ./build.sh release  stable, packed for others: build-stable/release/ (Skyline.zip and the mod loader by itself)
set -e
cd "$(dirname "$0")"
case "${1:-debug}" in
  debug)  B=build D=ON ;;
  stable|release) B=build-stable D=OFF ;;
  *) echo "usage: build.sh [debug|stable|release]"; exit 1 ;;
esac
touch src/core/core.cpp src/loader/loader.cpp  # build stamps reported in game are this build's
cmake -S . -B $B -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DCMAKE_BUILD_TYPE=Release -DSKYLINE_DEBUG=$D >/dev/null
cmake --build $B
ls -l $B/out/*.dll
[ "${1:-}" = release ] || exit 0

R=$B/release; Z=$R/zip; M=$Z/mods/skyline
rm -rf $R; mkdir -p $M/db $M/licenses
cp $B/out/modloader/*.dll $Z/; cp $B/out/modloader/*.dll $R/
cp modloader/INSTALL.txt $Z/
cp $B/out/skyline.dll $Z/mods/
cp db/*.json $M/db/; cp db/NOTICE.md db/LICENSE-* $M/licenses/
for l in imgui/LICENSE.txt miniaudio/LICENSE nlohmann/LICENSE.MIT zydis/LICENSE zydis/dependencies/zycore/LICENSE; do
  cp third_party/$l $M/licenses/$(basename $(dirname $l)).txt
done
cp third_party/fonts/OFL-Barlow.txt $M/licenses/
(cd $Z && cmake -E tar cf ../Skyline.zip --format=zip *); rm -rf $Z
ls -l $R
