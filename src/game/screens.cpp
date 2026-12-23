#include "game/screens.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/mem.h"

#include <map>
#include <string>

namespace screens {
using mem::Rd;

namespace {
constexpr uint32_t kMost = 256;  // 29 in the table when it was read

// [table object +0x20] -> {u32 name, u64 screen}[u16 at +0x28]
bool Table(uint64_t& list, uint16_t& n) {
    static std::string why;
    uint64_t t = 0;
    return addr::Need({&addr::hud_screens}, why) && Rd(addr::hud_screens.at, t) && t && Rd(t + 0x20, list) && list && Rd(t + 0x28, n) &&
           n && n <= kMost;
}

// Shown = loaded (stage 2, nothing pending) and not hidden (bit 0, which bit 1 overrules).
bool IsShown(uint64_t screen) {
    uint32_t flags = 0;
    uint16_t pending = 0;
    uint8_t stage = 0;
    return Rd(screen + 0x34, flags) && Rd(screen + 0x38, pending) && Rd(screen + 0x3A, stage) && stage == 2 && !pending &&
           ((flags & 2) || !(flags & 1));
}
}  // namespace

bool Ready() {
    uint64_t list = 0;
    uint16_t n = 0;
    return Table(list, n);
}

bool Shown(uint32_t name) {
    uint64_t list = 0;
    uint16_t n = 0;
    if (!Table(list, n))
        return false;
    uint32_t lo = 0, hi = n;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        uint32_t at = 0;
        if (!Rd(list + mid * 16, at))
            return false;
        if (at == name) {
            uint64_t screen = 0;
            return Rd(list + mid * 16 + 8, screen) && screen && IsShown(screen);
        }
        at < name ? lo = mid + 1 : hi = mid;
    }
    return false;
}

#if SKYLINE_DEV
void LogChanges() {
    static std::map<uint32_t, bool> last;
    uint64_t list = 0, screen = 0;
    uint16_t n = 0;
    if (!Table(list, n))
        return;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t name = 0;
        if (!Rd(list + i * 16, name) || !Rd(list + i * 16 + 8, screen) || !screen)
            continue;
        const bool on = IsShown(screen);
        if (auto [it, fresh] = last.try_emplace(name, on); (fresh && on) || it->second != on)
            it->second = on, LOG_I("screens: %08X %s", name, on ? "shown" : "hidden");
    }
}
#endif

}  // namespace screens
