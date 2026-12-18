#include "features/aim.h"

#include "core/core.h"
#include "game/addresses.h"
#include "features/esp.h"
#include "features/weapons.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/peds.h"
#include "game/probe.h"
#include "game/title.h"

#include <windows.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace features {

using json = nlohmann::json;

static std::atomic<int> g_saDamage{100};

// Real-bullet silent aim. title+0xE0A0A0 (weapon, fire params, 0, 0) fires a weapon; 18 callers, one is
// SHOOT_SINGLE_BULLET_BETWEEN_COORDS (title+0x3EB3A90), which builds the params: +0x00 start, +0x10 end (vec4),
// +0x50 the shooter's entity (title+0x526E340 of the owner). A pre-call hook (unique 61-byte signature, shipped =
// live bytes, 12-byte relocatable prologue) moves the end of the player's own shots onto the target, so only the
// gun's own bullet does damage. The handler runs on whatever thread fires: plain memory only, no natives.
constexpr uint32_t kFirePrologue = 12;  // push r14/rsi/rdi/rbx; sub rsp,0x238
static std::atomic<uint64_t> g_playerEnt{0};    // the player's entity (script thread, each frame)
static std::atomic<bool> g_aimLive{false};      // a target is chosen right now
static std::atomic<float> g_aimX{0}, g_aimY{0}, g_aimZ{0};
static std::atomic<bool> g_aimBlocked{false};  // something between the camera and the target: the start moves too
static std::atomic<float> g_aimSX{0}, g_aimSY{0}, g_aimSZ{0};
static std::atomic<int> g_fireSeen{0}, g_fireMoved{0}, g_fireLogged{0};
static std::atomic<bool> g_realBullet{true};

// Which callers pass the player as +0x50 (diagnostics): the return address sits right after the saved registers
// (the loader's stub pushes rcx..rax onto the caller's frame, so regs + 0x38 = the call's return address).
struct FireCaller { std::atomic<uint64_t> ret{0}; std::atomic<int> count{0}; };

static FireCaller g_fireCallers[16];
static std::atomic<uint32_t> g_ownShotThread{0};  // set while the script thread fires our own extra bullet

static void OnFire(void*, const SkyPreCallRegs* r) {
    if (g_ownShotThread.load(std::memory_order_relaxed) == GetCurrentThreadId())
        return;  // our own SHOOT_SINGLE_BULLET: its coordinates are already right
    uint64_t params = r->rdx, owner = 0, me = g_playerEnt.load(std::memory_order_relaxed);
    if (!me || !params || !Rd(params + 0x50, owner) || owner != me)
        return;
    g_fireSeen.fetch_add(1, std::memory_order_relaxed);
    uint64_t ret = 0;
    Rd(reinterpret_cast<uintptr_t>(r) + 0x38, ret);
    for (FireCaller& c : g_fireCallers) {
        uint64_t cur = c.ret.load();
        if (cur == ret) {
            c.count.fetch_add(1);
            break;
        }
        if (cur == 0 && c.ret.compare_exchange_strong(cur, ret)) {
            c.count.fetch_add(1);
            uint8_t dump[0x80] = {};
            probe::Read(uintptr_t(params), dump, sizeof dump);
            LOG_I("features: fire caller %s (weapon %p): params %s", probe::Describe(uintptr_t(ret)).c_str(),
                  reinterpret_cast<void*>(r->rcx), probe::HexBytes(dump, sizeof dump).c_str());
            break;
        }
    }
    // title+0xE0A370 (the fire setup) takes the start from [params+0x70] if set (else the matrix at +0x68, else the
    // weapon) and the end point from [params+0x78] if set (else from the weapon). The player's shots leave +0x00 /
    // +0x10 zero (seen 20:36); the end pointer is replaced by one to this thread's copy of the target point.
    uint64_t p68 = 0, p70 = 0, p78 = 0;
    Rd(params + 0x68, p68), Rd(params + 0x70, p70), Rd(params + 0x78, p78);
    bool live = g_aimLive.load(std::memory_order_relaxed) && g_silentAim.load(std::memory_order_relaxed) &&
                g_realBullet.load(std::memory_order_relaxed);
    bool moved = false;
    // SHOOT_SINGLE_BULLET's "perfect accuracy" argument is bit 0x2 of the flags dword at +0xD8 (title+0x3EB3E50);
    // the fire setup copies +0xC0..+0x10C as is. Set for the player's shots: no spread.
    uint32_t flags = 0, flagsBefore = 0;
    bool haveFlags = Rd(params + 0xD8, flags);
    flagsBefore = flags;
    if (haveFlags && (g_noSpread.load(std::memory_order_relaxed) || live) && !(flags & 2))
        Wr(params + 0xD8, flags | 2u);
    if (live) {
        // no thread_local (its exit hooks would point into an unloaded core): a slot per thread id, in the core
        alignas(16) static float ends[64][4];
        float* end = ends[(GetCurrentThreadId() >> 2) % 64];
        float w = 0;
        if (p78)
            Rd(p78 + 12, w);
        end[0] = g_aimX.load(), end[1] = g_aimY.load(), end[2] = g_aimZ.load(), end[3] = w;
        if (std::isfinite(end[0] + end[1] + end[2])) {
            uint64_t ptr = reinterpret_cast<uint64_t>(&end[0]);
            moved = Wr(params + 0x78, ptr);
            if (moved)
                g_fireMoved.fetch_add(1, std::memory_order_relaxed);
            // Through Walls with cover in the way: the bullet starts right in front of the target instead
            if (moved && p70 && g_aimBlocked.load(std::memory_order_relaxed) && g_saWalls.load(std::memory_order_relaxed)) {
                alignas(16) static float starts[64][4];
                float* st = starts[(GetCurrentThreadId() >> 2) % 64];
                float sw = 0;
                Rd(p70 + 12, sw);
                st[0] = g_aimSX.load(), st[1] = g_aimSY.load(), st[2] = g_aimSZ.load(), st[3] = sw;
                if (std::isfinite(st[0] + st[1] + st[2]))
                    Wr(params + 0x70, reinterpret_cast<uint64_t>(st));
            }
        }
    }
    if (g_fireLogged.fetch_add(1, std::memory_order_relaxed) < 6) {  // the first calls of a session, for checking
        float m[4] = {}, st[4] = {}, en[4] = {};
        if (p68)
            probe::Read(uintptr_t(p68 + 0x30), m, sizeof m);
        if (p70)
            probe::Read(uintptr_t(p70), st, sizeof st);
        if (p78)
            probe::Read(uintptr_t(p78), en, sizeof en);
        LOG_I("features: player shot: +68 %p (pos %.1f %.1f %.1f) +70 %p (%.1f %.1f %.1f) +78 %p (%.1f %.1f %.1f) "
              "flags 0x%X%s",
              reinterpret_cast<void*>(p68), double(m[0]), double(m[1]), double(m[2]), reinterpret_cast<void*>(p70),
              double(st[0]), double(st[1]), double(st[2]), reinterpret_cast<void*>(p78), double(en[0]),
              double(en[1]), double(en[2]), flagsBefore,
              moved ? " -> end now the target" : live ? " (target, NOT moved)" : "");
    }
}

void InstallFireHook() {
    const SkyHostApi* h = core::Host();
    if (!SKY_HOST_HAS(h, HookPreCall) || !SKY_HOST_HAS(h, HookSetHandler)) {
        g_fireWhy = "the loader has no hook support";
        return;
    }
    if (!addr::weapon_fire) {
        g_fireWhy = addr::weapon_fire.why;
        LOG_W("features: real-bullet aim unavailable: %s", g_fireWhy.c_str());
        return;
    }
    const uintptr_t target = addr::weapon_fire.at;
    const bool rehook = addr::weapon_fire.hooked;  // after a core reload the entry is our jump
    if (!rehook) {
        json xr;
        try {
            xr = probe::XrefsTo(target + 1, kFirePrologue - 1, 4);
        } catch (const std::exception& e) {
            g_fireWhy = std::string("could not check what branches into the fire function's prologue: ") + e.what();
            LOG_W("features: real-bullet aim unavailable: %s", g_fireWhy.c_str());
            return;
        }
        if (xr.value("count", 0) != 0) {
            g_fireWhy = "code branches into the fire function's prologue";
            LOG_W("features: real-bullet aim unavailable: %s", g_fireWhy.c_str());
            return;
        }
    }
    char err[512] = {};
    int32_t slot = h->HookPreCall(target, addr::weapon_fire.bytes.data(), kFirePrologue, "weapon fire", err, sizeof err);
    if (slot < 0 || !h->HookSetHandler(slot, OnFire, nullptr)) {
        g_fireWhy = std::string("hook refused: ") + err;
        LOG_W("features: real-bullet aim unavailable: %s", g_fireWhy.c_str());
        return;
    }
    g_fireSlot = slot;
    g_fireWhy.clear();
    LOG_I("features: weapon fire hooked at %s (slot %d%s)", probe::Describe(target).c_str(), slot,
          rehook ? ", re-attached" : "");
}

// Silent aim: picks the target nearest the crosshair every frame. With the fire hook the player's own bullet is sent
// there (OnFire); without it, one more bullet is fired by the game for the player from just before the target.
static double g_nextSilent = 0;

// No recoil: while the player fires (and 0.4 s after), the gameplay camera's shakes get amplitude 0.
static double g_lastShotAt = -10;

void RecoilStep(Handle me) {
    if (!g_noRecoil.load(std::memory_order_relaxed))
        return;
    double now = core::Host()->Now();
    if (CallInt(N_IS_PED_SHOOTING, Args().h(me)) & 0xFF)
        g_lastShotAt = now;
    if (now - g_lastShotAt > 0.4)
        return;
    uint64_t cam = 0;
    if (Rd(addr::camera_gameplay.at, cam) && cam)
        Call(N_CAM_SHAKE_AMPLITUDE, Args().f(0.0f));
}

void SilentAimStep(Handle me) {
    if (g_skelCheck) {
        alignas(16) Handle ref = me;
        g_playerEnt.store(g_pedEntityFn(&ref), std::memory_order_relaxed);
    }
    if (!g_silentAim.load(std::memory_order_relaxed)) {
        g_aimLive.store(false, std::memory_order_relaxed);
        return;
    }
    double now = core::Host()->Now();
    float aspect = g_aspect.load(std::memory_order_relaxed), fov = g_saFov.load(std::memory_order_relaxed);
    bool hostileOnly = g_saHostileOnly.load(), skipDowned = g_saIgnoreDowned.load();
    // Candidates inside the circle: someone fighting you before threats before anyone else; among equals, nearest
    // the crosshair, distance counted too (20:54: it picked peds 80-110 m away over close enemies). The last target
    // gets a bonus so a burst stays on one ped instead of flicking between two.
    static Handle lastTarget{};
    struct Cand {
        const Tracked* t;
        float score;
    };
    Cand cands[48];
    int nc = 0;
    for (const Tracked& t : g_tracked) {
        if (nc == 48 || !t.onScreen || (hostileOnly && !t.hostile && !t.threat) || (skipDowned && t.downed))
            continue;
        float d = std::hypot((t.hx - 0.5f) * aspect, t.hy - 0.5f);
        if (d > fov)
            continue;
        float score = d + t.dist * 0.002f + (t.hostile ? 0.0f : t.threat ? 5.0f : 10.0f) -
                      (t.h == lastTarget ? 0.06f : 0.0f);
        cands[nc++] = {&t, score};
    }
    std::sort(cands, cands + nc, [](const Cand& a, const Cand& b) { return a.score < b.score; });
    const Tracked* best = nullptr;
    V3 bone, cam;
    int b = 0, order[8], n = 0;
    for (int k : kAimOrder)
        if (g_saBones[k].load(std::memory_order_relaxed))
            order[n++] = k;
    if (n == 0)
        order[n++] = 0;  // nothing ticked: the head
    uint64_t c[16] = {};
    bool have = nc > 0 && Call(N_CAM_COORD, Args(), c);
    bool blocked = false;
    if (have) {
        cam = V3{std::bit_cast<float>(uint32_t(c[0])), std::bit_cast<float>(uint32_t(c[0] >> 32)),
                 std::bit_cast<float>(uint32_t(c[1]))};
        // Nothing else between the camera and the point? (hitting the target itself counts as clear)
        auto clear = [&](const V3& pt, const Handle& target) {
            int id = CallInt(N_LOS_PROBE, Args().v3(cam.x, cam.y, cam.z).v3(pt.x, pt.y, pt.z).i(-1).h(me).i(7));
            alignas(16) uint64_t hit[2] = {}, end[2] = {}, normal[2] = {}, e[2] = {};
            uint32_t st = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(id).p(hit).p(end).p(normal).p(e).b(false)));
            return !(st == 2 && (hit[0] & 0xFF) && !(Handle{e[0], e[1]} == target));
        };
        // The best few candidates in turn: the first with a visible ticked bone wins (bones in menu order). If no
        // one can be seen: the best candidate's first bone through cover (Through Walls), else no target.
        double t0 = core::Host()->Now();
        int probes = 0;
        bool found = false;
        for (int ci = 0; ci < std::min(nc, 4) && !found && probes < 24; ci++) {
            const Tracked* t = cands[ci].t;
            for (int i = 0; i < n && !found && probes < 24; i++) {
                V3 pts[2];
                int m = AimPoints(t->h, order[i], cam, pts);
                for (int j = 0; j < m && !found && probes < 24; j++) {
                    probes++;
                    if (clear(pts[j], t->h))
                        bone = pts[j], b = order[i], best = t, found = true;
                }
            }
        }
        static double nextCost = 0;
        double ms = (core::Host()->Now() - t0) * 1000.0;
        if (core::Host()->Now() >= nextCost && probes > 1) {
            nextCost = core::Host()->Now() + 30.0;
            LOG_I("features: silent aim: %d candidates, %d sight checks, %.2f ms, %s", nc, probes, ms,
                  found ? kAimTargetNames[b] : "none visible");
        }
        if (!found && g_saWalls.load()) {
            for (int i = 0; i < n && !found; i++) {
                V3 pts[2];
                if (AimPoints(cands[0].t->h, order[i], cam, pts))
                    bone = pts[0], b = order[i], best = cands[0].t, blocked = found = true;
            }
        }
        have = found;
    }
    lastTarget = have ? best->h : Handle{};
    V3 wallStart{};
    bool haveWallStart = false;
    static float lastCoverDist = -1;  // TEMP through-walls sample
    if (have && blocked) {
        // Where the cover ends on the target's side: a probe from the bone back toward the camera that ignores the
        // target; the bullet starts 8 cm past that hit, toward the bone (a fixed 0.8 m before the bone was still in
        // the cover for peds crouched against it: owner 2026-12-14 "through walls doesnt really work").
        int id = CallInt(N_LOS_PROBE, Args().v3(bone.x, bone.y, bone.z).v3(cam.x, cam.y, cam.z).i(-1).h(best->h).i(7));
        alignas(16) uint64_t hit[2] = {}, end[2] = {}, normal[2] = {}, e[2] = {};
        uint32_t st = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(id).p(hit).p(end).p(normal).p(e).b(false)));
        V3 hp{std::bit_cast<float>(uint32_t(end[0])), std::bit_cast<float>(uint32_t(end[0] >> 32)),
              std::bit_cast<float>(uint32_t(end[1]))};
        float l = Dist(bone, cam);
        if (st == 2 && (hit[0] & 0xFF) && std::isfinite(hp.x + hp.y + hp.z) && l > 0.1f && Dist(hp, bone) < l) {
            V3 dir{(bone.x - cam.x) / l, (bone.y - cam.y) / l, (bone.z - cam.z) / l};
            float back = std::max(Dist(hp, bone) - 0.08f, 0.05f);  // distance before the bone
            wallStart = V3{bone.x - dir.x * back, bone.y - dir.y * back, bone.z - dir.z * back};
            haveWallStart = true;
        }
        lastCoverDist = haveWallStart ? Dist(hp, bone) : -1;
        // The reverse probe goes through cars the target crouches behind (17:29: every remaining miss was a vehicle
        // 0.2-2.1 m before the bone). So walk the bullet's own path: anything but the target in the way moves the
        // start 8 cm past that hit, up to 3 times.
        if (l > 0.1f) {
            V3 dir{(bone.x - cam.x) / l, (bone.y - cam.y) / l, (bone.z - cam.z) / l};
            V3 from = haveWallStart ? wallStart : V3{bone.x - dir.x * 0.3f, bone.y - dir.y * 0.3f, bone.z - dir.z * 0.3f};
            for (int step = 0; step < 3; step++) {
                int pid = CallInt(N_LOS_PROBE, Args().v3(from.x, from.y, from.z).v3(bone.x, bone.y, bone.z).i(-1).h(me).i(7));
                alignas(16) uint64_t ph[2] = {}, pe[2] = {}, pn[2] = {}, pent[2] = {};
                uint32_t pst = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(pid).p(ph).p(pe).p(pn).p(pent).b(false)));
                if (!(pst == 2 && (ph[0] & 0xFF)) || Handle{pent[0], pent[1]} == best->h)
                    break;  // clear up to the target
                V3 at{std::bit_cast<float>(uint32_t(pe[0])), std::bit_cast<float>(uint32_t(pe[0] >> 32)),
                      std::bit_cast<float>(uint32_t(pe[1]))};
                float before = Dist(at, bone) - 0.08f;
                if (!std::isfinite(before) || before < 0.06f)
                    break;  // the cover touches the bone: leave it
                from = V3{bone.x - dir.x * before, bone.y - dir.y * before, bone.z - dir.z * before};
            }
            wallStart = from, haveWallStart = true;
        }
        static double nextWallLog = 0;
        if (now >= nextWallLog) {
            nextWallLog = now + 10.0;
            LOG_I("features: silent aim: cover probe %s, cover ends %.2f m before the %s",
                  haveWallStart ? "hit" : "missed", haveWallStart ? double(Dist(hp, bone)) : -1.0, kAimTargetNames[b]);
        }
    }
    if (have) {  // the end point: 1 m past the bone along the camera's line to it; the wall start 0.8 m before
        float l = Dist(bone, cam);
        float k = l > 0.1f ? 1.0f / l : 0.0f;
        g_aimX.store(bone.x + (bone.x - cam.x) * k), g_aimY.store(bone.y + (bone.y - cam.y) * k),
            g_aimZ.store(bone.z + (bone.z - cam.z) * k);
        if (haveWallStart)
            g_aimSX.store(wallStart.x), g_aimSY.store(wallStart.y), g_aimSZ.store(wallStart.z);
        else
            g_aimSX.store(bone.x - (bone.x - cam.x) * k * 0.8f), g_aimSY.store(bone.y - (bone.y - cam.y) * k * 0.8f),
                g_aimSZ.store(bone.z - (bone.z - cam.z) * k * 0.8f);
    }
    g_aimBlocked.store(have && blocked, std::memory_order_relaxed);
    g_aimLive.store(have, std::memory_order_relaxed);

    static Handle wallTarget{};
    static int wallHealth = 0, wallShots = 0, wallBone = 0, wallPath[4] = {};  // path: none, target, other ped/car, world
    static std::string wallOther;
    static float wallCover = -1, wallDist = 0;
    static double wallCheckAt = 0, nextWallCheck = 0;
    if (wallCheckAt > 0 && now >= wallCheckAt) {
        int hNow = Exists(wallTarget) ? int(CallInt(N_GET_ENTITY_HEALTH, Args().h(wallTarget))) : -1;
        LOG_I("features: silent aim: behind-cover target health %d -> %d (%.0f m, %s, cover ends %.2f m before it, "
              "%d extra bullets; their paths hit: target %d, other entity %d, world %d, nothing %d)", wallHealth, hNow,
              double(wallDist), kAimTargetNames[wallBone], double(wallCover), wallShots, wallPath[1], wallPath[2],
              wallPath[3], wallPath[0]);
        if (!wallOther.empty())
            LOG_I("features: silent aim: the other entities:%s", wallOther.c_str());
        wallCheckAt = 0;
    }
    if (now < g_nextSilent || !(CallInt(N_IS_PED_SHOOTING, Args().h(me)) & 0xFF))
        return;
    g_nextSilent = now + 0.05;
    static double nextCallers = 0;
    if (now >= nextCallers) {  // which fire callers move while the player shoots
        nextCallers = now + 3.0;
        std::string t;
        for (FireCaller& c : g_fireCallers)
            if (uint64_t ret = c.ret.load())
                t += " " + probe::Describe(uintptr_t(ret)) + "=" + std::to_string(c.count.load());
        LOG_I("features: fire callers with the player:%s", t.c_str());
    }
    if (!have) {
        static double nextWhy = 0;
        if (now >= nextWhy) {  // why nothing was hit, at most every 2 s while firing
            nextWhy = now + 2.0;
            int on = 0, hostile = 0, downed = 0;
            for (const Tracked& t : g_tracked)
                on += t.onScreen, hostile += t.onScreen && t.hostile, downed += t.onScreen && t.downed;
            LOG_I("features: silent aim: shot, no target: %zu peds near, %d on screen (%d hostile, %d downed), "
                  "hostile only %d, fov %.2f", g_tracked.size(), on, hostile, downed, int(hostileOnly), double(fov));
        }
        return;
    }
    // Did shots behind cover do anything? The target's health when shot and 0.6 s later, at most every 4 s.
    if (blocked && wallCheckAt == 0 && now >= nextWallCheck) {
        wallTarget = best->h;
        wallHealth = int(CallInt(N_GET_ENTITY_HEALTH, Args().h(wallTarget)));
        wallShots = 0, wallBone = b, wallCover = lastCoverDist, wallDist = best->dist;
        std::fill(std::begin(wallPath), std::end(wallPath), 0);
        wallOther.clear();
        wallCheckAt = now + 0.6, nextWallCheck = now + 4.0;
    }
    static double nextShotLog = 0;
    bool hookMode = g_fireSlot >= 0 && g_realBullet.load();
    if (now >= nextShotLog) {
        nextShotLog = now + 5.0;
        LOG_I("features: silent aim: shot at a %sped %.1f m away (%s%s), %s (player shots seen %d, moved %d)",
              best->hostile ? "hostile " : "", double(best->dist), kAimTargetNames[b], blocked ? ", behind cover" : "",
              hookMode ? "real bullet" : "extra bullet", g_fireSeen.load(), g_fireMoved.load());
    }
    if (hookMode && blocked && true) {
        // Behind cover the gun's own bullet did no damage even with its start moved (17:12: health 150 -> 150):
        // an extra bullet from just past the cover, at most every 0.15 s.
        static double nextExtra = 0;
        uint32_t weapon = CurrentWeapon(me);
        float len = Dist(bone, cam);
        if (now >= nextExtra && weapon && weapon != 0x5595784F && len > 0.5f) {
            nextExtra = now + 0.15;
            V3 dir{(bone.x - cam.x) / len, (bone.y - cam.y) / len, (bone.z - cam.z) / len};
            V3 from = haveWallStart ? wallStart : V3{bone.x - dir.x * 0.3f, bone.y - dir.y * 0.3f, bone.z - dir.z * 0.3f};
            V3 to{bone.x + dir.x * 0.4f, bone.y + dir.y * 0.4f, bone.z + dir.z * 0.4f};
            if (wallCheckAt > 0 && best->h == wallTarget) {
                wallShots++;
                int id = CallInt(N_LOS_PROBE, Args().v3(from.x, from.y, from.z).v3(to.x, to.y, to.z).i(-1).h(me).i(7));
                alignas(16) uint64_t hit[2] = {}, hp[2] = {}, nm[2] = {}, e[2] = {};
                uint32_t st = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(id).p(hit).p(hp).p(nm).p(e).b(false)));
                Handle he{e[0], e[1]};
                int kind = !(st == 2 && (hit[0] & 0xFF)) ? 0 : he == best->h ? 1 : he ? 2 : 3;
                wallPath[kind]++;
                if (kind == 2 && wallOther.size() < 300) {
                    V3 at{std::bit_cast<float>(uint32_t(hp[0])), std::bit_cast<float>(uint32_t(hp[0] >> 32)),
                          std::bit_cast<float>(uint32_t(hp[1]))};
                    char buf[160];
                    snprintf(buf, sizeof buf, " [type %d, model 0x%08X, hit %.2f m from the start, %.2f m before the bone]",
                             int(CallInt(N_ENTITY_TYPE, Args().h(he))), uint32_t(EntityModel(he)), double(Dist(at, from)),
                             double(Dist(at, bone)));
                    wallOther += buf;
                }
            }
            g_ownShotThread.store(GetCurrentThreadId());
            Call(N_SHOOT_BULLET, Args().v3(from.x, from.y, from.z).v3(to.x, to.y, to.z).i(g_saDamage.load()).b(true)
                                     .i(int32_t(weapon)).h(me).b(true).f(-1.0f).b(true));
            g_ownShotThread.store(0);
        }
    }
    if (hookMode)
        return;  // OnFire moves the gun's own bullet
    uint32_t weapon = CurrentWeapon(me);
    if (!weapon || weapon == 0x5595784F /*unarmed*/)
        return;
    float len = Dist(bone, cam);
    if (!(len > 0.5f))
        return;
    V3 dir{(bone.x - cam.x) / len, (bone.y - cam.y) / len, (bone.z - cam.z) / len};
    V3 from{bone.x - dir.x * 0.6f, bone.y - dir.y * 0.6f, bone.z - dir.z * 0.6f};
    V3 to{bone.x + dir.x * 0.4f, bone.y + dir.y * 0.4f, bone.z + dir.z * 0.4f};
    Call(N_SHOOT_BULLET, Args().v3(from.x, from.y, from.z).v3(to.x, to.y, to.z).i(g_saDamage.load()).b(true)
                             .i(int32_t(weapon)).h(me).b(true).f(-1.0f).b(true));
}

}  // namespace features
