#pragma once
// Teleport to the waypoint.
#include "game/calls.h"

namespace features {

// Teleport to the waypoint: the vehicle you are in (or you) goes to the waypoint's own height and is held there (position
// set, speed 0, every frame) while the area streams in; once the ground probe gives the same height three frames running,
// it is put on the ground. Held at 800 m before 2026-12-15: the ground didn't load from up there (601 frames, nothing).
// Nothing is frozen: FREEZE_ENTITY_POSITION on the player ped leaves a script lock keyed to the script that happened
// to be running (VISE clears it by writing game memory), and a frozen seated ped moved out of its car froze the game
// on 2026-12-12 (21:35).
inline struct Teleport {
    int stage = 0;  // 0 idle, 1 searching
    float x = 0, y = 0, wz = 0, heading = 0;
    int frames = 0, hits = 0;
    float lastZ = 0;
    bool inVehicle = false, known = false;  // known: the waypoint has a height of its own
    Handle target;
    float Hold() const { return known ? wz + (inVehicle ? 1.5f : 1.0f) : 60.0f; }
} g_tp;

void TeleportStart(Handle ped);
void TeleportStep();

}  // namespace features
