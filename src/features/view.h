#pragma once
// First person, field of view, crosshair.
#include "game/camera.h"

#include <imgui.h>

#include <atomic>
#include <string>
#include <vector>

namespace features {

inline std::atomic<bool> g_firstPerson{false}, g_firstPersonVeh{false};
inline std::atomic<int> g_fov[camera::kFovViews] = {0, 0, 0, 0};

// Drawn at the screen centre by the overlay (render thread). Hidden while a loading screen shows or the screen isn't
// faded in (RadioStep reads both every 0.25 s on the script thread).
inline std::atomic<bool> g_cross{false}, g_crossFpOnly{false};
inline std::atomic<int> g_crossStyle{0}, g_crossSize{8}, g_crossGap{3}, g_crossThick{2}, g_crossColour{0}, g_crossAlpha{90};
inline const std::vector<std::string> kCrossStyles = {"Cross", "Dot", "Cross + Dot", "Circle", "Circle + Dot", "T"};
inline const std::vector<std::string> kCrossColours = {"White", "Green", "Red", "Cyan", "Yellow", "Magenta", "Black"};

void DrawCrosshair(ImDrawList* dl, float w, float h);

}  // namespace features
