#!/bin/sh
# Builds Skyline with mingw-w64.
#   ./build.sh          debug:  build/out/skyline.dll + skyline.core.dll (hot reload, MCP server, GPU snapshots)
#   ./build.sh stable   stable: build-stable/out/skyline.dll (the menu only)
#   ./build.sh release  stable, packed for others: build-stable/release/Skyline.zip (for VISE or a mods folder) and
#                       Skyline-with-modloader.zip (for the game folder)
#   ./build.sh pengvin  for PengVIn, with the system's own compiler: build-pengvin/Skyline-PengVIn.zip
set -e
cd "$(dirname "$0")"
if [ "${1:-}" = pengvin ]; then
  B=build-pengvin M=$B/zip/skyline
  touch src/pengvin/host.cpp
  cmake -S src/pengvin -B $B -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
  cmake --build $B
  rm -rf $B/zip $B/*.zip; mkdir -p $M/db $M/licenses
  cp $B/out/skyline.so $M/
  sed "s/VERSION/$(sed -n 's/.*SKYLINE_VERSION "\(.*\)".*/\1/p' src/version.h)/" src/pengvin/mod.toml > $M/mod.toml
  cp src/pengvin/INSTALL.md $M/README.md  # PengVIn shows it on its Mods page
  cp db/*.json $M/db/; cp db/NOTICE.md db/LICENSE-* $M/licenses/
  for l in imgui/LICENSE.txt miniaudio/LICENSE nlohmann/LICENSE.MIT; do cp third_party/$l $M/licenses/$(basename $(dirname $l)).txt; done
  cp third_party/fonts/OFL-Barlow.txt $M/licenses/
  (cd $B/zip && cmake -E tar cf ../Skyline-PengVIn.zip --format=zip skyline)
  ls -l $B/*.zip
  exit 0
fi
case "${1:-debug}" in
  debug)  B=build D=ON ;;
  stable|release) B=build-stable D=OFF ;;
  *) echo "usage: build.sh [debug|stable|release|pengvin]"; exit 1 ;;
esac
touch src/core/core.cpp src/loader/loader.cpp  # build stamps reported in game are this build's
cmake -S . -B $B -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DCMAKE_BUILD_TYPE=Release -DSKYLINE_DEBUG=$D >/dev/null
cmake --build $B
ls -l $B/out/*.dll
[ "${1:-}" = release ] || exit 0

R=$B/release; Z=$R/zip; M=$Z/skyline
rm -rf $R; mkdir -p $M/db $M/licenses
cp $B/out/skyline.dll $Z/skyline.asi
cp INSTALL.txt $M/
cp db/*.json $M/db/; cp db/NOTICE.md db/LICENSE-* $M/licenses/
for l in imgui/LICENSE.txt miniaudio/LICENSE nlohmann/LICENSE.MIT zydis/LICENSE zydis/dependencies/zycore/LICENSE; do
  cp third_party/$l $M/licenses/$(basename $(dirname $l)).txt
done
cp third_party/fonts/OFL-Barlow.txt $M/licenses/
(cd $Z && cmake -E tar cf ../Skyline.zip --format=zip *)
# the same files in mods/, with the mod loader that loads them
mkdir $R/with; mv $Z $R/with/mods; cp $B/out/modloader/Bink2Scarlett.dll $R/with/
cp modloader/INSTALL.txt $R/with/; rm $R/with/mods/skyline/INSTALL.txt
(cd $R/with && cmake -E tar cf ../Skyline-with-modloader.zip --format=zip *); rm -rf $R/with
ls -l $R
