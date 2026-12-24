#include "features/vehicle_create.h"

#include "core/core.h"
#include "features/owned_cars.h"
#include "game/addresses.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/mem.h"
#include "game/script.h"
#include "game/title.h"
#include "menu/menu.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace features {

// Vehicles are made with the game's own VEHICLE::_CREATE_VEHICLE_FROM_SETUP_ASYNC, called from the script our tick
// runs in, so the game registers the vehicle to that script: our DELETE_VEHICLE then passes its owner check
// (title+0x1D291E0). The raw create queue (title+0x4ABE250) made vehicles no script owned, so nothing could delete them
// (2026-12-12 23:00). Sequence and layouts from Kerosene (MIT, src/spawn.cpp, after ViceHook) and checked here:
//  - the call needs a token for the calling script program's vehicle create-task type (hash 0xB160382E3F59FF92):
//    program = frame walk from [ctx+0x48] (title+0x3DD2E0, the context's vtable fn 4, read here instead of called),
//    type ranges at program+0x144 (count) / +0x148 (24-byte entries), 136-byte records with the hash at +0x10;
//  - the native returns a task; it is held with the game's strong-handle pin (title+0x381A110) and polled through the
//    script heap ([TLS+0x1470]: slots +0x1610, stride +0x161C); status (q[2] >> 16) & 0xFF, 5 = done, q[4] error,
//    q[5..6] the vehicle handle; released (title+0x205D410) only once done: releasing a running task corrupted the
//    heap in ViceHook's tests, so one that never finishes stays pinned (leaked).
// The vehicle has no world spawn point: the game's own placements of a model are not touched.
constexpr uint64_t kVehicleTaskType = 0xB160382E3F59FF92ull;

using PinFn = void (GAMECALL*)(void* holder, void* task);
static PinFn g_pin = nullptr, g_unpin = nullptr;

void LocateCreate() {
    if (!addr::Need({&addr::task_pin, &addr::task_release}, g_createWhy)) {
        LOG_W("features: vehicle creation unavailable: %s", g_createWhy.c_str());
        return;
    }
    if (!N_CREATE_VEHICLE_ASYNC.n) {
        g_createWhy = "_CREATE_VEHICLE_FROM_SETUP_ASYNC not in the native database";
        LOG_W("features: vehicle creation unavailable: %s", g_createWhy.c_str());
        return;
    }
    g_pin = addr::task_pin.as<PinFn>();
    g_unpin = addr::task_release.as<PinFn>();
    g_create = true;
    g_createWhy.clear();
    script::SetPinFilter(ScriptSuits);
    LOG_I("features: vehicle creation through the async native");
}

static uintptr_t ProgramOf(uintptr_t ctx) {
    uintptr_t frame = 0;
    if (!ctx || !Rd(ctx + 0x48, frame))
        return 0;
    for (int i = 0; i < 256; ++i, frame -= 0x38) {
        uint64_t mark = 0, prog = 0;
        if (!Rd(frame + 0x18, mark)) break;
        if (mark) {
            uint32_t count = 0;
            uint64_t table = 0;
            if (Rd(frame + 8, prog) && Rd(prog + 0x144, count) && count && count <= 64 && Rd(prog + 0x148, table) &&
                table)
                return prog;
            break;
        }
    }
    return 0;
}

static uintptr_t ScriptProgram(std::string& why) {
    const uintptr_t ctx = script::Context();
    if (!ctx) {
        why = "no running script context";
        return 0;
    }
    uintptr_t prog = ProgramOf(ctx);
    if (!prog)
        why = "no script program with task types";
    return prog;
}

static uint32_t TaskToken(uintptr_t prog, uint64_t typeHash) {
    uint32_t count = 0;
    uint64_t table = 0;
    if (!Rd(prog + 0x144, count) || !Rd(prog + 0x148, table))
        return 0;
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        uint64_t e = table + i * 24ull, hdr = 0, recs = 0;
        uint32_t base = 0, end = 0;
        if (!Rd(e, hdr) || !Rd(hdr + 0x30, recs) || !Rd(e + 0x10, base) || !Rd(e + 0x14, end))
            continue;
        if (!recs || end <= base || end - base > 200000)
            continue;
        for (uint32_t t = base; t < end; ++t) {
            uint64_t h = 0;
            if (!Rd(recs + uint64_t(t - base) * 136 + 0x10, h))
                break;
            if (h == typeHash)
                return t;
        }
    }
    return 0;
}

// Pin filter: only scripts whose program has the vehicle create task type (cached per program; called on several
// interpreter threads at once, so the cache is only touched under a try-lock).
static std::mutex g_progMutex;

static std::unordered_map<uintptr_t, bool> g_progSuits;

bool ScriptSuits(uintptr_t ctx) {
    uintptr_t prog = ProgramOf(ctx);
    if (!prog)
        return false;
    std::unique_lock<std::mutex> lock(g_progMutex, std::try_to_lock);
    if (!lock.owns_lock())
        return false;
    auto it = g_progSuits.find(prog);
    if (it != g_progSuits.end())
        return it->second;
    bool ok = TaskToken(prog, kVehicleTaskType) != 0;
    if (g_progSuits.size() < 4096)
        g_progSuits[prog] = ok;
    if (ok)
        LOG_I("features: script program %s has the vehicle create task type", mem::Hex(prog).c_str());
    return ok;
}

int StartCreate(uint64_t model, float x, float y, float z, float heading, const std::string& what, std::string& why) {
    if (!g_create) {
        why = g_createWhy;
        return -1;
    }
    int slot = -1;
    for (int i = 0; i < 8; ++i)
        if (!g_tasks[i].used) {
            slot = i;
            break;
        }
    if (slot < 0) {
        why = "too many vehicles still being made";
        return -1;
    }
    uintptr_t prog = ScriptProgram(why);
    if (!prog)
        return -1;
    static uintptr_t cachedProg = 0;
    static uint32_t cachedToken = 0;
    uint32_t token = prog == cachedProg ? cachedToken : TaskToken(prog, kVehicleTaskType);
    if (!token) {
        why = "this script has no vehicle create task type";
        return -1;
    }
    cachedProg = prog;
    cachedToken = token;
    // Kerosene/ViceHook's block: model, 0, 0, region -1 (+0x1C), position (+0x20), heading radians (+0x30),
    // flags 0x10100 (+0x38), -1.0f at +0x54, cancel token 0, type token.
    uint64_t c[14] = {model, 0, 0, 0xFFFFFFFF00000000ull};
    float pos[4] = {x, y, z, 0};
    memcpy(&c[4], pos, 16);
    memcpy(&c[6], &heading, 4);
    c[7] = 0x10100;
    c[10] = 0xBF80000000000000ull;
    c[13] = token;
    Args a;
    for (uint64_t v : c)
        a.put(v);
    uint64_t r[natives::kResults] = {};
    if (!Call(N_CREATE_VEHICLE_ASYNC, a, r)) {
        why = "the create native was refused";
        return -1;
    }
    uint64_t probeTask[8];
    if (!r[0] || !mem::Read(uintptr_t(r[0]), probeTask, sizeof probeTask)) {
        why = "the create native returned no task";
        return -1;
    }
    CreateTask& t = g_tasks[slot];
    t = CreateTask{};
    t.used = true;
    t.what = what;
    g_pin(t.holder, reinterpret_cast<void*>(r[0]));
    if (!uint32_t(t.holder[0])) {
        t.used = false;  // nothing held, nothing to release
        why = "could not hold the create task";
        return -1;
    }
    LOG_I("features: create %s: task token %u, held as 0x%08X", what.c_str(), token, uint32_t(t.holder[0]));
    return slot;
}

int StartGive(Handle ped, uint32_t item, uint64_t fit, std::string& why) {
    if (!g_create) {
        why = g_createWhy;
        return -1;
    }
    if (!N_GIVE_WEAPON.n) {
        why = "_GIVE_WEAPON_TO_PED_WITH_OPTIONS not in the native database";
        return -1;
    }
    int slot = -1;
    for (int i = 0; i < 8; ++i)
        if (!g_tasks[i].used) {
            slot = i;
            break;
        }
    if (slot < 0) {
        why = "too many tasks still running";
        return -1;
    }
    uintptr_t prog = ScriptProgram(why);
    if (!prog)
        return -1;
    uint32_t token = TaskToken(prog, kVehicleTaskType);
    if (!token) {
        why = "this script has no task type for it";
        return -1;
    }
    Args a;
    a.h(ped).put(0).put(0).put(item).put(1ull | (0xFFFFFFFFull << 32)).put(uint64_t(0xE4DF46D5u) << 32 /*joaat default*/)
        .put(fit).put(0).put(token);
    uint64_t r[natives::kResults] = {};
    if (!Call(N_GIVE_WEAPON, a, r)) {
        why = "the give native was refused";
        return -1;
    }
    uint64_t probeTask[8];
    if (!r[0] || !mem::Read(uintptr_t(r[0]), probeTask, sizeof probeTask)) {
        why = "the give native returned no task";
        return -1;
    }
    CreateTask& t = g_tasks[slot];
    t = CreateTask{};
    t.used = t.give = true;
    t.what = "give " + mem::Hex(item);
    g_pin(t.holder, reinterpret_cast<void*>(r[0]));
    if (!uint32_t(t.holder[0])) {
        t.used = false;
        return -2;  // nothing held: Kerosene treats it as done
    }
    return slot;
}

int StartWeaponObject(uint32_t weapon, float x, float y, float z, const std::string& what, std::string& why) {
    if (!g_create) {
        why = g_createWhy;
        return -1;
    }
    if (!N_CREATE_WEAPON_OBJECT.n) {
        why = "_CREATE_WEAPON_OBJECT_ASYNC not in the native database";
        return -1;
    }
    int slot = -1;
    for (int i = 0; i < 8; ++i)
        if (!g_tasks[i].used) {
            slot = i;
            break;
        }
    if (slot < 0) {
        why = "too many tasks still running";
        return -1;
    }
    uintptr_t prog = ScriptProgram(why);
    if (!prog)
        return -1;
    uint32_t token = TaskToken(prog, kVehicleTaskType);
    if (!token) {
        why = "this script has no task type for it";
        return -1;
    }
    uint64_t req[18] = {};
    req[2] = weapon;  // +0x10 hash, +0x14 preset 0
    req[8] = uint64_t(std::bit_cast<uint32_t>(x)) | uint64_t(std::bit_cast<uint32_t>(y)) << 32;  // +0x40
    req[9] = std::bit_cast<uint32_t>(z);
    req[12] = 2;  // +0x60 rotation order, as the natives use
    Args a;
    for (uint64_t v : req)
        a.put(v);
    a.put(0).put(token);
    uint64_t r[natives::kResults] = {};
    if (!Call(N_CREATE_WEAPON_OBJECT, a, r)) {
        why = "the create native was refused";
        return -1;
    }
    uint64_t probeTask[8];
    if (!r[0] || !mem::Read(uintptr_t(r[0]), probeTask, sizeof probeTask)) {
        why = "the create native returned no task";
        return -1;
    }
    CreateTask& t = g_tasks[slot];
    t = CreateTask{};
    t.used = t.object = true;
    t.what = what;
    g_pin(t.holder, reinterpret_cast<void*>(r[0]));
    if (!uint32_t(t.holder[0])) {
        t.used = false;
        why = "the task could not be held";
        return -1;
    }
    LOG_I("features: create %s: task token %u, held as 0x%08X", what.c_str(), token, uint32_t(t.holder[0]));
    return slot;
}

void DeleteObject(Handle obj) {
    alignas(16) uint64_t h[2] = {obj.lo, obj.hi};
    Call(N_DELETE_OBJECT, Args().p(h));  // takes effect at the end of the frame: check DOES_ENTITY_EXIST later
}

static bool TaskObject(uint32_t handle, uint64_t q[8]);

int PollGive(int slot, std::string& why, double timeout) {
    CreateTask& t = g_tasks[slot];
    uint64_t q[8];
    if (TaskObject(uint32_t(t.holder[0]), q)) {
        uint32_t st = uint32_t((q[2] >> 16) & 0xFF);
        if (st >= 5) {
            g_unpin(t.holder, nullptr);
            t.used = false;
            if (st != 5) {
                why = "status " + std::to_string(st);
                return -1;
            }
            return 1;
        }
    }
    if (g_playTime - t.since > timeout) {
        LOG_W("features: %s still running after %.0f s: left held", t.what.c_str(), g_playTime - t.since);
        why = "not done in time";
        t.orphan = true;
        return -1;
    }
    return 0;
}

static bool TaskObject(uint32_t handle, uint64_t q[8]) {
    const uintptr_t block = core::Pv().memory.titleTls();
    uint64_t heap = 0, slots = 0, obj = 0;
    uint32_t stride = 0;
    if (!block || !Rd(block + 0x1470, heap) || !Rd(heap + 0x1610, slots) || !Rd(heap + 0x161C, stride) || !slots ||
        !stride)
        return false;
    if (!Rd(slots + uint64_t((handle >> 4) & 0xFFFFFF) * stride, obj))
        return false;
    obj &= 0x00FFFFFFFFFFFFFFull;
    return obj && mem::Read(uintptr_t(obj), q, 8 * 8);
}

// 0 still running, 1 done (out = the vehicle), -1 failed. A finished task is released; one that runs past the
// timeout is left held (leaked) and the slot stays taken.
int PollCreate(int slot, Handle& out, std::string& why, double timeout) {
    CreateTask& t = g_tasks[slot];
    uint64_t q[8];
    if (TaskObject(uint32_t(t.holder[0]), q)) {
        uint32_t st = uint32_t((q[2] >> 16) & 0xFF);
        if (st >= 5) {
            g_unpin(t.holder, nullptr);
            t.used = false;
            if (st != 5 || q[4]) {
                why = "the game refused it (status " + std::to_string(st) + ")";
                return -1;
            }
            out = Handle{q[5], q[6]};
            if (!out) {
                why = "the task finished with no vehicle";
                return -1;
            }
            return 1;
        }
    }
    if (g_playTime - t.since > timeout) {
        LOG_W("features: create %s still running after %.0f s: left held", t.what.c_str(), g_playTime - t.since);
        why = "not done in time";
        t.orphan = true;  // keeps the slot; OrphanStep keeps polling it
        return -1;
    }
    return 0;
}

void OrphanStep() {
    for (int i = 0; i < 8; ++i) {
        CreateTask& t = g_tasks[i];
        if (!t.used || !t.orphan)
            continue;
        Handle v;
        std::string why;
        if (t.give) {
            if (PollGive(i, why, 1e18) != 0)
                LOG_I("features: late %s finished", t.what.c_str());
            continue;
        }
        int r = PollCreate(i, v, why, 1e18);
        if (r == 1 && t.object) {
            DeleteObject(v);
            LOG_I("features: late %s arrived: deleted", t.what.c_str());
            continue;
        }
        if (r == 1) {
            bool gone = DeleteVehicle(v);
            LOG_I("features: late %s deleted%s", t.what.c_str(), gone ? "" : " (?)");
        }
    }
}

// Script thread. PED::GET_PED_NEARBY_VEHICLES writes a pointer to a game array into slot 0 of the buffer. Layout seen
// in game (2026-12-12): +0x08 low dword = count, +0x10 = capacity, 16-byte handles from +0x28 (VISE reads the
// capacity as the count). The array is a reused game buffer: read it right away, with mem::Read only.
std::vector<Handle> NearbyVehicles(Handle ped, uint64_t* arrOut, uint64_t* countOut) {
    std::vector<Handle> out;
    alignas(16) uint64_t buf[8] = {};
    if (!ped || !Call(N_GET_PED_NEARBY_VEHICLES, Args().h(ped).p(buf)))
        return out;
    uint64_t arr = buf[0], hdr[6] = {};
    if (arrOut)
        *arrOut = arr;
    if (arr < 0x10000 || !mem::Read(uintptr_t(arr), hdr, sizeof hdr) || hdr[2] > 512)
        return out;
    uint64_t count = std::min<uint64_t>(uint32_t(hdr[1]), hdr[2]);
    if (countOut)
        *countOut = count;
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t pair[2] = {};
        if (!mem::Read(uintptr_t(arr + 0x28 + i * 16), pair, sizeof pair))
            break;
        if (pair[0] || pair[1])
            out.push_back(Handle{pair[0], pair[1]});
    }
    return out;
}

// The game removes the vehicle at the end of the frame (DOES_ENTITY_EXIST stays true until then), so the result is
// checked 10 frames later (DeleteCheckStep).
struct DeleteCheck {
    Handle veh;
    int due = -1;
};

static DeleteCheck g_delChecks[16];

bool DeleteVehicle(Handle v) {
    if (!Exists(v))
        return true;
    Call(N_SET_ENTITY_AS_MISSION_ENTITY, Args().h(v).b(true).b(true));
    alignas(16) Handle copy = v;
    Call(N_DELETE_VEHICLE, Args().p(&copy));
    for (DeleteCheck& c : g_delChecks)
        if (c.due < 0) {
            c = DeleteCheck{v, g_frame.load() + 10};
            break;
        }
    return true;
}

void DeleteCheckStep(int frame) {
    for (DeleteCheck& c : g_delChecks)
        if (c.due >= 0 && frame >= c.due) {
            if (Exists(c.veh))
                LOG_W("features: vehicle 0x%016llX:0x%016llX still exists 10 frames after DELETE_VEHICLE",
                      (unsigned long long)c.veh.lo, (unsigned long long)c.veh.hi);
            c = DeleteCheck{};
        }
}

void DeletePendingStep() {
    PendingDelete& d = g_pendingDelete;
    if (!d.veh)
        return;
    if (!Exists(d.veh)) {
        d = PendingDelete{};
        return;
    }
    if (PlayerVehicle(PlayerPed()) == d.veh) {
        if (g_playTime - d.since > 10) {  // still in it: the player kept it
            LOG_I("features: spawn: previous spawn kept (you are still in it)");
            d = PendingDelete{};
        }
        return;
    }
    // The player can have made it his own since. A copy of a stored vehicle has that one's plate, and is found as that one.
    if (const OwnedCar o = FindOwned(d.veh); !o.why.empty() || (o.record && o.record != d.state)) {
        if (!o.why.empty() && g_playTime - d.since < 10)
            return;  // can't be told right now
        LOG_I("features: spawn: previous spawn kept: %s", o.why.empty() ? ("record " + mem::Hex(o.record)).c_str() : o.why.c_str());
        menu::Notify(o.why.empty() ? "Previous vehicle kept: it is yours" : "Previous vehicle kept, it may be yours: " + o.why);
        d = PendingDelete{};
        return;
    }
    bool gone = DeleteVehicle(d.veh);
    LOG_I("features: spawn: previous spawned vehicle deleted%s", gone ? "" : " (?)");
    d = PendingDelete{};
}

}  // namespace features
