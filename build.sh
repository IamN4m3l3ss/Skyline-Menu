#!/bin/sh
# Builds Skyline for PengVIn with the system's compiler (gcc 13+ or clang 17+, cmake, ninja).
#   ./build.sh       release: build/Skyline-PengVIn.zip (the skyline folder for PengVIn's mods folder)
#   ./build.sh dev   hot reload + dev tools: build-dev/out/skyline.so + skyline.core.so
set -e
cd "$(dirname "$0")"
JOBS=${JOBS:-$(nproc)}
if [ "${1:-}" = dev ]; then
  cmake -S . -B build-dev -G Ninja -DCMAKE_BUILD_TYPE=Release -DSKYLINE_DEV=ON >/dev/null
  cmake --build build-dev -j "$JOBS"
  ls -l build-dev/out/*.so
  exit 0
fi
B=build M=build/zip/skyline
cmake -S . -B $B -G Ninja -DCMAKE_BUILD_TYPE=Release -DSKYLINE_DEV=OFF >/dev/null
cmake --build $B -j "$JOBS"
rm -rf $B/zip $B/*.zip; mkdir -p $M/db $M/licenses
cp $B/out/skyline.so $M/
sed "s/VERSION/$(sed -n 's/.*SKYLINE_VERSION "\(.*\)".*/\1/p' src/version.h)/" pkg/mod.toml.in > $M/mod.toml
cp pkg/README.md $M/README.md  # PengVIn shows it on its Mods page
cp db/*.json $M/db/; cp LICENSE db/NOTICE.md db/LICENSE-* $M/licenses/
for l in imgui/LICENSE.txt miniaudio/LICENSE stb/LICENSE nlohmann/LICENSE.MIT; do cp third_party/$l $M/licenses/$(basename $(dirname $l)).txt; done
cp pkg/lua-license.txt $M/licenses/lua.txt
cp third_party/fonts/OFL-Barlow.txt $M/licenses/
(cd $B/zip && cmake -E tar cf ../Skyline-PengVIn.zip --format=zip skyline)
ls -l $B/*.zip
