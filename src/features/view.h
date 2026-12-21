#pragma once
// First person, field of view, crosshair.
#include "game/camera.h"

#include "menu/menu.h"

#include <imgui.h>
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
inline std::atomic<int> g_crossStyle{0}, g_crossSize{8}, g_crossGap{3}, g_crossThick{2}, g_crossAlpha{90};
inline const std::vector<std::string> kCrossStyles = {"Cross", "Dot", "Cross + Dot", "Circle", "Circle + Dot", "T"};
// The colours the list before 2026-12-21 offered, by index (menu.ini values from then).
inline const std::vector<uint32_t> kCrossLegacy = {IM_COL32(255, 255, 255, 255), IM_COL32(60, 255, 90, 255), IM_COL32(255, 50, 50, 255),
                                                   IM_COL32(40, 230, 255, 255),  IM_COL32(255, 230, 40, 255), IM_COL32(255, 60, 230, 255),
                                                   IM_COL32(0, 0, 0, 255)};
inline menu::Colour g_crossColour{IM_COL32(255, 255, 255, 255)};

void DrawCrosshair(ImDrawList* dl, float w, float h);

}  // namespace features
