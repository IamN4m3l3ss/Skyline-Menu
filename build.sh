#!/bin/sh
# Cross-compile skyline.dll (loader) + skyline.core.dll with mingw-w64 -> build/out/
set -e
cd "$(dirname "$0")"
touch src/core/core.cpp src/loader/loader.cpp  # build stamps reported in game are this build's
cmake -S . -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build
ls -l build/out/skyline.dll build/out/skyline.core.dll
