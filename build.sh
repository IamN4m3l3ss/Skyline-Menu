#!/bin/sh
# Builds Skyline with mingw-w64.
#   ./build.sh          debug:  build/out/skyline.dll + skyline.core.dll (hot reload, MCP server, GPU snapshots)
#   ./build.sh stable   stable: build-stable/out/skyline.dll (the menu only)
#   ./build.sh release  stable, packed for others: build-stable/release/Skyline.zip (for a mods folder) and Skyline-VISE.zip
#   ./build.sh pengvin  for PengVIn, with the system's own compiler: build-pengvin/Skyline-PengVIn.zip
#   ./build.sh pengvin-dev  PengVIn with hot reload: build-pengvin-dev/out/skyline.so + skyline.core.so (tools/deploy-pengvin.sh)
set -e
cd "$(dirname "$0")"
if [ "${1:-}" = pengvin-dev ]; then
  cmake -S src/pengvin -B build-pengvin-dev -G Ninja -DCMAKE_BUILD_TYPE=Release -DSKYLINE_PV_DEV=ON >/dev/null
  cmake --build build-pengvin-dev
  ls -l build-pengvin-dev/out/
  exit 0
fi
if [ "${1:-}" = pengvin ]; then
  B=build-pengvin M=$B/zip/skyline
  touch src/pengvin/host.cpp
  cmake -S src/pengvin -B $B -G Ninja -DCMAKE_BUILD_TYPE=Release >/dev/null
  cmake --build $B
  rm -rf $B/zip $B/*.zip; mkdir -p $M/db $M/licenses
  cp $B/out/skyline.so $M/
  sed "s/VERSION/$(sed -n 's/.*SKYLINE_VERSION "\(.*\)".*/\1/p' src/version.h)/" src/pengvin/mod.toml > $M/mod.toml
  cp src/pengvin/INSTALL.md $M/README.md  # PengVIn shows it on its Mods page
  cp db/*.json $M/db/; cp LICENSE db/NOTICE.md db/LICENSE-* $M/licenses/
  for l in imgui/LICENSE.txt miniaudio/LICENSE stb/LICENSE nlohmann/LICENSE.MIT; do cp third_party/$l $M/licenses/$(basename $(dirname $l)).txt; done
  cp third_party/fonts/OFL-Barlow.txt $M/licenses/
  (cd $B/zip && cmake -E tar cf ../Skyline-PengVIn.zip --format=zip skyline)
  ls -l $B/*.zip
  exit 0
fi
case "${1:-debug}" in
  debug)  B=build D=ON ;;
  stable|release) B=build-stable D=OFF ;;
  *) echo "usage: build.sh [debug|stable|release|pengvin|pengvin-dev]"; exit 1 ;;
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
cp db/*.json $M/db/; cp LICENSE db/NOTICE.md db/LICENSE-* $M/licenses/
for l in imgui/LICENSE.txt miniaudio/LICENSE stb/LICENSE nlohmann/LICENSE.MIT zydis/LICENSE zydis/dependencies/zycore/LICENSE; do
  cp third_party/$l $M/licenses/$(basename $(dirname $l)).txt
done
cp third_party/fonts/OFL-Barlow.txt $M/licenses/
(cd $Z && cmake -E tar cf ../Skyline.zip --format=zip *)
sed 's/the mods folder of what you start the game with/the plugins folder of VISE/' INSTALL.txt > $M/INSTALL.txt  # the same files otherwise
(cd $Z && cmake -E tar cf ../Skyline-VISE.zip --format=zip *); rm -rf $Z
ls -l $R
