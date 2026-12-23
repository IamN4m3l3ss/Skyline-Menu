#include "features/vehicle_parts.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/mem.h"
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
std::vector<uint32_t> StoredParts(uint32_t stateId) {
    std::vector<uint32_t> out;
    uint32_t count = 0;
    uint64_t arr = 0;
    if (!Rd(addr::stored_vehicle_count.at, count) || !Rd(addr::stored_vehicles.at, arr) || !arr || count > 512)
        return out;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t e = 0, items = 0;
        uint32_t id = 0, n = 0;
        if (!Rd(arr + i * 8ull, e) || !e || !Rd(e + 0x10, id) || id != stateId)
            continue;
        if (!Rd(e + 0x24, n) || !Rd(e + 0x28, items) || !items || n > 1024)
            break;
        out.resize(n);
        if (n && !mem::Read(uintptr_t(items), out.data(), n * 4ull))
            out.clear();
        break;
    }
    return out;
}

// Vehicle -> its mods component, the lookup title+0x4E68150 does (byte-checked in LocateVehMods).
static bool g_vmCheck = false;

static uint64_t (GAMECALL* g_vehEntityFn)(const void*) = nullptr;
static uintptr_t g_vmMul = 0, g_vmTab = 0, g_vmPool = 0;

void LocateVehMods() {
    std::string why;
    if (!addr::Need({&addr::vehicle_mods_lookup, &addr::vehicle_entity, &addr::vehicle_component_step,
                     &addr::vehicle_component_slots, &addr::vehicle_component_pool}, why)) {
        LOG_W("features: stored-vehicle parts unavailable: %s", why.c_str());
        return;
    }
    g_vehEntityFn = addr::vehicle_entity.as<uint64_t (GAMECALL*)(const void*)>();
    g_vmMul = addr::vehicle_component_step.at;
    g_vmTab = addr::vehicle_component_slots.at;
    g_vmPool = addr::vehicle_component_pool.at;
    g_vmCheck = true;
}

// A vehicle's component of one column of the table; its pool's base is at pool + `at`, the element size behind it.
static uint64_t VehComponent(Handle veh, uint32_t column, uint32_t at) {
    if (!g_vmCheck || !veh)
        return 0;
    alignas(16) Handle ref = veh;
    uint64_t ent = g_vehEntityFn(&ref), tab = 0, pool = 0, step = 0, base = 0;
    uint32_t h = 0, mul = 0;
    uint16_t slot = 0;
    if (!ent || !Rd(ent + 0x9C, h) || (h & 0x3E0000) != 0x40000 || !Rd(g_vmMul, mul) || !Rd(g_vmTab, tab) || !tab)
        return 0;
    const uint32_t idx = (h & 0x1FFFF) * mul + column;
    if (!Rd(tab + uint64_t(idx) * 2, slot) || slot == 0xFFFF || !Rd(g_vmPool, pool) || !pool ||
        !Rd(pool + at + 8, step) || !Rd(pool + at, base))
        return 0;
    return slot * step + base;
}

static uint64_t VehMods(Handle veh) { return VehComponent(veh, 0x1E, 0x1E0); }

bool VehHasMods(Handle veh) {
    uint64_t probeQ = 0;
    const uint64_t comp = VehMods(veh);
    return comp && Rd(comp + 0x300, probeQ);  // the add reads +0x304 / +0x308
}

// What the game's own capture reads (title+0x1C729D0): model +0x350, parts +0x304 / +0x308, a part's hash at +0x20.
bool ReadFitted(Handle veh, Fitted& out) {
    out = {};
    const uint64_t comp = VehMods(veh);
    uint32_t n = 0;
    uint64_t arr = 0;
    if (!comp || !Rd(comp + 0x350, out.model) || !Rd(comp + 0x304, n) || !Rd(comp + 0x308, arr) || n > 1024 || (n && !arr))
        return false;
    std::vector<uint64_t> defs(n);
    if (n && !mem::Read(uintptr_t(arr), defs.data(), n * 8ull))
        return false;
    for (uint64_t d : defs) {
        uint32_t h = 0;
        if (!Rd(d + 0x20, h))
            return false;
        out.parts.push_back(h);
    }
    return true;
}

// The add (title+0x3D1E560) turns a part into the parts it stands for on this vehicle and queues those: component +0x288
// (+0x290: the ones to come off), count +0x0C, definitions from +0x10. 0 while nothing waits.
bool ReadWaiting(Handle veh, bool off, std::vector<uint32_t>& out) {
    out.clear();
    const uint64_t comp = VehMods(veh);
    uint64_t queue = 0;
    uint32_t n = 0;
    if (!comp || !Rd(comp + (off ? 0x290 : 0x288), queue))
        return false;
    if (!queue)
        return true;
    if (!Rd(queue + 0x0C, n) || n > 256)
        return false;
    for (uint32_t i = 0; i < n; ++i) {
        uint64_t def = 0;
        uint32_t h = 0;
        if (!Rd(queue + 0x10 + i * 8ull, def) || !def || !Rd(def + 0x20, h))
            return false;
        out.push_back(h);
    }
    return true;
}

// The number plate, found the way the capture finds it (title+0x1C72A9A). Empty: none, or it can't be read.
std::string PlateOf(Handle veh) {
    std::string why, text;
    const uint64_t comp = VehComponent(veh, 0x16, 0x160);
    uint64_t draw = 0, probeQ = 0;
    if (!comp || !addr::Need({&addr::vehicle_plate_find, &addr::vehicle_plate_text}, why) || !Rd(comp + 8, draw) || !draw ||
        !Rd((draw & ~0xFull) + 0x28, probeQ))
        return {};
    const uint64_t plate = addr::vehicle_plate_find.as<uint64_t (GAMECALL*)(uint64_t)>()(draw);
    if (!plate || !Rd(plate + 0x88, probeQ) || !probeQ)
        return {};
    const char* t = addr::vehicle_plate_text.as<const char* (GAMECALL*)(uint64_t)>()(plate);
    for (int i = 0; t && i < 8 && t[i]; ++i)
        text += t[i];
    while (!text.empty() && text.back() == ' ')
        text.pop_back();
    return text;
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
            double start = core::Now();
            while (j.next < j.parts.size() && core::Now() - start < 0.002) {
                uint32_t it = j.parts[j.next++];
                double t0 = core::Now();
                Call(N_ADD_MOD_ITEM, Args().h(j.veh).i(int64_t(it)));
                j.added++;
                double dt = core::Now() - t0;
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
