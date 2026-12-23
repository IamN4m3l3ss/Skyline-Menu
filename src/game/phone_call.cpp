#include "game/phone_call.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/mem.h"

#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>

namespace phone_call {
using mem::Rd;

namespace {
// Script objects start with a pointer to their class; its name hash stands at +0x18. Seen live 2026-12-23: the manager (one, it
// stays where it is) holds the call at +0x58; the call's state at +0x19C: 1 dialling, 4 connected, 7 ended (4.3 s, then let go).
constexpr uint32_t kManager = 0x442EB295, kCall = 0x52AE0A2C;
constexpr size_t kSlice = 256 << 10;
constexpr uint64_t kMask = 0x00FFFFFFFFFFFFFFull;  // references carry flags in the top byte

uint64_t g_manager = 0, g_class = 0;  // the object and its class pointer, checked before every use

bool IsClass(uint64_t cls, uint32_t want) {
    uint32_t h = 0;
    return cls && Rd(cls + 0x18, h) && h == want;
}

// One slice a tick, so a pass over the 13 MB takes about two seconds and no frame notices.
void Search() {
    static uint64_t at = 0;
    static double next = 0;
    static std::unordered_set<uint64_t> other;  // class pointers already looked at
    static std::vector<uint64_t> buf(kSlice / 8);
    uint64_t heap = 0;
    uint32_t size = 0;
    if (core::Now() < next || !Rd(addr::script_heap.at, heap) || !Rd(addr::script_heap_size.at, size) || !heap || size > (256u << 20))
        return;
    if (at >= size) {
        at = 0, next = core::Now() + 5, other.clear();  // not there (yet: the scripts start with the save)
        return;
    }
    const size_t n = std::min<uint64_t>(kSlice, size - at);
    if (mem::Read(heap + at, buf.data(), n))
        for (size_t i = 0; i < n / 8; ++i) {
            const uint64_t v = buf[i];
            if (v < 0x100000000ull || v >> 47 || v & 7 || (v >= heap && v < heap + size) || !other.insert(v).second)
                continue;
            if (IsClass(v, kManager)) {
                g_manager = heap + at + i * 8, g_class = v, at = 0, other.clear();
                LOG_I("phone_call: call manager found");
                return;
            }
        }
    at += n;
}
}  // namespace

bool Going() {
    static std::string why;
    if (!addr::Need({&addr::script_heap, &addr::script_heap_size}, why))
        return false;
    uint64_t cls = 0, call = 0;
    if (g_manager && (!Rd(g_manager, cls) || cls != g_class || !IsClass(cls, kManager)))
        g_manager = 0;  // another save was loaded
    if (!g_manager) {
        Search();
        return false;
    }
    return Rd(g_manager + 0x58, call) && (call &= kMask) && Rd(call, cls) && IsClass(cls, kCall);
}

}  // namespace phone_call
