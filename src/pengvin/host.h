#pragma once
#include "pengvin/pengvin.h"

namespace overlay {  // pengvin/overlay.cpp, called by the host
void Draw(const pengvin::Surface& s);
bool OnKey(uintptr_t, uint8_t vk, bool down, uint16_t repeats, uint8_t mods);
bool OnMouse(uintptr_t, uint8_t buttons, int32_t dx, int32_t dy, int32_t wheel);
uint32_t OnPad(uintptr_t, uint32_t slot, bool connected, pengvin::Pad* pad);
inline bool (*g_focused)() = nullptr;
}  // namespace overlay
