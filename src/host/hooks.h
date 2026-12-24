#pragma once
// Hook slots: the loader's half of Loader::hook / setHandler. Kept apart from PengVIn so a test can run them
// without the game.
#include "host/loader.h"

#include <atomic>
#include <cstdint>

namespace host {

struct Slot {
    uintptr_t original = 0;  // offset 0: hook_entry.S jumps here
    uintptr_t target = 0;
    uint64_t handle = 0;  // in the host's detour chain; 0: an older host's plain detour
    std::atomic<HookFn> fn{nullptr};
    std::atomic<void*> user{nullptr};
    std::atomic<int> inside{0};
    const char* name = "";
};

// The thunk for a slot: mov r11, slot; jmp [sky_hook_entry].
constexpr size_t kThunkSize = 24;
void ThunkBytes(const Slot* s, uint8_t out[kThunkSize]);
bool SetHandler(Slot& s, HookFn fn, void* user);  // waits up to 5 s for threads in the old handler

}  // namespace host

extern "C" void sky_hook_entry();
