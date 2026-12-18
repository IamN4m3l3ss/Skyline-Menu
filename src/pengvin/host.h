#pragma once
#include "pengvin/pengvin.h"

#include <cstddef>
#include <cstdint>

namespace overlay {  // pengvin/overlay.cpp, called by the host
void Draw(const pengvin::Surface& s);
bool OnKey(uintptr_t, uint8_t vk, bool down, uint16_t repeats, uint8_t mods);
bool OnMouse(uintptr_t, uint8_t buttons, int32_t dx, int32_t dy, int32_t wheel);
uint32_t OnPad(uintptr_t, uint32_t slot, bool connected, pengvin::Pad* pad);
size_t Canvases(uint32_t* out, size_t cap);  // the host's canvases it holds (fonts), for freeing after Shutdown
inline bool (*g_focused)() = nullptr;
}  // namespace overlay

// What the core side gives skyline.so besides SkylineCoreGetApi (pengvin/attach.cpp). In the dev build
// (SKYLINE_PV_DEV) the core is skyline.core.so and skyline.so finds these by name.
struct SkyPvOverlay {
    void (*draw)(const pengvin::Surface& s);
    bool (*key)(uintptr_t, uint8_t vk, bool down, uint16_t repeats, uint8_t mods);
    bool (*mouse)(uintptr_t, uint8_t buttons, int32_t dx, int32_t dy, int32_t wheel);
    uint32_t (*pad)(uintptr_t, uint32_t slot, bool connected, pengvin::Pad* pad);
    size_t (*canvases)(uint32_t* out, size_t cap);
};
#ifndef SKYLINE_PV_DEV
#define SKYLINE_PV_DEV 0
#endif
#if SKYLINE_PV_DEV
#define SKY_PV_EXPORT __attribute__((visibility("default")))
#else
#define SKY_PV_EXPORT
#endif
extern "C" SKY_PV_EXPORT void SkylinePengvinAttach(const pengvin::Host* host);
extern "C" SKY_PV_EXPORT const SkyPvOverlay* SkylinePengvinOverlay();
