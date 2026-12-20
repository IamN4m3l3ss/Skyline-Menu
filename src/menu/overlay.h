#pragma once
// The menu on screen: Dear ImGui drawn through PengVIn's overlay (its draw_mesh, put on the screen by the card), and the
// keys and pad buttons PengVIn passes us. The menu's own input thread works out what they do (input.h).
#include "host/pengvin.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#if SKYLINE_DEV
#include <nlohmann/json.hpp>
#endif

namespace overlay {

bool Init();
void Shutdown();
uint64_t Presents();  // overlay frames so far

// PengVIn's callbacks (through the loader)
void Draw(const pengvin::Surface* s);
bool OnKey(uint8_t vk, bool down, uint16_t repeats, uint8_t mods);  // true: the game doesn't get it
bool OnMouse(uint8_t buttons, int32_t dx, int32_t dy, int32_t wheel);
uint32_t OnPad(uint32_t slot, bool connected, pengvin::Pad* pad);  // the buttons the game doesn't get
// Flying (any thread): W/S/A/D or the left stick, Space/E and Ctrl/Q or the triggers (right up, left down), Shift fast,
// Alt slow; fire = left mouse button or right trigger past half. HoldMovement(true) keeps those keys and the left
// stick / triggers from the game until it is called with false.
struct Move {
    float fwd = 0, side = 0, up = 0;
    bool fast = false, slow = false, fire = false;
};
Move MoveInput();
void HoldMovement(bool on);
size_t Canvases(uint32_t* out, size_t cap);  // PengVIn pictures we hold (fonts), freed by the loader after we're gone

#if SKYLINE_DEV
nlohmann::json Status();
nlohmann::json Inject(const std::vector<std::string>& keys);  // dev tools: menu keys, one a frame; waits for them
#endif

}  // namespace overlay
