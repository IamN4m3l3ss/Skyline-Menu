#pragma once
// Built-in features (player first; vehicles and weapons next) and the menu tree that drives them. Menu actions run
// on the render thread and only set flags or queue work; everything that calls natives runs on the script thread
// (the per-tick function, once per game frame).
#include <nlohmann/json.hpp>

struct ImDrawList;

namespace features {
// Chams: what the overlay's shader needs (render thread). Spots in pixels; red 1 = deadly, 0 = downing.
struct ChamSpot {
    float x, y, r, red;
};
struct ChamLook {
    float fill, glow, glowSize, edge, edgeAlpha, spots, hostile[3], threat[3], other[3], downed[3], seen[3], hidden[3];
    bool bySight;
};
// Three sets of the same length: placed with the camera one frame older, the named one, one newer. Which of them made
// the picture can't be told for sure here (it drifts by one): the shader takes the set that lies on the bodies.
const std::vector<ChamSpot>& ChamSpots(int set);
ChamLook GetChamLook();
nlohmann::json ViewDebug();  // recent cameras and people, to check the placement against a dumped mask


void Init();      // builds the menu, registers the script tick
void Shutdown();  // turns applied effects off where that is safe, clears the tick
nlohmann::json Status();
void DrawOverlay(ImDrawList* dl, float w, float h, double now);  // render thread, every frame (ESP)
bool InVehicle();     // the player is in (or entering) a vehicle, as of the last game frame
bool WantsOverlay();  // ESP or the aim circle is on: draw even with the menu closed
nlohmann::json NearbyVehiclesTool();
nlohmann::json NearbyPedsTool();
nlohmann::json PedMaskTool(int channel, float strength, float distance);
nlohmann::json DeleteVehicleTool(const nlohmann::json& args);  // diagnostic: the player's nearby vehicles (runs natives)

}  // namespace features
