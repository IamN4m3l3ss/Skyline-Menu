#pragma once
// Speedometer HUD: speed, engine RPM and gear of the player's vehicle, drawn by the overlay.
#include "game/calls.h"

#include <imgui.h>

#include <atomic>
#include <string>
#include <vector>

namespace features {

inline std::atomic<bool> g_speedo{false};
inline std::atomic<int> g_speedoUnits{0};  // 0 mph, 1 km/h
inline std::atomic<int> g_speedoStyle{0};  // kSpeedoStyles
inline std::atomic<int> g_speedoSize{100};  // percent
inline std::atomic<int> g_speedoPos{0};     // kSpeedoPositions
inline const std::vector<std::string> kSpeedoPositions = {"Bottom Right", "Bottom Centre", "Bottom Left", "Top Right"};
inline const std::vector<std::string> kSpeedoStyles = {"Modern", "Street", "Minimal", "Race Dash", "Classic", "Neon Ring"};

void LocateSpeedo();         // once at start: the gearbox lookup's addresses
void SpeedoStep(Handle ped);  // script thread, every frame
void DrawSpeedo(ImDrawList* dl, float w, float h);  // render thread
// Moves what was drawn since vertex v0 into the chosen corner (key: what is drawn, e.g. the style).
void PlaceSpeedo(ImDrawList* dl, int v0, float w, float h, int key);

// Styles made by scripts (lua): listed after the built-in ones.
std::vector<std::string> SpeedoStyleNames();
void SetScriptSpeedoStyles(const std::vector<std::string>& names);  // script thread
void SpeedoStylePicked();                                          // the style list changed (menu)
int SpeedoScriptStyle();                                           // the chosen script style, or -1
constexpr int kNeutral = -3;  // SpeedoData::gear: neutral (bikes standing)
struct SpeedoData {
    float speedMs = 0, rpm = 0, top = 7000;  // top: the scale the built-in styles use
    int gear = -2, gears = 0;                // gear -2 unknown, 0 reverse, kNeutral neutral
};
bool SpeedoNow(SpeedoData& d);  // false: not in a vehicle

// Offline pictures (tests/menu-preview): a fixed reading, shown without easing or fading in.
void SpeedoFake(float speedMs, float rpm, float maxRpm, int gear, int gears);

}  // namespace features
