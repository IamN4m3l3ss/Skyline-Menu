#include "features/vehicle_parts.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/probe.h"
#include "game/title.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace features {

// A new vehicle gets its default parts fitted during its first frames, which undoes a stored state put on at once
// (owner: previews showed no spoilers or paint; Kerosene waits 3 frames before its setups). The state goes on again
// at frames 3 and 20.
struct EquipJob {
    Handle veh;
    uint32_t state = 0;
    int frames = 0;
    const char* what = "";
    std::vector<uint32_t> parts;  // the stored entry's fitted parts, read at frame 3
    size_t next = 0;
    int doneAt = -1;
    int added = 0;
    double spent = 0, worst = 0;  // seconds in the calls, the slowest one
};

// The stored entry's parts (item hashes at +0x28, count at +0x24): what _EQUIP_VEHICLE_SETUP_FORCED does not put
// on (title+0x57DFE60 restores only damage, dirt, plate and health).
static std::vector<uint32_t> StoredParts(uint32_t stateId) {
    std::vector<uint32_t> out;
    probe::Module t;
    uint32_t count = 0;
    uint64_t arr = 0;
    if (!probe::Title(t) || !Rd(addr::stored_vehicle_count.at, count) || !Rd(addr::stored_vehicles.at, arr) || !arr || count > 512)
        return out;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t e = 0, items = 0;
        uint32_t id = 0, n = 0;
        if (!Rd(arr + i * 8ull, e) || !e || !Rd(e + 0x10, id) || id != stateId)
            continue;
        if (!Rd(e + 0x24, n) || !Rd(e + 0x28, items) || !items || n > 1024)
            break;
        out.resize(n);
        if (n && !probe::Read(uintptr_t(items), out.data(), n * 4ull))
            out.clear();
        break;
    }
    return out;
}

// Vehicle -> its mods component, the lookup title+0x4E68150 does (byte-checked in LocateVehMods).
static bool g_vmCheck = false;

static uint64_t (__fastcall* g_vehEntityFn)(const void*) = nullptr;
static uintptr_t g_vmMul = 0, g_vmTab = 0, g_vmPool = 0;

void LocateVehMods() {
    std::string why;
    if (!addr::Need({&addr::vehicle_mods_lookup, &addr::vehicle_entity, &addr::vehicle_component_step,
                     &addr::vehicle_component_slots, &addr::vehicle_component_pool}, why)) {
        LOG_W("features: stored-vehicle parts unavailable: %s", why.c_str());
        return;
    }
    g_vehEntityFn = addr::vehicle_entity.as<uint64_t (__fastcall*)(const void*)>();
    g_vmMul = addr::vehicle_component_step.at;
    g_vmTab = addr::vehicle_component_slots.at;
    g_vmPool = addr::vehicle_component_pool.at;
    g_vmCheck = true;
}

static bool VehHasMods(Handle veh) {
    if (!g_vmCheck)
        return false;
    alignas(16) Handle ref = veh;
    uint64_t ent = g_vehEntityFn(&ref), tab = 0, pool = 0, step = 0, base = 0, probeQ = 0;
    uint32_t h = 0, mul = 0;
    uint16_t slot = 0;
    if (!ent || !Rd(ent + 0x9C, h) || (h & 0x3E0000) != 0x40000 || !Rd(g_vmMul, mul) || !Rd(g_vmTab, tab) || !tab)
        return false;
    uint32_t idx = (h & 0x1FFFF) * mul + 0x1E;
    if (!Rd(tab + uint64_t(idx) * 2, slot) || slot == 0xFFFF || !Rd(g_vmPool, pool) || !pool ||
        !Rd(pool + 0x1E8, step) || !Rd(pool + 0x1E0, base))
        return false;
    uint64_t comp = slot * step + base;
    return comp && Rd(comp + 0x300, probeQ);  // the add reads +0x304 / +0x308
}

static std::vector<EquipJob> g_equipJobs;

void QueueEquip(Handle veh, uint32_t state, const char* what) {
    if (state && g_equipJobs.size() < 8)
        g_equipJobs.push_back(EquipJob{veh, state, 0, what});
}

void EquipStep() {
    for (size_t i = 0; i < g_equipJobs.size();) {
        EquipJob& j = g_equipJobs[i];
        j.frames++;
        if (!Exists(j.veh)) {
            g_equipJobs.erase(g_equipJobs.begin() + long(i));
            continue;
        }
        if (j.frames == 3) {
            Call(N_EQUIP_SETUP_FORCED, Args().h(j.veh).i(j.state).i(-1).b(false));  // condition, plate
            j.parts = StoredParts(j.state);
            if (!VehHasMods(j.veh)) {
                LOG_W("features: %s: no mods component (or the check is unavailable): parts not fitted", j.what);
                j.parts.clear();
            }
        }
        // _IS_MOD_INSTALLED_ON_VEHICLE is NOT used: ~40 ms a call and true for every part of the list
        // (core-25, 21:40: 176 calls 7.1 s, nothing fitted); core-24's freeze was its 176 checks in one frame.
        // Every part is added, at most ~2 ms of calls a frame.
        if (j.frames >= 3 && j.next < j.parts.size()) {
            double start = core::Host()->Now();
            while (j.next < j.parts.size() && core::Host()->Now() - start < 0.002) {
                uint32_t it = j.parts[j.next++];
                double t0 = core::Host()->Now();
                Call(N_ADD_MOD_ITEM, Args().h(j.veh).i(int64_t(it)));
                j.added++;
                double dt = core::Host()->Now() - t0;
                j.spent += dt;
                j.worst = std::max(j.worst, dt);
            }
            if (j.next == j.parts.size()) {
                j.doneAt = j.frames;
                LOG_I("features: %s: stored state 0x%08X: %d of %zu parts added, %.1f ms in "
                      "calls, slowest %.2f ms, %d frames", j.what, j.state, j.added, j.parts.size(), j.spent * 1000,
                      j.worst * 1000, j.frames - 3);
            }
        }
        if (j.frames >= 20 && (j.doneAt >= 0 || j.parts.empty() || j.frames > 1200)) {
            g_equipJobs.erase(g_equipJobs.begin() + long(i));
            continue;
        }
        i++;
    }
}

}  // namespace features
