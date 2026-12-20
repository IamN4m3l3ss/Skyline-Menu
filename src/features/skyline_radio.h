#pragma once
// Skyline Radio in the game: the menu, the station on the car radio wheel, pausing with the game.
#include "game/calls.h"

#include <atomic>
#include <string>
#include <cstdint>

namespace features {

// Skyline Radio (radio.cpp plays; here: menu values and the game side)
inline std::atomic<bool> g_radioOn{false}, g_radioShuffle{false}, g_radioNormalize{true};
inline std::atomic<int> g_radioVolume{60};
inline std::atomic<int> g_radioLevel{-12};
inline std::atomic<int> g_eqBand[10]{};
inline std::string g_eqPreset;  // menu thread / init
inline std::atomic<bool> g_eqAll{false};
void ApplyEq();
bool SetEqPreset(const std::string& name, std::string& why);
void LoadEqPreset();  // at start, after the menu values
inline std::atomic<int> g_stationLabel{0};     // the station's name in the wheel: 0 "Skyline Station", 1 the playlist
inline std::atomic<bool> g_stationName{true};   // our name on the wheel (off = the game's answer, for comparing)
inline std::atomic<bool> g_stationWant{false};  // "Skyline Station" in the wheel
inline std::atomic<bool> g_screenOk{false};  // no loading screen + faded in (crosshair; render thread reads)

// One rule (owner 2026-12-14, the modes + car-radio muting fought the wheel): with Skyline Station in the wheel the
// music plays exactly while the car radio is tuned to it; without it Skyline Radio is a plain player from the menu.
// Nothing here turns the game's radio off or changes its volume.
void RadioStep(Handle ped);
void BuildRadioMenu(int page);

// MISC::_GET_PAUSE_STATE_FLAGS (handler title+0x3E86BE0 -> title+0x3EB0870, read 2026-12-14) is four plain globals:
// bit 0 byte [title+0x7446278] != 0, bit 1 byte [title+0xABBE2E0], bits 2+ byte [title+0xABBE2E1] << 2, bit 7 when
// u32 [[title+0xA02D000]] == 2. 0 in normal play (checked live 22:3x). Read directly here, so it works on the radio
// thread even if scripts stop while the pause menu is open. Which bit the pause menu / map set: logged on change.
inline uintptr_t g_pauseBase = 0;

bool GamePausedProbe();

}  // namespace features
