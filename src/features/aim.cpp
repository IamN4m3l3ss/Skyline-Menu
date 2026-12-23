#include "features/aim.h"

#include "core/core.h"
#include "game/addresses.h"
#include "features/esp.h"
#include "features/weapons.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/peds.h"
#include "game/mem.h"
#include "game/title.h"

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
static std::atomic<uint64_t> g_playerEnt{0};    // the player's entity (script thread, each frame)
static std::atomic<bool> g_aimLive{false};      // a target is chosen right now
static std::atomic<float> g_aimX{0}, g_aimY{0}, g_aimZ{0};
static std::atomic<bool> g_aimBlocked{false};  // something between the camera and the target: the start moves too
static std::atomic<float> g_aimSX{0}, g_aimSY{0}, g_aimSZ{0};
static std::atomic<uint32_t> g_ownShotThread{0};  // set while the script thread fires our own extra bullet

void ExtraBullet(const V3& from, const V3& to, uint32_t weapon, Handle owner) {
    g_ownShotThread.store(core::ThreadId());
    Call(N_SHOOT_BULLET, Args().v3(from.x, from.y, from.z).v3(to.x, to.y, to.z).i(g_saDamage.load()).b(true)
                             .i(int32_t(weapon)).h(owner).b(true).f(-1.0f).b(true));
    g_ownShotThread.store(0);
}

#if SKYLINE_DEV
// Test logging: what the player's shots look like, who calls the fire routine, what bullets through cover do.
static std::atomic<int> g_fireSeen{0}, g_fireMoved{0};
struct FireCaller { std::atomic<uint64_t> ret{0}; std::atomic<int> count{0}; };
static FireCaller g_fireCallers[16];

static void NoteCaller(const host::Regs* r, uint64_t params) {
    g_fireSeen.fetch_add(1, std::memory_order_relaxed);
    uint64_t ret = 0;
    Rd(r->rsp, ret);  // the call's return address
    for (FireCaller& c : g_fireCallers) {
        uint64_t cur = c.ret.load();
        if (cur == ret) {
            c.count.fetch_add(1);
            return;
        }
        if (cur == 0 && c.ret.compare_exchange_strong(cur, ret)) {
            c.count.fetch_add(1);
            uint8_t dump[0x80] = {};
            mem::Read(uintptr_t(params), dump, sizeof dump);
            LOG_I("features: fire caller %s (weapon %p): params %s", mem::Describe(uintptr_t(ret)).c_str(),
                  reinterpret_cast<void*>(r->rcx), mem::HexBytes(dump, sizeof dump).c_str());
            return;
        }
    }
}

static void NoteShot(uint64_t params, uint64_t p70, uint64_t p78, uint32_t flags, bool moved, bool live) {
    static std::atomic<int> logged{0};
    if (moved)
        g_fireMoved.fetch_add(1, std::memory_order_relaxed);
    if (logged.fetch_add(1, std::memory_order_relaxed) >= 6)  // the first calls of a session
        return;
    uint64_t p68 = 0;
    Rd(params + 0x68, p68);
    float m[4] = {}, st[4] = {}, en[4] = {};
    if (p68)
        mem::Read(uintptr_t(p68 + 0x30), m, sizeof m);
    if (p70)
        mem::Read(uintptr_t(p70), st, sizeof st);
    if (p78)
        mem::Read(uintptr_t(p78), en, sizeof en);
    LOG_I("features: player shot: +68 %p (pos %.1f %.1f %.1f) +70 %p (%.1f %.1f %.1f) +78 %p (%.1f %.1f %.1f) "
          "flags 0x%X%s",
          reinterpret_cast<void*>(p68), double(m[0]), double(m[1]), double(m[2]), reinterpret_cast<void*>(p70),
          double(st[0]), double(st[1]), double(st[2]), reinterpret_cast<void*>(p78), double(en[0]),
          double(en[1]), double(en[2]), flags,
          moved ? " -> end now the target" : live ? " (target, NOT moved)" : "");
}

// Did shots behind cover do anything? The target's health when shot and 0.6 s later, at most every 4 s.
static struct WallCheck {
    Handle target;
    int health = 0, shots = 0, bone = 0, path[4] = {};  // path: none, target, other ped/car, world
    std::string other;
    float cover = -1, dist = 0;
    double checkAt = 0, next = 0;

    void Begin(double now, const Tracked& t, int boneIdx, float coverDist) {
        if (checkAt != 0 || now < next)
            return;
        target = t.h, health = int(CallInt(N_GET_ENTITY_HEALTH, Args().h(t.h)));
        shots = 0, bone = boneIdx, cover = coverDist, dist = t.dist;
        std::fill(std::begin(path), std::end(path), 0);
        other.clear();
        checkAt = now + 0.6, next = now + 4.0;
    }
    void Bullet(Handle me, const Handle& at, const V3& from, const V3& to, const V3& bonePos) {
        if (checkAt <= 0 || !(at == target))
            return;
        shots++;
        int id = CallInt(N_LOS_PROBE, Args().v3(from.x, from.y, from.z).v3(to.x, to.y, to.z).i(-1).h(me).i(7));
        alignas(16) uint64_t hit[2] = {}, hp[2] = {}, nm[2] = {}, e[2] = {};
        uint32_t st = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(id).p(hit).p(hp).p(nm).p(e).b(false)));
        Handle he{e[0], e[1]};
        int kind = !(st == 2 && (hit[0] & 0xFF)) ? 0 : he == at ? 1 : he ? 2 : 3;
        path[kind]++;
        if (kind == 2 && other.size() < 300) {
            V3 p{std::bit_cast<float>(uint32_t(hp[0])), std::bit_cast<float>(uint32_t(hp[0] >> 32)),
                 std::bit_cast<float>(uint32_t(hp[1]))};
            char buf[160];
            snprintf(buf, sizeof buf, " [type %d, model 0x%08X, hit %.2f m from the start, %.2f m before the bone]",
                     int(CallInt(N_ENTITY_TYPE, Args().h(he))), uint32_t(EntityModel(he)), double(Dist(p, from)), double(Dist(p, bonePos)));
            other += buf;
        }
    }
    void Step(double now) {
        if (checkAt <= 0 || now < checkAt)
            return;
        checkAt = 0;
        LOG_I("features: silent aim: behind-cover target health %d -> %d (%.0f m, %s, cover ends %.2f m before it, "
              "%d extra bullets; their paths hit: target %d, other entity %d, world %d, nothing %d)", health,
              Exists(target) ? int(CallInt(N_GET_ENTITY_HEALTH, Args().h(target))) : -1, double(dist), kAimTargetNames[bone],
              double(cover), shots, path[1], path[2], path[3], path[0]);
        if (!other.empty())
            LOG_I("features: silent aim: the other entities:%s", other.c_str());
    }
} g_wall;
#endif

static void OnFire(void*, host::Regs* r) {
    if (g_ownShotThread.load(std::memory_order_relaxed) == core::ThreadId())
        return;  // our own SHOOT_SINGLE_BULLET: its coordinates are already right
    uint64_t params = r->rdx, owner = 0, me = g_playerEnt.load(std::memory_order_relaxed);
    if (!me || !params || !Rd(params + 0x50, owner) || owner != me)
        return;
#if SKYLINE_DEV
    NoteCaller(r, params);
#endif
    // title+0xE0A370 (the fire setup) takes the start from [params+0x70] if set (else the matrix at +0x68, else the
    // weapon) and the end point from [params+0x78] if set (else from the weapon). The player's shots leave +0x00 /
    // +0x10 zero (seen 20:36); the end pointer is replaced by one to this thread's copy of the target point.
    uint64_t p70 = 0, p78 = 0;
    Rd(params + 0x70, p70), Rd(params + 0x78, p78);
    bool live = g_aimLive.load(std::memory_order_relaxed) && g_silentAim.load(std::memory_order_relaxed);
    bool moved = false;
    // SHOOT_SINGLE_BULLET's "perfect accuracy" argument is bit 0x2 of the flags dword at +0xD8 (title+0x3EB3E50);
    // the fire setup copies +0xC0..+0x10C as is. Set for the player's shots: no spread.
    uint32_t flags = 0;
    bool haveFlags = Rd(params + 0xD8, flags);
    if (haveFlags && (g_noSpread.load(std::memory_order_relaxed) || live) && !(flags & 2))
        Wr(params + 0xD8, flags | 2u);
    if (live) {
        // no thread_local (its exit hooks would point into an unloaded core): a slot per thread id, in the core
        alignas(16) static float ends[64][4];
        float* end = ends[(core::ThreadId() >> 2) % 64];
        float w = 0;
        if (p78)
            Rd(p78 + 12, w);
        end[0] = g_aimX.load(), end[1] = g_aimY.load(), end[2] = g_aimZ.load(), end[3] = w;
        if (std::isfinite(end[0] + end[1] + end[2])) {
            uint64_t ptr = reinterpret_cast<uint64_t>(&end[0]);
            moved = Wr(params + 0x78, ptr);
            // Through Walls with cover in the way: the bullet starts right in front of the target instead
            if (moved && p70 && g_aimBlocked.load(std::memory_order_relaxed) && g_saWalls.load(std::memory_order_relaxed)) {
                alignas(16) static float starts[64][4];
                float* st = starts[(core::ThreadId() >> 2) % 64];
                float sw = 0;
                Rd(p70 + 12, sw);
                st[0] = g_aimSX.load(), st[1] = g_aimSY.load(), st[2] = g_aimSZ.load(), st[3] = sw;
                if (std::isfinite(st[0] + st[1] + st[2]))
                    Wr(params + 0x70, reinterpret_cast<uint64_t>(st));
            }
        }
    }
#if SKYLINE_DEV
    NoteShot(params, p70, p78, flags, moved, live);
#endif
}

// Nothing may branch into the bytes the hook replaces: checked offline by the address tool (not in this repository).
void InstallFireHook() {
    std::string err;
    g_fireSlot = core::Hook(addr::weapon_fire, "weapon fire", OnFire, nullptr, err);
    if (g_fireSlot < 0) {
        g_fireWhy = err;
        LOG_W("features: real-bullet aim unavailable: %s", g_fireWhy.c_str());
        return;
    }
    g_fireWhy.clear();
    LOG_I("features: weapon fire hooked at %s (slot %d)", mem::Describe(addr::weapon_fire.at).c_str(), g_fireSlot);
}

// Silent aim: picks the target nearest the crosshair every frame. With the fire hook the player's own bullet is sent
// there (OnFire); without it, one more bullet is fired by the game for the player from just before the target.
static double g_nextSilent = 0;

// No recoil: while the player fires (and 0.4 s after), the gameplay camera's shakes get amplitude 0.
static double g_lastShotAt = -10;

void RecoilStep(Handle me) {
    if (!g_noRecoil.load(std::memory_order_relaxed))
        return;
    double now = core::Now();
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
    double now = core::Now();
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
    [[maybe_unused]] int b = 0;  // the chosen bone, for the logs
    int order[8], n = 0;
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
        [[maybe_unused]] const double t0 = core::Now();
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
#if SKYLINE_DEV
        static double nextCost = 0;
        double ms = (core::Now() - t0) * 1000.0;
        if (core::Now() >= nextCost && probes > 1) {
            nextCost = core::Now() + 30.0;
            LOG_I("features: silent aim: %d candidates, %d sight checks, %.2f ms, %s", nc, probes, ms,
                  found ? kAimTargetNames[b] : "none visible");
        }
#endif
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
    [[maybe_unused]] float coverDist = -1;  // where the cover ends before the bone (dev log)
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
        coverDist = haveWallStart ? Dist(hp, bone) : -1;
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
#if SKYLINE_DEV
        static double nextWallLog = 0;
        if (now >= nextWallLog) {
            nextWallLog = now + 10.0;
            LOG_I("features: silent aim: cover probe %s, cover ends %.2f m before the %s", coverDist >= 0 ? "hit" : "missed",
                  double(coverDist), kAimTargetNames[b]);
        }
#endif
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

#if SKYLINE_DEV
    g_wall.Step(now);
#endif
    if (now < g_nextSilent || !(CallInt(N_IS_PED_SHOOTING, Args().h(me)) & 0xFF))
        return;
    g_nextSilent = now + 0.05;
#if SKYLINE_DEV
    static double nextCallers = 0;
    if (now >= nextCallers) {  // which fire callers move while the player shoots
        nextCallers = now + 3.0;
        std::string t;
        for (FireCaller& c : g_fireCallers)
            if (uint64_t ret = c.ret.load())
                t += " " + mem::Describe(uintptr_t(ret)) + "=" + std::to_string(c.count.load());
        LOG_I("features: fire callers with the player:%s", t.c_str());
    }
#endif
    if (!have) {
#if SKYLINE_DEV
        static double nextWhy = 0;
        if (now >= nextWhy) {  // why nothing was hit, at most every 2 s while firing
            nextWhy = now + 2.0;
            int on = 0, hostile = 0, downed = 0;
            for (const Tracked& t : g_tracked)
                on += t.onScreen, hostile += t.onScreen && t.hostile, downed += t.onScreen && t.downed;
            LOG_I("features: silent aim: shot, no target: %zu peds near, %d on screen (%d hostile, %d downed), "
                  "hostile only %d, fov %.2f", g_tracked.size(), on, hostile, downed, int(hostileOnly), double(fov));
        }
#endif
        return;
    }
    const bool hookMode = g_fireSlot >= 0;
#if SKYLINE_DEV
    if (blocked)
        g_wall.Begin(now, *best, b, coverDist);
    static double nextShotLog = 0;
    if (now >= nextShotLog) {
        nextShotLog = now + 5.0;
        LOG_I("features: silent aim: shot at a %sped %.1f m away (%s%s), %s (player shots seen %d, moved %d)",
              best->hostile ? "hostile " : "", double(best->dist), kAimTargetNames[b], blocked ? ", behind cover" : "",
              hookMode ? "real bullet" : "extra bullet", g_fireSeen.load(), g_fireMoved.load());
    }
#endif
    if (hookMode && blocked) {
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
#if SKYLINE_DEV
            g_wall.Bullet(me, best->h, from, to, bone);
#endif
            ExtraBullet(from, to, weapon, me);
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
