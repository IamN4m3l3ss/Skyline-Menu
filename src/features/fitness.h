#pragma once
// Gym stats and the levels of the phone's Fitness app.
#include "game/calls.h"

#include <atomic>

namespace features {

inline std::atomic<bool> g_reqGymMax{false}, g_keepGymMax{false};
inline double g_nextGymCheck = 0;
inline std::atomic<int> g_fitStr{0}, g_fitCardio{0}, g_fitFocus{0};  // menu: levels as the app shows them (1-based)

// Script thread: read the current character's levels into the menu values.
void FitRefresh();

// Script thread: str/cardio/focus 1-based as the app shows them, 0 = keep; max = every level to its top.
void FitApply(int str, int cardio, int focus, bool max);
void GymMax(Handle ped, bool always);

}  // namespace features
