#include "features/spawner.h"

#include "core/core.h"
#include "features/preview.h"
#include "features/vehicle.h"
#include "features/vehicle_create.h"
#include "features/vehicle_list.h"
#include "features/customize.h"
#include "features/vehicle_parts.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "menu/menu.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace features {

// Models the preview loads stay requested (the 10 most recent) so returning to a vehicle is instant; the game keeps
// a requested model in memory. All are released 60 s after the menu closes. (The game only streams models from its
// own archives, so there is nothing to keep on disk.)
static std::vector<uint64_t> g_modelCache;

static double g_menuClosedAt = 0;
constexpr size_t kModelCacheSize = 10;
static bool ModelCached(uint64_t h) { return std::find(g_modelCache.begin(), g_modelCache.end(), h) != g_modelCache.end(); }

void CacheModel(uint64_t h) {
    auto it = std::find(g_modelCache.begin(), g_modelCache.end(), h);
    if (it != g_modelCache.end())
        g_modelCache.erase(it);
    else
        Call(N_REQUEST_MODEL, Args().put(h));
    g_modelCache.push_back(h);
    while (g_modelCache.size() > kModelCacheSize) {
        uint64_t old = g_modelCache.front();
        g_modelCache.erase(g_modelCache.begin());
        if (old != SpawningModel())
            Call(N_SET_MODEL_AS_NO_LONGER_NEEDED, Args().put(old));
    }
}

// A model the spawner or preview is done with: kept if cached.
static void ReleaseModel(uint64_t h) {
    if (!ModelCached(h))
        Call(N_SET_MODEL_AS_NO_LONGER_NEEDED, Args().put(h));
}

void ModelCacheStep(double now) {
    if (menu::Open()) {
        g_menuClosedAt = 0;
        return;
    }
    if (g_menuClosedAt == 0) {
        g_menuClosedAt = now;
        return;
    }
    if (now - g_menuClosedAt < 60 || g_modelCache.empty())
        return;
    uint64_t keep = SpawningModel();
    for (uint64_t h : g_modelCache)
        if (h != keep)
            Call(N_SET_MODEL_AS_NO_LONGER_NEEDED, Args().put(h));
    LOG_I("features: preview model cache released (%zu models)", g_modelCache.size());
    g_modelCache.clear();
}

static std::atomic<bool> g_spawnInside{true}, g_deletePrev{true}, g_spawnAir{true}, g_autoTracker{true};

// A helicopter or plane spawned in the air: engine on, blades at full speed / flying speed, applied again once the
// player is in the seat (the warp is a task that ends a few frames later; until then nobody flies it).
static struct AirJob {
    Handle veh;
    int kind = 0, frames = 0;
    double since = g_playTime;
} g_air;

constexpr float kPlaneSpeed = 60.0f;  // m/s

static void AirApply(const AirJob& a) {
    Call(N_SET_VEHICLE_ENGINE_ON, Args().h(a.veh).b(true).b(true).b(false));
    if (a.kind == 1)
        Call(N_HELI_BLADES_FULL, Args().h(a.veh));
    else
        Call(N_SET_VEHICLE_FORWARD_SPEED, Args().h(a.veh).f(kPlaneSpeed).b(false));
}

void AirStep() {
    AirJob& a = g_air;
    if (!a.kind)
        return;
    a.frames++;
    const bool late = g_playTime - a.since > 4;
    if (!Exists(a.veh) || late) {
        if (late)
            LOG_W("features: air spawn: you were not in the seat after 4 s");
        a = AirJob{};
        return;
    }
    if (PlayerVehicle(PlayerPed()) == a.veh) {
        AirApply(a);
        LOG_I("features: air spawn: in the seat after %d frames, %s", a.frames,
              a.kind == 1 ? "blades at full speed" : "flying speed set");
        a = AirJob{};
        return;
    }
    if (a.kind == 2)
        Call(N_SET_VEHICLE_FORWARD_SPEED, Args().h(a.veh).f(kPlaneSpeed).b(false));  // keep it gliding meanwhile
}

uint64_t SpawningModel() { return g_sp.stage != 0 && g_sp.idx >= 0 ? g_vehs[g_sp.idx].hash : 0; }

static void SpawnAbort(const std::string& msg) {
    if (g_sp.task >= 0 && g_tasks[g_sp.task].used)
        g_tasks[g_sp.task].orphan = true;  // let it finish, then delete what it made
    if (g_sp.idx >= 0)
        ReleaseModel(g_vehs[g_sp.idx].hash);
    LOG_I("features: spawn: %s", msg.c_str());
    menu::Notify(msg);
    g_sp = Spawn{};
}

void SpawnStart(Handle ped, int idx, uint32_t state, int mine) {
    if (g_sp.stage != 0) {
        menu::Notify("Already spawning a vehicle");
        return;
    }
    if (!g_create) {
        menu::Notify("Vehicle spawner unavailable: " + g_createWhy);
        return;
    }
    const VehDef& v = g_vehs[idx];
    if (!(CallInt(N_IS_MODEL_VALID, Args().put(v.hash)) & 0xFF) ||
        !(CallInt(N_IS_MODEL_A_VEHICLE, Args().put(v.hash)) & 0xFF)) {
        g_vehState[idx].store(-1);
        menu::Notify(v.name + " is not in this build");
        return;
    }
    Handle cur = PlayerVehicle(ped);
    Handle anchor = cur ? cur : ped;
    float ax, ay, az;
    float h = CallFloat(N_GET_ENTITY_HEADING, Args().h(anchor));  // radians on this build
    if (!EntityPos(anchor, ax, ay, az) || !std::isfinite(h)) {
        menu::Notify("Could not read your position");
        return;
    }
    float d = cur ? 9.0f : 6.0f, up = 1.0f;
    int air = 0;
    if (g_spawnAir.load() && g_spawnInside.load()) {  // nobody to fly it otherwise
        if (CallInt(N_IS_MODEL_A_HELI, Args().put(v.hash)) & 0xFF)
            air = 1, d = 25.0f, up = 60.0f;
        else if (CallInt(N_IS_MODEL_A_PLANE, Args().put(v.hash)) & 0xFF)
            air = 2, d = 60.0f, up = 150.0f;
    }
    g_sp = Spawn{1, idx, 0, ax - std::sin(h) * d, ay + std::cos(h) * d, az + up, h, -1, ped, air, state, mine};
    Call(N_REQUEST_MODEL, Args().put(v.hash));
    Call(N_REQUEST_COLLISION_AT_COORD, Args().v3(g_sp.x, g_sp.y, g_sp.z));
    LOG_I("features: spawn %s (%s 0x%016llX) at (%.1f, %.1f, %.1f)", v.name.c_str(), v.model.c_str(),
          (unsigned long long)v.hash, double(g_sp.x), double(g_sp.y), double(g_sp.z));
    menu::Notify("Loading " + v.name + "...");
}

std::string PopInfo(Handle e) {
    char b[64];
    snprintf(b, sizeof b, "pop %d, mission %d", CallInt(N_GET_ENTITY_POPULATION_TYPE, Args().h(e), -1),
             CallInt(N_IS_ENTITY_A_MISSION_ENTITY, Args().h(e)) & 0xFF);
    return b;
}

static void SpawnFound(Handle veh, bool releaseModel = true) {
    const VehDef& v = g_vehs[g_sp.idx];
    Handle ped = g_sp.ped;
    std::string before = PopInfo(veh);
    Call(N_SET_ENTITY_AS_MISSION_ENTITY, Args().h(veh).b(true).b(true));  // stays until we let it go
    LOG_I("features: spawn: new vehicle %s; after SET_ENTITY_AS_MISSION_ENTITY %s", before.c_str(), PopInfo(veh).c_str());
    Call(N_SET_VEHICLE_DOORS_LOCKED, Args().h(veh).i(1));
    Call(N_SET_VEHICLE_NEEDS_KEYS, Args().h(veh).b(false));
    Call(N_SET_VEHICLE_NEVER_UNLOCKS, Args().h(veh).b(false));
    if (g_spawnInside.load()) {
        Call(N_TASK_WARP_PED_INTO_VEHICLE, Args().h(ped).h(veh).i(-1));
        Call(N_SET_VEHICLE_ENGINE_ON, Args().h(veh).b(true).b(true).b(false));
    }
    if (g_sp.state) {
        bool ok = CallInt(N_EQUIP_SETUP_FORCED, Args().h(veh).i(g_sp.state).i(-1).b(false)) & 0xFF;
        LOG_I("features: personal vehicle: state 0x%08X put on the copy: %s", g_sp.state, ok ? "ok" : "refused");
        if (!ok)
            menu::Notify("The game did not put the saved parts on the copy");
        QueueEquip(veh, g_sp.state, "personal vehicle");
    }
    CarSpawned(veh, g_sp.mine);
    if (g_sp.air) {
        g_air = AirJob{veh, g_sp.air};
        AirApply(g_air);
    }
    if (g_autoTracker.load())
        QueueTrackerJob(veh, v.name, 1.0, false);  // its parts are fitted during the first frames
    // The warp is a task that completes a few frames later, so the previous spawn is deleted once the player is
    // out of it (DeletePendingStep), never while they still sit in it.
    if (g_deletePrev.load() && g_lastSpawned && !(g_lastSpawned == veh))
        g_pendingDelete = PendingDelete{g_lastSpawned};
    g_lastSpawned = veh;
    LOG_I("features: spawn: %s found after %d frames", v.name.c_str(), g_sp.frames);
    if (releaseModel)
        ReleaseModel(v.hash);
    menu::Notify("Spawned " + v.name);
    g_sp = Spawn{};
}

void SpawnStep() {
    Spawn& s = g_sp;
    s.frames++;
    const VehDef& v = g_vehs[s.idx];
    if (!(PlayerPed() == s.ped)) {
        SpawnAbort("Spawn cancelled (player changed)");
        return;
    }
    if (s.stage == 1) {
        if (g_playTime - s.since > 30) {
            SpawnAbort(v.name + " did not load in time");
            return;
        }
        if (!(CallInt(N_HAS_MODEL_LOADED, Args().put(v.hash)) & 0xFF)) {
            if (s.frames % 30 == 0)
                Call(N_REQUEST_MODEL, Args().put(v.hash));
            return;
        }
        std::string why;
        int task = StartCreate(v.hash, s.x, s.y, s.z, s.heading, v.name, why);
        if (task < 0) {
            SpawnAbort(v.name + ": " + why);
            return;
        }
        s.task = task;
        s.stage = 2;
        s.frames = 0;
        s.since = g_playTime;
        return;
    }
    if (s.stage == 2) {
        Handle found;
        std::string why;
        int r = PollCreate(s.task, found, why);
        if (r == 1) {
            s.task = -1;
            SpawnFound(found);
        } else if (r < 0) {
            s.task = -1;
            SpawnAbort(v.name + ": " + why);
        }
    }
}

// One page per class (and Special); filled when opened, so models the game turned out not to have are left out.
static void FillVehiclePage(menu::Page& p, const std::string& cls, bool special) {
    p.items.clear();
    std::vector<int> ids;
    for (size_t i = 0; i < g_vehs.size(); ++i) {
        const VehDef& v = g_vehs[i];
        if (special ? !v.special : VehClass(i) != cls)
            continue;
        int8_t st = g_vehState[i].load(std::memory_order_relaxed);
        if (st < 0)
            continue;
        std::string label;
        for (auto& [id, l] : g_vehClasses)
            if (id == v.cls)
                label = l;
        menu::Item it;
        it.label = v.name;
        it.desc = special ? label : std::string("");
        int idx = int(i);
        it.action = [idx] { g_reqSpawn = idx; };
        p.items.push_back(std::move(it));
        ids.push_back(idx);
    }
    if (p.items.empty()) {
        menu::Item it;
        it.label = "Nothing here";
        it.desc = "";
        it.action = [] {};
        p.items.push_back(std::move(it));
    }
    for (size_t k = 0; k < ids.size(); ++k) {
        int idx = ids[k], prev = k ? ids[k - 1] : -1, next = k + 1 < ids.size() ? ids[k + 1] : -1;
        p.items[k].onHover = [idx, prev, next](bool on) {
            if (on) {
                g_previewPrev = prev;
                g_previewNext = next;
                g_previewState = 0;
                g_previewWant = idx;
            } else {
                int e = idx;
                g_previewWant.compare_exchange_strong(e, -1);
            }
        };
    }
}

void BuildSpawnerMenu(int page) {
    if (g_vehs.empty()) {
        menu::AddAction(page, "Unavailable", "The vehicle list did not load.", [] {});
        return;
    }
    int opts = menu::AddPage("Spawn Options", "Spawn Vehicle");
    menu::AddSubmenu(page, "Spawn Options", "", opts);
    menu::AddDivider(page, "Classes");
    for (auto& [id, label] : g_vehClasses) {
        size_t n = std::count_if(g_vehs.begin(), g_vehs.end(), [&](const VehDef& v) { return v.cls == id; });
        if (!n)
            continue;
        int cp = menu::AddPage(label);
        std::string cls = id;
        menu::AddSubmenu(page, label, "", cp).right = [cls] {  // as the page lists them: the game's own class
            int c = 0;
            for (size_t i = 0; i < g_vehs.size(); ++i)
                c += g_vehState[i].load(std::memory_order_relaxed) >= 0 && VehClass(i) == cls;
            return std::to_string(c);
        };
        menu::SetOnEnter(cp, [cls](menu::Page& p) { FillVehiclePage(p, cls, false); });
    }
    menu::AddToggle(opts, "Preview", "", &g_previewOn);
    menu::AddToggle(opts, "Spawn Inside", "", &g_spawnInside);
    menu::AddToggle(opts, "Aircraft In The Air", "", &g_spawnAir);
    menu::AddToggle(opts, "Remove Trackers", "", &g_autoTracker);
    menu::AddToggle(opts, "Delete Previous", "", &g_deletePrev).key =
        "Spawn Vehicle/Delete Previous Spawn";
}

}  // namespace features
