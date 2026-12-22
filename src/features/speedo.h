#pragma once
// Speedometer HUD: speed, engine RPM and gear of the player's vehicle, drawn by the overlay.
#include "game/calls.h"
#include "menu/menu.h"

#include <imgui.h>

#include <atomic>
#include <string>
#include <vector>

namespace features {

inline std::atomic<bool> g_speedo{false};
inline std::atomic<int> g_speedoUnits{0};  // 0 mph, 1 km/h
inline std::atomic<int> g_speedoStyle{0};  // kSpeedoStyles
inline std::atomic<int> g_speedoSize{100};  // percent
inline std::atomic<int> g_speedoPos{0};     // kSpeedoPositions: older menu.ini only, turned into X / Y once
inline std::atomic<int> g_speedoX{-50}, g_speedoY{-50};  // pixels: >= 0 from the left / top edge, < 0 from the right / bottom
inline const std::vector<std::string> kSpeedoPositions = {"Bottom Right", "Bottom Centre", "Bottom Left", "Top Right"};
// Saved by index: 0 was "Modern", 5 "Neon Ring" (2026-12-21 redesign).
inline const std::vector<std::string> kSpeedoStyles = {"Sport", "Street", "Minimal", "Race Dash", "Classic", "Tuner"};
// Extra gauges: turbo (estimated, the game has none), nitro (only with a tank), fuel (only with a tank).
inline std::atomic<bool> g_speedoTurbo{true}, g_speedoNitro{true}, g_speedoFuel{true};
// Colours: the style's own, the menu's accents (main + second, the rest the style's), or all picked.
inline std::atomic<int> g_speedoColours{0};
inline const std::vector<std::string> kSpeedoColourSources = {"Style", "Menu", "Custom"};
// main: scale, rim, glow; second: needle, highlights; then redline, numbers, nitro, fuel, boost (also the turbo dial's lit
// ticks), face (the dial's background), revs (the lit revs)
inline menu::Colour g_speedoMain{IM_COL32(70, 200, 255, 255)}, g_speedoSecond{IM_COL32(255, 120, 40, 255)},
    g_speedoRed{IM_COL32(255, 52, 64, 255)}, g_speedoText{IM_COL32(255, 255, 255, 255)}, g_speedoNos{IM_COL32(60, 225, 110, 255)},
    g_speedoFuelC{IM_COL32(255, 255, 255, 255)}, g_speedoBoost{IM_COL32(70, 200, 255, 255)}, g_speedoFace{IM_COL32(16, 34, 62, 255)},
    g_speedoRevs{IM_COL32(70, 200, 255, 255)};  // revs: the lit part of the rev bar / ticks (the unlit part is main)
inline menu::Colour* const kSpeedoColourSlots[] = {&g_speedoMain, &g_speedoSecond, &g_speedoRed, &g_speedoText, &g_speedoNos,
                                                   &g_speedoFuelC, &g_speedoBoost, &g_speedoFace, &g_speedoRevs};
// Glow and soft shadows (owner 2026-12-22): 0..100 %; their colours are custom colours (Colours = Custom), else the style's.
inline std::atomic<int> g_speedoGlow{100}, g_speedoShadow{100};
inline menu::Colour g_speedoGlowC{IM_COL32(70, 200, 255, 255)}, g_speedoShadowC{IM_COL32(0, 0, 0, 255)};
float EngineThrottle(Handle veh);  // the engine's throttle -1..1 (1 = floored), -2 = not readable
void SeedSpeedoColours();  // Custom picked: the pickers start from the style's own colours if all are untouched

void LocateSpeedo();         // once at start: the gearbox lookup's addresses
void SpeedoStep(Handle ped);  // script thread, every frame
void DrawSpeedo(ImDrawList* dl, float w, float h);  // render thread
// Moves what was drawn since vertex v0 into the chosen corner (key: what is drawn, e.g. the style).
// fit: scaled so every built-in style has the same size (their boxes fitted into one frame).
void PlaceSpeedo(ImDrawList* dl, int v0, float w, float h, int key, bool fit = false);

// Styles made by scripts (lua): listed after the built-in ones.
std::vector<std::string> SpeedoStyleNames();
void SetScriptSpeedoStyles(const std::vector<std::string>& names);  // script thread
void SpeedoStylePicked();                                          // the style list changed (menu)
int SpeedoScriptStyle();                                           // the chosen script style, or -1
constexpr int kNeutral = -3;  // SpeedoData::gear: neutral (bikes standing)
struct SpeedoData {
    float speedMs = 0, rpm = 0, top = 7000;  // top: the scale the built-in styles use
    float limit = 0;                         // the engine's rev limiter, 0 = unknown
    float upshift = 0;                       // the gearbox's upshift point at full throttle, 0 = unknown
    int gear = -2, gears = 0;                // gear -2 unknown, 0 reverse, kNeutral neutral
    float fuel = -1, nitro = -1;             // 0..1, -1 = no tank
    bool nitroOn = false;
    float boost = 0;                         // boost estimate, -1 (vacuum) .. 1
    float redline = 0;                       // where the built-in styles' red starts (rpm)
    float throttle = -2;                     // -1 .. 1, -2 = unknown
    int induction = 0;                       // fitted: 0 none, 1 turbo, 2 supercharger
    bool bike = false;
    bool showTurbo = false, showNitro = false, showFuel = false;  // the gauge is on in the menu and the vehicle has it
    // the speedometer colours in use (IM_COL32): main, second, redline, numbers, nitro, fuel, boost, face, revs
    uint32_t colours[9] = {};
};
bool SpeedoNow(SpeedoData& d);  // false: not in a vehicle
std::string GearText(int gear);  // "" unknown, "N" neutral, "R" reverse, else the number

// Offline pictures (tests/menu-preview): a fixed reading, shown without easing or fading in.
void SpeedoFake(float speedMs, float rpm, float maxRpm, int gear, int gears);

}  // namespace features
