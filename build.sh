#!/bin/sh
# Builds Skyline for PengVIn with the system's compiler (gcc 13+ or clang 17+, cmake, ninja, zip).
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
# Loads on any glibc from 2.38 on: a newer symbol version fails the release (pin it in src/host/glibc.h).
NEW=$(objdump -T $B/out/skyline.so | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sort -uV | awk -F'[_.]' '$2 > 2 || $3 > 38')
[ -z "$NEW" ] || { echo "skyline.so needs a newer glibc than 2.38: $NEW" >&2; objdump -T $B/out/skyline.so | grep -E "$(echo $NEW | tr ' ' '|')" >&2; exit 1; }
# What the mod catalog asks for: one exported symbol, no library that could be missing.
[ "$(nm -D --defined-only $B/out/skyline.so | awk '{print $3}')" = pengvin_mod_entry ] || { echo "skyline.so must export pengvin_mod_entry alone" >&2; exit 1; }
if ldd $B/out/skyline.so | grep "not found" >&2; then exit 1; fi
if nm -D --undefined-only $B/out/skyline.so | grep -E ' (v?fork|exec[vl]p?e?|execvpe|popen|system|posix_spawnp?|socket|connect|bind|listen)(@|$)' >&2; then
  echo "skyline.so must not start programs or open sockets" >&2; exit 1
fi
cp $B/out/skyline.so $M/
sed "s/VERSION/$(sed -n 's/.*SKYLINE_VERSION "\(.*\)".*/\1/p' src/version.h)/" pkg/mod.toml.in > $M/mod.toml
cp pkg/README.md $M/README.md  # PengVIn shows it on its Mods page
cp db/*.json db/vehicle-parts.txt $M/db/; cp LICENSE db/NOTICE.md db/LICENSE-* $M/licenses/
for l in imgui/LICENSE.txt miniaudio/LICENSE stb/LICENSE nlohmann/LICENSE.MIT; do cp third_party/$l $M/licenses/$(basename $(dirname $l)).txt; done
cp pkg/lua-license.txt $M/licenses/lua.txt
cp third_party/fonts/OFL-Barlow.txt $M/licenses/
find $B/zip/skyline -exec chmod u=rwX,go=rX {} + -exec touch -d 2026-01-01T00:00:00Z {} +
(cd $B/zip && find skyline -type f | LC_ALL=C sort | TZ=UTC zip -X -9 -q ../Skyline-PengVIn.zip -@)
ls -l $B/Skyline-PengVIn.zip
sha256sum $B/Skyline-PengVIn.zip
