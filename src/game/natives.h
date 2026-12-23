#pragma once
// Script natives. PengVIn calls them (guarded, only handlers it checked); db/natives.json adds how many argument slots
// each takes, which is checked before every call. Handles and vectors take 2 slots. Script thread only.
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace natives {

struct Native {
    std::string name;  // "PLAYER::PLAYER_PED_ID"
    uint64_t hash = 0;
    uint32_t rva = 0;  // the handler, from our list (0 unknown); check the bytes there before reading its code
    int args = -1, returns = -1;  // slot counts, -1 = unknown
    std::string sig;
};

bool Init();
const Native* Find(const std::string& nameOrHash);  // "PLAYER::PLAYER_PED_ID", "PLAYER_PED_ID" or "0x6471F11FF69D8A77"
// PengVIn writes every result slot it is told there is room for, used by the native or not: always 16, and the type says so.
constexpr size_t kResults = 16;
using Results = std::span<uint64_t, kResults>;
// false: not on the script thread, refused, or it faulted.
bool Invoke(const Native& n, const uint64_t* args, int argCount, Results results);
// Natives whose name contains query (any case); total = all matches.
std::vector<Native> Search(const std::string& query, size_t limit, size_t& total);
size_t Count();

}  // namespace natives
