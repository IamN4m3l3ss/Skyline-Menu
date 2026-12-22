#pragma once
// Moving the player: noclip, super jump, run and swim speed; flying the vehicle, horn boost; world density.
#include "game/calls.h"

#include <atomic>

namespace features {

inline std::atomic<bool> g_noclip{false}, g_superJump{false}, g_vehFly{false}, g_hornBoost{false};
inline std::atomic<float> g_noclipSpeed{10.0f};  // m/s; Shift x4, Alt x0.25
inline std::atomic<float> g_jumpHeight{10.0f};   // m
inline std::atomic<float> g_runSpeed{1.0f}, g_swimSpeed{1.0f};  // times normal
inline std::atomic<float> g_flySpeed{30.0f};     // m/s
inline std::atomic<float> g_hornPower{25.0f};    // m/s gained per second of horn
inline std::atomic<float> g_hornTop{140.0f};     // m/s, horn boost stops adding above it
inline std::atomic<int> g_driftGrip{40};         // drift mode: rear tyres' sideways grip, percent of the game's own
inline std::atomic<int> g_driftPower{60};        // drift mode: percent of the speed a slide on the gas scrubs off that is given back
inline std::atomic<float> g_pedDensity{100.0f}, g_trafficDensity{100.0f};  // percent; 100 = the game's own

void MovementStep(Handle ped, int frame);  // script thread, every frame
void MovementShutdown();                   // script thread: lets go of anything flown
bool MovementActive();                     // anything to undo

}  // namespace features
