#pragma once
// Explosive rounds, one-hit kills, the weapon in hand.
#include "game/calls.h"

#include <atomic>
#include <cstdint>

namespace features {

inline std::atomic<bool> g_explosiveRounds{false}, g_oneHit{false};
inline std::atomic<int> g_explosionType{0};
inline std::atomic<float> g_explosionSize{1.0f};

uint32_t CurrentWeapon(Handle ped);
void ShotStep(Handle ped);

}  // namespace features
