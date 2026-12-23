#include "features/preview.h"

#include "features/customize.h"

#include "core/core.h"
#include "features/spawner.h"
#include "features/vehicle_create.h"
#include "features/vehicle_list.h"
#include "features/vehicle_parts.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "menu/menu.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <string>

namespace features {

constexpr double kPreviewDelay = 0.15;  // s on an item before its preview is made (fast scrolling makes none)

static float PreviewDistance(int idx) {
    std::string c = VehClass(size_t(idx));
    if (c == "helicopters" || c == "planes")
        return 20;
    if (c == "boats" || c == "buses" || c == "commercial" || c == "military")
        return 13;
    if (c == "motorcycles" || c == "bicycles")
        return 6.5f;
    return 9;
}

// Point d metres from the camera, `side` radians right of the view (radians: x pitch, z yaw; GTA forward for yaw h is
// (-sin h, cos h), so right is a smaller yaw).
constexpr float kPreviewSide = 0.22f;

static bool CameraPoint(float d, float& x, float& y, float& z, float side = kPreviewSide) {
    uint64_t c[16] = {}, r[16] = {};
    if (!Call(N_CAM_COORD, Args(), c) || !Call(N_CAM_ROT, Args().i(2), r))
        return false;
    float cx = std::bit_cast<float>(uint32_t(c[0])), cy = std::bit_cast<float>(uint32_t(c[0] >> 32)),
          cz = std::bit_cast<float>(uint32_t(c[1]));
    float pitch = std::bit_cast<float>(uint32_t(r[0])), yaw = std::bit_cast<float>(uint32_t(r[1]));
    if (!std::isfinite(cx + cy + cz + pitch + yaw))
        return false;
    pitch = std::clamp(pitch, -0.35f, 0.35f);  // keep it near eye level, out of the ground and the sky
    yaw -= side;
    x = cx - std::sin(yaw) * std::cos(pitch) * d;
    y = cy + std::cos(yaw) * std::cos(pitch) * d;
    z = cz + std::sin(pitch) * d - 0.6f;
    return true;
}

std::function<void(bool)> HoverPreview(int idx, int prev, int next, uint32_t state, int mine) {
    return [=](bool on) {
        if (on) {
            g_previewPrev = prev;
            g_previewNext = next;
            g_previewState = state;
            g_previewMine = mine;
            g_previewWant = idx;
        } else {
            int e = idx;
            g_previewWant.compare_exchange_strong(e, -1);
        }
    };
}

void PreviewEnd(const char* why) {
    if (g_pv.task >= 0 && g_tasks[g_pv.task].used)
        g_tasks[g_pv.task].orphan = true;  // still being made: delete it when it shows up
    if (g_pv.stage == 3 && Exists(g_pv.veh)) {
        if (PlayerVehicle(PlayerPed()) == g_pv.veh) {  // got in somehow: leave it as a normal car
            Call(N_SET_ENTITY_INVINCIBLE, Args().h(g_pv.veh).b(false));
            Call(N_SET_VEHICLE_DOORS_LOCKED, Args().h(g_pv.veh).i(1));
            Call(N_SET_HAS_GRAVITY, Args().h(g_pv.veh).b(true));
            Call(N_DISABLE_COLLISION, Args().h(g_pv.veh).b(true).b(false));
            Call(N_SET_FORCE_HD, Args().h(g_pv.veh).b(false));
        } else {
            DeleteVehicle(g_pv.veh);
        }
    }
    if (why)
        LOG_I("features: preview: %s", why);
    int failed = g_pv.failedIdx, want = g_pv.wantIdx;
    uint32_t wantState = g_pv.wantState;
    int wantMine = g_pv.wantMine;
    double since = g_pv.wantSince;
    g_pv = Preview{};
    g_pv.failedIdx = failed;
    g_pv.wantIdx = want;
    g_pv.wantState = wantState;
    g_pv.wantMine = wantMine;
    g_pv.wantSince = since;
}

static void PreviewPlace(Preview& p) {
    float x, y, z;
    if (CameraPoint(p.dist, x, y, z))
        Call(N_SET_COORDS_HEADING, Args().h(p.veh).v3(x, y, z).f(p.heading).b(false).b(false).f(0.0f));
}

void PreviewStep(Handle ped, int frame) {
    double now = core::Now();
    int want = g_previewOn.load(std::memory_order_relaxed) && g_create && g_sp.stage == 0 && menu::Open()
                   ? g_previewWant.load(std::memory_order_relaxed)
                   : -1;
    if (want < -1 || want >= int(g_vehs.size()))
        want = -1;
    uint32_t wantState = want >= 0 ? g_previewState.load(std::memory_order_relaxed) : 0;
    int wantMine = want >= 0 ? g_previewMine.load(std::memory_order_relaxed) : 0;
    if (want != g_pv.wantIdx || wantState != g_pv.wantState || wantMine != g_pv.wantMine) {
        g_pv.wantIdx = want;
        g_pv.wantState = wantState;
        g_pv.wantMine = wantMine;
        g_pv.wantSince = now;
        g_pv.failedIdx = -1;  // a car that failed previews again after you move away and back
        if (want >= 0) {  // load it and its neighbours now, so the preview (and a spawn) need not wait
            for (int n : {g_previewPrev.load(), g_previewNext.load()})
                if (n >= 0 && n < int(g_vehs.size()) && n != want && g_vehState[n].load() >= 0)
                    CacheModel(g_vehs[n].hash);
            if (g_vehState[want].load() >= 0)
                CacheModel(g_vehs[want].hash);
        }
    }
    Preview& p = g_pv;
    if (p.stage != 0 && !(p.ped == ped)) {
        PreviewEnd("player changed");
        return;
    }
    if (p.stage == 0) {
        if (want < 0 || want == p.failedIdx || now - p.wantSince < kPreviewDelay || g_vehState[want].load() < 0)
            return;
        p.stage = 1;
        p.since = g_playTime;
        p.idx = want;
        p.state = wantState;
        p.mine = wantMine;
        p.frames = 0;
        p.dist = PreviewDistance(want);
        p.heading = 0;
        p.ped = ped;
        CacheModel(g_vehs[want].hash);
        // fall through: the model is often loaded already
    }
    const VehDef& v = g_vehs[p.idx];
    p.frames++;
    if (want != p.idx || wantState != p.state || wantMine != p.mine)
        p.cancel = true;
    if (p.stage == 1) {
        if (p.cancel) {
            PreviewEnd(nullptr);
            return;
        }
        if (g_playTime - p.since > 30) {
            p.failedIdx = p.idx;
            PreviewEnd("model did not load in time");
            return;
        }
        if (!(CallInt(N_HAS_MODEL_LOADED, Args().put(v.hash)) & 0xFF)) {
            if (p.frames % 30 == 0)
                Call(N_REQUEST_MODEL, Args().put(v.hash));
            return;
        }
        float x, y, z;
        if (!CameraPoint(p.dist, x, y, z))
            return;
        std::string why;
        int task = StartCreate(v.hash, x, y, z + 40.0f, p.heading, "preview " + v.name, why);
        if (task < 0) {
            p.failedIdx = p.idx;
            PreviewEnd(("could not make " + v.name + ": " + why).c_str());
            return;
        }
        p.task = task;
        p.stage = 2;
        p.frames = 0;
        return;
    }
    if (p.stage == 2) {
        Handle found;
        std::string why;
        int r = PollCreate(p.task, found, why);
        if (r == 0)
            return;
        p.task = -1;
        if (r < 0) {
            p.failedIdx = p.idx;
            p.stage = 0;
            PreviewEnd(why.c_str());
            return;
        }
        p.veh = found;
        p.stage = 3;
        p.frames = 0;
        Call(N_SET_ENTITY_AS_MISSION_ENTITY, Args().h(found).b(true).b(true));
        if (p.cancel) {
            PreviewEnd(nullptr);
            return;
        }
        Call(N_DISABLE_COLLISION, Args().h(found).b(false).b(false));
        Call(N_SET_HAS_GRAVITY, Args().h(found).b(false));
        Call(N_SET_FORCE_HD, Args().h(found).b(true));
        if (p.state && !(CallInt(N_EQUIP_SETUP_FORCED, Args().h(found).i(p.state).i(-1).b(false)) & 0xFF))
            LOG_W("features: preview: stored state 0x%08X refused", p.state);
        QueueEquip(found, p.state, "preview");
        if (p.mine)
            DressPreview(found, p.mine);
        Call(N_SET_ENTITY_INVINCIBLE, Args().h(found).b(true));
        Call(N_SET_VEHICLE_DOORS_LOCKED, Args().h(found).i(2));
        PreviewPlace(p);
        LOG_I("features: preview: %s", v.name.c_str());
        return;
    }
    // stage 3: showing
    if (p.cancel || !Exists(p.veh)) {
        PreviewEnd(nullptr);
        return;
    }
    p.heading = std::remainder(p.heading + 0.012f, 6.2831853f);
    PreviewPlace(p);
    if (!p.hdLogged && p.frames == 90) {
        p.hdLogged = true;
        LOG_I("features: preview %s high detail after 90 frames: %d", v.name.c_str(),
              CallInt(N_IS_VEH_HD, Args().h(p.veh)) & 0xFF);
    }
}

}  // namespace features
