#include "features/weapons.h"

#include "core/core.h"
#include "game/calls.h"
#include "game/native_list.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace features {

static double g_nextShot = 0;

uint32_t CurrentWeapon(Handle ped) {
    alignas(16) uint64_t out[2] = {};
    if (!Call(N_GET_CURRENT_WEAPON, Args().h(ped).p(out).i(0).b(false)))
        return 0;
    return uint32_t(out[0]);
}

// Where the crosshair is: a line probe along the camera's view, ignoring the player.
static bool AimHit(Handle ped, float& x, float& y, float& z, Handle& ent) {
    uint64_t c[16] = {}, r[16] = {};
    if (!Call(N_CAM_COORD, Args(), c) || !Call(N_CAM_ROT, Args().i(2), r))
        return false;
    float cx = std::bit_cast<float>(uint32_t(c[0])), cy = std::bit_cast<float>(uint32_t(c[0] >> 32)),
          cz = std::bit_cast<float>(uint32_t(c[1]));
    float pitch = std::bit_cast<float>(uint32_t(r[0])), yaw = std::bit_cast<float>(uint32_t(r[1]));
    if (!std::isfinite(cx + cy + cz + pitch + yaw))
        return false;
    float dx = -std::sin(yaw) * std::cos(pitch), dy = std::cos(yaw) * std::cos(pitch), dz = std::sin(pitch);
    int id = CallInt(N_LOS_PROBE, Args().v3(cx, cy, cz).v3(cx + dx * 1000, cy + dy * 1000, cz + dz * 1000).i(-1).h(ped).i(7));
    alignas(16) uint64_t hit[2] = {}, end[2] = {}, normal[2] = {}, e[2] = {};
    uint32_t st = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(id).p(hit).p(end).p(normal).p(e).b(false)));
    if (st != 2 || !(hit[0] & 0xFF))
        return false;
    x = std::bit_cast<float>(uint32_t(end[0]));
    y = std::bit_cast<float>(uint32_t(end[0] >> 32));
    z = std::bit_cast<float>(uint32_t(end[1]));
    ent = Handle{e[0], e[1]};
    return std::isfinite(x + y + z);
}

void ShotStep(Handle ped) {
    bool expl = g_explosiveRounds.load(std::memory_order_relaxed), one = g_oneHit.load(std::memory_order_relaxed);
    if (!expl && !one)
        return;
    double now = core::Now();
    if (now < g_nextShot || !(CallInt(N_IS_PED_SHOOTING, Args().h(ped)) & 0xFF))
        return;
    g_nextShot = now + 0.08;
    float x, y, z;
    Handle e;
    if (!AimHit(ped, x, y, z, e))
        return;
    if (one && e && !(e == ped) && (CallInt(N_IS_ENTITY_A_PED, Args().h(e)) & 0xFF))
        Call(N_SET_ENTITY_HEALTH, Args().h(e).i(0).h(ped).b(false).b(false));
    if (expl) {
        float px, py, pz, size = std::clamp(g_explosionSize.load(), 0.1f, 10.0f);
        if (!EntityPos(ped, px, py, pz))
            return;
        float d2 = (x - px) * (x - px) + (y - py) * (y - py) + (z - pz) * (z - pz);
        if (d2 < 9.0f * std::max(1.0f, size))
            return;  // never right next to you (a shot into a wall at arm's length)
        Call(N_ADD_EXPLOSION, Args().v3(x, y, z).i(g_explosionType.load()).f(size).b(true).b(false).f(1.0f));
    }
}

}  // namespace features

// ------------------------------------------------------------------ spawner
#include "core/core.h"
#include "features/aim.h"
#include "features/esp.h"
#include "features/vehicle_create.h"
#include "game/peds.h"
#include "menu/menu.h"
#include "menu/overlay.h"

#include <fstream>
#include <nlohmann/json.hpp>

namespace features {

bool LoadWeapons(std::string& why) {
    std::ifstream in(core::Db("weapons"));
    if (!in) {
        why = "db/weapons.json missing";
        return false;
    }
    nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
    if (j.is_discarded() || !j.contains("weapons") || !j.contains("classes")) {
        why = "db/weapons.json unreadable";
        return false;
    }
    g_weapons.clear();
    g_weaponClasses.clear();
    for (const auto& c : j["classes"])
        g_weaponClasses.push_back({c.value("id", ""), c.value("label", "")});
    for (const auto& w : j["weapons"]) {
        WeaponInfo info;
        info.hash = uint32_t(std::stoul(w.value("key", "0"), nullptr, 16));
        info.name = w.value("name", "");
        info.cls = w.value("class", "");
        if (info.hash && !info.name.empty())
            g_weapons.push_back(std::move(info));
    }
    return !g_weapons.empty();
}

void FillAmmo(Handle ped, uint32_t w) {
    const int ammo = CallInt(N_AMMO_TYPE, Args().h(ped).i(int32_t(w)));
    if (!ammo)
        return;
    int32_t mx = 0;
    Call(N_MAX_AMMO, Args().h(ped).p(&mx).i(int32_t(w)));
    Call(N_SET_AMMO_BY_TYPE, Args().h(ped).i(ammo).i(mx > 0 ? mx : 9999).i(0));
}

static bool Carried(Handle ped, uint32_t w) { return CallInt(N_CARRYING_WEAPON, Args().h(ped).i(int32_t(w))) & 0xFF; }

// One give at a time (Kerosene's order, MIT, src/weapons.cpp): into a free place on the body; if that kind is full
// (2 long guns, 2 handguns, 1 melee, 1 throwable), again taking the place of one of that kind, which is removed.
static struct Give {
    int stage = 0;  // 0 idle, 1 task running, 2 waiting until it is on the body
    int idx = -1, slot = -1, frames = 0;
    bool swapped = false;
    std::string why;
} g_give;

static void GiveEnd(Handle ped, bool ok) {
    const WeaponInfo& w = g_weapons[size_t(g_give.idx)];
    if (ok) {
        FillAmmo(ped, w.hash);
        Call(N_SET_CURRENT_WEAPON, Args().h(ped).i(int32_t(w.hash)).b(true).i(0).b(false).b(false).i(0));
        menu::Notify(w.name);
        LOG_I("features: weapon %s (%08X) given%s", w.name.c_str(), w.hash, g_give.swapped ? " in place of one" : "");
    } else {
        menu::Notify("Couldn't give " + w.name + (g_give.why.empty() ? "" : ": " + g_give.why));
        LOG_W("features: weapon %s (%08X) not given: %s", w.name.c_str(), w.hash, g_give.why.c_str());
    }
    g_give = Give{};
}

static void GiveStart(Handle ped, uint64_t fit) {
    const WeaponInfo& w = g_weapons[size_t(g_give.idx)];
    g_give.slot = StartGive(ped, w.hash, fit, g_give.why);
    g_give.frames = 0;
    g_give.stage = g_give.slot == -1 ? 0 : g_give.slot == -2 ? 2 : 1;
    if (g_give.stage == 0)
        GiveEnd(ped, false);
}

void WeaponGiveStep(Handle ped) {
    if (g_reqAmmo.exchange(false)) {
        if (uint32_t w = CurrentWeapon(ped)) {
            FillAmmo(ped, w);
            menu::Notify("Ammo filled");
        }
    }
    Give& g = g_give;
    if (g.stage == 0) {
        const int idx = g_reqWeapon.exchange(-1);
        if (idx < 0 || idx >= int(g_weapons.size()))
            return;
        g.idx = idx;
        if (Carried(ped, g_weapons[size_t(idx)].hash))
            return GiveEnd(ped, true);
        if (!(CallInt(N_WEAPON_VALID, Args().i(int32_t(g_weapons[size_t(idx)].hash))) & 0xFF)) {
            g.why = "not a weapon in this game";
            return GiveEnd(ped, false);
        }
        GiveStart(ped, 0);
        return;
    }
    if (g.stage == 1) {
        const int r = PollGive(g.slot, g.why);
        if (r == 0)
            return;
        g.stage = 2;
        g.frames = 0;
    }
    if (Carried(ped, g_weapons[size_t(g.idx)].hash))
        return GiveEnd(ped, true);
    if (++g.frames < 30)
        return;
    if (!g.swapped) {
        g.swapped = true;
        g.why.clear();
        GiveStart(ped, 1ull | (2ull << 32));
        return;
    }
    if (g.why.empty())
        g.why = "no room";
    GiveEnd(ped, false);
}

// ------------------------------------------------------------------ rapid fire, trigger bot
// Fighting you or a threat, as the ESP judges it; peds it doesn't track: in combat or armed (the ESP's own tests).
static bool PedIsThreat(Handle e) {
    for (const Tracked& t : g_tracked)
        if (t.h == e)
            return t.hostile || t.threat;
    return (CallInt(N_IN_COMBAT, Args().h(e).h({})) & 0xFF) || (CallInt(N_IS_ARMED, Args().h(e).i(6)) & 0xFF);
}

static double g_lastShooting = -1, g_shotDebt = 0, g_lastFire = 0, g_nextTrigger = 0, g_fireLog = 0;

void FireStep(Handle ped) {
    const bool rapid = g_rapidFire.load(std::memory_order_relaxed), trigger = g_triggerBot.load(std::memory_order_relaxed);
    if (!rapid && !trigger)
        return;
    const double now = core::Now();
    if (PlayerVehicle(ped))
        return;
    const bool shooting = CallInt(N_IS_PED_SHOOTING, Args().h(ped)) & 0xFF;
    if (shooting)
        g_lastShooting = now;
    const bool aiming = CallInt(N_FREE_AIMING, Args().i(0)) & 0xFF;
    if (trigger && aiming && now >= g_nextTrigger) {
        float x, y, z;
        Handle e;
        if (AimHit(ped, x, y, z, e) && e && !(e == ped) && (CallInt(N_IS_ENTITY_A_PED, Args().h(e)) & 0xFF) &&
            !(CallInt(N_DEAD_OR_DYING, Args().h(e).b(true)) & 0xFF) && !(CallInt(N_IS_PED_PLAYER, Args().h(e)) & 0xFF) &&
            (!g_tbThreatsOnly.load(std::memory_order_relaxed) || PedIsThreat(e))) {
            const bool ok = CallInt(N_DISCHARGE, Args().h(ped)) & 0xFF;
            g_nextTrigger = now + 0.12;
            if (now > g_fireLog) {
                g_fireLog = now + 5;
                LOG_I("features: trigger bot: fired at a ped (%s)", ok ? "taken" : "refused");
            }
        }
    }
    const double dt = std::clamp(now - g_lastFire, 0.0, 0.1);
    g_lastFire = now;
    if (!rapid || !overlay::MoveInput().fire || now - g_lastShooting > 0.3 ||
        (CallInt(N_RELOADING, Args().h(ped)) & 0xFF)) {
        g_shotDebt = 0;
        return;
    }
    const uint32_t weapon = CurrentWeapon(ped);
    if (!weapon)
        return;
    g_shotDebt += dt * std::clamp(g_fireRate.load(), 5, 60);
    int shots = int(g_shotDebt);
    if (!shots)
        return;
    g_shotDebt -= shots;
    float x, y, z;
    Handle e;
    V3 hand;
    if (!BonePos(ped, Joaat("skel_r_hand"), hand))
        return;
    V3 to;
    if (AimHit(ped, x, y, z, e))
        to = {x, y, z};
    else {
        uint64_t c[16] = {}, r[16] = {};
        if (!Call(N_CAM_COORD, Args(), c) || !Call(N_CAM_ROT, Args().i(2), r))
            return;
        const float pitch = std::bit_cast<float>(uint32_t(r[0])), yaw = std::bit_cast<float>(uint32_t(r[1]));
        to = {hand.x - std::sin(yaw) * std::cos(pitch) * 500, hand.y + std::cos(yaw) * std::cos(pitch) * 500,
              hand.z + std::sin(pitch) * 500};
    }
    const float len = std::max(0.01f, Dist(hand, to));
    const V3 from{hand.x + (to.x - hand.x) / len * 0.5f, hand.y + (to.y - hand.y) / len * 0.5f,
                  hand.z + (to.z - hand.z) / len * 0.5f};
    for (int i = 0; i < std::min(shots, 3); ++i)
        ExtraBullet(from, to, weapon, ped);
}

}  // namespace features

// ------------------------------------------------------------------ preview
namespace features {

static struct WeaponPreview {
    int stage = 0;  // 0 idle, 1 waiting for the object, 2 showing
    int idx = -1, task = -1, frames = 0, wantIdx = -1, failedIdx = -1;
    float heading = 0;
    Handle obj;
    double wantSince = 0;
} g_wp;
static Handle g_wpGone;  // deleted last: checked a few frames later
static int g_wpGoneFrames = 0;

static bool InFront(float d, float side, float& x, float& y, float& z) {
    uint64_t c[16] = {}, r[16] = {};
    if (!Call(N_CAM_COORD, Args(), c) || !Call(N_CAM_ROT, Args().i(2), r))
        return false;
    const float cx = std::bit_cast<float>(uint32_t(c[0])), cy = std::bit_cast<float>(uint32_t(c[0] >> 32)),
                cz = std::bit_cast<float>(uint32_t(c[1]));
    float pitch = std::bit_cast<float>(uint32_t(r[0])), yaw = std::bit_cast<float>(uint32_t(r[1]));
    if (!std::isfinite(cx + cy + cz + pitch + yaw))
        return false;
    pitch = std::clamp(pitch, -0.35f, 0.35f);
    yaw -= side;
    x = cx - std::sin(yaw) * std::cos(pitch) * d;
    y = cy + std::cos(yaw) * std::cos(pitch) * d;
    z = cz + std::sin(pitch) * d - 0.1f;
    return true;
}

void WeaponPreviewEnd(const char* why) {
    if (g_wp.obj) {
        DeleteObject(g_wp.obj);
        g_wpGone = g_wp.obj;
        g_wpGoneFrames = 0;
    }
    // a task still running stays in its slot: OrphanStep deletes what it brings
    if (g_wp.stage == 1 && g_wp.task >= 0)
        g_tasks[g_wp.task].orphan = true;
    if (why)
        LOG_I("features: weapon preview ended: %s", why);
    const int want = g_wp.wantIdx, failed = g_wp.failedIdx;
    const double since = g_wp.wantSince;
    g_wp = WeaponPreview{};
    g_wp.wantIdx = want;
    g_wp.failedIdx = failed;
    g_wp.wantSince = since;
}

bool WeaponPreviewActive() { return g_wp.stage != 0; }

constexpr float kWpDist = 1.6f, kWpSide = 0.32f;

void WeaponPreviewStep(Handle ped) {
    const double now = core::Now();
    if (g_wpGone && ++g_wpGoneFrames == 5) {
        LOG_I("features: weapon preview object deleted: %s",
              CallInt(N_DOES_ENTITY_EXIST, Args().h(g_wpGone)) & 0xFF ? "NO, still there" : "yes");
        g_wpGone = {};
    }
    int want = menu::Open() && g_create ? g_weaponHover.load(std::memory_order_relaxed) : -1;
    if (want >= int(g_weapons.size()))
        want = -1;
    if (want != g_wp.wantIdx) {
        g_wp.wantIdx = want;
        g_wp.wantSince = now;
        g_wp.failedIdx = -1;
    }
    WeaponPreview& p = g_wp;
    if (p.stage != 0 && want != p.idx) {
        WeaponPreviewEnd(nullptr);
        return;
    }
    if (p.stage == 0) {
        if (want < 0 || want == p.failedIdx || now - p.wantSince < 0.15)
            return;
        float x, y, z;
        if (!InFront(kWpDist, kWpSide, x, y, z))
            return;
        std::string why;
        const WeaponInfo& w = g_weapons[size_t(want)];
        p.task = StartWeaponObject(w.hash, x, y, z + 3.0f, "preview " + w.name, why);
        if (p.task < 0) {
            p.failedIdx = want;
            LOG_W("features: weapon preview of %s: %s", w.name.c_str(), why.c_str());
            return;
        }
        p.stage = 1;
        p.idx = want;
        p.frames = 0;
        return;
    }
    if (p.stage == 1) {
        std::string why;
        Handle o;
        const int r = PollCreate(p.task, o, why, 300);
        if (r == 0)
            return;
        if (r < 0) {
            p.failedIdx = p.idx;
            LOG_W("features: weapon preview of %s: %s", g_weapons[size_t(p.idx)].name.c_str(), why.c_str());
            p.stage = 0;
            p.task = -1;
            return;
        }
        const int type = CallInt(N_ENTITY_TYPE, Args().h(o));
        LOG_I("features: weapon preview of %s: entity type %d", g_weapons[size_t(p.idx)].name.c_str(), type);
        p.obj = o;
        p.task = -1;
        p.stage = 2;
        Call(N_DISABLE_COLLISION, Args().h(o).b(false).b(false));
        Call(N_SET_HAS_GRAVITY, Args().h(o).b(false));
    }
    float x, y, z;
    p.heading = std::remainder(p.heading + 0.02f, 6.2831853f);
    if (InFront(kWpDist, kWpSide, x, y, z)) {
        Call(N_SET_COORDS_HEADING, Args().h(p.obj).v3(x, y, z).f(p.heading).b(false).b(false).f(0.0f));
        Call(N_SET_VELOCITY, Args().h(p.obj).v3(0, 0, 0));
    }
}

}  // namespace features
