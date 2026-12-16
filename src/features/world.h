#pragma once
// Time of day and weather.
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace features {

inline std::atomic<int> g_hour{12};
inline std::atomic<bool> g_freezeTime{false};
inline bool g_clockPaused = false;  // script thread

// Hashes of the weather types the game has loaded (any thread; reads only).
std::vector<uint32_t> WeatherHashes(std::string* why = nullptr);
std::string WeatherLabel(uint32_t h);
void SetWeather(uint32_t h, std::string label);

}  // namespace features
