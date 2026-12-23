#pragma once
// Teleport to the waypoint.
#include "game/calls.h"

#include <mutex>
#include <string>
#include <vector>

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
    double since = g_playTime;
    float lastZ = 0;
    bool inVehicle = false, known = false;  // known: the waypoint has a height of its own
    bool exact = false;                     // a saved place: put back at its own height
    float exactZ = 0;
    std::string what = "waypoint";
    Handle target;
    float Hold() const { return known ? wz + (inVehicle ? 1.5f : 1.0f) : 60.0f; }
} g_tp;

// Highest ground below (x, y, probeZ); false when the game has none there (not streamed in).
bool GroundAt(float x, float y, float probeZ, float& z);

void TeleportStart(Handle ped);  // to the waypoint
// exact: a saved spot (z = where you stood); else z is the map's height there (0 = unknown).
void TeleportTo(Handle ped, float x, float y, float z, bool exact, const std::string& what);

// Saved places (settings/places.ini) and where you were before the last teleport.
struct Place {
    std::string name;
    float x = 0, y = 0, z = 0, heading = 0;
};
extern std::mutex g_placesMutex;
extern std::vector<Place> g_places;
extern Place g_back;
extern bool g_haveBack;
void LoadPlaces();
void SavePlaceHere(Handle ped);  // script thread
void RemovePlace(size_t i);
void TeleportStep();

}  // namespace features
