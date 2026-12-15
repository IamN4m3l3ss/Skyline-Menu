#pragma once
#include <atomic>
// GPU snapshot: which pipelines (the game's shader programs by name) the frames use, how often and how long, and
// switching single ones off. Hooks the host command lists' one shared method table (vkd3d-proton; LARP's passes.rs does
// the same), installed at the first use, taken out on unload. Snapshots are JSON files in <home>\snapshots\.
#include <nlohmann/json.hpp>

#include <string>
#include <vector>

struct ID3D12Resource;

namespace gpu {
extern std::atomic<uint64_t> g_frameSeq;  // camera frames so far (camera.cpp counts the final camera's copies)
uint64_t MaskSeq();                       // the camera frame the copied mask was made with

void RequestSnapshot();  // any thread; a notification says when it is saved
nlohmann::json Status();
nlohmann::json SetOff(const std::vector<std::string>& keys);  // exactly these pipelines are off (empty: none)
// The game's entity mask, copied every frame while wanted (and while the game draws it).
void WantMask(bool on);
uint64_t MaskAge();
ID3D12Resource* MaskTexture(int* format);  // the sharpest fresh copy (in COPY_DEST, lives as long as the process) or null
nlohmann::json DumpMask();
void Shutdown();

}  // namespace gpu
