#pragma once
// Loader-owned pre-call hooks (docs/ARCHITECTURE.md 4.2). A hooked function's entry becomes `jmp rel32` to a
// permanent per-target stub in loader memory near the image; the stub saves the argument registers, calls the
// slot's current handler (if any), restores them and runs the displaced instructions + a jump back. Slots, stubs and
// trampolines are never freed, so removing a handler is a pointer store plus a drain, never a code write.
#include "skyline_abi.h"

#include <cstdint>

namespace hooks {

void Init(uintptr_t imageBase, uint32_t imageSize, void (*log)(int level, const char* text));
int32_t PreCall(uintptr_t target, const uint8_t* expected, uint32_t len, const char* name, char* err,
                uint32_t errLen);
bool SetHandler(int32_t slot, SkyPreCallFn fn, void* user);
// Replace hooks: the same entry jump and stub memory; the stub returns the handler's value instead of running the
// original when the handler says so.
int32_t Replace(uintptr_t target, const uint8_t* expected, uint32_t len, const char* name, char* err,
                uint32_t errLen);
bool SetReplace(int32_t slot, SkyReplaceFn fn, void* user);
// Clears every handler whose code or user pointer lies in [lo, hi) and waits until no thread runs them.
// false: a thread is still inside after the timeout (the caller must then not unmap that range).
bool ReleaseRange(uintptr_t lo, uintptr_t hi);

}  // namespace hooks
