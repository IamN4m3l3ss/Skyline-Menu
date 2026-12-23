#include "game/prompts.h"

#include "game/addresses.h"
#include "game/calls.h"
#include "game/mem.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace prompts {
using mem::Rd;

// [manager +0x140] list*[u32 at +0x148] (53); list: +8 prompt*[4], +0x28 u32 how many, +0xA0 the next one (title+0x6FB3A6).
// Prompt: +0x30 {u16 action id, u8, u8}[4], +0x40 u32 how many (title+0x508EF0), +0xBD8 u32 why it is hidden, 0 = it isn't.
bool Actions(std::vector<uint16_t>& ids) {
    static std::string why;
    uint64_t manager = 0, lists = 0;
    uint32_t n = 0;
    ids.clear();
    if (!addr::Need({&addr::button_prompts}, why) || !Rd(addr::button_prompts.at, manager) || !manager || !Rd(manager + 0x140, lists) || !lists ||
        !Rd(manager + 0x148, n) || !n || n > 256)
        return false;
    std::vector<uint64_t> heads(n);
    if (!mem::Read(lists, heads.data(), n * sizeof(uint64_t)))
        return false;
    for (uint64_t at : heads)
        for (int links = 0; at && links < 16; ++links) {
            uint8_t list[0xA8];
            if (at < 0x10000 || !mem::Read(at, list, sizeof list))
                break;
            uint64_t prompt[4];
            uint32_t count = 0;
            memcpy(prompt, list + 8, sizeof prompt), memcpy(&count, list + 0x28, 4), memcpy(&at, list + 0xA0, 8);
            for (uint32_t i = 0; i < count && count <= 4; ++i) {
                struct {
                    uint16_t id;
                    uint8_t kind, zero;
                } action[4];
                uint32_t actions = 0, hidden = 1;
                if (!Rd(prompt[i] + 0x30, action) || !Rd(prompt[i] + 0x40, actions) || !Rd(prompt[i] + 0xBD8, hidden) || hidden || actions > 4)
                    continue;
                for (uint32_t k = 0; k < actions; ++k)
                    if (std::find(ids.begin(), ids.end(), action[k].id) == ids.end())
                        ids.push_back(action[k].id);
            }
        }
    return true;
}

// Groups of 16 control bytes (the hash's low 7 bits, >= 0x80 = empty) and 16 {u32 hash, u16 id, u8, u8}; title+0xB1B050.
uint16_t ActionId(std::string_view name) {
    static std::string why;
    const uint32_t hash = features::Joaat(name);
    uint32_t groups = 0;
    uint64_t at = 0;
    if (!addr::Need({&addr::input_actions}, why) || !Rd(addr::input_actions.at + 0x30, groups) || !groups || groups > 4096 || groups & (groups - 1) ||
        !Rd(addr::input_actions.at + 0x38, at) || !at)
        return 0;
    for (uint32_t i = 0, g = hash >> 7 & (groups - 1); i < groups; ++i, g = (g + 1) & (groups - 1)) {
        struct {
            uint8_t control[16];
            struct {
                uint32_t hash;
                uint16_t id;
                uint8_t kind, zero;
            } entry[16];
        } group;
        static_assert(sizeof group == 0x90);
        if (!Rd(at + uint64_t(g) * sizeof group, group))
            return 0;
        bool full = true;
        for (int k = 0; k < 16; ++k)
            if (group.control[k] >= 0x80)
                full = false;
            else if (group.entry[k].hash == hash)
                return group.entry[k].id;
        if (!full)
            return 0;
    }
    return 0;
}

}  // namespace prompts
