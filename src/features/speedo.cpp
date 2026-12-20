#include "features/speedo.h"
#include "menu/input.h"

#include "core/core.h"
#include "features/skyline_radio.h"
#include "game/addresses.h"
#include "game/native_list.h"
#include "game/mem.h"
#include "game/title.h"
#include "menu/menu.h"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace features {

// Engine RPM: GET_VEHICLE_ENVEFF_SCALE is misnamed on this build (VISE): it returns the engine part's average RPM, -1 if
// none. Handler + title+0x4AABE50 read offline 2026-12-19: entity and part both null-checked.
// Gear count: _GET_NUM_AVAILABLE_VEHICLE_GEARS reads the gearbox part (title+0x5056860, column 0x10 of the vehicle
// component table: step title+0xABBDFE4, slots title+0xABBDFF0, pool title+0xABBE000 +0x100 base / +0x108 size) at
// +0xE4 WITHOUT checking it exists: not called, the lookup is mirrored here with checked reads.
namespace {
bool g_ok = false;
uint64_t(GAMECALL* g_entityFn)(const void*) = nullptr;
uintptr_t g_step = 0, g_slots = 0, g_pool = 0;

struct Reading {
    float speed = 0, rpm = -1, maxRpm = 0;  // m/s
    int gear = -2, gears = 0;               // gear -2 = unknown
    double at = -1;
};
std::mutex g_mu;
Reading g_now;
bool g_fake = false;

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

uint64_t Gearbox(Handle veh) {
    if (!g_ok)
        return 0;
    alignas(16) Handle ref = veh;
    uint64_t ent = g_entityFn(&ref), tab = 0, pool = 0, size = 0, base = 0;
    uint32_t id = 0, mul = 0;
    uint16_t slot = 0;
    if (!ent || !Rd(ent + 0x9C, id) || (id & 0x3E0000) != 0x40000 || !Rd(g_step, mul) || !Rd(g_slots, tab) || !tab)
        return 0;
    const uint64_t row = uint64_t((id & 0x1FFFF) * mul + 0x10);
    if (!Rd(tab + row * 2, slot) || slot == 0xFFFF || !Rd(g_pool, pool) || !pool || !Rd(pool + 0x108, size) ||
        !Rd(pool + 0x100, base) || !base)
        return 0;
    return base + slot * size;
}
}  // namespace

void LocateSpeedo() {
    std::string why;
    if (!addr::Need({&addr::vehicle_entity, &addr::vehicle_component_step, &addr::vehicle_component_slots,
                     &addr::vehicle_component_pool}, why)) {
        LOG_W("features: speedometer gear unavailable: %s", why.c_str());
        return;
    }
    g_entityFn = addr::vehicle_entity.as<uint64_t (GAMECALL*)(const void*)>();
    g_step = addr::vehicle_component_step.at, g_slots = addr::vehicle_component_slots.at, g_pool = addr::vehicle_component_pool.at;
    g_ok = true;
}

void SpeedoStep(Handle ped) {
    if (!g_speedo.load(std::memory_order_relaxed))
        return;
    Handle veh = PlayerVehicle(ped);
    Reading r;
    // not over the cinematic camera or a cutscene (owner, 2026-12-19; checked live: cinematic camera = true)
    const bool cinematic = (N_CINEMATIC_CAM.n && CallInt(N_CINEMATIC_CAM) & 0xFF) || (N_CUTSCENE_PLAYING.n && CallInt(N_CUTSCENE_PLAYING) & 0xFF);
    // nor over the game's d-pad wheels (radio, character, camera mode): held + 0.5 s
    const bool wheel = core::Now() - input::DpadAt() < 0.5;
    if (veh && !cinematic && !wheel) {
        static Handle last{};
        static float maxRpm = 0;
        static bool bike = false;
        if (!(last == veh))
            last = veh, maxRpm = 0, bike = CallInt(N_IS_MODEL_A_BIKE, Args().put(EntityModel(veh))) & 0xFF;
        r.speed = CallFloat(N_GET_ENTITY_SPEED, Args().h(veh));
        r.rpm = CallFloat(N_VEH_RPM, Args().h(veh), -1);
        if (std::isfinite(r.rpm) && r.rpm > maxRpm && r.rpm < 30000)
            maxRpm = r.rpm;
        r.maxRpm = maxRpm;
        if (uint64_t gb = Gearbox(veh)) {
            int32_t n = 0;
            if (Rd(gb + 0xE4, n) && n > 0 && n < 16)
                r.gears = n;
            // Current gear at +0xD4 (2026-12-19, logged while the owner drove an 8-gear car: 1 at rest, 1->8 accelerating,
            // down again braking; +0xE0 follows it, +0xDC leads it while shifting). 0 = reverse (as in RAGE; not seen yet).
            if (int32_t g = -1; r.gears && Rd(gb + 0xD4, g) && g >= 0 && g <= r.gears)
                r.gear = g;
            // Motorcycles count from 0 (logged 2026-12-20, 6-gear bike: 0 up to ~25 m/s at 11,000 rpm, then 1, 2, 3, 4):
            // shown one higher. Cars count from 1, 0 = reverse.
            if (bike && r.gear >= 0 && r.gear < r.gears) {
                V3 v{};  // raw 0 rolling backwards = reverse (owner: showed 1)
                const bool back = r.gear == 0 && N_ENTITY_SPEED_VECTOR.n &&
                                  CallV3(N_ENTITY_SPEED_VECTOR, Args().h(veh).b(true), v) && v.y < -0.3f;
                if (!back)
                    r.gear += 1;
            }
#if SKYLINE_DEV
            // Motorcycles show N in first gear (owner 2026-12-20): the raw fields whenever one changes.
            if (int32_t f[4]{}; Rd(gb + 0xD4, f[0]) && Rd(gb + 0xDC, f[1]) && Rd(gb + 0xE0, f[2]) && Rd(gb + 0xE4, f[3])) {
                static int32_t seen[4]{-9, -9, -9, -9};
                if (memcmp(f, seen, sizeof f) != 0) {
                    memcpy(seen, f, sizeof f);
                    V3 v{};
                    if (N_ENTITY_SPEED_VECTOR.n)
                        CallV3(N_ENTITY_SPEED_VECTOR, Args().h(veh).b(true), v);
                    LOG_I("speedo gear: +D4 %d +DC %d +E0 %d +E4 %d, %.1f m/s (forward %.1f), rpm %.0f", f[0], f[1], f[2], f[3],
                          r.speed, v.y, r.rpm);
                }
            }
#endif
            // Gear 0 = reverse when going backwards (owner: right for cars and bikes), else neutral.
            if (r.gear == 0) {
                V3 v{};
                if (!N_ENTITY_SPEED_VECTOR.n || !CallV3(N_ENTITY_SPEED_VECTOR, Args().h(veh).b(true), v) || v.y > -0.3f)
                    r.gear = kNeutral;
            }
        }
        r.at = Now();
    }
    std::lock_guard lk(g_mu);
    g_now = r;
}

// "" unknown, "N" neutral, "R" reverse, else the number
std::string GearText(int g) { return g == kNeutral ? "N" : g < 0 ? "" : g == 0 ? "R" : std::to_string(g); }

namespace {
ImU32 Mix(ImU32 a, ImU32 b, float t) {
    auto ch = [&](int sh) { return int(float((a >> sh) & 0xFF) + (float((b >> sh) & 0xFF) - float((a >> sh) & 0xFF)) * t); };
    return IM_COL32(ch(0), ch(8), ch(16), ch(24));
}
ImU32 Alpha(ImU32 c, float a) { return (c & ~IM_COL32_A_MASK) | (ImU32(std::clamp(a, 0.0f, 1.0f) * 255) << IM_COL32_A_SHIFT); }
void Centred(ImDrawList* dl, ImFont* f, float size, ImVec2 c, ImU32 col, const char* s, float spacing = 0) {
    ImVec2 sz = f->CalcTextSizeA(size, FLT_MAX, 0, s);
    float x = c.x - (sz.x + spacing * float(std::strlen(s) - 1)) * 0.5f, y = c.y - sz.y * 0.5f;
    if (spacing == 0) {
        dl->AddText(f, size, {x, y}, col, s);
        return;
    }
    for (const char* p = s; *p; ++p) {  // letter-spaced
        char one[2] = {*p, 0};
        dl->AddText(f, size, {x, y}, col, one);
        x += f->CalcTextSizeA(size, FLT_MAX, 0, one).x + spacing;
    }
}
}  // namespace


ImU32 StreetNeon() { return IM_COL32(90, 235, 220, 255); }  // colour settings come next

// Text slanted like italics: drawn upright, then its vertices sheared around the text's middle line.
void Slanted(ImDrawList* dl, ImFont* f, float size, ImVec2 p, ImU32 col, const char* s, float shear = 0.22f) {
    const int v0 = dl->VtxBuffer.Size;
    dl->AddText(f, size, p, col, s);
    const float mid = p.y + size * 0.5f;
    for (int i = v0; i < dl->VtxBuffer.Size; ++i)
        dl->VtxBuffer[i].pos.x += (mid - dl->VtxBuffer[i].pos.y) * shear;
}
void SlantedCentred(ImDrawList* dl, ImFont* f, float size, ImVec2 c, ImU32 col, const char* s, float shear = 0.22f) {
    const ImVec2 sz = f->CalcTextSizeA(size, FLT_MAX, 0, s);
    Slanted(dl, f, size, {c.x - sz.x * 0.5f, c.y - sz.y * 0.5f}, col, s, shear);
}

// "Street" (2026-12-21): the owner's liked blue neon glass dial (00:18 version) laid out like their reference arcade
// tach: everything compact, the LCD speed box in the opening at the bottom of the dial, the MT gear box beside it.
// Original drawing, no marks of any game.
void DrawStreet(ImDrawList* dl, float w, float h, const Reading& r, float speedMs, float rpm, float fade, bool kmh, float size) {
    constexpr float kPi = 3.14159265f;
    const float k = h / 1080.0f * size, R = 135 * k;
    const ImVec2 c(w - R - 60 * k, h - R - 70 * k);
    ImFont* title = static_cast<ImFont*>(menu::TitleFont());
    ImFont* body = static_cast<ImFont*>(menu::BodyFont());
    if (!title)
        title = ImGui::GetFont();
    if (!body)
        body = ImGui::GetFont();
    const ImU32 neon = IM_COL32(70, 200, 255, 255), neon2 = IM_COL32(170, 238, 255, 255), hot = IM_COL32(255, 56, 72, 255);
    const ImU32 white = IM_COL32(240, 250, 255, 255), warm = IM_COL32(255, 120, 40, 255);
    auto A = [&](ImU32 col, float a) { return Alpha(col, a * fade); };
    auto Glow = [&](ImFont* f, float sz, ImVec2 p, ImU32 col, ImU32 glow, const char* t, float shear = 0.22f) {
        for (int i = 0; i < 8; ++i) {
            const float ga = float(i) * kPi / 4;
            Slanted(dl, f, sz, {p.x + std::cos(ga) * 2.5f * k, p.y + std::sin(ga) * 2.5f * k}, A(glow, 0.10f), t, shear);
        }
        Slanted(dl, f, sz, p, A(col, 1.0f), t, shear);
    };

    const float top = std::ceil(std::max(8000.0f, r.maxRpm * 1.05f) / 1000.0f) * 1000.0f;
    const float redAt = std::clamp((top - 1000.0f) / top, 0.8f, 0.92f);
    const float frac = std::clamp(rpm / top, 0.0f, 1.02f);
    const float a0 = 0.75f * kPi, sweep = 1.5f * kPi;

    // glass face, neon rim with a halo
    dl->AddCircleFilled(c, R + 8 * k, A(IM_COL32(4, 10, 22, 255), 0.55f), 96);
    dl->AddCircleFilled(c, R * 0.55f, A(IM_COL32(20, 40, 70, 255), 0.18f), 64);
    // rim only over the scale: the opening at the bottom holds the speed box
    dl->PathArcTo(c, R + 8 * k, a0 - 0.06f * kPi, a0 + sweep + 0.06f * kPi, 72);
    dl->PathStroke(A(neon, 0.20f), 0, 9 * k);
    dl->PathArcTo(c, R + 8 * k, a0 - 0.06f * kPi, a0 + sweep + 0.06f * kPi, 72);
    dl->PathStroke(A(neon, 0.85f), 0, 2 * k);
    dl->PathArcTo(c, R - 2 * k, a0 + sweep * redAt, a0 + sweep, 24);  // red zone
    dl->PathStroke(A(hot, 0.35f), 0, 9 * k);

    // ticks: 10 a thousand, longer at 500 and 1000; lit up to the needle
    const int per = 10, n = int(top / 1000) * per;
    for (int i = 0; i <= n; ++i) {
        const float s = float(i) / float(n), a = a0 + sweep * s;
        const ImVec2 d(std::cos(a), std::sin(a));
        const bool major = i % per == 0, half = i % (per / 2) == 0, lit = s <= frac;
        const float len = (major ? 17 : half ? 11 : 6) * k, out = R - 4 * k;
        const ImU32 col = s >= redAt ? hot : neon2;
        const ImVec2 p0(c.x + d.x * (out - len), c.y + d.y * (out - len)), p1(c.x + d.x * out, c.y + d.y * out);
        if (major || lit)
            dl->AddLine(p0, p1, A(s >= redAt ? hot : neon, lit ? 0.35f : 0.18f), (major ? 8.0f : 5.0f) * k);
        dl->AddLine(p0, p1, A(col, lit ? 1.0f : 0.75f), (major ? 3.0f : half ? 2.0f : 1.2f) * k);
        if (major) {
            char num[8];
            std::snprintf(num, sizeof num, "%d", i / per);
            const ImVec2 at(c.x + d.x * (R - 40 * k), c.y + d.y * (R - 40 * k));
            const ImVec2 sz = title->CalcTextSizeA(26 * k, FLT_MAX, 0, num);
            Glow(title, 26 * k, {at.x - sz.x * 0.5f, at.y - sz.y * 0.5f}, s >= redAt ? hot : white, s >= redAt ? hot : neon, num);
        }
    }
    {
        const char* lab = "x1000r/min";
        const ImVec2 sz = body->CalcTextSizeA(15 * k, FLT_MAX, 0, lab);
        Slanted(dl, body, 15 * k, {c.x - sz.x * 0.5f, c.y - R * 0.40f - sz.y * 0.5f}, A(neon2, 0.85f), lab, 0.15f);
    }

    // needle with glow
    const float a = a0 + sweep * frac;
    const ImVec2 d(std::cos(a), std::sin(a));
    const ImVec2 tip(c.x + d.x * (R - 10 * k), c.y + d.y * (R - 10 * k)), tail(c.x - d.x * 20 * k, c.y - d.y * 20 * k);
    const ImU32 nc = frac >= redAt ? hot : warm;
    dl->AddLine(tail, tip, A(nc, 0.18f), 13 * k);
    dl->AddLine(tail, tip, A(nc, 0.40f), 7 * k);
    dl->AddLine(tail, tip, A(IM_COL32(255, 236, 220, 255), 1.0f), 2.5f * k);
    dl->AddCircleFilled(c, 11 * k, A(IM_COL32(8, 16, 30, 255), 0.95f), 32);
    dl->AddCircle(c, 11 * k, A(neon, 0.9f), 32, 2 * k);

    // LCD speed box in the opening at the bottom of the dial, MT gear box right beside it
    const float ph = 40 * k, pw = 136 * k, gw = 36 * k, gap = 4 * k;
    const float y0 = c.y + R * 0.80f;
    const ImVec2 p0(c.x - (pw + gap + gw) * 0.5f, y0), p1(p0.x + pw, y0 + ph);
    const ImVec2 g0(p1.x + gap, y0), g1(g0.x + gw, y0 + ph);
    for (auto [q0, q1] : {std::pair{p0, p1}, std::pair{g0, g1}}) {
        dl->AddRectFilled(q0, q1, A(IM_COL32(2, 8, 18, 255), 0.75f), 5 * k);
        dl->AddRect(q0, q1, A(neon, 0.22f), 5 * k, 0, 6 * k);
        dl->AddRect(q0, q1, A(neon, 0.95f), 5 * k, 0, 1.6f * k);
    }
    const int speed = std::clamp(int(std::lround(speedMs * (kmh ? 3.6f : 2.2369363f))), 0, 999);
    char num[8];
    std::snprintf(num, sizeof num, "%3d", speed);
    const float ds = 34 * k;
    const ImVec2 full = title->CalcTextSizeA(ds, FLT_MAX, 0, "888");
    const ImVec2 at(p0.x + 10 * k, p0.y + (ph - full.y) * 0.5f);
    Slanted(dl, title, ds, at, A(neon, 0.14f), "888", 0.15f);
    const float cell = full.x / 3;
    for (int i = 0; i < 3; ++i) {
        if (num[i] == ' ')
            continue;
        const char ch[2] = {num[i], 0};
        const float cw = title->CalcTextSizeA(ds, FLT_MAX, 0, ch).x;
        Glow(title, ds, {at.x + cell * float(i) + (cell - cw) * 0.5f, at.y}, white, neon, ch, 0.15f);
    }
    {
        const char* unit = kmh ? "km/h" : "mph";
        const ImVec2 us = body->CalcTextSizeA(18 * k, FLT_MAX, 0, unit);
        Glow(body, 18 * k, {p1.x - us.x - 9 * k, p0.y + (ph - us.y) * 0.5f + 2 * k}, neon2, neon, unit, 0.12f);
    }
    {
        const ImVec2 ms = body->CalcTextSizeA(10 * k, FLT_MAX, 0, "MT");
        Slanted(dl, body, 10 * k, {(g0.x + g1.x - ms.x) * 0.5f, g0.y + 2 * k}, A(neon2, 0.95f), "MT", 0.1f);
        const std::string g = (r.gear >= 0 || r.gear == kNeutral) ? GearText(r.gear) : "-";
        const ImVec2 gs = title->CalcTextSizeA(26 * k, FLT_MAX, 0, g.c_str());
        Glow(title, 26 * k, {(g0.x + g1.x - gs.x) * 0.5f, g1.y - gs.y - 1 * k}, r.gear == 0 ? hot : white,
             r.gear == 0 ? hot : neon, g.c_str(), 0.15f);
    }
}


// ------------------------------------------------------------------ more presets (all original designs)
struct Gauge {
    ImDrawList* dl;
    float w, h, k, fade;
    ImFont *title, *body;
    ImU32 accA, accB;
    const Reading* r;
    float speed, rpm, top;  // speed in the chosen unit; rpm and its scale
    bool kmh;
    ImU32 A(ImU32 c, float a) const { return Alpha(c, a * fade); }
    const char* Unit() const { return kmh ? "KM/H" : "MPH"; }
    std::string Gear() const { return GearText(r->gear); }
};
constexpr float kPi = 3.14159265f;
const ImU32 kRed = IM_COL32(255, 56, 72, 255), kWhite = IM_COL32(255, 255, 255, 255);

// "Minimal": no panel, big digits at the bottom right, gear beside them, a thin RPM line under.
void DrawMinimal(const Gauge& g) {
    ImDrawList* dl = g.dl;
    const float k = g.k;
    char num[16];
    std::snprintf(num, sizeof num, "%d", int(std::lround(g.speed)));
    const float big = 84 * k;
    const ImVec2 sz = g.title->CalcTextSizeA(big, FLT_MAX, 0, num);
    const float right = g.w - 70 * k, base = g.h - 90 * k;
    const ImVec2 at(right - sz.x, base - sz.y);
    dl->AddText(g.title, big, {at.x + 3 * k, at.y + 3 * k}, g.A(IM_COL32(0, 0, 0, 255), 0.45f), num);
    dl->AddText(g.title, big, at, g.A(kWhite, 1), num);
    const std::string gear = g.Gear();
    if (!gear.empty()) {  // a ring badge left of the digits, level with their middle
        const ImVec2 gc(at.x - 40 * k, base - sz.y * 0.45f);
        const ImU32 gcol = g.r->gear == 0 ? kRed : g.accA;
        dl->AddCircleFilled(gc, 27 * k, g.A(IM_COL32(0, 0, 0, 255), 0.35f), 40);
        dl->AddCircle(gc, 25 * k, g.A(gcol, 1), 40, 3 * k);
        Centred(dl, g.title, 34 * k, {gc.x, gc.y - 1 * k}, g.A(kWhite, 1), gear.c_str());
    }
    dl->AddText(g.body, 15 * k, {right - g.body->CalcTextSizeA(15 * k, FLT_MAX, 0, g.Unit()).x, base + 2 * k},
                g.A(IM_COL32(230, 230, 240, 255), 0.85f), g.Unit());
    const float f = std::clamp(g.rpm / g.top, 0.0f, 1.0f), x0 = right - 330 * k, y = base + 30 * k, th = 3 * k;
    const float xr = x0 + (right - x0) * 0.85f;  // red zone from 85 %
    dl->AddRectFilled({x0, y - th}, {xr, y + th}, g.A(kWhite, 0.16f), th);
    dl->AddRectFilled({xr + 2 * k, y - th}, {right, y + th}, g.A(kRed, 0.35f), th);
    const float xf = x0 + (right - x0) * f;
    if (f > 0.005f)
        dl->AddRectFilledMultiColor({x0, y - th}, {std::min(xf, xr), y + th}, g.A(g.accB, 1), g.A(g.accA, 1), g.A(g.accA, 1), g.A(g.accB, 1));
    if (f > 0.85f)
        dl->AddRectFilled({xr + 2 * k, y - th}, {xf, y + th}, g.A(kRed, 1), th);
}

// "Race Dash": a dark plate with a row of shift lights, the gear big in the middle, speed left, rpm right.
void DrawRaceDash(const Gauge& g) {
    ImDrawList* dl = g.dl;
    const float k = g.k, pw = 420 * k, ph = 150 * k;
    const ImVec2 p0(g.w - pw - 50 * k, g.h - ph - 60 * k), p1(p0.x + pw, p0.y + ph);
    dl->AddRectFilled(p0, p1, g.A(IM_COL32(10, 10, 12, 255), 0.82f), 14 * k);
    dl->AddRect(p0, p1, g.A(IM_COL32(255, 255, 255, 255), 0.12f), 14 * k, 0, 1.5f * k);
    // shift lights: 15, green -> yellow -> red; all blink blue at the top
    const int n = 15;
    const float f = std::clamp(g.rpm / g.top, 0.0f, 1.0f);
    const bool shift = f > 0.93f && std::fmod(Now(), 0.16) < 0.08;
    const float lr = 8 * k, step = (pw - 60 * k) / float(n - 1);
    for (int i = 0; i < n; ++i) {
        const float at = 0.45f + 0.5f * float(i) / float(n - 1);  // lights start at 45 % of the scale
        const bool lit = f >= at;
        ImU32 c = i < 6 ? IM_COL32(40, 230, 90, 255) : i < 11 ? IM_COL32(255, 200, 40, 255) : kRed;
        if (shift)
            c = IM_COL32(70, 140, 255, 255);
        const ImVec2 lc(p0.x + 30 * k + step * float(i), p0.y + 24 * k);
        if (lit || shift)
            dl->AddCircleFilled(lc, lr * 1.8f, g.A(c, 0.22f), 20);
        dl->AddCircleFilled(lc, lr, g.A(lit || shift ? c : IM_COL32(60, 60, 66, 255), 1), 20);
    }
    // gear box
    const ImVec2 gc(p0.x + pw * 0.5f, p0.y + ph * 0.6f);
    dl->AddRectFilled({gc.x - 42 * k, gc.y - 46 * k}, {gc.x + 42 * k, gc.y + 46 * k}, g.A(IM_COL32(22, 22, 26, 255), 1), 10 * k);
    dl->AddRect({gc.x - 42 * k, gc.y - 46 * k}, {gc.x + 42 * k, gc.y + 46 * k}, g.A(g.accA, 0.8f), 10 * k, 0, 2 * k);
    const std::string gear = g.Gear().empty() ? "-" : g.Gear();
    Centred(dl, g.title, 76 * k, gc, g.A(g.r->gear == 0 ? kRed : kWhite, 1), gear.c_str());
    // speed left, rpm right
    char num[16];
    std::snprintf(num, sizeof num, "%d", int(std::lround(g.speed)));
    const ImVec2 sc(p0.x + pw * 0.2f, gc.y - 6 * k);
    Centred(dl, g.title, 56 * k, sc, g.A(kWhite, 1), num);
    Centred(dl, g.body, 13 * k, {sc.x, sc.y + 36 * k}, g.A(IM_COL32(170, 170, 185, 255), 1), g.Unit(), 2 * k);
    std::snprintf(num, sizeof num, "%d", int(std::lround(g.rpm / 10) * 10));
    const ImVec2 rc(p0.x + pw * 0.8f, gc.y - 6 * k);
    Centred(dl, g.title, 40 * k, rc, g.A(f > 0.85f ? kRed : kWhite, 1), num);
    Centred(dl, g.body, 13 * k, {rc.x, rc.y + 36 * k}, g.A(IM_COL32(170, 170, 185, 255), 1), "RPM", 2 * k);
}

// "Classic": a cream analogue speed dial with a red needle, a small rpm arc and the gear in a window.
void DrawClassic(const Gauge& g) {
    ImDrawList* dl = g.dl;
    const float k = g.k, R = 118 * k;
    const ImVec2 c(g.w - R - 60 * k, g.h - R - 70 * k);
    const ImU32 face = IM_COL32(238, 232, 216, 255), ink = IM_COL32(28, 26, 24, 255), chrome = IM_COL32(150, 150, 158, 255);
    dl->AddCircleFilled(c, R + 9 * k, g.A(IM_COL32(40, 40, 44, 255), 0.95f), 72);
    dl->AddCircle(c, R + 6 * k, g.A(chrome, 1), 72, 4 * k);
    dl->AddCircleFilled(c, R, g.A(face, 0.97f), 72);
    // speed scale: auto top (whole 20s), 270 degrees
    static float scaleTop = 160;
    const float want = std::max(g.kmh ? 240.0f : 160.0f, std::ceil(g.speed * 1.15f / 20.0f) * 20.0f);
    scaleTop = std::max(scaleTop, want);
    const float a0 = 0.75f * kPi, sweep = 1.5f * kPi;
    const int majors = int(scaleTop / 20);
    for (int i = 0; i <= majors * 4; ++i) {
        const float s = float(i) / float(majors * 4), a = a0 + sweep * s;
        const ImVec2 d(std::cos(a), std::sin(a));
        const bool major = i % 4 == 0;
        const float in = major ? R - 16 * k : R - 9 * k;
        dl->AddLine({c.x + d.x * in, c.y + d.y * in}, {c.x + d.x * (R - 3 * k), c.y + d.y * (R - 3 * k)}, g.A(ink, 1), (major ? 2.5f : 1.2f) * k);
        if (major && (i / 4) % (majors > 10 ? 2 : 1) == 0) {
            char num[12];
            std::snprintf(num, sizeof num, "%d", i / 4 * 20);
            Centred(dl, g.title, 19 * k, {c.x + d.x * (R - 32 * k), c.y + d.y * (R - 32 * k)}, g.A(ink, 1), num);
        }
    }
    Centred(dl, g.body, 12 * k, {c.x, c.y - R * 0.36f}, g.A(ink, 0.8f), g.Unit(), 1.5f * k);
    // rpm in a small odometer-like window under the hub
    {
        const float rf = std::clamp(g.rpm / g.top, 0.0f, 1.0f);
        char rpm[16];
        std::snprintf(rpm, sizeof rpm, "%d", int(std::lround(g.rpm / 50) * 50));
        const ImVec2 rc(c.x, c.y + R * 0.34f);
        dl->AddRectFilled({rc.x - 30 * k, rc.y - 11 * k}, {rc.x + 30 * k, rc.y + 11 * k}, g.A(IM_COL32(30, 28, 26, 255), 1), 2 * k);
        Centred(dl, g.title, 17 * k, rc, g.A(rf > 0.85f ? IM_COL32(255, 90, 70, 255) : IM_COL32(240, 232, 210, 255), 1), rpm);
        Centred(dl, g.body, 9 * k, {rc.x, rc.y + 19 * k}, g.A(ink, 0.7f), "RPM", 1.5f * k);
    }
    // gear window
    const std::string gear = g.Gear();
    if (!gear.empty()) {
        const ImVec2 wc(c.x, c.y + R * 0.66f);
        dl->AddRectFilled({wc.x - 17 * k, wc.y - 15 * k}, {wc.x + 17 * k, wc.y + 15 * k}, g.A(IM_COL32(20, 20, 20, 255), 1), 3 * k);
        Centred(dl, g.title, 24 * k, wc, g.A(g.r->gear == 0 ? IM_COL32(255, 80, 60, 255) : IM_COL32(255, 230, 170, 255), 1), gear.c_str());
    }
    // needle
    const float a = a0 + sweep * std::clamp(g.speed / scaleTop, 0.0f, 1.0f);
    const ImVec2 d(std::cos(a), std::sin(a)), n(-d.y, d.x);
    const ImVec2 tip(c.x + d.x * (R - 10 * k), c.y + d.y * (R - 10 * k));
    const ImVec2 b0(c.x + n.x * 4 * k - d.x * 16 * k, c.y + n.y * 4 * k - d.y * 16 * k), b1(c.x - n.x * 4 * k - d.x * 16 * k, c.y - n.y * 4 * k - d.y * 16 * k);
    dl->AddTriangleFilled({b0.x + 2 * k, b0.y + 3 * k}, {tip.x + 2 * k, tip.y + 3 * k}, {b1.x + 2 * k, b1.y + 3 * k}, g.A(IM_COL32(0, 0, 0, 255), 0.25f));
    dl->AddTriangleFilled(b0, tip, b1, g.A(IM_COL32(205, 28, 28, 255), 1));
    dl->AddCircleFilled(c, 10 * k, g.A(IM_COL32(30, 30, 32, 255), 1), 24);
    dl->AddCircle(c, 10 * k, g.A(chrome, 1), 24, 2 * k);
}

// "Neon Ring": one thin full ring filling clockwise with the rpm, glowing; speed inside, gear above it.
void DrawNeonRing(const Gauge& g) {
    ImDrawList* dl = g.dl;
    const float k = g.k, R = 92 * k;
    const ImVec2 c(g.w - R - 70 * k, g.h - R - 80 * k);
    const float f = std::clamp(g.rpm / g.top, 0.0f, 1.0f), a0 = -0.5f * kPi;
    dl->AddCircleFilled(c, R + 16 * k, g.A(IM_COL32(4, 4, 10, 255), 0.5f), 64);
    dl->AddCircle(c, R, g.A(kWhite, 0.10f), 96, 4 * k);
    for (int i = 0; i < int(g.top / 1000); ++i) {  // a tick every 1000 rpm, just inside the ring
        const float a = a0 + 2 * kPi * float(i) * 1000.0f / g.top;
        const ImVec2 d(std::cos(a), std::sin(a));
        dl->AddLine({c.x + d.x * (R - 9 * k), c.y + d.y * (R - 9 * k)}, {c.x + d.x * (R - 15 * k), c.y + d.y * (R - 15 * k)},
                    g.A(kWhite, 0.35f), 1.5f * k);
    }
    if (f > 0.003f) {
        const ImU32 col = f > 0.88f ? kRed : Mix(g.accB, g.accA, f / 0.88f);
        for (int layer = 0; layer < 3; ++layer) {  // glow: wide and faint to thin and bright
            const float wdt = (layer == 0 ? 16.0f : layer == 1 ? 9.0f : 4.0f) * k, al = layer == 0 ? 0.15f : layer == 1 ? 0.35f : 1.0f;
            dl->PathArcTo(c, R, a0, a0 + 2 * kPi * f, std::max(8, int(96 * f)));
            dl->PathStroke(g.A(col, al), 0, wdt);
        }
        const ImVec2 tip(c.x + std::cos(a0 + 2 * kPi * f) * R, c.y + std::sin(a0 + 2 * kPi * f) * R);
        dl->AddCircleFilled(tip, 4 * k, g.A(kWhite, 1), 16);
    }
    char num[16];
    std::snprintf(num, sizeof num, "%d", int(std::lround(g.speed)));
    Centred(dl, g.title, 60 * k, {c.x, c.y + 4 * k}, g.A(kWhite, 1), num);
    Centred(dl, g.body, 12 * k, {c.x, c.y + 38 * k}, g.A(IM_COL32(200, 200, 220, 255), 0.8f), g.Unit(), 2.5f * k);
    const std::string gear = g.Gear();
    if (!gear.empty()) {
        const ImVec2 gc(c.x, c.y - 42 * k);
        const ImU32 gcol = g.r->gear == 0 ? kRed : g.accA;
        dl->AddRectFilled({gc.x - 18 * k, gc.y - 13 * k}, {gc.x + 18 * k, gc.y + 13 * k}, g.A(gcol, 0.22f), 13 * k);
        dl->AddRect({gc.x - 18 * k, gc.y - 13 * k}, {gc.x + 18 * k, gc.y + 13 * k}, g.A(gcol, 0.9f), 13 * k, 0, 1.5f * k);
        Centred(dl, g.title, 22 * k, {gc.x, gc.y - 1 * k}, g.A(kWhite, 1), gear.c_str());
    }
}

void DrawStyle(ImDrawList* dl, float w, float h, int style, const Reading& r, float shownSpeed, float shownRpm, float fade, bool kmh,
               float size);

// A round gauge at the bottom right: RPM as a lit arc of segments (the menu's accents, red near the top), the speed
// in the middle, the gear in a badge in the arc's opening. Values ease toward the script thread's readings.
// Every style is drawn somewhere, then moved: the box around all it ever drew (since the style or size changed) goes
// into the chosen corner, the same distance from the edges for all of them. The box only grows, so a moving needle or
// a wider number never shifts the gauge.
void PlaceSpeedo(ImDrawList* dl, int v0, float w, float h, int key) {
    static float x0, y0, x1, y1;
    static int lastKey = -1;
    static double lastAt = 0;
    const int size = g_speedoSize.load(std::memory_order_relaxed), pos = g_speedoPos.load(std::memory_order_relaxed);
    key = key * 1000 + size;
    const double t = Now();
    if (key != lastKey || t - lastAt > 2 || dl->VtxBuffer.Size <= v0)
        x0 = y0 = 1e9f, x1 = y1 = -1e9f, lastKey = key;
    lastAt = t;
    for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
        const ImVec2 p = dl->VtxBuffer[i].pos;
        x0 = std::min(x0, p.x), y0 = std::min(y0, p.y), x1 = std::max(x1, p.x), y1 = std::max(y1, p.y);
    }
    if (x1 < x0)
        return;
    const float m = 40 * h / 1080.0f;
    float dx = (w - m) - x1, dy = (h - m) - y1;  // bottom right
    if (pos == 1)
        dx = w * 0.5f - (x0 + x1) * 0.5f;
    else if (pos == 2)
        dx = m - x0;
    else if (pos == 3)
        dy = m - y0;
    for (int i = v0; i < dl->VtxBuffer.Size; ++i)
        dl->VtxBuffer[i].pos.x += dx, dl->VtxBuffer[i].pos.y += dy;
}

// Script styles: picked like the others, remembered by name (scripts load after the menu values, and their order can
// change), in settings/speedo.ini.
namespace {
std::mutex g_styleMu;
std::vector<std::string> g_scriptStyles;
std::string g_wantStyle;  // a script style the player picked
bool g_wantRead = false;

std::filesystem::path StyleFile() { return core::Home() / "settings" / "speedo.ini"; }
void ReadWant() {
    if (g_wantRead)
        return;
    g_wantRead = true;
    std::ifstream f(StyleFile());
    std::string line;
    while (std::getline(f, line))
        if (line.rfind("ScriptStyle=", 0) == 0)
            g_wantStyle = line.substr(12);
}
void WriteWant() {
    std::ofstream f(StyleFile(), std::ios::trunc);
    f << "ScriptStyle=" << g_wantStyle << "\n";
}
}  // namespace

std::vector<std::string> SpeedoStyleNames() {
    std::lock_guard lk(g_styleMu);
    std::vector<std::string> all = kSpeedoStyles;
    all.insert(all.end(), g_scriptStyles.begin(), g_scriptStyles.end());
    return all;
}

void SetScriptSpeedoStyles(const std::vector<std::string>& names) {
    std::lock_guard lk(g_styleMu);
    ReadWant();
    const int cur = g_speedoStyle.load(), builtins = int(kSpeedoStyles.size());
    g_scriptStyles = names;
    if (!g_wantStyle.empty()) {
        auto it = std::find(names.begin(), names.end(), g_wantStyle);
        if (it != names.end())
            g_speedoStyle = builtins + int(it - names.begin());
        else if (cur >= builtins)
            g_speedoStyle = 0;  // its script is gone (it comes back when the script does)
    }
}

void SpeedoStylePicked() {
    std::lock_guard lk(g_styleMu);
    ReadWant();
    const int cur = g_speedoStyle.load(), builtins = int(kSpeedoStyles.size());
    const std::string want = cur >= builtins && cur - builtins < int(g_scriptStyles.size()) ? g_scriptStyles[size_t(cur - builtins)] : "";
    if (want != g_wantStyle) {
        g_wantStyle = want;
        WriteWant();
    }
}

int SpeedoScriptStyle() {
    if (!g_speedo.load(std::memory_order_relaxed))
        return -1;
    const int i = g_speedoStyle.load(std::memory_order_relaxed) - int(kSpeedoStyles.size());
    std::lock_guard lk(g_styleMu);
    return i >= 0 && i < int(g_scriptStyles.size()) ? i : -1;
}

bool SpeedoNow(SpeedoData& d) {
    Reading r;
    {
        std::lock_guard lk(g_mu);
        r = g_now;
    }
    if (r.at < 0 || Now() - r.at > 0.5 || !std::isfinite(r.speed))
        return false;
    d.speedMs = std::max(0.0f, r.speed), d.rpm = r.rpm >= 0 && std::isfinite(r.rpm) ? r.rpm : 0;
    d.top = std::ceil(std::max(7000.0f, r.maxRpm * 1.05f) / 1000.0f) * 1000.0f;
    d.gear = r.gear, d.gears = r.gears;
    return true;
}

void SpeedoFake(float speedMs, float rpm, float maxRpm, int gear, int gears) {
    std::lock_guard lk(g_mu);
    g_now = Reading{speedMs, rpm, maxRpm, gear, gears, 1e18};
    g_fake = true;
}

void DrawSpeedo(ImDrawList* dl, float w, float h) {
    if (!g_speedo.load(std::memory_order_relaxed) || !g_screenOk.load(std::memory_order_relaxed))
        return;
    Reading r;
    {
        std::lock_guard lk(g_mu);
        r = g_now;
    }
    static double lastDraw = 0;
    static float shownSpeed = 0, shownRpm = 0, fade = 0;
    const double t = Now();
    const float dt = float(std::clamp(t - lastDraw, 0.0, 0.1));
    lastDraw = t;
    const bool live = (r.at >= 0 && t - r.at < 0.5 && std::isfinite(r.speed)) || g_fake;
    if (g_fake)
        fade = 1, shownSpeed = r.speed, shownRpm = r.rpm;
    fade = std::clamp(fade + (live ? dt : -dt) * 5.0f, 0.0f, 1.0f);
    if (fade <= 0)
        return;
    const float ease = 1.0f - std::exp(-dt * 14.0f);
    if (live) {
        shownSpeed += (std::max(0.0f, r.speed) - shownSpeed) * ease;
        shownRpm += ((r.rpm >= 0 && std::isfinite(r.rpm) ? r.rpm : 0.0f) - shownRpm) * ease;
    }

    const bool kmh = g_speedoUnits.load(std::memory_order_relaxed) == 1;
    const float size = std::clamp(g_speedoSize.load(std::memory_order_relaxed), 50, 200) / 100.0f;
    const int style = g_speedoStyle.load(std::memory_order_relaxed);
    if (style >= int(kSpeedoStyles.size()))
        return;  // a script's style: Lua draws it (lua::Draw places it with PlaceSpeedo)
    const int v0 = dl->VtxBuffer.Size;
    DrawStyle(dl, w, h, style, r, shownSpeed, shownRpm, fade, kmh, size);
    PlaceSpeedo(dl, v0, w, h, style);
}

void DrawStyle(ImDrawList* dl, float w, float h, int style, const Reading& r, float shownSpeed, float shownRpm, float fade, bool kmh,
               float size) {
    if (style == 1) {
        DrawStreet(dl, w, h, r, shownSpeed, shownRpm, fade, kmh, size);
        return;
    }
    if (style >= 2) {
        Gauge g{dl, w, h, h / 1080.0f * size, fade, static_cast<ImFont*>(menu::TitleFont()), static_cast<ImFont*>(menu::BodyFont()),
                0, 0, &r, shownSpeed * (kmh ? 3.6f : 2.2369363f), shownRpm,
                std::ceil(std::max(7000.0f, r.maxRpm * 1.05f) / 1000.0f) * 1000.0f, kmh};
        if (!g.title)
            g.title = ImGui::GetFont();
        if (!g.body)
            g.body = ImGui::GetFont();
        uint32_t a = 0, b = 0;
        menu::Accents(a, b);
        g.accA = a, g.accB = b;
        if (style == 2)
            DrawMinimal(g);
        else if (style == 3)
            DrawRaceDash(g);
        else if (style == 4)
            DrawClassic(g);
        else
            DrawNeonRing(g);
        return;
    }
    const int speed = int(std::lround(shownSpeed * (kmh ? 3.6f : 2.2369363f)));
    const float k = h / 1080.0f * size, R = 104 * k;
    const ImVec2 c(w - R - 56 * k, h - R - 64 * k);
    ImFont* title = static_cast<ImFont*>(menu::TitleFont());
    ImFont* body = static_cast<ImFont*>(menu::BodyFont());
    if (!title)
        title = ImGui::GetFont();
    if (!body)
        body = ImGui::GetFont();
    uint32_t accA = 0, accB = 0;
    menu::Accents(accA, accB);

    // backdrop: soft dark disc with a faint rim
    dl->AddCircleFilled(c, R + 18 * k, Alpha(IM_COL32(8, 7, 16, 255), 0.88f * fade), 64);
    dl->AddCircle(c, R + 18 * k, Alpha(accB, 0.55f * fade), 64, 2.0f * k);
    dl->AddCircle(c, R + 22 * k, Alpha(IM_COL32(0, 0, 0, 255), 0.25f * fade), 64, 5.0f * k);

    // RPM arc: 270 degrees open at the bottom, scaled to the most this vehicle has shown (the game gives no redline)
    const float top = std::ceil(std::max(7000.0f, r.maxRpm * 1.05f) / 1000.0f) * 1000.0f;
    const float frac = std::clamp(shownRpm / top, 0.0f, 1.0f), red = 0.85f;
    constexpr float kPi = 3.14159265f;
    const float a0 = 0.75f * kPi, sweep = 1.5f * kPi;
    const int n = 54;
    const float gap = 0.18f * sweep / n;
    for (int i = 0; i < n; ++i) {
        const float s0 = float(i) / n, s1 = float(i + 1) / n;
        const bool lit = s0 < frac;
        ImU32 col;
        if (s0 >= red)
            col = lit ? IM_COL32(255, 56, 72, 255) : IM_COL32(255, 56, 72, 70);
        else
            col = lit ? Mix(accB, accA, s0 / red) : IM_COL32(255, 255, 255, 30);
        dl->PathArcTo(c, R, a0 + sweep * s0 + gap * 0.5f, a0 + sweep * s1 - gap * 0.5f, 4);
        dl->PathStroke(Alpha(col, float((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f * fade), 0, (lit ? 11.0f : 9.0f) * k);
    }
    // thousands: ticks and numbers inside the arc
    for (int i = 0; i <= int(top / 1000); ++i) {
        const float s = float(i) * 1000.0f / top, a = a0 + sweep * s;
        const ImVec2 dir(std::cos(a), std::sin(a));
        dl->AddLine({c.x + dir.x * (R - 12 * k), c.y + dir.y * (R - 12 * k)}, {c.x + dir.x * (R - 19 * k), c.y + dir.y * (R - 19 * k)},
                    Alpha(s >= red ? IM_COL32(255, 90, 100, 255) : IM_COL32(220, 215, 240, 255), 0.7f * fade), 2.0f * k);
        char num[12];
        std::snprintf(num, sizeof num, "%d", i);
        Centred(dl, body, 16 * k, {c.x + dir.x * (R - 32 * k), c.y + dir.y * (R - 32 * k)},
                Alpha(s >= red ? IM_COL32(255, 110, 120, 255) : IM_COL32(215, 210, 238, 255), 0.9f * fade), num);
    }
    // the arc's lit end glows
    if (frac > 0.005f) {
        const float a = a0 + sweep * frac;
        const ImVec2 tip(c.x + std::cos(a) * R, c.y + std::sin(a) * R);
        const ImU32 tc = frac >= red ? IM_COL32(255, 56, 72, 255) : Mix(accB, accA, frac / red);
        dl->AddCircleFilled(tip, 11 * k, Alpha(tc, 0.25f * fade), 24);
        dl->AddCircleFilled(tip, 5.5f * k, Alpha(IM_COL32(255, 255, 255, 255), 0.9f * fade), 24);
    }

    // speed and unit
    char num[16];
    std::snprintf(num, sizeof num, "%d", speed);
    Centred(dl, title, 66 * k, {c.x + 2 * k, c.y - 6 * k + 2 * k}, Alpha(IM_COL32(0, 0, 0, 255), 0.5f * fade), num);
    Centred(dl, title, 66 * k, {c.x, c.y - 6 * k}, Alpha(IM_COL32(248, 246, 255, 255), fade), num);
    Centred(dl, body, 14 * k, {c.x, c.y + 30 * k}, Alpha(IM_COL32(190, 182, 220, 255), 0.9f * fade), kmh ? "KM/H" : "MPH", 2.5f * k);

    // gear badge in the arc's opening
    if (r.gear >= 0 || r.gear == kNeutral) {
        char g[12];
        std::snprintf(g, sizeof g, "%s", GearText(r.gear).c_str());
        const ImVec2 gc(c.x, c.y + R * 0.80f);
        const float gr = 19 * k;
        const ImU32 fill = r.gear == 0 ? IM_COL32(255, 56, 72, 255) : accA;
        dl->AddCircleFilled(gc, gr + 4 * k, Alpha(fill, 0.25f * fade), 32);
        dl->AddCircleFilled(gc, gr, Alpha(Mix(fill, accB, 0.35f), fade), 32);
        Centred(dl, title, 27 * k, {gc.x, gc.y - 1 * k}, Alpha(IM_COL32(255, 255, 255, 255), fade), g);
    }
}

}  // namespace features
