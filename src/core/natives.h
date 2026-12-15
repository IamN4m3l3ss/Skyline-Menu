#pragma once
// Script natives of the running build, from <home>\db\natives-<version>.json (see db/NOTICE.md), used only when the
// title's COFF timestamp and image size match the file's build. A native is called with the game's own frame:
//   struct { uint64_t* args; uint64_t* results; int32_t argCount; int32_t pad; }   handler(&frame)
// (checked in PLAYER_PED_ID / GET_ENTITY_COORDS: [rcx] args, [rcx+8] results, [rcx+0x10] count, negative = query).
// Handles and vectors take 2 slots. Natives are called only on the script thread (script.h).
#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>

namespace natives {

using json = nlohmann::json;

struct Native {
    std::string name;
    uint64_t hash = 0;
    uint32_t rva = 0;
    int args = -1, returns = -1;  // slot counts, -1 = unknown
    std::string sig;
};

bool Init();
bool Available(std::string* why = nullptr);
const Native* Find(const std::string& nameOrHash);  // "PLAYER::PLAYER_PED_ID", "PLAYER_PED_ID" or "0x6471F11FF69D8A77"

// Script thread only. results must hold 8 slots. false: unknown native / not available / wrong thread.
bool Invoke(const Native& n, const uint64_t* args, int argCount, uint64_t* results);

// MCP
json Search(const std::string& query, size_t limit);
json CallTool(const json& a);

}  // namespace natives
