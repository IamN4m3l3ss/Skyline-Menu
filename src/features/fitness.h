#pragma once
// Gym stats and the levels of the phone's Fitness app.
#include "game/calls.h"

#include <atomic>

namespace features {

constexpr int kGymBars = 4;  // health, stamina, melee stamina, focus
inline std::atomic<int> g_gymBar[kGymBars];
inline std::atomic<bool> g_gymLock{false};  // holds them all
inline std::atomic<int> g_fitStr{0}, g_fitCardio{0}, g_fitFocus{0};  // menu: levels as the app shows them (1-based)

// Script thread: read the current character's bars and levels into the menu values.
void FitRefresh();

// Script thread: str/cardio/focus 1-based as the app shows them, 0 = keep; max = every level to its top.
void FitApply(int str, int cardio, int focus, bool max);
// Script thread: one bar (0 health, 1 stamina, 2 melee stamina, 3 focus) to 0..100; -1 = all.
void GymSet(int bar, int value);
void GymStep(Handle ped);  // the lock

}  // namespace features
