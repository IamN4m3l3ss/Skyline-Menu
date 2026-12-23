#pragma once
// The game's HUD messages (text messages, tips, race titles, ...): one manager holds them all, waiting or on the screen.
#include <cstdint>

namespace messages {

constexpr uint32_t kBanner = 1u << 0, kCard = 1u << 12;  // the two kinds with a picture: a sender's, for one

// Which kinds show right now, one bit each (13 kinds). False: can't tell.
bool Shown(uint32_t& kinds);

}  // namespace messages
