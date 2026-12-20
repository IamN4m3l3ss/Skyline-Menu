#include "host/hooks.h"

#include <chrono>
#include <cstring>
#include <thread>

extern "C" __attribute__((visibility("hidden"))) void sky_hook_dispatch(host::Slot* s, host::Regs* r) {
    s->inside.fetch_add(1, std::memory_order_acquire);
    if (host::HookFn fn = s->fn.load(std::memory_order_acquire))
        fn(s->user.load(std::memory_order_acquire), r);
    s->inside.fetch_sub(1, std::memory_order_release);
}

namespace host {

void ThunkBytes(const Slot* s, uint8_t out[kThunkSize]) {
    const uint64_t slot = reinterpret_cast<uint64_t>(s), entry = reinterpret_cast<uint64_t>(&sky_hook_entry);
    const uint8_t code[kThunkSize] = {0x49, 0xBB, 0, 0, 0, 0, 0, 0, 0, 0,  // mov r11, imm64
                                      0xFF, 0x25, 0, 0, 0, 0,              // jmp [rip + 0]
                                      0, 0, 0, 0, 0, 0, 0, 0};             // address of sky_hook_entry
    std::memcpy(out, code, kThunkSize);
    std::memcpy(out + 2, &slot, 8);
    std::memcpy(out + 16, &entry, 8);
}

bool SetHandler(Slot& s, HookFn fn, void* user) {
    s.fn.store(nullptr, std::memory_order_release);
    for (int i = 0; s.inside.load(std::memory_order_acquire) && i < 5000; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (s.inside.load(std::memory_order_acquire))
        return false;
    s.user.store(user, std::memory_order_release);
    s.fn.store(fn, std::memory_order_release);
    return true;
}

}  // namespace host
