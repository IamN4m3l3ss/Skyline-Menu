#pragma once
// Stored Vehicles.
#include "features/vehicle_list.h"
#include "game/calls.h"
#include "menu/menu.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace features {

// The game's stored vehicle states, read straight from its list (no game allocation) on the script thread and
// shown by the menu from a snapshot.
struct PvEntry {
    uint32_t id = 0, model = 0;
    uint64_t flags = 0;
    int parts = 0, veh = -1;  // veh: index in g_vehs, -1 = not in our list
    std::string plate;
    bool kept() const { return (flags >> 32) & 1; }
    std::string Name() const {
        std::string n = veh >= 0 ? g_vehs[veh].name : "Unknown model";
        if (!plate.empty())
            n += "  [" + plate + "]";
        return n;
    }
};

inline std::mutex g_pvMutex;
inline std::vector<PvEntry> g_pvList;  // guarded by g_pvMutex

// Script thread.
int VehByJoaat(uint32_t model);  // index in g_vehs, -1 = not in our list
std::vector<PvEntry> ReadStoredStates();
void PvStep(Handle ped, int frame);
void FillPvPage(menu::Page& p, int actionsPage);
void FillPvActions(menu::Page& p);

}  // namespace features
