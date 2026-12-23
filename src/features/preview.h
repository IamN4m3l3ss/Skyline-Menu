#pragma once
// The see-before-you-spawn vehicle in front of the camera.
#include "game/calls.h"

#include <atomic>
#include <functional>
#include <cstdint>

namespace features {

// Resting on a vehicle in the spawner shows a slowly turning copy floating to the right of the view (moved with the
// camera every frame; collision and gravity off, invincible, locked, forced to high detail). It is a real vehicle made
// like a spawn (owned by our script, so it can be deleted), created high above the spot so it never appears inside
// anything: moving on deletes it. Selecting a vehicle deletes the preview and spawns normally. Vehicles can't be made
// see-through (SET_ENTITY_ALPHA, above).
// The hovered vehicle's model and its neighbours' are requested as soon as the hover lands (model cache above).
inline std::atomic<int> g_previewWant{-1};  // menu hover (render thread)
inline std::atomic<int> g_previewPrev{-1}, g_previewNext{-1};  // the hovered item's neighbours on the page
inline std::atomic<uint32_t> g_previewState{0};  // personal vehicle hovered: its stored state goes on the preview
inline std::atomic<int> g_previewMine{0};        // My Cars entry hovered: its parts go on the preview
inline std::atomic<bool> g_previewOn{true};

inline struct Preview {
    int stage = 0;  // 0 idle, 1 model loading, 2 waiting for the vehicle, 3 showing
    int idx = -1, frames = 0;
    double since = 0;  // stage 1 began (g_playTime)
    bool cancel = false, hdLogged = false;
    float heading = 0, dist = 9;
    int task = -1;
    Handle ped, veh;
    int wantIdx = -1, failedIdx = -1;
    uint32_t state = 0, wantState = 0;
    int mine = 0, wantMine = 0;
    double wantSince = 0;
} g_pv;

// A menu item's onHover: shows g_vehs[idx] while it is selected, with a stored state or a My Cars entry on it.
std::function<void(bool)> HoverPreview(int idx, int prev = -1, int next = -1, uint32_t state = 0, int mine = 0);
void PreviewEnd(const char* why);
void PreviewStep(Handle ped, int frame);

}  // namespace features
