#pragma once
// Chams on the card (vk.cpp): the game's entity mask, copied and coloured over the shown picture.
#include <atomic>
#include <cstdint>
#include <string>

namespace vk {
void Chams(bool on);
uint64_t MaskAge();  // 0: a mask came in within the last quarter second
std::string Tool(int mode, int frames, int keep, int cam);  // dev tools: copy settings and counts
void Stop();
}  // namespace vk

namespace gpu {  // what the chams and ESP features ask
inline std::atomic<uint64_t> g_frameSeq{0};  // camera frames seen (camera.cpp)
inline void WantMask(bool on) { vk::Chams(on); }
inline uint64_t MaskAge() { return vk::MaskAge(); }
inline bool MaskPaused() { return false; }
}  // namespace gpu
