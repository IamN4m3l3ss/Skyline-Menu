#pragma once
// Chams: marks people in the game's entity mask, which the overlay then colours.
#include "game/calls.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace features {

// What the overlay's shader needs (render thread). Spots in pixels; red 1 = deadly, 0 = downing.
struct ChamSpot {
    float x, y, r, red;
};
struct ChamLook {
    float fill, glow, glowSize, edge, edgeAlpha, spots, hostile[3], threat[3], other[3], downed[3], seen[3], hidden[3];
    bool bySight;
};
// The same spots placed for several moments: set = camera (one older, the named one, one newer) * kSpotShifts + how old the
// people are. Which camera made the picture is the same for a long time, then shifts by one (2026-12-16): the overlay counts
// the spots' pixels on bodies for each camera and changes g_spotCam only when another one is better for a while. Choosing
// every frame, or per person, made the spots jump. The people's ages are only for tools/re/spotcheck.py.
#if SKYLINE_DEBUG
inline constexpr int kSpotShifts = 11, kSpotUsual = 4;  // half a frame a step; kSpotUsual is g_spotShift
#else
inline constexpr int kSpotShifts = 1, kSpotUsual = 0;
#endif
inline constexpr int kSpotCams = 3, kSpotSets = kSpotCams * kSpotShifts;
#ifdef __linux__  // PengVIn: no camera picking (D3D12 occlusion counts); the middle one fits (owner 2026-12-19)
inline std::atomic<int> g_spotCam{1};
#else
inline std::atomic<int> g_spotCam{0};
#endif
inline constexpr int kSpotsPerPerson = 9;    // always that many, r = 0 for a missing one
const std::vector<ChamSpot>& ChamSpots(int set);
// For a renderer on another thread than the ESP drawing (PengVIn): DrawEspBoxes publishes its sets when done, CopySpots
// reads one of them under a lock.
void PublishSpots();
size_t CopySpots(int set, ChamSpot* out, size_t max);
ChamLook GetChamLook();
nlohmann::json PedMaskTool(int channel, float strength, float distance);

inline bool g_maskPass = false;

// Focus rewrites everybody's values all the time (they fade with distance): against ours that flickers. A replace hook
// on the setter drops the game's writes to the peds we mark; our own come from one thread.
inline int32_t g_maskSlot = -1;
inline std::atomic<uint64_t> g_maskDropped{0};

void LocateMaskPass();

inline std::vector<Handle> g_highlighted;  // script thread
inline constexpr int kStyleChams = 4;
inline std::atomic<int> g_chamBy{0};  // 0 who they are, 1 health, 2 in sight or behind cover

void GlowClear();

// The game's entity mask (what Focus glows with) for the peds the ESP shows (threats only with Threats Only): the mask
// pass and the through-wall weight. gpu.cpp copies it, the overlay colours it; Focus's own effect is not used (it tints
// the whole picture and its glow is faint and trails, owner 2026-12-15).
void GlowUpdate();

inline const std::vector<std::string> kChamColours = {"Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "Pink", "White", "Grey"};
inline std::atomic<int> g_chamFill{45}, g_chamGlow{60}, g_chamGlowSize{14}, g_chamEdge{2}, g_chamEdgeAlpha{100}, g_chamSpots{45};
inline std::atomic<int> g_chamHostile{0}, g_chamThreat{1}, g_chamOther{8}, g_chamDowned{9}, g_chamSeen{3}, g_chamHidden{0};
inline std::vector<ChamSpot> g_spots[kSpotSets];  // render thread; see ChamSpots

}  // namespace features
