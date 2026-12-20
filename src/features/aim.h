#pragma once
// Silent aim, no spread, no recoil: the hook on the game's weapon fire.
#include "game/calls.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace features {

inline std::atomic<bool> g_silentAim{false}, g_saHostileOnly{false}, g_saIgnoreDowned{true}, g_saWalls{true}, g_saShowFov{true};

// The bones silent aim may use (index = kAimTargetNames), tried in kAimOrder (the menu's order): the first one
// that can be seen wins; behind cover (Through Walls) the first ticked one.
inline std::atomic<bool> g_saBones[8] = {true, true, true, true, true, true, true, true};
inline constexpr int kAimOrder[] = {0, 1, 5, 6, 2, 3, 4, 7};  // head, heart, chest, pelvis, knees, elbows, hands, feet
inline std::atomic<float> g_saFov{0.2f};
inline int32_t g_fireSlot = -1;
inline std::string g_fireWhy = "not installed";
inline std::atomic<bool> g_noSpread{false}, g_noRecoil{false};
// One more bullet of `weapon` from `owner`, past the fire hook's redirect (rapid fire).
void ExtraBullet(const V3& from, const V3& to, uint32_t weapon, Handle owner);

void InstallFireHook();
void RecoilStep(Handle me);
void SilentAimStep(Handle me);

}  // namespace features
