#pragma once
// Starts and stops the features and runs them once per game frame. Each feature has its own file in this folder; the
// menu tabs are in menu/pages.cpp. Menu actions run on the render thread and only set flags or queue work: everything
// that calls natives runs on the script thread.
#include <nlohmann/json.hpp>

struct ImDrawList;

namespace features {

void Init();      // builds the menu, registers the script tick
void Shutdown();  // turns applied effects off where that is safe, clears the tick
nlohmann::json Status();
void DrawOverlay(ImDrawList* dl, float w, float h, double now);  // render thread, every frame (ESP)
bool InVehicle();     // the player is in (or entering) a vehicle, as of the last game frame
bool WantsOverlay();  // ESP or the aim circle is on: draw even with the menu closed

}  // namespace features
