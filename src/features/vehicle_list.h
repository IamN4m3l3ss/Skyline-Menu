#pragma once
// Every vehicle model the game has, with its name and class.
#include <atomic>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace features {

struct VehDef {
    std::string model, name, cls;
    uint64_t hash = 0;
    bool special = false;
};

inline std::vector<VehDef> g_vehs;
inline std::vector<std::pair<std::string, std::string>> g_vehClasses;  // id, label
inline std::vector<std::atomic<int8_t>> g_vehState;                    // 0 unchecked, 1 in the game, -1 not in it
inline std::atomic<size_t> g_vehChecked{0};

const std::string& VehClass(size_t i);
bool LoadVehicles(std::string& why);

// Script thread: check a few catalog models per frame against the game's model registry.
void CheckVehicleModels();

}  // namespace features
