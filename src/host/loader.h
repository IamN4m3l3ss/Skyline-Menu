#pragma once
// The loader (src/host) and the core (everything else). The loader is what PengVIn loads; it owns what has to outlive a
// core: the hooks, the log lines, PengVIn's callbacks. Release builds link both into one skyline.so. Dev builds make
// skyline.so (the loader) and skyline.core.so, which the loader runs from a copy and loads again when it changes.
// Both sides are built from this tree together, so C++ types are fine here, but no std:: objects cross (each library
// has its own C++ runtime).
#include "host/pengvin.h"

#include <bit>
#include <cstddef>
#include <cstdint>

namespace host {

// A hooked function's registers on entry (Win64), changeable by the handler. The layout is used by hook_entry.S.
struct Regs {
    uint64_t xmm[16][2];  // 0x000
    uint64_t rax, rcx, rdx, r8, r9, r10, r11, rdi, rsi;  // 0x100
    uint64_t rsp;   // 0x148: at entry, [rsp] = return address, [rsp + 0x28] = 5th argument
    uint64_t skip;  // 0x150: set nonzero to not run the original; rax goes back to the caller
    uint64_t slot;  // 0x158: (the loader's)
    float F(int i) const { return std::bit_cast<float>(uint32_t(xmm[i][0])); }  // the low float of xmm i
    void SetF(int i, float v) { xmm[i][0] = (xmm[i][0] & ~uint64_t(0xFFFFFFFF)) | std::bit_cast<uint32_t>(v); }
    uint64_t Stack(int arg) const { return reinterpret_cast<const uint64_t*>(rsp)[arg + 1]; }  // arg 4 = the 5th
};
static_assert(offsetof(Regs, rax) == 0x100 && offsetof(Regs, rsi) == 0x140 && offsetof(Regs, rsp) == 0x148 &&
              offsetof(Regs, slot) == 0x158 && sizeof(Regs) == 0x160);

using HookFn = void (*)(void* user, Regs* r);  // on the thread that called the function; keep it short, never throw
using LogReadFn = void (*)(void* user, uint64_t seq, double time, int level, const char* text);

constexpr uint32_t kVersion = 1;  // a core for another version of this interface needs the loader of its build

struct Loader {
    uint32_t version;
    const pengvin::Host* pv;
    uint32_t reloads;      // 0 for the first core of the session
    const char* coreFile;  // what is running ("skyline.so" in release builds)
    void (*log)(int level, const char* text);  // 0 debug, 1 info, 2 warning, 3 error
    double (*now)();                           // seconds since the game started us
    // A hook on the function at target, whose first n bytes must be expected. The same target again gives the same slot.
    // < 0: refused, why in err.
    int32_t (*hook)(uintptr_t target, const uint8_t* expected, size_t n, const char* name, char* err, size_t errLen);
    bool (*setHandler)(int32_t slot, HookFn fn, void* user);  // null: none; waits until no thread is in the old one
    bool (*hooked)(uintptr_t target);                          // our hook is there
    uint64_t (*logRead)(uint64_t after, LogReadFn fn, void* user);
    void (*requestReload)();  // dev builds
};

struct Core {
    uint32_t version;
    const char* build;  // version and build time
    // state: what the previous core handed over at stop (or null).
    bool (*start)(const Loader* l, const char* state, size_t n);
    // Undo what the core changed in the game; *state (malloc'd, the loader frees it) goes to the next core.
    void (*stop)(char** state, size_t* n);
    void (*tick)(uint32_t frame, double dt, bool playerReady);
    void (*overlay)(const pengvin::Surface* s);
    bool (*key)(uint8_t vk, bool down, uint16_t repeats, uint8_t mods);
    bool (*mouse)(uint8_t buttons, int32_t dx, int32_t dy, int32_t wheel);
    uint32_t (*pad)(uint32_t slot, bool connected, pengvin::Pad* pad);
    bool (*script)(uintptr_t thread, uint32_t frame);  // before each game script thread runs; true: the next ones too
    size_t (*canvases)(uint32_t* out, size_t cap);     // its overlay pictures, freed after it is gone
};

}  // namespace host

extern "C" const host::Core* SkylineCore();  // the core's one export
