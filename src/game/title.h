#pragma once
// Reading and checking the game's own code and memory before anything in it is used.
#include "game/probe.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace features {

bool Match(uintptr_t at, const char* pattern);
uintptr_t RelTarget(uintptr_t dispAt, uintptr_t next);
template <class T> bool Rd(uintptr_t a, T& v) { return a >= 0x10000 && probe::Read(a, &v, sizeof v); }

// Data writes only (never code): WriteProcessMemory on ourselves fails cleanly on a bad address instead of faulting.
template <class T> bool Wr(uintptr_t a, const T& v) {
    SIZE_T n = 0;
    return a >= 0x10000 && WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(a), &v, sizeof v, &n) &&
           n == sizeof v;
}

}  // namespace features
