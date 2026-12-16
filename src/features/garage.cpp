#include "features/garage.h"

#include "core/core.h"
#include "game/addresses.h"
#include "features/preview.h"
#include "features/spawner.h"
#include "features/vehicle_list.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/probe.h"
#include "game/title.h"
#include "menu/menu.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace features {

static std::atomic<uint32_t> g_pvSel{0};
static std::atomic<int> g_pvReq{0};  // 1 register current, 2 spawn copy of g_pvSel, 3 scrap g_pvSel
static std::unordered_map<uint32_t, int> g_vehByJoaat;

static std::vector<PvEntry> ReadStoredStates() {
    std::vector<PvEntry> out;
    probe::Module t;
    if (!probe::Title(t))
        return out;
    uint32_t count = 0;
    uint64_t arr = 0;
    if (!Rd(addr::stored_vehicle_count.at, count) || !Rd(addr::stored_vehicles.at, arr) || count > 512 || !arr)
        return out;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t e = 0;
        uint8_t b[0x68];
        if (!Rd(arr + i * 8ull, e) || !probe::Read(uintptr_t(e), b, sizeof b))
            continue;
        PvEntry p;
        memcpy(&p.flags, b, 8);
        memcpy(&p.id, b + 0x10, 4);
        memcpy(&p.model, b + 0x1C, 4);
        uint32_t parts = 0;  // +0x20 capacity, +0x24 count, +0x28 the part hashes (title+0x32E85E0 copies them)
        memcpy(&parts, b + 0x24, 4);
        p.parts = int(std::min<uint32_t>(parts, 100000));
        for (int k = 0; k < 8; ++k) {
            char c = char(b[0x60 + k]);
            if (c >= 0x20 && c < 0x7F)
                p.plate += c;
        }
        while (!p.plate.empty() && p.plate.back() == ' ')
            p.plate.pop_back();
        auto it = g_vehByJoaat.find(p.model);
        p.veh = it != g_vehByJoaat.end() ? it->second : -1;
        out.push_back(std::move(p));
    }
    return out;
}

static void PvRefresh() {
    if (g_vehByJoaat.empty())
        for (size_t i = 0; i < g_vehs.size(); ++i)
            g_vehByJoaat[Joaat(g_vehs[i].model)] = int(i);
    auto l = ReadStoredStates();
    static size_t logged = size_t(-1);
    if (l.size() != logged) {  // the list as the game has it, once per change in size
        logged = l.size();
        for (const PvEntry& e : l)
            LOG_I("features: stored vehicle 0x%08X flags 0x%llX model 0x%08X %s, %d parts", e.id,
                  (unsigned long long)e.flags, e.model, e.Name().c_str(), e.parts);
    }
    std::lock_guard<std::mutex> lock(g_pvMutex);
    g_pvList = std::move(l);
}

static PvEntry* PvFind(std::vector<PvEntry>& l, uint32_t id) {
    for (PvEntry& e : l)
        if (e.id == id)
            return &e;
    return nullptr;
}

static void PvRegister(Handle ped) {
    Handle veh = PlayerVehicle(ped);
    if (!veh) {
        menu::Notify("Get in the vehicle you want to register");
        return;
    }
    Call(N_SET_OWNED_BY_PLAYER, Args().h(veh).b(true));
    uint32_t id = uint32_t(CallInt(N_ADD_STORED_VEHICLE, Args().h(veh)));
    auto l = ReadStoredStates();
    PvEntry* e = id ? PvFind(l, id) : nullptr;
    LOG_I("features: personal vehicle: register -> id 0x%08X, %s (list %zu)", id,
          e ? (e->kept() ? "in the list, kept" : "in the list, NOT kept") : "not in the list", l.size());
    if (!id)
        menu::Notify("The game refused to store this vehicle");
    else if (!e)
        menu::Notify("Stored, but it is not in the vehicle list (see the log)");
    else
        menu::Notify("Registered " + e->Name());
    std::lock_guard<std::mutex> lock(g_pvMutex);
    g_pvList = std::move(l);
}

static void PvSpawn(Handle ped, uint32_t id) {
    auto l = ReadStoredStates();
    PvEntry* e = PvFind(l, id);
    if (!e) {
        menu::Notify("That vehicle is no longer in the list");
        return;
    }
    if (e->veh < 0) {
        char b[96];
        snprintf(b, sizeof b, "Unknown model 0x%08X: can't make a copy", e->model);
        menu::Notify(b);
        return;
    }
    LOG_I("features: personal vehicle: copy of state 0x%08X (%s)", id, e->Name().c_str());
    SpawnStart(ped, e->veh, id);
}

static void PvScrap(uint32_t id) {
    auto l = ReadStoredStates();
    PvEntry* e = PvFind(l, id);
    if (!e) {
        menu::Notify("That vehicle is no longer in the list");
        return;
    }
    if (!e->kept()) {
        menu::Notify("Only vehicles registered here can be scrapped (the game keeps the others)");
        return;
    }
    std::string name = e->Name();
    Call(N_RELEASE_KEPT_STATE, Args().i(id));
    auto after = ReadStoredStates();
    bool gone = !PvFind(after, id);
    LOG_I("features: personal vehicle: scrap state 0x%08X (%s): %s", id, name.c_str(), gone ? "removed" : "still there");
    menu::Notify(gone ? "Scrapped " + name : "The game did not remove " + name);
    std::lock_guard<std::mutex> lock(g_pvMutex);
    g_pvList = std::move(after);
}

void PvStep(Handle ped, int frame) {
    switch (g_pvReq.exchange(0)) {
    case 1:
        PvRegister(ped);
        break;
    case 2:
        PvSpawn(ped, g_pvSel.load());
        break;
    case 3:
        PvScrap(g_pvSel.load());
        break;
    default:
        if (menu::Open() && frame % 30 == 0)
            PvRefresh();
    }
}

void FillPvPage(menu::Page& p, int actionsPage) {
    p.items.clear();
    // No "Register" item: _ADD_VEHICLE_TO_STORED_VEHICLES works (19:03, Paragon -> kept entry 0x94EC5098) but this
    // list is not the garage, so it does not make the car the player's. PvRegister stays for when ownership is found.
    std::vector<PvEntry> l;
    {
        std::lock_guard<std::mutex> lock(g_pvMutex);
        l = g_pvList;
    }
    for (const PvEntry& e : l) {
        menu::Item it;
        it.kind = menu::Kind::Submenu;
        it.page = actionsPage;
        it.label = e.Name() + (e.kept() ? "  (registered)" : "");
        char b[160];
        snprintf(b, sizeof b, "%d parts", e.parts);
        it.desc = b;
        uint32_t id = e.id;
        int veh = e.veh;
        it.action = [id] { g_pvSel = id; };
        if (veh >= 0)
            it.onHover = [id, veh](bool on) {
                if (on) {
                    g_previewPrev = -1;
                    g_previewNext = -1;
                    g_previewState = id;
                    g_previewWant = veh;
                } else {
                    int e2 = veh;
                    g_previewWant.compare_exchange_strong(e2, -1);
                }
            };
        p.items.push_back(std::move(it));
    }
    if (l.empty()) {
        menu::Item it;
        it.label = "No stored vehicles";
        it.desc = "";
        it.action = [] {};
        p.items.push_back(std::move(it));
    }
}

void FillPvActions(menu::Page& p) {
    p.items.clear();
    uint32_t id = g_pvSel.load();
    PvEntry e;
    {
        std::lock_guard<std::mutex> lock(g_pvMutex);
        for (const PvEntry& x : g_pvList)
            if (x.id == id)
                e = x;
    }
    p.title = e.id ? e.Name() : "Stored Vehicle";
    menu::Item spawn;
    spawn.label = "Spawn Copy";
    spawn.desc = "";
    spawn.action = [] { g_pvReq = 2; };
    p.items.push_back(std::move(spawn));
    menu::Item scrap;
    scrap.label = e.kept() ? "Scrap" : "Scrap (not available)";
    scrap.desc = e.kept() ? "" : "";
    scrap.action = [] { g_pvReq = 3; };
    p.items.push_back(std::move(scrap));
}

}  // namespace features
