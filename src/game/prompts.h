#pragma once
// The game's button prompts (RACE / DECLINE, a phone notification's button, ...): which buttons they ask for right now.
#include <cstdint>
#include <string_view>
#include <vector>

namespace prompts {

// The ids of the actions the prompts in use ask for ("INPUT_CONTEXT_A", ...). The game fills its lists anew every frame, so a
// read can come out short: ask again. False: can't tell.
bool Actions(std::vector<uint16_t>& ids);
uint16_t ActionId(std::string_view name);  // 0: no such action, or can't tell

}  // namespace prompts
