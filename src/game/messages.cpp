#include "game/messages.h"

#include "game/addresses.h"
#include "game/mem.h"

#include <string>

namespace messages {
using mem::Rd;

// [manager +0x1440] message*[u32 at +0x143C]; message: +0x48 u32 kind, +0x50 u8 1 once it is on the screen (title+0x225D420
// goes through the list the same way).
bool Shown(uint32_t& kinds) {
    static std::string why;
    uint64_t manager = 0, list = 0;
    uint32_t n = 0;
    kinds = 0;
    if (!addr::Need({&addr::hud_messages}, why) || !Rd(addr::hud_messages.at, manager) || !manager || !Rd(manager + 0x143C, n) || n > 256 ||
        !Rd(manager + 0x1440, list) || (n && !list))
        return false;
    for (uint32_t i = 0; i < n; ++i) {
        uint64_t m = 0;
        uint32_t kind = 0;
        uint8_t shown = 0;
        if (Rd(list + i * 8, m) && m && Rd(m + 0x48, kind) && Rd(m + 0x50, shown) && shown == 1 && kind < 13)
            kinds |= 1u << kind;
    }
    return true;
}

}  // namespace messages
