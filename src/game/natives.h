#pragma once
// Script natives. PengVIn calls them (guarded, only handlers it checked); db/natives.json adds how many argument slots
// each takes, which is checked before every call. Handles and vectors take 2 slots. Script thread only.
#include <cstdint>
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
// results: 16 slots. false: not on the script thread, refused, or it faulted.
bool Invoke(const Native& n, const uint64_t* args, int argCount, uint64_t* results);
// Natives whose name contains query (any case); total = all matches.
std::vector<Native> Search(const std::string& query, size_t limit, size_t& total);
size_t Count();

}  // namespace natives
