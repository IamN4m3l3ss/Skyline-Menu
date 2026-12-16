#pragma once
// Ped ESP: who is tracked each frame, and drawing skeletons, boxes, distances and weak spots.
#include "game/calls.h"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <vector>

namespace features {

inline std::atomic<bool> g_esp{false}, g_espHostileOnly{false}, g_espDistance{true}, g_espWeak{false};
inline std::atomic<bool> g_espAnimals{false};  // dangerous animals, apart from the peds
inline std::atomic<int> g_espStyle{0};  // 0 skeleton, 1 box, 2 both
inline std::atomic<int> g_espRange{150};

struct Tracked {
    Handle h;
    bool hostile = false, downed = false, threat = false, alerted = false, suspicious = false;
    int animal = -1;  // not asked yet, 0 a person, 1 a harmless animal, 2 a dangerous one
    uint32_t group = 0;
    int healthState = -1, motion = -1, incap = -1;  // last logged
    double lastHostile = -100;
    // per frame
    bool onScreen = false;
    float hx = 0, hy = 0, fx = 0, fy = 0, dist = 0;
};

inline std::vector<Tracked> g_tracked;  // script thread

void EspStep(Handle me);

// Camera frames from a picture to the people in it, usually (2026-12-16, tools/re/spotcheck.py on drawn frames). It differs from
// frame to frame, so the weak spots on chams choose it themselves (chams.hlsl); everything else uses this.
inline std::atomic<float> g_spotShift{-1};
inline std::atomic<int> g_viewDelay{0};  // test: camera frames back from the one gpu.cpp names

// Render thread: boxes from the last script frame.
void DrawEspBoxes(ImDrawList* dl, float w, float h, double now);

nlohmann::json ViewDebug();  // recent cameras and people, to check the placement against a dumped mask

}  // namespace features
