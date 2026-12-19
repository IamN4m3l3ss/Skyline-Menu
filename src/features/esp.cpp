#include "features/esp.h"

#include "core/core.h"
#include "features/aim.h"
#include "features/chams.h"
#include "game/calls.h"
#include "game/camera.h"
#include "game/native_list.h"
#include "game/peds.h"
#include "render/gpu.h"

#include <windows.h>

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace features {

using json = nlohmann::json;

static_assert(std::size(kDowningSpots) + std::size(kDeadlySpots) == kSpotsPerPerson);

static double g_nextScan = 0;
static size_t g_scanCursor = 0;

struct EspBox {
    float hx, hy, fx, fy, dist;
    bool hostile, threat, downed, alerted, suspicious, animal;
    bool skel = false;
    uint32_t ok = 0;  // which points are on screen
    float ppm = 0;    // screen heights per metre at the ped (from its own bones)
    float px[kEspPoints], py[kEspPoints];
    V3 top, feet, w[kEspPoints];  // world: placed again with the shown frame's camera
    uint32_t have = 0;            // which points are known
    Handle who{};
};

static V3 g_espCam{};  // guarded: where the camera was (only to find the camera frames' origin)
static std::mutex g_espMutex;
static std::vector<EspBox> g_espBoxes;  // guarded
static double g_espStamp = 0;

// The same for the last frames, by camera frame: the picture on screen is a few frames old, and people move.
struct EspFrame {
    uint64_t seq = 0;
    V3 cam{};
    std::vector<EspBox> boxes;
};

static std::shared_ptr<const EspFrame> g_espFrames[8];  // guarded
static size_t g_espFrameAt = 0;

// 4 times a second: who is around (the player's nearby list, spread through a few of the found peds' own lists),
// who is fighting the player (held 4 s: IS_PED_IN_COMBAT flickers, Kerosene's observation) and who is down.
static void EspScan(Handle me, const V3& at, double now) {
    float range = float(g_espRange.load(std::memory_order_relaxed));
    std::vector<Handle> found;
    NearbyOf(me, found, 96);
    for (int k = 0; k < 3 && !g_tracked.empty(); ++k)
        NearbyOf(g_tracked[g_scanCursor++ % g_tracked.size()].h, found, 96);
    for (const Tracked& t : g_tracked)
        if (std::find(found.begin(), found.end(), t.h) == found.end())
            found.push_back(t.h);
    uint32_t myGroup = uint32_t(CallInt(N_REL_GROUP, Args().h(me)));
    if (myGroup && (myGroup != g_rel.player || now - g_rel.at > 2.0))
        RelRefresh(myGroup, now);
    std::vector<Tracked> next;
    static std::vector<Tracked> harmless, harmlessWas;  // asked already: not again every scan
    harmlessWas.swap(harmless);
    harmless.clear();
    for (const Handle& h : found) {
        if (h == me || !PedAlive(h) || (CallInt(N_IS_PED_PLAYER, Args().h(h)) & 0xFF) || IsProtagonist(h))
            continue;
        V3 p;
        if (!CallV3(N_GET_ENTITY_COORDS, Args().h(h).b(true), p) || Dist(p, at) > range)
            continue;
        Tracked t;
        for (const Tracked& o : g_tracked)
            if (o.h == h)
                t = o;
        if (t.animal < 0)
            for (const Tracked& o : harmlessWas)
                if (o.h == h)
                    t = o;
        t.h = h;
        // GET_RELATIONSHIP_BETWEEN_PEDS read 0 for every ped in a fight (20:54): combat is the only signal
        if (CallInt(N_IN_COMBAT, Args().h(h).h(me)) & 0xFF)
            t.lastHostile = now;
        t.hostile = now - t.lastHostile < 4.0;
        // Animals: only dangerous ones, or any that attacks you (owner); birds, cats and so on are left out, for
        // Silent Aim too.
        if (t.animal < 0) {
            t.animal = 0;
            if (CallInt(N_IS_ANIMAL, Args().h(h)) & 0xFF) {
                bool pred = CallInt(N_IS_PREDATOR, Args().h(h)) & 0xFF, dang = CallInt(N_IS_DANGEROUS, Args().h(h)) & 0xFF;
                t.animal = pred || dang ? 2 : 1;
                static std::vector<uint32_t> seen;
                uint32_t g = uint32_t(CallInt(N_REL_GROUP, Args().h(h)));
                uint32_t k = g * 4 + pred * 2 + dang;
                if (seen.size() < 64 && std::find(seen.begin(), seen.end(), k) == seen.end()) {
                    seen.push_back(k);
                    LOG_I("features: animal, group 0x%08X, %.0f m: predator %d, dangerous %d", g, double(Dist(p, at)),
                          int(pred), int(dang));
                }
            }
        }
        if (t.animal == 1 && !t.hostile) {
            t.dist = Dist(p, at);
            harmless.push_back(t);
            continue;
        }
        // Threat: fighting you, carrying a gun or explosives, alerted, or suspicious of you (owner: stealth at drug
        // spots should show the guards, not passers-by).
        t.group = uint32_t(CallInt(N_REL_GROUP, Args().h(h)));
        int stance = StanceToPlayer(t.group);  // 4 dislike, 5 hate: gangs, dealers
        bool armed = CallInt(N_IS_ARMED, Args().h(h).i(6)) & 0xFF;  // 2 explosives | 4 guns
        // in combat with anyone (an empty target: title+0x208DB90 -> title+0x50A0E20 with no target)
        bool fighting = CallInt(N_IN_COMBAT, Args().h(h).h({})) & 0xFF;
        t.alerted = CallInt(N_ALERTED, Args().h(h)) & 0xFF;
        float susp = CallFloat(N_SUSPICION, Args().h(h));
        t.suspicious = std::isfinite(susp) && susp > 0.01f;
        t.threat = t.hostile || fighting || stance >= 4 || armed || t.alerted || t.suspicious;
        {
            static std::vector<uint32_t> seen;  // which relationship groups are around, once each
            if (seen.size() < 64 && std::find(seen.begin(), seen.end(), t.group) == seen.end()) {
                seen.push_back(t.group);
                LOG_I("features: relationship group 0x%08X, stance to you %d (ped %.0f m: armed %d, alerted %d, "
                      "suspicion %.2f, fighting %d)", t.group, stance, double(Dist(p, at)), int(armed), int(t.alerted),
                      double(susp), int(t.hostile));
            }
        }
        int incap = CallInt(N_INCAPACITATED, Args().h(h).b(false).b(false)) & 0xFF;
        int motion = CallInt(N_DOWNED_MOTION, Args().h(h)) & 0xFF;
        int hs = CallInt(N_HEALTH_STATE, Args().h(h)) & 0xFF;
        // Downed = won't get up again: _GET_PED_HEALTH_STATE (byte per entity, title+0x7C331D8) 3 or 4. Measured
        // 2026-12-14 (head height above the feet as ground truth, ~65 peds): every ped that stayed down 12 s+
        // reached 3/4 (health 1-36); every ped that got up again only had 0/1, one of them WITH downed motion and
        // the incapacitated task (stumble), so those two signals are not used.
        t.downed = hs == 3 || hs == 4;
        if (t.dist < 40 && (hs != t.healthState || motion != t.motion || incap != t.incap)) {
            static int budget = 0;
            static double budgetAt = 0;
            if (now - budgetAt > 60)
                budgetAt = now, budget = 0;
            if (budget++ < 30 && t.healthState >= 0)  // which signal moves when a ped goes down (owner's report)
                LOG_I("features: ped %.0f m%s: health state %d -> %d, downed motion %d -> %d, incapacitated %d -> %d",
                      double(t.dist), t.hostile ? " (hostile)" : "", t.healthState, hs, t.motion, motion, t.incap, incap);
            t.healthState = hs, t.motion = motion, t.incap = incap;
        }
        t.dist = Dist(p, at);
        next.push_back(t);
    }
    std::sort(next.begin(), next.end(), [](const Tracked& a, const Tracked& b) { return a.dist < b.dist; });
    if (next.size() > 40)
        next.resize(40);
    g_tracked = std::move(next);
    GlowUpdate();
}

void EspStep(Handle me) {
    bool esp = g_esp.load(std::memory_order_relaxed) || g_espAnimals.load(std::memory_order_relaxed), aim = g_silentAim.load(std::memory_order_relaxed);
    if (!esp && !aim) {
        if (g_maskPass || !g_highlighted.empty())
            GlowClear();
        if (!g_tracked.empty()) {
            g_tracked.clear();
            std::lock_guard<std::mutex> lock(g_espMutex);
            g_espBoxes.clear();
        }
        return;
    }
    double now = core::Host()->Now();
    V3 at;
    if (!CallV3(N_GET_ENTITY_COORDS, Args().h(me).b(true), at))
        return;
    if (now >= g_nextScan) {
        g_nextScan = now + 0.25;
        EspScan(me, at, now);
    }
    uint32_t head = Joaat("skel_head");
    static uint32_t boneHash[kEspBoneCount] = {};
    if (!boneHash[0])
        for (int i = 0; i < kEspBoneCount; i++)
            boneHash[i] = Joaat(kEspBones[i]);
    int st = g_espStyle.load();
    bool wantSkel = esp && (st == 0 || st == 2 || g_espWeak.load());
    int skelCount = 0;
    std::vector<EspBox> boxes;
    for (Tracked& t : g_tracked) {
        t.onScreen = false;
        V3 c, hd;
        if (!(CallInt(N_DOES_ENTITY_EXIST, Args().h(t.h)) & 0xFF) || !CallV3(N_GET_ENTITY_COORDS, Args().h(t.h).b(true), c))
            continue;
        if (!BonePos(t.h, head, hd))
            hd = V3{c.x, c.y, c.z + 0.65f};
        V3 top{hd.x, hd.y, hd.z + 0.18f}, feet{c.x, c.y, std::min(c.z - 0.95f, hd.z - 0.4f)};
        t.dist = Dist(c, at);
        float tx, ty;
        if (!ToScreen(hd, t.hx, t.hy) || !ToScreen(top, tx, ty) || !ToScreen(feet, t.fx, t.fy))
            continue;
        t.onScreen = true;
        EspBox b{tx, ty, t.fx, t.fy, t.dist, t.hostile, t.threat, t.downed, t.alerted, t.suspicious, t.animal > 0};
        b.top = top, b.feet = feet, b.who = t.h;
        // Skeleton and weak spots for the nearest 16 on screen within 120 m (22 bone calls each)
        if (wantSkel && !b.animal && skelCount < 16 && t.dist < 120 && PedHasSkeleton(t.h)) {
            skelCount++;
            V3 w[kEspPoints];
            uint32_t have = 0;
            for (int i = 0; i < kEspBoneCount; i++)
                if (CallV3(N_BONE_COORDS, Args().h(t.h).i(int32_t(boneHash[i])).v3(0, 0, 0), w[i]) &&
                    (w[i].x || w[i].y || w[i].z))
                    have |= 1u << i;
            auto has = [&](int i) { return (have >> i) & 1; };
            if (has(2) && has(1) && has(7) && has(11))
                w[kHeart] = HeartFrom(w[2], w[1], w[7], w[11]), have |= 1u << kHeart;
            auto mid = [&](int a, int c, int o) {
                if (has(a) && has(c))
                    w[o] = V3{(w[a].x + w[c].x) * 0.5f, (w[a].y + w[c].y) * 0.5f, (w[a].z + w[c].z) * 0.5f},
                    have |= 1u << o;
                else if (has(a))
                    w[o] = w[a], have |= 1u << o;
            };
            mid(16, 20, kLShoe);
            mid(19, 21, kRShoe);
            for (int i = 0; i < kEspPoints; i++)
                if (has(i) && ToScreen(w[i], b.px[i], b.py[i]))
                    b.ok |= 1u << i;
            std::copy(std::begin(w), std::end(w), std::begin(b.w));
            b.have = have;
            b.skel = b.ok != 0;
            // a bone seen side-on shows its full length: the largest screen / world ratio is the scale
            const float aspect = g_aspect.load(std::memory_order_relaxed);
            for (auto& l : kEspLinks)
                if (((b.ok >> l[0]) & 1) && ((b.ok >> l[1]) & 1))
                    if (float m = Dist(w[l[0]], w[l[1]]); m > 0.08f)
                        b.ppm = std::max(b.ppm, std::hypot((b.px[l[0]] - b.px[l[1]]) * aspect, b.py[l[0]] - b.py[l[1]]) / m);
        }
        boxes.push_back(b);
    }
    V3 cam{};
    CallV3(N_CAM_COORD, Args(), cam);
    static camera::InStep step;
    const uint64_t seq = step(uint64_t(g_frame.load(std::memory_order_relaxed)));
    std::lock_guard<std::mutex> lock(g_espMutex);
    g_espCam = cam;
    g_espFrames[g_espFrameAt++ % 8] = std::make_shared<const EspFrame>(EspFrame{seq, cam, boxes});
    g_espBoxes = std::move(boxes);
    g_espStamp = now;
}

static std::atomic<uint32_t> g_presentThread{0};
static std::atomic<int> g_presentLead{1};  // how many frames the newest camera was ahead at the last Present

struct Projection {
    camera::View v;
    float o[3], t, aspect;
    bool operator()(const V3& p, float& sx, float& sy, float* depth = nullptr) const {
        float d[3] = {p.x - o[0] - v.m[12], p.y - o[1] - v.m[13], p.z - o[2] - v.m[14]};
        auto dot = [&](int r) { return d[0] * v.m[r] + d[1] * v.m[r + 1] + d[2] * v.m[r + 2]; };
        float z = dot(4);
        if (!(z > 0.1f))
            return false;
        sx = 0.5f + dot(0) / (z * t * aspect) * 0.5f, sy = 0.5f - dot(8) / (z * t) * 0.5f;
        if (depth)
            *depth = z;
        return true;
    }
};

static bool SetView(uint64_t seq, const V3& at, float aspect, Projection& p) {
    if (!camera::ViewAt(seq, p.v))
        return false;
    const float n[3] = {at.x, at.y, at.z};
    for (int i = 0; i < 3; ++i)
        p.o[i] = std::round((n[i] - p.v.m[12 + i]) / 32.0f) * 32.0f;
    p.t = std::tan(p.v.fov * 0.00872664626f), p.aspect = aspect;
    return true;
}

// The camera of the frame being shown. `at` is any world position of the camera within the last moments.
static bool ShownView(const V3& at, float aspect, Projection& p) {
    static camera::InStep step;
    SkyGfxInfo info{};
    info.structSize = sizeof info;
    core::Host()->GetGfxInfo(&info);
    const uint64_t now = gpu::g_frameSeq.load(std::memory_order_acquire), seq = step(info.presents) - 1;
    if (now < 8 || seq + 32 < now || seq > now)
        return false;
    g_presentLead.store(int(now - seq), std::memory_order_relaxed);
    g_presentThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    return SetView(seq - uint64_t(g_viewDelay.load(std::memory_order_relaxed)), at, aspect, p);
}

// The people at a frame number (g_spotShift counted in by the caller). Not every frame has positions: between the two
// nearest ones everybody is moved at their own speed (a car does more than half a metre a frame).
static std::vector<EspBox> PeopleAt(const std::shared_ptr<const EspFrame> (&past)[8], double seq) {
    const EspFrame *a = nullptr, *b = nullptr;  // a: the nearest, b: the next nearest
    auto off = [&](const EspFrame* f) { return std::fabs(double(f->seq) - seq); };
    for (auto& f : past) {
        if (!f)
            continue;
        if (!a || off(f.get()) < off(a))
            b = a, a = f.get();
        else if (f->seq != a->seq && (!b || off(f.get()) < off(b)))
            b = f.get();
    }
    if (!a)
        return {};
    std::vector<EspBox> out = a->boxes;
    if (!b || b->seq == a->seq || off(a) < 0.01 || off(a) > 3 || off(b) > 5)
        return out;
    const float k = float((seq - double(a->seq)) / (double(b->seq) - double(a->seq)));  // 0 at a, 1 at b
    for (EspBox& x : out)
        for (const EspBox& y : b->boxes)
            if (y.who == x.who) {
                if (Dist(x.top, y.top) > 8)  // put somewhere else
                    break;
                auto on = [&](V3& p, const V3& q) { p.x += (q.x - p.x) * k, p.y += (q.y - p.y) * k, p.z += (q.z - p.z) * k; };
                on(x.top, y.top), on(x.feet, y.feet);
                for (int i = 0; i < kEspPoints; ++i)
                    if ((x.have >> i) & (y.have >> i) & 1)
                        on(x.w[i], y.w[i]);
                break;
            }
    return out;
}

// Render thread: boxes from the last script frame.
void DrawEspBoxes(ImDrawList* dl, float w, float h, double now) {
    if (h > 0)
        g_aspect.store(w / h, std::memory_order_relaxed);
    for (auto& s : g_spots)
        s.clear();
    struct Publish {
        ~Publish() { PublishSpots(); }
    } publish;  // whichever way this returns
    const bool people = g_esp.load(std::memory_order_relaxed), animals = g_espAnimals.load(std::memory_order_relaxed);
    const bool esp = people || animals;
    if (g_silentAim.load(std::memory_order_relaxed) && g_saShowFov.load(std::memory_order_relaxed))
        dl->AddCircle(ImVec2(w * 0.5f, h * 0.5f), g_saFov.load() * h, IM_COL32(255, 255, 255, 70), 64, 1.5f);
    if (!esp)
        return;
    std::vector<EspBox> boxes;
    std::shared_ptr<const EspFrame> past[8];
    V3 cam{};
    {
        std::lock_guard<std::mutex> lock(g_espMutex);
        if (now - g_espStamp > 0.3)
            return;
        boxes = g_espBoxes;
        cam = g_espCam;
        std::copy(std::begin(g_espFrames), std::end(g_espFrames), std::begin(past));
    }
    const float shift = g_spotShift.load(std::memory_order_relaxed);
    auto at = [&](double seq) { return PeopleAt(past, seq + shift); };
    Projection view, beside[2];  // beside: one frame older / newer
    const bool placed = h > 0 && ShownView(cam, w / h, view);
    const bool older = placed && SetView(view.v.seq - 1, cam, w / h, beside[0]);
    const bool newer = placed && SetView(view.v.seq + 1, cam, w / h, beside[1]);
    const int picked = g_spotCam.load(std::memory_order_relaxed);
    const Projection& fits = picked == 0 && older ? beside[0] : picked == 2 && newer ? beside[1] : view;  // the picture's camera
    if (placed)
        if (auto shown = at(double(fits.v.seq)); !shown.empty())
            boxes = std::move(shown);
    if (placed)
        for (EspBox& b : boxes) {
            float tx, ty, gx, gy, z;
            if (!fits(b.top, tx, ty, &z) || !fits(b.feet, gx, gy))
                continue;
            b.hx = tx, b.hy = ty, b.fx = gx, b.fy = gy, b.ok = 0;
            b.ppm = 0.5f / (z * fits.t);
            for (int i = 0; i < kEspPoints; ++i)
                if (((b.have >> i) & 1) && fits(b.w[i], b.px[i], b.py[i]))
                    b.ok |= 1u << i;
        }
    const bool bodies = g_espStyle.load() == kStyleChams && gpu::MaskAge() < 4;  // spots go on the bodies (chams.hlsl)
    // The people at every moment the shader may choose from: half frames, from the oldest camera's to the newest one's.
    std::vector<EspBox> moments[(kSpotCams - 1) * 2 + kSpotShifts];
    if (bodies && placed && g_espWeak.load())
        for (int m = 0; m < int(std::size(moments)); ++m)
            moments[m] = at(double(view.v.seq) - 1 + (m - kSpotUsual) * 0.5);
    bool threatsOnly = g_espHostileOnly.load(), showDist = g_espDistance.load(), weak = g_espWeak.load();
    int style = g_espStyle.load();
    const ImU32 shadow = IM_COL32(0, 0, 0, 150);
    for (const EspBox& b : boxes) {
        if (b.animal ? !animals : !people || (threatsOnly && !b.hostile && !b.threat))
            continue;
        float y0 = b.hy * h, y1 = b.fy * h;
        if (y1 < y0)
            std::swap(y0, y1);
        float bh = std::max(y1 - y0, 6.0f), bw = bh * 0.42f, cx = b.hx * w;
        float x0 = cx - bw * 0.5f, x1 = cx + bw * 0.5f, k = std::max(bw * 0.28f, 4.0f);
        // red: fighting you; green: a dangerous animal; orange: armed / alerted / suspicious; grey: downed; white:
        // everyone else
        ImU32 col = b.downed    ? IM_COL32(150, 150, 160, 220)
                    : b.hostile ? IM_COL32(255, 70, 70, 235)
                    : b.animal  ? IM_COL32(80, 220, 160, 235)
                    : b.threat  ? IM_COL32(255, 160, 50, 235)
                                : IM_COL32(235, 235, 240, 190);
        auto P = [&](int i) { return ImVec2(b.px[i] * w, b.py[i] * h); };
        auto on = [&](int i) { return (b.ok >> i) & 1; };
        bool skel = b.skel && (style == 0 || style == 2);
        if ((b.animal && style != kStyleChams) || style == 1 || style == 2 || (style == 0 && !b.skel)) {
            auto corners = [&](ImU32 c, float t) {
                dl->AddLine({x0, y0}, {x0 + k, y0}, c, t), dl->AddLine({x0, y0}, {x0, y0 + k}, c, t);
                dl->AddLine({x1, y0}, {x1 - k, y0}, c, t), dl->AddLine({x1, y0}, {x1, y0 + k}, c, t);
                dl->AddLine({x0, y1}, {x0 + k, y1}, c, t), dl->AddLine({x0, y1}, {x0, y1 - k}, c, t);
                dl->AddLine({x1, y1}, {x1 - k, y1}, c, t), dl->AddLine({x1, y1}, {x1, y1 - k}, c, t);
            };
            corners(shadow, 3.0f);
            corners(col, 1.5f);
        }
        if (skel) {
            float th = std::clamp(bh * 0.006f, 1.2f, 2.2f);
            for (auto& l : kEspLinks)
                if (on(l[0]) && on(l[1]))
                    dl->AddLine(P(l[0]), P(l[1]), shadow, th + 1.6f);
            for (auto& l : kEspLinks)
                if (on(l[0]) && on(l[1]))
                    dl->AddLine(P(l[0]), P(l[1]), col, th);
            if (on(0)) {  // the head: a ring around the head bone, sized to the body
                float hr = std::clamp(bh * 0.055f, 3.0f, 26.0f);
                ImVec2 c = P(0);
                c.y -= hr * 0.55f;
                dl->AddCircle(c, hr, shadow, 20, th + 1.6f);
                dl->AddCircle(c, hr, col, 20, th);
            }
        }
        if (weak && b.skel && !b.downed && bodies) {
            const EspBox* then[std::size(moments)] = {};
            for (size_t m = 0; m < std::size(moments); ++m)
                for (const EspBox& o : moments[m])
                    if (o.who == b.who) {
                        then[m] = &o;
                        break;
                    }
            const Projection* cams[kSpotCams] = {older ? &beside[0] : &view, &view, newer ? &beside[1] : &view};
            auto spot = [&](int i, float metres, float red) {
                const float r = on(i) ? std::max(metres * b.ppm * h, 5.0f) : 0.0f;
                for (int c = 0; c < kSpotCams; ++c)
                    for (int s = 0; s < kSpotShifts; ++s) {
                        ChamSpot o{on(i) ? b.px[i] * w : 0.0f, on(i) ? b.py[i] * h : 0.0f, r, red};
                        const EspBox* p = then[c * 2 + s];
                        if (float x, y; r > 0 && placed && p && ((p->have >> i) & 1) && (*cams[c])(p->w[i], x, y))
                            o.x = x * w, o.y = y * h;
                        g_spots[c * kSpotShifts + s].push_back(o);
                    }
            };
            for (int i : kDowningSpots)
                spot(i, 0.10f, 0);
            for (int i : kDeadlySpots)
                spot(i, 0.14f, 1);
        } else if (weak && b.skel && !b.downed) {  // Focus's weak spots, glowing
            float r = std::clamp(bh * 0.026f, 2.5f, 9.0f);
            auto ball = [&](int i, ImU32 core, ImU32 glow) {
                if (!on(i))
                    return;
                ImVec2 c = P(i);
                dl->AddCircleFilled(c, r * 2.0f, glow, 20);
                dl->AddCircleFilled(c, r * 1.35f, glow, 20);
                dl->AddCircleFilled(c, r, core, 20);
            };
            for (int i : kDowningSpots)
                ball(i, IM_COL32(255, 225, 40, 235), IM_COL32(255, 210, 30, 45));
            for (int i : kDeadlySpots)
                ball(i, IM_COL32(255, 25, 25, 245), IM_COL32(255, 20, 20, 60));
        }
        if (b.alerted || b.suspicious) {  // "!" over the head: red alerted, yellow suspicious
            const char* bang = "!";
            float sz = std::clamp(bh * 0.12f, 14.0f, 34.0f);
            ImFont* f = ImGui::GetFont();
            ImVec2 ts = f->CalcTextSizeA(sz, FLT_MAX, 0, bang);
            ImVec2 at{cx - ts.x * 0.5f, y0 - ts.y - 4};
            ImU32 c = b.alerted ? IM_COL32(255, 60, 60, 255) : IM_COL32(255, 220, 60, 255);
            dl->AddText(f, sz, {at.x + 1.5f, at.y + 1.5f}, shadow, bang);
            dl->AddText(f, sz, at, c, bang);
        }
        if (showDist) {
            char t[16];
            snprintf(t, sizeof t, "%.0f m", double(b.dist));
            ImVec2 ts = ImGui::CalcTextSize(t);
            dl->AddText({cx - ts.x * 0.5f + 1, y1 + 4 + 1}, shadow, t);
            dl->AddText({cx - ts.x * 0.5f, y1 + 4}, col, t);
        }
    }
}

#if SKYLINE_DEBUG
json ViewDebug() {
    json cams = json::array(), peds = json::array();
    uint64_t now = gpu::g_frameSeq.load();
    for (uint64_t k = 0; k < 40 && k < now; ++k)
        if (camera::View v; camera::ViewAt(now - k, v))
            cams.push_back({{"seq", v.seq}, {"m", std::vector<float>(v.m, v.m + 16)}, {"fov", v.fov}});
    std::lock_guard<std::mutex> lock(g_espMutex);
    json past = json::array();  // who was where in the last frames: tools/re/spotfit.py
    for (auto& f : g_espFrames)
        if (f) {
            json who = json::array();
            for (const EspBox& b : f->boxes)
                if (b.have) {
                    json pts = json::array();
                    for (int i : {0, 1, 2, 7, 11, 15, 18})
                        if ((b.have >> i) & 1)
                            pts.push_back({b.w[i].x, b.w[i].y, b.w[i].z});
                    who.push_back({{"id", b.who.lo}, {"pts", pts}});
                }
            past.push_back({{"seq", f->seq}, {"cam", {f->cam.x, f->cam.y, f->cam.z}}, {"who", who}});
        }
    for (const EspBox& b : g_espBoxes)
        peds.push_back({{"top", {b.top.x, b.top.y, b.top.z}}, {"feet", {b.feet.x, b.feet.y, b.feet.z}}, {"m", b.dist}, {"hostile", b.hostile}, {"threat", b.threat}});
    return {{"past", past}, {"shift", g_spotShift.load()}, {"cams", cams}, {"peds", peds}, {"cam", {g_espCam.x, g_espCam.y, g_espCam.z}}, {"delay", g_viewDelay.load()},
            {"lead", g_presentLead.load()}, {"thread", g_presentThread.load()}, {"dropped", g_maskDropped.load()}, {"spots", g_spots[kSpotShifts + kSpotUsual].size()}};
}
#endif

}  // namespace features
