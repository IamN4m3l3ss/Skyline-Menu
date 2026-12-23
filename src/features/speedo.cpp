#include "features/speedo.h"
#include "menu/input.h"

#include "core/core.h"
#include "features/skyline_radio.h"
#include "game/addresses.h"
#include "game/native_list.h"
#include "game/phone_call.h"
#include "game/prompts.h"
#include "game/screens.h"
#include "game/mem.h"
#include "game/title.h"
#include "menu/glow.h"
#include "menu/menu.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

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
    float fuel = -1, nitro = -1;  // 0..1 of the tank; -1 = none
    bool nitroOn = false;
    float boost = 0;  // turbo estimate, -1 (vacuum) .. 1 (full boost); see SpeedoStep
    float limitRpm = 0;  // the engine's rev limiter; 0 = not read (see SpeedoStep)
    bool bike = false;   // no boost estimate on two wheels
    float shiftRpm = 0;  // the gearbox's upshift point at full throttle; 0 = not read
    int induction = 0;   // fitted in the induction slot: 0 nothing (no boost gauge), 1 turbo, 2 supercharger
    float throttle = -2; // the engine's throttle, -1 (engine braking) .. 1 (floored); -2 = not read
};
std::mutex g_mu;
Reading g_now;
bool g_fake = false;
constexpr int kCallBanner = 1, kTextBanner = 2, kButtons = 3;
int g_fakeBanner = 0;          // dev preview
std::atomic<int> g_banner{0};  // the game's banner at the bottom right of the screen

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// A part of the vehicle from its component table: column 0x10 = gearbox (title+0x5056860), 0x12 = the part with nitro
// (title+0x50572A0: pool +0x120 base / +0x128 size; read by _HAS_NITROUS / IS_NITROUS_ACTIVE / _SET_NITROUS_LEVEL, all
// read offline 2026-12-21: +0xA4 level, +0xA8 capacity, +0xAC active byte). Each column's pool pair sits 0x10 further.
uint64_t Part(Handle veh, uint32_t column) {
    if (!g_ok)
        return 0;
    alignas(16) Handle ref = veh;
    uint64_t ent = g_entityFn(&ref), tab = 0, pool = 0, size = 0, base = 0;
    uint32_t id = 0, mul = 0;
    uint16_t slot = 0;
    if (!ent || !Rd(ent + 0x9C, id) || (id & 0x3E0000) != 0x40000 || !Rd(g_step, mul) || !Rd(g_slots, tab) || !tab)
        return 0;
    const uint64_t row = uint64_t((id & 0x1FFFF) * mul + column);
    const uint64_t at = 0x100 + uint64_t(column - 0x10) * 0x10;  // 0x10: +0x100, 0x12: +0x120 (both functions read)
    if (!Rd(tab + row * 2, slot) || slot == 0xFFFF || !Rd(g_pool, pool) || !pool || !Rd(pool + at + 8, size) ||
        !Rd(pool + at, base) || !base)
        return 0;
    return base + slot * size;
}
uint64_t Gearbox(Handle veh) { return Part(veh, 0x10); }
}  // namespace

float EngineThrottle(Handle veh) {  // the first engine entry's +0x44 (see SpeedoStep); -2 = not read
    uint64_t np = Part(veh, 0x12), e = 0;
    uint32_t n = 0;
    float thr = 0;
    if (np && Rd(np + 0xEC, n) && n >= 1 && n < 8 && Rd(np + 0xF0, e) && e && Rd(e + 0x44, thr) && std::isfinite(thr))
        return std::clamp(thr, -1.0f, 1.0f);
    return -2;
}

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
    // nor over the game's d-pad menus (radio / car, character, missions, camera): the state the game's own HUD steps back on
    // (0 and 2 seen). It is 2 as well while a text message (8 s) or button prompts show, and while dialling. So a
    // menu is: the state went up with the d-pad held, and it still is held. Without the state (another game version): the d-pad.
    uint32_t state = 0;
    static std::string why;
    const bool known = addr::Need({&addr::hud_wheel_state}, why) && Rd(addr::hud_wheel_state.at, state);
    const double now = core::Now();
    const bool held = now - input::DpadHeldAt() < 0.3, phone = screens::Shown(screens::kCellphone);
    static uint32_t before = 0;
    static bool menu = false;
    menu = state == 2 && held && !phone && (menu || before != 2);
    before = state;
    const bool wheel = screens::Shown(screens::kQuickSelect) || (known ? menu : now - input::DpadAt() < 0.5);
    // out of the way of the call banner (up: subtitles are in the middle) and of a text message or button prompts
    // (left, a text message further: only when A / B / X / Y is asked for and the phone's button isn't, it is just buttons).
    // The state outlives a wheel by some 70 ms, and some prompts only flash: it has to last a moment without a wheel first.
    static double clear = 0;
    static bool pads = false, notification = false;  // asked for since then (a single look can miss some)
    static std::vector<uint16_t> asked, all;
    if (state != 2 || wheel || phone)
        clear = now, pads = notification = false, all.clear();
    else if (prompts::Actions(asked)) {
        static uint16_t phoneId = 0, padIds[4]{};
        if (!phoneId) {
            phoneId = prompts::ActionId("INPUT_PHONE_NOTIFICATION_ACCEPT");
            for (int i = 0; const char* name : {"INPUT_CONTEXT_A", "INPUT_CONTEXT_B", "INPUT_CONTEXT_X", "INPUT_CONTEXT_Y"})
                padIds[i++] = prompts::ActionId(name);
        }
        for (uint16_t id : asked) {
            notification |= id && id == phoneId;
            pads |= id && phoneId && std::find(std::begin(padIds), std::end(padIds), id) != std::end(padIds);
            if (std::find(all.begin(), all.end(), id) == all.end())
                all.push_back(id);
        }
    }
    const int banner = phone_call::Going() ? kCallBanner : now - clear <= 0.3 ? 0 : pads && !notification ? kButtons : kTextBanner;
    g_banner = banner ? banner : g_fakeBanner;
#if SKYLINE_DEV
    if (static uint32_t was = 0; (state | banner << 8 | wheel << 16 | uint32_t(all.size()) << 20) != was) {
        was = state | banner << 8 | wheel << 16 | uint32_t(all.size()) << 20;
        std::string ids;
        for (uint16_t id : all)
            ids += " " + std::to_string(id);
        LOG_I("speedo: hud state %u%s%s, actions%s", state, wheel ? ", menu" : "",
              banner == kCallBanner ? ", call" : banner == kTextBanner ? ", text" : banner ? ", buttons" : "", ids.c_str());
    }
    screens::LogChanges();
#endif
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
        r.maxRpm = maxRpm, r.bike = bike;
        if (uint64_t gb = Gearbox(veh)) {
            // Shift points (recorded 2026-12-21 at 20 Hz while the owner drove): +0xC8 = upshift rpm
            // (6615 at full throttle, lower when gentle: 5949-6247), +0xCC = downshift rpm, higher per gear (4710 in 3rd ..
            // 5662 in 8th); every shift followed its crossing. Kept: the highest +0xC8 seen in this vehicle (full throttle).
            static uint64_t shiftOf = 0;
            static float shiftMax = 0;
            if (gb != shiftOf)
                shiftOf = gb, shiftMax = 0;
            if (float up = 0; Rd(gb + 0xC8, up) && std::isfinite(up) && up > 1000 && up < 25000 && up > shiftMax)
                shiftMax = up;
            r.shiftRpm = shiftMax;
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
        // Fuel: (tank size, level), confirmed by Refuel's log lines. Nitro: the part's level and capacity.
        if (float size = 0, level = 0; Call(N_FUEL, Args().h(veh).p(&size).p(&level)) && size > 0)
            r.fuel = std::clamp(level / size, 0.0f, 1.0f);
        if (uint64_t np = Part(veh, 0x12)) {
            // Rev limiter (read 2026-12-21): the rpm native sums engine entry +0x34 (shaft speed, rad/s) x 9.5493 (60 / 2 pi)
            // over [part+0xF0] (count +0xEC, 0x120 each). The first entry holds +0x74 idle (900 rpm), +0x70 the limiter
            // (7250: free revs stopped there exactly; a scooter's 7800 peaked at 7707). +0x78.. vary without a pattern (8081 on
            // one car, 167 on the scooter): not a ceiling.
            if (uint32_t n = 0; Rd(np + 0xEC, n) && n >= 1 && n < 8) {
                uint64_t e = 0;
                float lim = 0, idle = 0;
                // +0x44 = throttle (read live 2026-12-21: 1.0 floored, 0.29 / 0.62 part, -1 engine braking, about -0.9 idle);
                // +0x3C = engine torque (about 880 floored at 6000 rpm, -11 idle, -70 engine braking).
                if (float thr = 0; Rd(np + 0xF0, e) && e && Rd(e + 0x44, thr) && std::isfinite(thr))
                    r.throttle = std::clamp(thr, -1.0f, 1.0f);
                if (Rd(np + 0xF0, e) && Rd(e + 0x70, lim) && Rd(e + 0x74, idle) && std::isfinite(lim) && std::isfinite(idle)) {
                    lim *= 9.549297f, idle *= 9.549297f;
                    if (lim > 2000 && lim < 25000 && idle > 100 && idle < lim)
                        r.limitRpm = lim;
                }
            }
            float level = 0, cap = 0;
            uint8_t on = 0;
            if (Rd(np + 0xA4, level) && Rd(np + 0xA8, cap) && cap > 0 && std::isfinite(level))
                r.nitro = std::clamp(level / cap, 0.0f, 1.0f), r.nitroOn = Rd(np + 0xAC, on) && on;
#if SKYLINE_DEV
            // Rev limit research (2026-12-21): the engine part of each vehicle, for reading it live.
            // The rpm native sums entry +0x34 (rad/s) x a constant over the entries at [part+0xF0] (count +0xEC, 0x120 each).
            static uint64_t loggedPart = 0;
            if (np != loggedPart) {
                uint32_t n = 0;
                uint64_t arr = 0;
                Rd(np + 0xEC, n), Rd(np + 0xF0, arr);
                float v[2]{}, t[2]{}, sh[2]{};  // t: +0x84 / +0x90, set only on the first car of three (turbo? unproven)
                const uint64_t gbx = Gearbox(veh);
                Rd(arr + 0x70, v[0]), Rd(arr + 0x74, v[1]), Rd(arr + 0x84, t[0]), Rd(arr + 0x90, t[1]);
                if (gbx)
                    Rd(gbx + 0xC8, sh[0]), Rd(gbx + 0xCC, sh[1]);
                loggedPart = np, LOG_I("speedo engine: part %llx, %u entries; rpm limiter %.0f idle %.0f, up %.0f down %.0f; +84 %.4g +90 %.4g; "
                                       "gearbox %llx", (unsigned long long)np, n, v[0] * 9.549297f, v[1] * 9.549297f, sh[0], sh[1], t[0], t[1],
                                       (unsigned long long)gbx);
            }
#endif
        }
        // Forced induction: the induction mod slot (joaat "induction"; read live 2026-12-21 on the owner's car: Turbo Upgrade
        // 03B0DBD7; Supercharger Upgrade A543027C, both after Save Garage's item list, facts only). Checked once a second.
        static Handle indOf{};
        static double indAt = 0;
        static int ind = 0;
        const double now = Now();
        if (!(indOf == veh) || now - indAt > 1.0) {
            const uint32_t item = uint32_t(CallInt(N_GET_MOD_ITEM_IN_SLOT, Args().h(veh).i(int32_t(0xDA2AA669u)), 0));
            ind = item == 0x03B0DBD7u ? 1 : item == 0xA543027Cu ? 2 : 0, indOf = veh, indAt = now;
        }
        r.induction = ind;
        // Boost: the game keeps no pressure (none found), so it is made from the engine's own throttle and revs: a turbo
        // builds with throttle once the revs are up and lags (spool), a supercharger follows at once; off throttle = vacuum.
        static float boost = 0;
        static double lastAt = 0;
        const float dt = float(std::clamp(now - lastAt, 0.001, 0.2));
        lastAt = now;
        const float rf = std::clamp(r.rpm / (r.limitRpm > 0 ? r.limitRpm : std::max(5000.0f, maxRpm)), 0.0f, 1.0f);
        const float thr = r.throttle > -2 ? r.throttle : 0.0f;
        const float spool = ind == 2 ? std::clamp(rf * 1.15f, 0.0f, 1.0f) : std::clamp((rf - 0.25f) / 0.45f, 0.0f, 1.0f);
        const float want = thr > 0.05f ? -0.25f + 1.25f * thr * spool : -0.6f;
        const float rate = ind == 2 ? 10.0f : want > boost ? 2.2f : 6.0f;
        boost += (want - boost) * (1 - std::exp(-dt * rate));
        r.boost = boost;
        r.at = now;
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
// c with its own alpha times a
ImU32 Alpha(ImU32 c, float a) {
    const float own = float((c >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
    return (c & ~IM_COL32_A_MASK) | (ImU32(std::clamp(a * own, 0.0f, 1.0f) * 255 + 0.5f) << IM_COL32_A_SHIFT);
}
// The colours a style draws with: its own, the menu's accents (main and second), or all picked (Speedometer > Colours).
struct Colours { ImU32 main, second, red, text, nos, fuel, boost, face, revs; };
Colours StyleColours(int style) {
    const ImU32 red = IM_COL32(255, 52, 64, 255), white = IM_COL32(255, 255, 255, 255), nos = IM_COL32(60, 225, 110, 255);
    uint32_t a = 0, b = 0;
    menu::Accents(a, b);
    switch (style) {
    case 0: return {IM_COL32(245, 246, 250, 255), IM_COL32(255, 44, 92, 255), IM_COL32(255, 44, 92, 255), white, nos, white,
                    IM_COL32(120, 200, 255, 255), IM_COL32(0, 0, 0, 255), IM_COL32(245, 246, 250, 255)};                // Sport
    case 1: return {IM_COL32(60, 170, 255, 255), IM_COL32(255, 120, 40, 255), IM_COL32(255, 56, 72, 255), IM_COL32(240, 250, 255, 255),
                    nos, IM_COL32(255, 120, 40, 255), IM_COL32(60, 170, 255, 255), IM_COL32(16, 34, 62, 255),
                    IM_COL32(60, 170, 255, 255)};                                                                        // Street
    case 3: return {IM_COL32(255, 150, 30, 255), IM_COL32(70, 140, 255, 255), red, white, nos, white, IM_COL32(255, 150, 30, 255),
                    IM_COL32(22, 22, 25, 255), IM_COL32(40, 230, 90, 255)};                                              // Race Dash
    case 4: return {IM_COL32(255, 112, 24, 255), IM_COL32(255, 232, 180, 255), IM_COL32(200, 30, 30, 255), IM_COL32(255, 232, 180, 255),
                    nos, IM_COL32(255, 112, 24, 255), IM_COL32(255, 112, 24, 255), IM_COL32(24, 24, 26, 255),
                    IM_COL32(255, 112, 24, 255)};                                                                        // Classic
    case 5: return {IM_COL32(40, 160, 255, 255), IM_COL32(255, 255, 255, 255), red, IM_COL32(200, 230, 255, 255), nos,
                    IM_COL32(40, 160, 255, 255), IM_COL32(40, 160, 255, 255), IM_COL32(18, 30, 52, 255),
                    IM_COL32(200, 230, 255, 255)};                                                                       // Tuner
    default: return {a, b, red, white, nos, white, a, IM_COL32(0, 0, 0, 255), a};                                        // Minimal
    }
}
Colours Palette(int style) {
    const int src = g_speedoColours.load(std::memory_order_relaxed);
    if (src == 2)
        return {g_speedoMain.get(), g_speedoSecond.get(), g_speedoRed.get(), g_speedoText.get(), g_speedoNos.get(), g_speedoFuelC.get(),
                g_speedoBoost.get(), g_speedoFace.get(), g_speedoRevs.get()};
    Colours c = StyleColours(style);
    if (src == 1) {
        uint32_t a = 0, b = 0;
        menu::Accents(a, b);
        if (c.revs == c.main)
            c.revs = a;
        c.main = a, c.second = b, c.boost = a;
    }
    return c;
}
}  // namespace



// ------------------------------------------------------------------ the styles (2026-12-21, all original drawings)
// Every style draws around its own centre; PlaceSpeedo scales the result to one size and moves it into the corner.
constexpr float kPi = 3.14159265f;
const ImU32 kRed = IM_COL32(255, 52, 64, 255), kWhite = IM_COL32(255, 255, 255, 255), kBlack = IM_COL32(0, 0, 0, 255);
const ImU32 kNitro = IM_COL32(60, 225, 110, 255), kLow = IM_COL32(255, 70, 60, 255);

// The box a style is laid out in (its real parts, not glows or shades): placing and sizing go by it.
ImVec4 g_styleBox;
bool g_styleBoxSet = false;
float g_styleWeight = 1;  // how big a style comes out against the others (1 = the round dials)
void Frame(ImVec2 c, float k, float l, float t, float r, float b, float weight = 1) {
    g_styleBox = {c.x + l * k, c.y + t * k, c.x + r * k, c.y + b * k}, g_styleBoxSet = true, g_styleWeight = weight;
}

// The scale's top: the next 1000 above the rev limiter (7250 -> 8000, 7800 -> 8000), else above the highest revs seen.
float ScaleTop(const Reading& r) {
    const float lim = r.limitRpm > 0 ? r.limitRpm + 150.0f : r.maxRpm * 1.05f;
    return std::ceil(std::max(r.limitRpm > 0 ? 3000.0f : 7000.0f, lim) / 1000.0f) * 1000.0f;
}

// rgb times f (f > 1 goes toward white), alpha kept
ImU32 Shade(ImU32 c, float f) {
    if (f > 1)
        return Mix(c, (c & IM_COL32_A_MASK) | 0x00FFFFFF, std::min(f - 1, 1.0f));
    auto ch = [&](int sh) { return ImU32(float((c >> sh) & 0xFF) * std::max(f, 0.0f)) << sh; };
    return ch(0) | ch(8) | ch(16) | (c & IM_COL32_A_MASK);
}
struct Gauge {
    ImDrawList* dl;
    float k, fade;
    ImFont *num, *label;  // numbers (condensed bold), small labels (condensed semibold)
    ImU32 main, second;
    const Reading* r;
    float speed, rpm, top;  // speed in the chosen unit; rpm and its scale
    bool kmh, turbo, nitro, fuel;  // extras to show (wanted and the vehicle has them)
    ImU32 red = 0, text = 0, nos = 0, fuelC = 0, boost = 0, face = 0, revs = 0;  // the rest of the palette (Colours)
    ImU32 FuelC() const { return r->fuel < 0.15f ? red : fuelC; }
    // the face's two shades: the colour in the middle, near black at the rim
    ImU32 FaceIn(float a = 1) const { return A(face, a); }
    ImU32 FaceOut(float a = 1) const { return A(Shade(face, 0.15f), a); }
    ImU32 A(ImU32 c, float a = 1) const { return Alpha(c, a * fade); }
    // A soft drop shadow (text, needles, under the dial): the Shadow amount and colour of the menu. Drawn with glow::Plain.
    float shadowAmt = 1;
    ImU32 shadowRgb = IM_COL32(0, 0, 0, 255);
    ImU32 Shadow(float a) const { return Alpha(shadowRgb, a * fade * shadowAmt); }
    const char* Unit() const { return kmh ? "KM/H" : "MPH"; }
    std::string Gear() const { return GearText(r->gear); }
    std::string GearOr() const { const std::string s = Gear(); return s.empty() ? "-" : s; }
    float Rf() const { return std::clamp(rpm / top, 0.0f, 1.02f); }
    // red from the gearbox's upshift point, else 7 % under the limiter, else the old guess
    float RedAt() const {
        if (r->shiftRpm > 0 && (r->limitRpm <= 0 || r->shiftRpm < r->limitRpm))
            return std::clamp(r->shiftRpm / top, 0.5f, 0.98f);
        return r->limitRpm > 0 ? std::clamp(r->limitRpm * 0.93f / top, 0.5f, 0.98f) : std::clamp((top - 1500.0f) / top, 0.78f, 0.9f);
    }
    bool Reverse() const { return r->gear == 0; }
    bool Redline() const { return Rf() >= RedAt(); }
    int Speed() const { return std::clamp(int(std::lround(speed)), 0, 999); }
    float Pulse(float hz = 2.0f) const { return 0.5f + 0.5f * std::sin(float(Now()) * hz * 2 * kPi); }
};

// ---- basics
ImVec2 Dir(float a) { return {std::cos(a), std::sin(a)}; }
ImVec2 At(ImVec2 c, float a, float rad) { return {c.x + std::cos(a) * rad, c.y + std::sin(a) * rad}; }
void Arc(ImDrawList* dl, ImVec2 c, float rad, float a0, float a1, float th, ImU32 col) {  // either direction
    if (std::fabs(a1 - a0) < 0.002f)
        return;
    dl->PathArcTo(c, rad, a0, a1, std::max(6, int(std::fabs(a1 - a0) * 40)));
    dl->PathStroke(col, 0, th);
}
void Tick(ImDrawList* dl, ImVec2 c, float a, float r0, float r1, float th, ImU32 col) { dl->AddLine(At(c, a, r0), At(c, a, r1), col, th); }
void Shear(ImDrawList* dl, int v0, float mid, float shear) {
    if (shear != 0)
        for (int i = v0; i < dl->VtxBuffer.Size; ++i)
            dl->VtxBuffer[i].pos.x += (mid - dl->VtxBuffer[i].pos.y) * shear;
}
// text placed by an anchor: ax / ay 0 = left / top, 0.5 = middle, 1 = right / bottom
void Txt(ImDrawList* dl, ImFont* f, float size, ImVec2 p, ImU32 col, const char* s, float ax = 0.5f, float ay = 0.5f, float shear = 0,
         float spacing = 0) {
    ImVec2 sz = f->CalcTextSizeA(size, FLT_MAX, 0, s);
    const size_t n = std::strlen(s);
    if (spacing != 0 && n > 1)
        sz.x += spacing * float(n - 1);
    ImVec2 at(p.x - sz.x * ax, p.y - sz.y * ay);
    const int v0 = dl->VtxBuffer.Size;
    if (spacing == 0)
        dl->AddText(f, size, at, col, s);
    else
        for (const char* q = s; *q; ++q) {
            const char one[2] = {*q, 0};
            dl->AddText(f, size, at, col, one);
            at.x += f->CalcTextSizeA(size, FLT_MAX, 0, one).x + spacing;
        }
    Shear(dl, v0, p.y - sz.y * ay + sz.y * 0.5f, shear);
}
// small text with a soft dark shadow (readable on any background)
void Label(const Gauge& g, float size, ImVec2 p, ImU32 col, const char* s, float ax = 0.5f, float ay = 0.5f, float shear = 0, float spacing = 0) {
    const ImVec2 sz = g.label->CalcTextSizeA(size, FLT_MAX, 0, s);
    {
        glow::Plain plain;
        glow::Text(g.dl, g.label, size, {p.x - sz.x * ax + 1 * g.k, p.y - sz.y * ay + 1.5f * g.k}, g.Shadow(0.75f), s, shear);
    }
    Txt(g.dl, g.label, size, p, col, s, ax, ay, shear, spacing);
}
// Big numbers: a vertical gradient (top -> bottom), a dark outline, and optionally a coloured glow behind.
void Fancy(const Gauge& g, ImFont* f, float size, ImVec2 p, const char* s, ImU32 top, ImU32 bottom, float ax = 0.5f, float ay = 0.5f,
           float shear = 0, float outline = 0, ImU32 glowCol = 0) {
    ImDrawList* dl = g.dl;
    const ImVec2 sz = f->CalcTextSizeA(size, FLT_MAX, 0, s);
    const ImVec2 at(p.x - sz.x * ax, p.y - sz.y * ay);
    const float mid = at.y + sz.y * 0.5f;
    {
        glow::Plain plain;
        glow::Text(dl, f, size, {at.x + size * 0.03f, at.y + size * 0.05f}, g.Shadow(0.6f), s, shear);  // drop shadow
    }
    if (glowCol & IM_COL32_A_MASK)
        glow::Text(dl, f, size, at, glowCol, s, shear);
    if (outline > 0)
        for (int i = 0; i < 8; ++i) {
            const int v0 = dl->VtxBuffer.Size;
            const ImVec2 o = Dir(float(i) * kPi / 4);
            dl->AddText(f, size, {at.x + o.x * outline, at.y + o.y * outline}, g.A(kBlack, 0.85f), s);
            Shear(dl, v0, mid, shear);
        }
    const int v0 = dl->VtxBuffer.Size;
    dl->AddText(f, size, at, top, s);
    const float y0 = at.y + sz.y * 0.15f, y1 = at.y + sz.y * 0.9f;  // the glyphs' body, not the line's padding
    for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v = dl->VtxBuffer[i];
        v.col = Mix(top, bottom, std::clamp((v.pos.y - y0) / (y1 - y0), 0.0f, 1.0f));
    }
    Shear(dl, v0, mid, shear);
}

// ---- shapes with per-vertex colour
// A band between radii r0 and r1 from a0 to a1, coloured per vertex: col(angle, 0 inner / 1 outer).
template <class F>
void Band(ImDrawList* dl, ImVec2 c, float r0, float r1, float a0, float a1, F col) {
    const int segs = std::clamp(int(std::fabs(a1 - a0) * std::max(r1, 20.0f) / 6.0f), 8, 240);
    const ImVec2 uv = ImGui::GetDrawListSharedData()->TexUvWhitePixel;
    dl->PrimReserve(segs * 6, (segs + 1) * 2);
    const ImDrawIdx base = ImDrawIdx(dl->_VtxCurrentIdx);
    for (int i = 0; i <= segs; ++i) {
        const float a = a0 + (a1 - a0) * float(i) / float(segs);
        dl->PrimWriteVtx(At(c, a, r0), uv, col(a, 0));
        dl->PrimWriteVtx(At(c, a, r1), uv, col(a, 1));
    }
    for (int i = 0; i < segs; ++i) {
        const ImDrawIdx q = ImDrawIdx(base + i * 2);
        dl->PrimWriteIdx(q), dl->PrimWriteIdx(ImDrawIdx(q + 1)), dl->PrimWriteIdx(ImDrawIdx(q + 3));
        dl->PrimWriteIdx(q), dl->PrimWriteIdx(ImDrawIdx(q + 3)), dl->PrimWriteIdx(ImDrawIdx(q + 2));
    }
}
// a disc darker or lighter toward the rim, with a smooth edge
void Disc(const Gauge& g, ImVec2 c, float R, ImU32 inner, ImU32 outer) {
    Band(g.dl, c, 0, R, 0, 2 * kPi, [&](float, int o) { return o ? outer : inner; });
    g.dl->AddCircle(c, R - 0.5f, outer, 96, 1.2f);
}
// Metal: lit from above (bright at the top, dark at the bottom, a second glint at the upper left).
ImU32 MetalAt(ImU32 base, float a) {
    const float up = -std::sin(a);  // 1 at the top of the screen
    const float glint = std::pow(std::max(0.0f, std::cos(a + 0.72f * kPi)), 12.0f);
    return Shade(base, 0.55f + 0.6f * (up * 0.5f + 0.5f) + glint * 0.8f);
}
void MetalRing(const Gauge& g, ImVec2 c, float r0, float r1, float a0, float a1, ImU32 base) {
    Band(g.dl, c, r0, r1, a0, a1, [&](float a, int o) { return g.A(MetalAt(base, a + (o ? 0 : kPi)), 1); });  // inner edge lit the other way: a bevel
    Arc(g.dl, c, r1, a0, a1, 1.2f * g.k, g.A(kBlack, 0.5f));
    Arc(g.dl, c, r0, a0, a1, 1.2f * g.k, g.A(kBlack, 0.5f));
}
// a soft glass sheen over the upper part of a dial
void Glass(const Gauge& g, ImVec2 c, float R, float strength = 1) {
    Band(g.dl, c, R * 0.45f, R * 0.97f, 1.08f * kPi, 1.92f * kPi, [&](float a, int o) {
        const float s = std::sin((a - 1.08f * kPi) / (0.84f * kPi) * kPi);  // 0 at the ends
        return g.A(kWhite, (o ? 0.10f : 0.0f) * s * strength);
    });
}
// a convex polygon filled with a vertical gradient, with an optional edge
void Panel(const Gauge& g, const ImVec2* pts, int n, ImU32 top, ImU32 bottom, ImU32 edge = 0, float edgeTh = 0) {
    ImDrawList* dl = g.dl;
    float y0 = 1e9f, y1 = -1e9f;
    for (int i = 0; i < n; ++i)
        y0 = std::min(y0, pts[i].y), y1 = std::max(y1, pts[i].y);
    const ImVec2 uv = ImGui::GetDrawListSharedData()->TexUvWhitePixel;
    dl->PrimReserve((n - 2) * 3, n);
    const ImDrawIdx base = ImDrawIdx(dl->_VtxCurrentIdx);
    for (int i = 0; i < n; ++i)
        dl->PrimWriteVtx(pts[i], uv, Mix(top, bottom, (pts[i].y - y0) / std::max(1.0f, y1 - y0)));
    for (int i = 1; i < n - 1; ++i)
        dl->PrimWriteIdx(base), dl->PrimWriteIdx(ImDrawIdx(base + i)), dl->PrimWriteIdx(ImDrawIdx(base + i + 1));
    dl->AddPolyline(pts, n, edge ? edge : Mix(top, bottom, 0.5f), ImDrawFlags_Closed, edge ? edgeTh : 1.0f);
}
// a tapered needle, lit on one half and shaded on the other, with a soft shadow
void Needle(ImDrawList* dl, ImVec2 c, float a, float len, float tail, float w, ImU32 col) {
    const ImVec2 d = Dir(a), n(-d.y, d.x);
    const ImVec2 pts[4] = {{c.x - d.x * tail + n.x * w * 0.6f, c.y - d.y * tail + n.y * w * 0.6f},
                           {c.x + d.x * len + n.x * w * 0.18f, c.y + d.y * len + n.y * w * 0.18f},
                           {c.x + d.x * len - n.x * w * 0.18f, c.y + d.y * len - n.y * w * 0.18f},
                           {c.x - d.x * tail - n.x * w * 0.6f, c.y - d.y * tail - n.y * w * 0.6f}};
    dl->AddConvexPolyFilled(pts, 4, col);
}
void Needle3D(const Gauge& g, ImVec2 c, float a, float len, float tail, float w, ImU32 col, float glowA = 0) {
    ImDrawList* dl = g.dl;
    const ImVec2 d = Dir(a), n(-d.y, d.x);
    Needle(dl, {c.x + 2 * g.k, c.y + 4 * g.k}, a, len, tail, w, g.Shadow(0.35f));
    if (glowA > 0)
        glow::Line(dl, At(c, a, -tail), At(c, a, len), w * 1.4f, g.A(col, glowA));
    const ImVec2 back = {c.x - d.x * tail, c.y - d.y * tail}, tip = {c.x + d.x * len, c.y + d.y * len};
    const ImVec2 l = {back.x + n.x * w * 0.6f, back.y + n.y * w * 0.6f}, r = {back.x - n.x * w * 0.6f, back.y - n.y * w * 0.6f};
    dl->AddTriangleFilled(back, l, tip, g.A(Shade(col, 1.25f)));
    dl->AddTriangleFilled(back, tip, r, g.A(Shade(col, 0.78f)));
}
// A needle that leaves a short fading trail when it moves fast (each caller keeps its own).
struct Trail {
    float a[5]{};
    bool init = false;
    void Draw(const Gauge& g, ImVec2 c, float now, float len, float w, ImU32 col) {
        if (!init)
            std::fill(std::begin(a), std::end(a), now), init = true;
        for (int i = 4; i > 0; --i)
            a[i] = a[i - 1];
        a[0] = now;
        for (int i = 4; i >= 1; --i)
            if (std::fabs(a[i] - now) > 0.01f)
                Needle(g.dl, c, a[i], len, 0, w, g.A(col, 0.10f * float(5 - i) / 4));
    }
};
// a metallic hub: a lit disc with a dark centre
void Hub(const Gauge& g, ImVec2 c, float r, ImU32 ring) {
    Band(g.dl, c, 0, r, 0, 2 * kPi, [&](float a, int o) { return g.A(o ? MetalAt(IM_COL32(150, 155, 165, 255), a) : IM_COL32(230, 232, 238, 255)); });
    g.dl->AddCircle(c, r, g.A(ring), 32, 1.8f * g.k);
    g.dl->AddCircleFilled(c, r * 0.38f, g.A(IM_COL32(20, 22, 28, 255)), 16);
}
// boost -1..1 to a 0..1 dial position, 0 boost at 35 %
float BoostPos(float b) { return b < 0 ? 0.35f * (1 + std::max(b, -1.0f)) : 0.35f + 0.65f * std::min(b, 1.0f); }


// ------------------------------------------------------------------ shared by several styles
// An arc of width th with round ends (a0 to a1, either order). One strip across the shape from the start cap's tip over
// the arc to the end cap's tip (no overlapping triangles: see-through colours stay even), with a 1 px soft edge.
// An arc band with round ends and a 1 px soft edge; its centre line, half width and colour may change along it
// (rad(a), half(a), col(a)). One strip, no overlaps, so see-through colours stay even.
template <class FR, class FH, class FC>
void RoundArcV(ImDrawList* dl, ImVec2 c, float a0, float a1, FR rad, FH half, FC col) {
    if (a1 < a0)
        std::swap(a0, a1);
    if ((a1 - a0) * rad(a0) < 0.5f)
        return;
    struct Pair { ImVec2 a, b, na, nb; ImU32 col; };  // outer / inner point, their outward normals, colour
    std::vector<Pair> ps;
    const int caps = 6, segs = std::clamp(int((a1 - a0) * rad(a0) / 4.0f), 4, 160);
    auto cap = [&](float at, float dir, float f) {  // dir -1 behind a0, +1 ahead of a1; f 0 (edge) .. pi/2 (tip)
        const float h = half(at);
        const ImVec2 p = At(c, at, rad(at)), r = Dir(at), t(-r.y * dir, r.x * dir);
        const ImVec2 na(std::cos(f) * r.x + std::sin(f) * t.x, std::cos(f) * r.y + std::sin(f) * t.y);
        const ImVec2 nb(-std::cos(f) * r.x + std::sin(f) * t.x, -std::cos(f) * r.y + std::sin(f) * t.y);
        ps.push_back({{p.x + na.x * h, p.y + na.y * h}, {p.x + nb.x * h, p.y + nb.y * h}, na, nb, col(at)});
    };
    for (int i = caps; i > 0; --i)
        cap(a0, -1, 0.5f * kPi * float(i) / float(caps));
    for (int i = 0; i <= segs; ++i) {
        const float a = a0 + (a1 - a0) * float(i) / float(segs), h = half(a), rr = rad(a);
        const ImVec2 r = Dir(a);
        ps.push_back({At(c, a, rr + h), At(c, a, rr - h), r, {-r.x, -r.y}, col(a)});
    }
    for (int i = 1; i <= caps; ++i)
        cap(a1, 1, 0.5f * kPi * float(i) / float(caps));
    const ImVec2 uv = ImGui::GetDrawListSharedData()->TexUvWhitePixel;
    const float aa = 1.0f;
    const int n = int(ps.size());
    dl->PrimReserve((n - 1) * 18, n * 4);
    const ImDrawIdx base = ImDrawIdx(dl->_VtxCurrentIdx);
    for (const Pair& q : ps) {
        const ImU32 clear = q.col & ~IM_COL32_A_MASK;
        dl->PrimWriteVtx(q.a, uv, q.col);
        dl->PrimWriteVtx(q.b, uv, q.col);
        dl->PrimWriteVtx({q.a.x + q.na.x * aa, q.a.y + q.na.y * aa}, uv, clear);
        dl->PrimWriteVtx({q.b.x + q.nb.x * aa, q.b.y + q.nb.y * aa}, uv, clear);
    }
    auto quad = [&](int i0, int i1, int i2, int i3) {
        dl->PrimWriteIdx(ImDrawIdx(base + i0)), dl->PrimWriteIdx(ImDrawIdx(base + i1)), dl->PrimWriteIdx(ImDrawIdx(base + i2));
        dl->PrimWriteIdx(ImDrawIdx(base + i0)), dl->PrimWriteIdx(ImDrawIdx(base + i2)), dl->PrimWriteIdx(ImDrawIdx(base + i3));
    };
    for (int i = 0; i + 1 < n; ++i) {
        const int u = i * 4, v = u + 4;  // A B Af Bf
        quad(u, u + 1, v + 1, v);          // the band
        quad(u + 2, u, v, v + 2);          // outer soft edge
        quad(u + 1, u + 3, v + 3, v + 1);  // inner soft edge
    }
}
void RoundArc(ImDrawList* dl, ImVec2 c, float rad, float a0, float a1, float th, ImU32 col) {
    RoundArcV(dl, c, a0, a1, [rad](float) { return rad; }, [th](float) { return th * 0.5f; }, [col](float) { return col; });
}
// A filled arc from b0 toward b1 (either direction), round ends: a dark track, the faint unfilled part, the filled part.
void ArcFill(const Gauge& g, ImVec2 c, float rad, float b0, float b1, float t, float th, ImU32 col, bool glowOn) {
    RoundArc(g.dl, c, rad, b0, b1, th + 3 * g.k, g.A(kBlack, 0.55f));
    RoundArc(g.dl, c, rad, b0, b1, th, g.A(col, 0.16f));
    const float e = b0 + (b1 - b0) * std::clamp(t, 0.0f, 1.0f);
    if (std::fabs(e - b0) < 0.01f)
        return;
    if (glowOn)
        glow::Arc(g.dl, c, rad, b0, e, th * 2.2f, g.A(col, 0.85f));
    RoundArc(g.dl, c, rad, b0, e, th, g.A(col));
}
// the points of a rounded rectangle, clockwise from the top left
std::vector<ImVec2> RoundPts(ImVec2 a, ImVec2 b, float r) {
    std::vector<ImVec2> pts;
    const ImVec2 cs[4] = {{a.x + r, a.y + r}, {b.x - r, a.y + r}, {b.x - r, b.y - r}, {a.x + r, b.y - r}};
    for (int q = 0; q < 4; ++q)
        for (int i = 0; i <= 6; ++i) {
            const float t = kPi + 0.5f * kPi * float(q) + 0.5f * kPi * float(i) / 6;
            pts.push_back({cs[q].x + std::cos(t) * r, cs[q].y + std::sin(t) * r});
        }
    return pts;
}

// ------------------------------------------------------------------ Street (the owner's blue neon glass dial, with depth)
// Same layout as before: neon rim over the scale, ticks lit up to the needle, the LCD speed box in the dial's opening and
// the MT gear box beside it. Added: a glass face with depth, a bevelled rim, a 3D needle, inset LCDs with lit digits.
// A small dial's rim, left out where it runs into a bigger dial (centre c, radius avoid): fn(a0, a1) per visible piece.
template <class F>
void RimOutside(ImVec2 tc, float rr, ImVec2 c, float avoid, F fn) {
    const int n = 180;
    float start = 0;
    bool on = false;
    for (int i = 0; i <= n; ++i) {
        const float a = 2 * kPi * float(i) / float(n);
        const ImVec2 p = At(tc, a, rr);
        const bool out = i < n && std::hypot(p.x - c.x, p.y - c.y) > avoid;
        if (out && !on)
            start = a, on = true;
        else if (!out && on)
            fn(start, a), on = false;
    }
}
void DrawStreet(const Gauge& g, ImVec2 c) {
    ImDrawList* dl = g.dl;
    const float k = g.k, R = 135 * k;
    const ImU32 neon = g.main, warm = g.second, neon2 = Mix(neon, kWhite, 0.55f), hot = g.red;
    const ImU32 white = g.text;
    auto Glow = [&](ImFont* f, float sz, ImVec2 p, ImU32 col, ImU32 gl, const char* t, float shear = 0.22f) {  // p = top left
        glow::Text(dl, f, sz, p, g.A(gl, 0.85f), t, shear);
        Txt(dl, f, sz, p, g.A(col), t, 0, 0, shear);
    };
    const float redAt = g.RedAt(), frac = g.Rf();
    const float a0 = 0.75f * kPi, sweep = 1.5f * kPi;
    // turbo: a small neon dial at the bottom left, behind the main one
    if (g.turbo) {
        const ImVec2 tc(c.x - R - 22 * k, c.y + 104 * k);
        const float tr = 44 * k, t0 = 0.75f * kPi, ts = 1.5f * kPi, pos = BoostPos(g.r->boost);
        Disc(g, tc, tr + 4 * k, g.FaceIn(0.75f), g.FaceOut(0.9f));
        RimOutside(tc, tr + 4 * k, c, R + 12 * k, [&](float b0, float b1) {  // no rim inside the main dial
            glow::Arc(dl, tc, tr + 4 * k, b0, b1, 8 * k, g.A(neon, 0.6f));
            Arc(dl, tc, tr + 4 * k, b0, b1, 2 * k, g.A(neon2, 0.95f));
        });
        for (int i = 0; i <= 12; ++i) {
            const float u = float(i) / 12, a = t0 + ts * u;
            const bool major = i % 3 == 0, lit = u <= pos;
            const ImVec2 q0 = At(tc, a, tr - (major ? 11 : 6) * k), q1 = At(tc, a, tr - 2 * k);
            if (lit)
                glow::Line(dl, q0, q1, 4 * k, g.A(g.boost, 0.7f));
            dl->AddLine(q0, q1, g.A(lit ? Mix(g.boost, kWhite, 0.55f) : neon2, lit ? 1 : 0.55f), (major ? 2.4f : 1.4f) * k);
        }
        Tick(dl, tc, t0 + ts * 0.35f, tr - 14 * k, tr - 2 * k, 2.6f * k, g.A(kWhite, 0.9f));  // zero boost
        Txt(dl, g.label, 10 * k, At(tc, t0 + 0.08f, tr - 20 * k), g.A(neon2, 0.8f), "-");
        Txt(dl, g.label, 10 * k, At(tc, t0 + ts - 0.08f, tr - 20 * k), g.A(neon2, 0.8f), "+");
        Txt(dl, g.label, 11 * k, {tc.x, tc.y + tr * 0.48f}, g.A(neon2, 0.9f), "TURBO", 0.5f, 0.5f, 0.12f, 1.2f * k);
        const float a = t0 + ts * pos;
        Needle3D(g, tc, a, tr - 13 * k, 7 * k, 4 * k, Mix(warm, IM_COL32(255, 236, 220, 255), 0.5f), 0.35f);  // tip inside the ticks
        Hub(g, tc, 6 * k, neon);
        Glass(g, tc, tr);
    }
    // glass face: deep blue in the middle to near black at the rim, a faint inner ring, the sheen on top
    Disc(g, c, R + 8 * k, g.FaceIn(0.62f), g.FaceOut(0.82f));
    Arc(dl, c, R * 0.56f, 0, 2 * kPi, 1 * k, g.A(neon, 0.18f));
    Band(dl, c, R - 18 * k, R + 7 * k, a0, a0 + sweep, [&](float, int o) { return g.A(neon, o ? 0.10f : 0.0f); });  // light from the rim
    // rim: bevelled, neon over the scale only
    glow::Arc(dl, c, R + 8 * k, a0 - 0.06f * kPi, a0 + sweep + 0.06f * kPi, 10 * k, g.A(neon, 0.6f));
    MetalRing(g, c, R + 6 * k, R + 11 * k, a0 - 0.06f * kPi, a0 + sweep + 0.06f * kPi, Shade(neon, 0.9f));
    Arc(dl, c, R + 8.5f * k, a0 - 0.06f * kPi, a0 + sweep + 0.06f * kPi, 1.4f * k, g.A(neon2, 0.9f));
    Arc(dl, c, R - 2 * k, a0 + sweep * redAt, a0 + sweep, 10 * k, g.A(hot, frac >= redAt ? 0.45f + 0.25f * g.Pulse(4) : 0.32f));
    // ticks: 10 a thousand, longer at 500 and 1000; lit up to the needle
    const int per = 10, n = int(g.top / 1000) * per;
    for (int i = 0; i <= n; ++i) {
        const float s = float(i) / float(n), a = a0 + sweep * s;
        const bool major = i % per == 0, half = i % (per / 2) == 0, lit = s <= frac;
        const float len = (major ? 17 : half ? 11 : 6) * k, out = R - 4 * k;
        const ImU32 col = s >= redAt ? hot : lit ? Mix(g.revs, kWhite, 0.55f) : neon2;
        const ImVec2 p0 = At(c, a, out - len), p1 = At(c, a, out);
        if (major || lit)
            glow::Line(dl, p0, p1, (major ? 7.0f : 4.5f) * k, g.A(s >= redAt ? hot : lit ? g.revs : neon, lit ? 0.75f : 0.35f));
        dl->AddLine(p0, p1, g.A(col, lit ? 1.0f : 0.75f), (major ? 3.0f : half ? 2.0f : 1.2f) * k);
        if (major) {
            char num[12];
            std::snprintf(num, sizeof num, "%d", i / per);
            const ImVec2 at = At(c, a, R - 40 * k);
            const ImVec2 sz = g.num->CalcTextSizeA(26 * k, FLT_MAX, 0, num);
            Glow(g.num, 26 * k, {at.x - sz.x * 0.5f, at.y - sz.y * 0.5f}, s >= redAt ? hot : white, s >= redAt ? hot : neon, num);
        }
    }
    Txt(dl, g.label, 15 * k, {c.x, c.y - R * 0.40f}, g.A(neon2, 0.85f), "x1000r/min", 0.5f, 0.5f, 0.15f);
    if (g.nitro) {  // nitro: a thin arc inside the scale, left
        const float b0 = 0.80f * kPi, b1 = 1.30f * kPi;
        ArcFill(g, c, R * 0.56f, b0, b1, g.r->nitro, 6 * k, g.nos, g.r->nitroOn);
        Label(g, 12 * k, At(c, 0.76f * kPi, R * 0.56f), g.A(g.nos), "N2O", 0.5f, 0.5f, 0.12f);
    }
    // needle with glow and a trail, metal hub
    static Trail trail;
    const float a = a0 + sweep * std::min(frac, 1.0f);
    const ImU32 nc = frac >= redAt ? hot : warm;
    trail.Draw(g, c, a, R - 10 * k, 5 * k, nc);
    Needle3D(g, c, a, R - 10 * k, 22 * k, 5.5f * k, Mix(nc, IM_COL32(255, 236, 220, 255), 0.55f), 0.7f);
    Hub(g, c, 11 * k, neon);
    Glass(g, c, R);
    // LCD speed box in the opening at the bottom, MT gear box beside it: inset, a faint lit backing
    const float ph = 40 * k, pw = 136 * k, gw = 36 * k, gap = 4 * k, y0 = c.y + R * 0.80f;
    const ImVec2 p0(c.x - (pw + gap + gw) * 0.5f, y0), p1(p0.x + pw, y0 + ph), g0(p1.x + gap, y0), g1(g0.x + gw, y0 + ph);
    for (auto [q0, q1] : {std::pair{p0, p1}, std::pair{g0, g1}}) {
        glow::Rect(dl, q0, q1, 5 * k, 8 * k, g.A(neon, 0.6f));
        dl->AddRectFilledMultiColor(q0, q1, g.A(IM_COL32(10, 26, 46, 255), 0.85f), g.A(IM_COL32(10, 26, 46, 255), 0.85f),
                                    g.A(IM_COL32(2, 6, 14, 255), 0.9f), g.A(IM_COL32(2, 6, 14, 255), 0.9f));
        dl->AddLine({q0.x + 3 * k, q0.y + 2 * k}, {q1.x - 3 * k, q0.y + 2 * k}, g.A(kBlack, 0.6f), 2 * k);  // inner shadow
        dl->AddRect(q0, q1, g.A(neon, 0.95f), 5 * k, 0, 1.6f * k);
    }
    char num[8];
    std::snprintf(num, sizeof num, "%3d", g.Speed());
    const float ds = 34 * k;
    const ImVec2 full = g.num->CalcTextSizeA(ds, FLT_MAX, 0, "888");
    const ImVec2 at(p0.x + 10 * k, p0.y + (ph - full.y) * 0.5f);
    Txt(dl, g.num, ds, at, g.A(neon, 0.14f), "888", 0, 0, 0.15f);
    const float cell = full.x / 3;
    for (int i = 0; i < 3; ++i) {
        if (num[i] == ' ')
            continue;
        const char ch[2] = {num[i], 0};
        const float cw = g.num->CalcTextSizeA(ds, FLT_MAX, 0, ch).x;
        Glow(g.num, ds, {at.x + cell * float(i) + (cw > 0 ? (cell - cw) * 0.5f : 0), at.y}, white, neon, ch, 0.15f);
    }
    {
        const ImVec2 us = g.label->CalcTextSizeA(18 * k, FLT_MAX, 0, g.kmh ? "km/h" : "mph");
        Glow(g.label, 18 * k, {p1.x - us.x - 9 * k, p0.y + (ph - us.y) * 0.5f + 2 * k}, neon2, neon, g.kmh ? "km/h" : "mph", 0.12f);
    }
    Txt(dl, g.label, 10 * k, {(g0.x + g1.x) * 0.5f, g0.y + 2 * k}, g.A(neon2, 0.95f), "MT", 0.5f, 0, 0.1f);
    const std::string gr = (g.r->gear >= 0 || g.r->gear == kNeutral) ? g.Gear() : "-";
    const ImVec2 gs = g.num->CalcTextSizeA(26 * k, FLT_MAX, 0, gr.c_str());
    Glow(g.num, 26 * k, {(g0.x + g1.x - gs.x) * 0.5f, g1.y - gs.y - 1 * k}, g.Reverse() ? hot : white, g.Reverse() ? hot : neon, gr.c_str(), 0.15f);
    // fuel: a neon arc outside the rim on the right, filling upward
    const float xr = R + 26 * k;
    if (g.fuel) {
        ArcFill(g, c, xr, 0.20f * kPi, -0.20f * kPi, g.r->fuel, 5 * k, g.FuelC(), true);
        const ImVec2 fe = At(c, 0.20f * kPi, xr);
        Txt(dl, g.label, 12 * k, {fe.x, fe.y + 13 * k}, g.A(neon2), "FUEL", 0.5f, 0.5f, 0.12f, 1 * k);
    }
    Frame(c, k, g.turbo ? -R / k - 22 - 48 : -R / k - 14, -150, R / k + (g.fuel ? 36 : 14), std::max((p1.y - c.y) / k + 4, g.turbo ? 104 + 48.0f : 0.0f));
}

// ------------------------------------------------------------------ Sport
// Made of light only: no face, no frame. A tapered arc that leaves a streak behind its tip, nitro as a second arc
// inside that flares when it burns, fuel as the dotted line along the outside, boost as a short arc on top, the gear
// glowing in the middle and the speed huge and slanted.
void DrawSport(const Gauge& g, ImVec2 c) {
    ImDrawList* dl = g.dl;
    const float k = g.k, R = 128 * k, a0 = 0.80f * kPi, sweep = 1.40f * kPi, red = g.RedAt(), f = g.Rf();
    const ImU32 hotc = g.red;
    {
        glow::Plain plain;
        glow::Dot(dl, {c.x, c.y + 30 * k}, R * 1.45f, g.Shadow(0.4f));
    }
    // the rev bar: its outer edge on R, widening a little toward the top; the colour runs into the redline colour
    auto width = [&](float s) { return (6 + 5 * s) * k; };
    auto sOf = [&](float a) { return (a - a0) / sweep; };
    auto mid = [&](float a) { return R - width(sOf(a)) * 0.5f; };
    auto half = [&](float a) { return width(sOf(a)) * 0.5f; };
    auto hot = [&](float s) { return std::clamp((s - (red - 0.06f)) / 0.06f, 0.0f, 1.0f); };  // 0 below, 1 from the redline on
    RoundArcV(dl, c, a0, a0 + sweep, mid, half, [&](float a) {
        const float s = sOf(a);
        return g.A(Mix(kWhite, hotc, hot(s)), 0.10f + 0.12f * hot(s));
    });
    if (f > 0.004f) {
        const float e = a0 + sweep * std::min(f, 1.0f);
        const ImU32 lc = Mix(g.revs, hotc, hot(f));
        glow::Arc(dl, c, mid(e), a0 + sweep * std::max(0.0f, f - 0.10f), e, width(f) * 0.9f, g.A(lc, 0.3f));  // a soft glow near the tip
        RoundArcV(dl, c, a0, e, mid, half, [&](float a) {
            const float s = sOf(a);
            return g.A(Mix(Mix(Shade(g.revs, 0.55f), g.revs, std::pow(s / std::max(f, 0.01f), 0.6f)), hotc, hot(s)));
        });
        const ImVec2 tip = At(c, e, mid(e));
        glow::Dot(dl, tip, 12 * k, g.A(lc, 0.5f));
        dl->AddCircleFilled(tip, 2.5f * k, g.A(kWhite), 16);
    }
    for (int i = 0; i <= int(g.top / 250); ++i) {  // dots every 250 rpm along the outside, lit with the revs
        const float s = float(i) * 250.0f / g.top;
        dl->AddCircleFilled(At(c, a0 + sweep * s, R + 10 * k), (i % 4 == 0 ? 2.2f : 1.3f) * k,
                            g.A(s >= red ? hotc : kWhite, s <= f ? 0.95f : 0.35f), 10);
    }
    for (int i = 0; i <= int(g.top / 1000); ++i) {  // numbers float inside
        const float s = float(i) * 1000.0f / g.top, a = a0 + sweep * s;
        char nb[12];
        std::snprintf(nb, sizeof nb, "%d", i);
        const bool lit = s <= f;
        if (lit) {
            const ImVec2 at = At(c, a, R - 34 * k), sz = g.num->CalcTextSizeA(21 * k, FLT_MAX, 0, nb);
            glow::Text(dl, g.num, 21 * k, {at.x - sz.x * 0.5f, at.y - sz.y * 0.5f}, g.A(s >= red ? hotc : g.revs, 0.4f), nb, 0.14f);
        }
        Txt(dl, g.num, 21 * k, At(c, a, R - 34 * k), g.A(s >= red ? hotc : g.text, lit ? 1 : 0.5f), nb, 0.5f, 0.5f, 0.14f);
    }
    // nitro, boost and fuel: three arcs of one inner ring, left to right
    {
        const float rr = R - 58 * k;
        auto part = [&](float u0, float u1, float t, ImU32 col, bool burn, const char* label, bool down = false) {
            const float b0 = a0 + sweep * u0, b1 = a0 + sweep * u1;
            ArcFill(g, c, rr, down ? b1 : b0, down ? b0 : b1, t, 5 * k, col, burn);
            Txt(dl, g.label, 11 * k, At(c, (b0 + b1) * 0.5f, rr - 15 * k), g.A(col, 0.85f), label, 0.5f, 0.5f, 0.12f, 1 * k);
        };
        if (g.nitro)
            part(0.0f, 0.30f, g.r->nitro, g.nos, g.r->nitroOn, "N2O");
        if (g.turbo)
            part(0.35f, 0.65f, BoostPos(g.r->boost), g.boost, false, "BOOST");
        if (g.fuel)
            part(0.70f, 1.0f, g.r->fuel, g.FuelC(), false, "FUEL", true);
    }
    // gear glowing in the middle
    const std::string gs = g.GearOr();
    const ImVec2 gsz = g.num->CalcTextSizeA(54 * k, FLT_MAX, 0, gs.c_str());
    glow::Text(dl, g.num, 54 * k, {c.x - gsz.x * 0.5f, c.y - 6 * k - gsz.y * 0.5f}, g.A(g.Reverse() ? g.red : g.second, 0.9f), gs.c_str(), 0.12f);
    Txt(dl, g.num, 54 * k, {c.x, c.y - 6 * k}, g.A(g.text), gs.c_str(), 0.5f, 0.5f, 0.12f);
    // the speed
    char sp[8];
    std::snprintf(sp, sizeof sp, "%d", g.Speed());
    const float big = 110 * k, sy = c.y + 92 * k;
    const ImVec2 ssz = g.num->CalcTextSizeA(big, FLT_MAX, 0, sp);
    glow::Text(dl, g.num, big, {c.x - ssz.x * 0.5f, sy - ssz.y * 0.5f}, g.A(g.main, 0.35f), sp, 0.16f);
    Fancy(g, g.num, big, {c.x, sy}, sp, g.A(g.text), g.A(Shade(g.text, 0.8f)), 0.5f, 0.5f, 0.16f);
    const ImVec2 uc(c.x + ssz.x * 0.5f + 8 * k, sy + ssz.y * 0.28f);
    Txt(dl, g.label, 18 * k, uc, g.A(g.second), g.Unit(), 0, 1, 0.16f, 1.5f * k);
    Frame(c, k, -R / k - 14, -R / k - 14, R / k + 14, 92 + ssz.y / k * 0.4f);
}

// ------------------------------------------------------------------ Minimal
// The speed big and slanted (softly lit from above), the gear in a small box, a stepped rev bar under it, and thin
// bars for nitro / fuel / boost side by side.
void ThinBar(const Gauge& g, ImVec2 p, float w, const char* label, float t, ImU32 col, bool glowOn) {
    ImDrawList* dl = g.dl;
    const float k = g.k, lw = g.label->CalcTextSizeA(13 * k, FLT_MAX, 0, label).x + 6 * k, h = 4 * k;
    Label(g, 13 * k, {p.x, p.y + h * 0.5f}, g.A(kWhite, 0.85f), label, 0, 0.5f, 0.12f);
    const ImVec2 b0(p.x + lw, p.y), b1(p.x + w, p.y + h);
    dl->AddRectFilled({b0.x - 1 * k, b0.y - 1 * k}, {b1.x + 1 * k, b1.y + 1 * k}, g.A(kBlack, 0.45f), h);
    dl->AddRectFilled(b0, b1, g.A(kWhite, 0.2f), h * 0.5f);
    const float x = b0.x + (b1.x - b0.x) * std::clamp(t, 0.0f, 1.0f);
    if (t > 0.01f) {
        if (glowOn)
            glow::Line(dl, {b0.x, b0.y + h * 0.5f}, {x, b0.y + h * 0.5f}, 9 * k, g.A(col, 0.7f));
        dl->AddRectFilled(b0, {std::max(x, b0.x + h), b1.y}, g.A(col), h * 0.5f);
    }
}
void DrawMinimal(const Gauge& g, ImVec2 c) {
    ImDrawList* dl = g.dl;
    const float k = g.k, right = c.x + 150 * k, base = c.y;
    char sp[8];
    std::snprintf(sp, sizeof sp, "%d", g.Speed());
    const float big = 88 * k;
    const ImVec2 sz = g.num->CalcTextSizeA(big, FLT_MAX, 0, "000");
    Fancy(g, g.num, big, {right - 52 * k, base}, sp, g.A(g.text), g.A(Shade(g.text, 0.8f)), 1, 1, 0.14f);
    Label(g, 15 * k, {right, base - 18 * k}, g.A(kWhite, 0.85f), g.Unit(), 1, 1, 0.12f, 1.5f * k);
    // gear box left of the widest speed
    const ImVec2 g0(right - 52 * k - sz.x - 58 * k, base - 66 * k), g1(g0.x + 42 * k, g0.y + 48 * k);
    const ImU32 ga = g.Reverse() ? g.red : g.main;
    dl->AddRectFilled(g0, g1, g.A(kBlack, 0.4f), 6 * k);
    dl->AddRect(g0, g1, g.A(ga), 6 * k, 0, 2 * k);
    Fancy(g, g.num, 36 * k, {(g0.x + g1.x) * 0.5f, (g0.y + g1.y) * 0.5f - 1 * k}, g.GearOr().c_str(), g.A(g.text),
          g.A(Shade(g.text, 0.8f)), 0.5f, 0.5f, 0.1f);
    // rev bar: steps rising to the right
    const int n = 36;
    const float x0 = g0.x, w = right - x0, step = w / n, y = base + 24 * k, red = g.RedAt(), f = g.Rf();
    for (int i = 0; i < n; ++i) {
        const float s = (float(i) + 0.5f) / n, hgt = (5 + 9 * s) * k;
        const bool lit = s <= f, hot = s >= red;
        const ImU32 col = hot ? g.red : Mix(g.revs, g.second, s / red);
        const ImVec2 p0(x0 + step * float(i), y - hgt), p1(p0.x + step * 0.62f, y);
        if (lit && hot)
            glow::Rect(dl, p0, p1, 1 * k, 5 * k, g.A(g.red, 0.6f));
        dl->AddRectFilledMultiColor(p0, p1, g.A(lit ? Shade(col, 1.2f) : kWhite, lit ? 1 : 0.16f), g.A(lit ? Shade(col, 1.2f) : kWhite, lit ? 1 : 0.16f),
                                    g.A(lit ? Shade(col, 0.8f) : kWhite, lit ? 1 : 0.1f), g.A(lit ? Shade(col, 0.8f) : kWhite, lit ? 1 : 0.1f));
    }
    // nitro / fuel / boost side by side
    const int count = int(g.nitro) + int(g.fuel) + int(g.turbo);
    if (count) {
        const float gap = 14 * k, bw = (w - gap * float(count - 1)) / float(count), by = y + 14 * k;
        float bx = x0;
        if (g.nitro)
            ThinBar(g, {bx, by}, bw, "N2O", g.r->nitro, g.r->nitroOn ? kWhite : g.nos, g.r->nitroOn), bx += bw + gap;
        if (g.fuel)
            ThinBar(g, {bx, by}, bw, "FUEL", g.r->fuel, g.FuelC(), false), bx += bw + gap;
        if (g.turbo)
            ThinBar(g, {bx, by}, bw, "BOOST", BoostPos(g.r->boost), g.boost, false);
    }
    Frame(c, k, (x0 - c.x) / k, -84, (right - c.x) / k, (y - c.y) / k + (count ? 22 : 4), 0.72f);
}

// ------------------------------------------------------------------ Race Dash
// A plain motorsport display: a black unit with shift lights along the top (the revs), then on the screen the gear
// big in the middle, speed and revs beside it, and nitro / fuel / boost as small readouts along the bottom.
void DrawRaceDash(const Gauge& g, ImVec2 c) {
    ImDrawList* dl = g.dl;
    const float k = g.k, pw = 470 * k, ph = 196 * k;
    const ImVec2 p0(c.x - pw * 0.5f, c.y - ph * 0.5f), p1(p0.x + pw, p0.y + ph);
    dl->AddRectFilled(p0, p1, g.FaceIn(0.94f), 14 * k);
    dl->AddRect(p0, p1, g.A(IM_COL32(70, 72, 78, 255)), 14 * k, 0, 1.5f * k);
    // shift lights
    const float f = g.Rf();
    const int n = 15;
    const float lr = 7.5f * k, step = (pw - 80 * k) / float(n - 1);
    const float shift = g.RedAt();  // the upshift point: all lights on and flashing there
    const bool flash = f >= shift && std::fmod(Now(), 0.14) < 0.07;
    for (int i = 0; i < n; ++i) {
        const float at = shift * (0.6f + 0.4f * float(i) / float(n - 1));
        const bool lit = f >= at || flash;
        const ImU32 col = flash ? g.red : i < 6 ? g.revs : i < 11 ? IM_COL32(255, 190, 30, 255) : g.red;
        const ImVec2 lc(p0.x + 40 * k + step * float(i), p0.y + 20 * k);
        if (lit)
            glow::Dot(dl, lc, lr * 2.4f, g.A(col, 0.6f));
        dl->AddCircleFilled(lc, lr, g.A(lit ? col : Shade(col, 0.22f)), 20);
    }
    // screen
    const ImVec2 s0(p0.x + 14 * k, p0.y + 38 * k), s1(p1.x - 14 * k, p1.y - 14 * k);
    dl->AddRectFilled(s0, s1, g.A(IM_COL32(4, 5, 7, 255)), 6 * k);
    const float sw = s1.x - s0.x;
    // gear in the middle, speed left, revs right
    const float my = s0.y + 52 * k;
    Txt(dl, g.num, 92 * k, {c.x, my}, g.A(g.Reverse() ? g.red : g.text), g.GearOr().c_str());
    char t[16];
    std::snprintf(t, sizeof t, "%d", g.Speed());
    Txt(dl, g.num, 58 * k, {s0.x + sw * 0.19f, my - 6 * k}, g.A(g.text), t);
    Txt(dl, g.label, 13 * k, {s0.x + sw * 0.19f, my + 28 * k}, g.A(kWhite, 0.55f), g.Unit(), 0.5f, 0.5f, 0, 2 * k);
    std::snprintf(t, sizeof t, "%d", int(std::lround(g.rpm / 50) * 50));
    Txt(dl, g.num, 42 * k, {s0.x + sw * 0.81f, my - 6 * k}, g.A(g.Redline() ? g.red : g.text), t);
    Txt(dl, g.label, 13 * k, {s0.x + sw * 0.81f, my + 28 * k}, g.A(kWhite, 0.55f), "RPM", 0.5f, 0.5f, 0, 2 * k);
    // bottom row
    dl->AddLine({s0.x + 10 * k, s1.y - 32 * k}, {s1.x - 10 * k, s1.y - 32 * k}, g.A(IM_COL32(40, 42, 48, 255)), 1 * k);
    float mx = s0.x + 22 * k;
    const float ry = s1.y - 16 * k;
    auto item = [&](const char* label, const char* value, ImU32 col, float v) {
        Txt(dl, g.label, 13 * k, {mx, ry}, g.A(kWhite, 0.55f), label, 0, 0.5f, 0, 1 * k);
        const float lx = mx + g.label->CalcTextSizeA(13 * k, FLT_MAX, 0, label).x + 8 * k;
        Txt(dl, g.num, 20 * k, {lx, ry}, g.A(col), value, 0, 0.5f);
        const float bx = lx + g.num->CalcTextSizeA(20 * k, FLT_MAX, 0, value).x + 10 * k, bw = mx + sw / 3 - 40 * k - bx;
        dl->AddRectFilled({bx, ry - 3 * k}, {bx + bw, ry + 3 * k}, g.A(IM_COL32(30, 32, 38, 255)), 3 * k);
        if (v > 0.005f)
            dl->AddRectFilled({bx, ry - 3 * k}, {bx + std::max(6 * k, bw * std::clamp(v, 0.0f, 1.0f)), ry + 3 * k}, g.A(col), 3 * k);
        mx += sw / 3;
    };
    char v[16];
    if (g.nitro)
        std::snprintf(v, sizeof v, "%d%%", int(g.r->nitro * 100)), item("N2O", v, g.nos, g.r->nitro);
    if (g.fuel)
        std::snprintf(v, sizeof v, "%d%%", int(g.r->fuel * 100)), item("FUEL", v, g.FuelC(), g.r->fuel);
    if (g.turbo)
        std::snprintf(v, sizeof v, "%+.1f", g.r->boost), item("BOOST", v, g.boost, BoostPos(g.r->boost));
    Frame(c, k, -pw / k * 0.5f, -ph / k * 0.5f, pw / k * 0.5f, ph / k * 0.5f);
}

// ------------------------------------------------------------------ Classic
// A real car instrument: a rolled chrome bezel, a matte black face with cream printing, a thin orange needle under a
// domed black cap, a reflection streak across the glass, two small dials for boost and fuel, a nitro lamp, a drum
// for gear and revs.
ImU32 Chrome(float a, float level) {  // polished: light from above, one soft highlight at the upper left
    const float up = -std::sin(a);
    const float v = 0.5f + 0.32f * up + 0.28f * std::pow(std::max(0.0f, std::cos(a + 0.75f * kPi)), 6.0f);
    const int x = std::clamp(int(255 * v * level), 0, 255);
    return IM_COL32(x, x, std::min(255, x + 6), 255);
}
void ChromeRing(const Gauge& g, ImVec2 c, float r0, float r1) {
    // a rounded rim: brightest along its middle, darker toward both edges, all lit from the same side
    const float m = r0 + (r1 - r0) * 0.45f;
    Band(g.dl, c, m, r1, 0, 2 * kPi, [&](float a, int o) { return g.A(Chrome(a, o ? 0.62f : 1.0f)); });
    Band(g.dl, c, r0, m, 0, 2 * kPi, [&](float a, int o) { return g.A(Chrome(a, o ? 1.0f : 0.7f)); });
    g.dl->AddCircle(c, r1, g.A(kBlack, 0.55f), 96, 1.2f * g.k);
    g.dl->AddCircle(c, r0, g.A(kBlack, 0.8f), 96, 1.2f * g.k);
}
void Cap(const Gauge& g, ImVec2 c, float r) {
    Band(g.dl, {c.x - r * 0.2f, c.y - r * 0.25f}, 0, r, 0, 2 * kPi, [&](float, int o) { return g.A(o ? IM_COL32(8, 8, 10, 255) : IM_COL32(80, 80, 86, 255)); });
    g.dl->AddCircle(c, r, g.A(kBlack), 32, 1.5f * g.k);
}
void SubDial(const Gauge& g, ImVec2 c, float R, float t, const char* lo, const char* hi, const char* label, bool low) {
    ImDrawList* dl = g.dl;
    const float k = g.k, a0 = 1.0f * kPi, sweep = 1.0f * kPi;
    const ImU32 ink = g.second;
    ChromeRing(g, c, R, R + 3.5f * k);
    Disc(g, c, R, g.A(IM_COL32(20, 20, 22, 255)), g.A(IM_COL32(10, 10, 12, 255)));
    for (int i = 0; i <= 4; ++i)
        Tick(dl, c, a0 + sweep * float(i) / 4, R - (i % 2 ? 4 : 7) * k, R - 1 * k, 1.4f * k, g.A(i == 0 && low ? g.red : ink, 0.9f));
    Txt(dl, g.label, 10 * k, At(c, a0 + 0.14f, R - 11 * k), g.A(ink, 0.85f), lo);
    Txt(dl, g.label, 10 * k, At(c, -0.14f, R - 11 * k), g.A(ink, 0.85f), hi);
    Txt(dl, g.label, 8.5f * k, {c.x, c.y + R * 0.42f}, g.A(ink, 0.7f), label, 0.5f, 0.5f, 0, 1 * k);
    const float a = a0 + sweep * std::clamp(t, 0.0f, 1.0f);
    Needle(dl, {c.x + 1 * k, c.y + 2 * k}, a, R - 3 * k, 3 * k, 2.5f * k, g.Shadow(0.5f));
    Needle(dl, c, a, R - 3 * k, 3 * k, 2.5f * k, g.A(g.main));
    Cap(g, c, 3.5f * k);
}
void DrawClassic(const Gauge& g, ImVec2 c) {
    ImDrawList* dl = g.dl;
    const float k = g.k, R = 126 * k;
    const ImU32 ink = g.second;
    glow::Dot(dl, {c.x + 6 * k, c.y + 14 * k}, R * 1.3f, g.A(kBlack, 0.65f));
    ChromeRing(g, c, R + 2 * k, R + 9 * k);
    Disc(g, c, R + 2 * k, g.FaceIn(), g.A(Shade(g.face, 0.5f)));
    Band(dl, c, R - 10 * k, R + 2 * k, 0, 2 * kPi, [&](float, int o) { return g.A(kBlack, o ? 0.75f : 0.0f); });  // the bezel's shadow on the face
    static float scaleTop = 160;
    const float stepV = g.kmh ? 20.0f : 10.0f;
    scaleTop = std::max({scaleTop, g.kmh ? 260.0f : 160.0f, std::ceil(g.speed * 1.1f / (stepV * 2)) * stepV * 2});
    const float a0 = 0.75f * kPi, sweep = 1.5f * kPi;
    const int majors = int(scaleTop / stepV);
    Band(dl, c, R - 8 * k, R - 3 * k, a0 + sweep * 0.84f, a0 + sweep, [&](float, int) { return g.A(IM_COL32(200, 30, 30, 255), 0.9f); });
    for (int i = 0; i <= majors * 4; ++i) {
        const float s = float(i) / float(majors * 4), a = a0 + sweep * s;
        const bool major = i % 4 == 0, half = i % 2 == 0;
        Tick(dl, c, a, R - (major ? 18 : half ? 11 : 7) * k, R - 3 * k, (major ? 3.0f : half ? 1.7f : 1.0f) * k, g.A(ink, major ? 1 : 0.8f));
        if (major && (i / 4) % 2 == 0) {
            char nb[12];
            std::snprintf(nb, sizeof nb, "%d", int(float(i / 4) * stepV));
            Txt(dl, g.num, 22 * k, At(c, a, R - 38 * k), g.A(g.text), nb);
        }
    }
    Txt(dl, g.label, 12 * k, {c.x, c.y - R * 0.42f}, g.A(ink, 0.85f), g.Unit(), 0.5f, 0.5f, 0, 2 * k);
    Txt(dl, g.label, 9 * k, {c.x, c.y - R * 0.31f}, g.A(ink, 0.5f), "SKYLINE", 0.5f, 0.5f, 0, 3 * k);
    if (g.turbo)
        SubDial(g, {c.x - 44 * k, c.y + 26 * k}, 21 * k, BoostPos(g.r->boost), "-", "+", "BOOST", false);
    if (g.fuel)
        SubDial(g, {c.x + 44 * k, c.y + 26 * k}, 21 * k, g.r->fuel, "E", "F", "FUEL", g.r->fuel < 0.15f);
    // drum: gear | revs
    const ImVec2 wc(c.x, c.y + R * 0.64f), w0(wc.x - 50 * k, wc.y - 14 * k), w1(wc.x + 50 * k, wc.y + 14 * k);
    dl->AddRectFilled({w0.x - 3 * k, w0.y - 3 * k}, {w1.x + 3 * k, w1.y + 3 * k}, g.A(IM_COL32(4, 4, 5, 255)), 3 * k);
    const ImU32 dm = g.A(IM_COL32(232, 224, 204, 255)), de = g.A(IM_COL32(110, 104, 92, 255));
    dl->AddRectFilledMultiColor(w0, {w1.x, wc.y}, de, de, dm, dm);
    dl->AddRectFilledMultiColor({w0.x, wc.y}, w1, dm, dm, de, de);
    dl->AddLine({wc.x - 16 * k, w0.y}, {wc.x - 16 * k, w1.y}, g.A(IM_COL32(40, 38, 34, 255)), 2 * k);
    Txt(dl, g.num, 22 * k, {wc.x - 33 * k, wc.y}, g.A(g.Reverse() ? IM_COL32(200, 20, 20, 255) : IM_COL32(20, 20, 22, 255)), g.GearOr().c_str());
    char rpm[12];
    std::snprintf(rpm, sizeof rpm, "%d", int(std::lround(g.rpm / 50) * 50));
    Txt(dl, g.num, 20 * k, {wc.x + 17 * k, wc.y}, g.A(g.Redline() ? IM_COL32(200, 20, 20, 255) : IM_COL32(20, 20, 22, 255)), rpm);
    // nitro: a tell-tale lamp between the small dials and the drum, its level as five dots
    if (g.nitro) {
        const ImVec2 lp(c.x - 30 * k, c.y + 54 * k);
        const ImU32 on = g.r->nitroOn ? Shade(g.nos, 1.3f) : g.nos;
        if (g.r->nitroOn)
            glow::Text(dl, g.label, 12 * k, {lp.x - 10 * k, lp.y - 8 * k}, g.A(g.nos, 0.9f), "N2O");
        Txt(dl, g.label, 12 * k, lp, g.A(on, g.r->nitroOn ? 1 : 0.75f), "N2O", 0.5f, 0.5f, 0, 1 * k);
        for (int i = 0; i < 5; ++i)
            dl->AddCircleFilled({lp.x + 22 * k + float(i) * 9 * k, lp.y}, 2.6f * k, g.A(g.nos, g.r->nitro > (float(i) + 0.5f) / 5 ? 0.95f : 0.15f), 10);
    }
    // needle, counterweight, cap
    const float a = a0 + sweep * std::clamp(g.speed / scaleTop, 0.0f, 1.0f);
    Needle(dl, {c.x + 3 * k, c.y + 5 * k}, a, R - 10 * k, 28 * k, 5 * k, g.Shadow(0.55f));
    Needle(dl, c, a, R - 10 * k, 28 * k, 5 * k, g.A(g.main));
    dl->AddLine(c, At(c, a, R - 14 * k), g.A(Shade(g.main, 1.4f), 0.7f), 1 * k);
    Cap(g, c, 14 * k);
    // glass: one reflection streak across the upper left, a faint second one
    Band(dl, c, R * 0.80f, R * 0.90f, 1.05f * kPi, 1.48f * kPi, [&](float x, int) {
        const float s = std::sin((x - 1.05f * kPi) / (0.43f * kPi) * kPi);
        return g.A(kWhite, 0.13f * s);
    });
    Band(dl, c, R * 0.58f, R * 0.62f, 1.12f * kPi, 1.38f * kPi, [&](float x, int) {
        const float s = std::sin((x - 1.12f * kPi) / (0.26f * kPi) * kPi);
        return g.A(kWhite, 0.07f * s);
    });
    Frame(c, k, -R / k - 18, -R / k - 18, R / k + 18, R / k + 18);
}

// ------------------------------------------------------------------ Tuner
// 7-segment digits, slanted, lit with a glow. mask bits a..g = 1, 2, 4, 8, 16, 32, 64.
int SegMask(char ch) {
    static const int digit[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};
    return ch >= '0' && ch <= '9' ? digit[ch - '0'] : ch == '-' ? 0x40 : ch == 'N' ? 0x54 : ch == 'R' ? 0x50 : 0;
}
void Seg7(const Gauge& g, ImVec2 p, float w, float h, float t, int mask, ImU32 on, float shear) {
    ImDrawList* dl = g.dl;
    const float gap = t * 0.16f, midY = p.y + h * 0.5f, ht = t * 0.5f;
    auto sh = [&](ImVec2 q) { return ImVec2(q.x + (midY - q.y) * shear, q.y); };
    auto seg = [&](ImVec2 a, ImVec2 b, bool lit) {
        const bool horiz = std::fabs(b.y - a.y) < 0.01f;
        ImVec2 pts[6];
        if (horiz)
            pts[0] = a, pts[1] = {a.x + ht, a.y - ht}, pts[2] = {b.x - ht, b.y - ht}, pts[3] = b, pts[4] = {b.x - ht, b.y + ht}, pts[5] = {a.x + ht, a.y + ht};
        else
            pts[0] = a, pts[1] = {a.x + ht, a.y + ht}, pts[2] = {b.x + ht, b.y - ht}, pts[3] = b, pts[4] = {b.x - ht, b.y - ht}, pts[5] = {a.x - ht, a.y + ht};
        for (ImVec2& q : pts)
            q = sh(q);
        if (!lit)
            return;
        glow::Line(dl, sh(a), sh(b), t * 1.3f, g.A(on, 0.5f));
        Panel(g, pts, 6, g.A(Shade(on, 1.45f)), g.A(Shade(on, 0.85f)), g.A(kBlack, 0.75f), 1.4f * g.k);
    };
    const float x0 = p.x + ht, x1 = p.x + w - ht, y0 = p.y + ht, y1 = p.y + h - ht, ym = midY;
    seg({x0 + gap, y0}, {x1 - gap, y0}, mask & 1);
    seg({x1, y0 + gap}, {x1, ym - gap}, mask & 2);
    seg({x1, ym + gap}, {x1, y1 - gap}, mask & 4);
    seg({x0 + gap, y1}, {x1 - gap, y1}, mask & 8);
    seg({x0, ym + gap}, {x0, y1 - gap}, mask & 16);
    seg({x0, y0 + gap}, {x0, ym - gap}, mask & 32);
    seg({x0 + gap, ym}, {x1 - gap, ym}, mask & 64);
}
// right-aligned digits (cells without a digit stay empty)
void Seg7Text(const Gauge& g, float right, float top, float w, float h, float t, int cells, const std::string& txt, ImU32 on) {
    const float step = w + t * 0.9f;
    for (int i = 0; i < cells; ++i) {
        const int fromEnd = cells - 1 - i, idx = int(txt.size()) - 1 - fromEnd;
        Seg7(g, {right - step * float(fromEnd) - w, top}, w, h, t, idx >= 0 ? SegMask(txt[size_t(idx)]) : 0, on, 0.12f);
    }
}
// a dash with a dark edge
void Dash(const Gauge& g, ImVec2 c, float a, float r0, float r1, float th, ImU32 col, bool glowOn) {
    const float k = g.k;
    if (glowOn)
        glow::Line(g.dl, At(c, a, r0), At(c, a, r1), th * 1.5f, g.A(col, 0.5f));
    Tick(g.dl, c, a, r0 - 1.2f * k, r1 + 1.2f * k, th + 2.4f * k, g.A(kBlack, 0.85f));
    Tick(g.dl, c, a, r0, r1, th, g.A(col));
}
// text turned by an angle around its centre
void TurnedTxt(ImDrawList* dl, ImFont* f, float size, ImVec2 c, float angle, ImU32 col, const char* s) {
    const ImVec2 sz = f->CalcTextSizeA(size, FLT_MAX, 0, s);
    const int v0 = dl->VtxBuffer.Size;
    dl->AddText(f, size, {c.x - sz.x * 0.5f, c.y - sz.y * 0.5f}, col, s);
    const float cs = std::cos(angle), sn = std::sin(angle);
    for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
        ImVec2& q = dl->VtxBuffer[i].pos;
        const float x = q.x - c.x, y = q.y - c.y;
        q = {c.x + x * cs - y * sn, c.y + x * sn + y * cs};
    }
}
// The layout of the owner's tuner reference (image 21) in its own look: a 227-degree tach of outlined dashes over a dark face,
// numbers inside, a long needle with a trail; nitro as a green sector around the hub with a thin ring; gear and speed
// as glowing 7-segment digits inside the dial (gear right of the hub, speed below it); a boost dial on the left.
void DrawTuner(const Gauge& g, ImVec2 c) {
    ImDrawList* dl = g.dl;
    const float k = g.k, R = 128 * k, a0 = 0.60f * kPi, sweep = 1.26f * kPi, red = g.RedAt(), f = g.Rf();
    const ImU32 blue = g.main, ice = g.text;
    const ImVec2 tc(c.x - R - 50 * k, c.y + 34 * k);
    if (g.turbo) {
        // boost dial: dashes, red blocks at both ends, white needle
        const float tr = 52 * k, t0 = 0.60f * kPi, ts = 1.18f * kPi;
        Disc(g, tc, tr + 8 * k, g.FaceIn(0.75f), g.FaceOut(0.85f));
        RimOutside(tc, tr + 9 * k, c, R + 8 * k, [&](float b0, float b1) {  // no rim inside the main dial
            glow::Arc(dl, tc, tr + 9 * k, b0, b1, 9 * k, g.A(blue, 0.55f));
            Arc(dl, tc, tr + 9 * k, b0, b1, 2 * k, g.A(Mix(blue, kWhite, 0.35f)));
        });
        for (int i = 0; i <= 12; ++i) {
            const float s = float(i) / 12, ta = t0 + ts * s;
            if (s < 0.12f || s > 0.88f)
                continue;
            const bool major = i % 3 == 0;
            Dash(g, tc, ta, tr - (major ? 13 : 8) * k, tr, (major ? 4.5f : 3.5f) * k, s <= BoostPos(g.r->boost) ? g.boost : blue, false);
        }
        for (float e0 : {0.0f, 0.89f}) {
            Arc(dl, tc, tr - 6 * k, t0 + ts * e0, t0 + ts * (e0 + 0.11f), 15 * k, g.A(kBlack, 0.85f));
            Band(dl, tc, tr - 12 * k, tr, t0 + ts * (e0 + 0.01f), t0 + ts * (e0 + 0.10f), [&](float, int o) { return g.A(Shade(g.red, o ? 1.2f : 0.7f)); });
        }
        Label(g, 16 * k, At(tc, t0 + ts * 0.06f, tr - 19 * k), g.A(kWhite, 0.9f), "-");
        Label(g, 16 * k, At(tc, t0 + ts * 0.94f, tr - 19 * k), g.A(kWhite, 0.9f), "+");
        const float ta = t0 + ts * BoostPos(g.r->boost);
        Needle(dl, tc, ta, tr - 6 * k, 10 * k, 7 * k, g.A(kBlack, 0.7f));
        Needle3D(g, tc, ta, tr - 8 * k, 8 * k, 5 * k, IM_COL32(236, 242, 250, 255));
        Hub(g, tc, 9 * k, blue);
        Glass(g, tc, tr, 0.8f);
        // in the empty lower right of the dial, turned along its curve (owner 2026-12-21)
        TurnedTxt(dl, g.label, 15 * k, At(tc, 0.27f * kPi, tr * 0.55f), 0.27f * kPi - 0.5f * kPi, g.A(ice, 0.95f), "Turbo");
    }
    // face: graded, the scale's side lit faintly, fine decorative rings
    Disc(g, c, R + 4 * k, g.FaceIn(0.75f), g.FaceOut(0.85f));
    Band(dl, c, R - 30 * k, R + 4 * k, a0, a0 + sweep, [&](float, int o) { return g.A(blue, o ? 0.14f : 0.0f); });
    Arc(dl, c, R * 0.62f, a0, a0 + sweep, 1 * k, g.A(blue, 0.3f));
    Arc(dl, c, R * 0.64f, a0, a0 + sweep, 1 * k, g.A(blue, 0.15f));
    glow::Arc(dl, c, R + 6 * k, 0, 2 * kPi, 12 * k, g.A(blue, 0.55f));  // a glowing blue rim
    Arc(dl, c, R + 6 * k, 0, 2 * kPi, 2.2f * k, g.A(Mix(blue, kWhite, 0.35f)));
    // dashes every 250 rpm, red from the red line, lit up to the needle
    const int steps = int(g.top / 250);
    for (int i = 0; i <= steps; ++i) {
        const float s = float(i) * 250.0f / g.top, a = a0 + sweep * s;
        const bool major = i % 4 == 0, half = i % 2 == 0, hot = s >= red, lit = s <= f + 0.001f;
        const float len = (major ? 24 : half ? 16 : 10) * k, th = (major ? 6.0f : half ? 5.0f : 3.8f) * k;
        if (!lit)
            glow::Line(dl, At(c, a, R - len), At(c, a, R), th * 1.2f, g.A(hot ? g.red : blue, 0.3f));
        Dash(g, c, a, R - len, R, th, hot ? (lit ? Shade(g.red, 1.3f) : g.red) : lit ? g.revs : blue, lit);
        if (major) {
            char n[12];
            std::snprintf(n, sizeof n, "%d", i / 4);
            const ImVec2 at = At(c, a, R - 42 * k), nsz = g.num->CalcTextSizeA(22 * k, FLT_MAX, 0, n);
            glow::Text(dl, g.num, 22 * k, {at.x - nsz.x * 0.5f, at.y - nsz.y * 0.5f}, g.A(hot ? g.red : blue, 0.7f), n, 0.12f);
            Fancy(g, g.num, 22 * k, at, n, g.A(hot ? Shade(g.red, 1.3f) : ice), g.A(hot ? g.red : Shade(ice, 0.8f)), 0.5f, 0.5f, 0.12f, 1.2f * k);
        }
    }
    if (g.Redline())
        glow::Arc(dl, c, R - 10 * k, a0 + sweep * red, a0 + sweep, 16 * k, g.A(g.red, 0.3f + 0.4f * g.Pulse(5)));
    // nitro sector
    if (g.nitro) {
        const float nr = 48 * k, b0 = 0.80f * kPi, b1 = 1.36f * kPi, e = b0 + (b1 - b0) * g.r->nitro;
        Arc(dl, c, nr - 2 * k, b1, b0 + 2 * kPi, 3.5f * k, g.A(g.nos, 0.65f));
        Arc(dl, c, nr, b0, b1, 46 * k, g.A(kBlack, 0.55f));
        Band(dl, c, nr - 21 * k, nr + 21 * k, b0, b1, [&](float, int o) { return g.A(g.nos, o ? 0.16f : 0.06f); });
        if (g.r->nitroOn)
            glow::Arc(dl, c, nr, b0, e, 48 * k, g.A(g.nos, 0.4f + 0.3f * g.Pulse(6)));
        Band(dl, c, nr - 21 * k, nr + 21 * k, b0, e, [&](float, int o) { return g.A(o ? Shade(g.nos, 1.25f) : Shade(g.nos, 0.6f)); });
        for (int i = 1; i < 4; ++i)
            Tick(dl, c, b0 + (b1 - b0) * float(i) / 4, nr - 22 * k, nr + 22 * k, 2.5f * k, g.A(IM_COL32(4, 14, 8, 255), 0.9f));
        TurnedTxt(dl, g.label, 13 * k, At(c, 0.22f * kPi, nr + 2 * k), 0.22f * kPi - 0.5f * kPi, g.A(kWhite, 0.9f), "N2O");
    }
    // needle
    static Trail trail;
    const float a = a0 + sweep * std::min(f, 1.02f);
    trail.Draw(g, c, a, R - 10 * k, 6 * k, ice);
    Needle(dl, c, a, R - 8 * k, 16 * k, 9.5f * k, g.A(kBlack, 0.7f));
    Needle3D(g, c, a, R - 10 * k, 14 * k, 7 * k, IM_COL32(236, 242, 250, 255));
    Hub(g, c, 15 * k, blue);
    dl->AddCircle(c, 21 * k, g.A(blue, 0.6f), 32, 1.5f * k);
    Glass(g, c, R, 0.8f);
    // gear right of the hub under the end of the scale, the unit under it, the speed below the hub
    Seg7Text(g, c.x + 108 * k, c.y - 12 * k, 28 * k, 46 * k, 7.5f * k, 1, g.GearOr(), g.Reverse() ? g.red : blue);
    Fancy(g, g.label, 20 * k, {c.x + 112 * k, c.y + 50 * k}, g.Unit(), g.A(ice), g.A(Shade(ice, 0.8f)), 1, 0.5f, 0.18f, 1 * k);
    Seg7Text(g, c.x + 82 * k, c.y + 64 * k, 22 * k, 34 * k, 5.5f * k, 3, std::to_string(g.Speed()), blue);
    if (g.fuel) {  // fuel: a thin arc outside the rim, bottom right
        const float fr = R + 14 * k, b0 = 0.56f * kPi, b1 = 0.14f * kPi;
        ArcFill(g, c, fr, b0, b1, g.r->fuel, 5 * k, g.FuelC(), false);
        const ImVec2 fe = At(c, b0, fr);
        Txt(dl, g.label, 11 * k, {fe.x - 10 * k, fe.y}, g.A(ice, 0.8f), "FUEL", 1, 0.5f, 0.12f, 1 * k);
    }
    Frame(c, k, g.turbo ? -R / k - 50 - 65 : -R / k - 8, -R / k - 10, R / k + 20, R / k + (g.fuel ? 30 : 8));
}

void DrawStyle(ImDrawList* dl, float w, float h, int style, const Reading& r, float shownSpeed, float shownRpm, float fade, bool kmh,
               float size);

// A round gauge at the bottom right: RPM as a lit arc of segments (the menu's accents, red near the top), the speed
// in the middle, the gear in a badge in the arc's opening. Values ease toward the script thread's readings.
// Every style is drawn somewhere, then moved: the box around all it ever drew (since the style or size changed) goes
// into the chosen corner, the same distance from the edges for all of them. The box only grows, so a moving needle or
// a wider number never shifts the gauge.
// The game's banners at the bottom right, sized with the screen's height: the call's measured on a 2560x1440 picture (520 x 106,
// 40 from the right, 35 from the bottom), a tip's or text message's 520 x 142 with two lines, and its button
// 60 further left; room for a line more. Two buttons with short
// words take 175 x 120 there; some room for longer ones.
// How far a box has to go to be clear of one: not at all if it isn't in the way, else just out of it. Up for a call (subtitles are
// in the middle), left for the others, unless the other way is a lot shorter.
static ImVec2 BannerShift(float x, float y, float bw, float bh, float w, float h, int banner) {
    const float gap = h * 0.012f, left = w - h * (banner == kButtons ? 0.18f : banner == kTextBanner ? 0.435f : 0.389f) - gap, right = w - h * 0.028f + gap, bottom = h * 0.976f + gap;
    const float top = h * (banner == kTextBanner ? 0.85f : banner == kButtons ? 0.892f : 0.902f) - gap;
    if (x + bw <= left || x >= right || y + bh <= top || y >= bottom)
        return {};
    const float up = y + bh - top, aside = x + bw - left;
    const bool goUp = banner != kCallBanner ? up * (banner == kTextBanner ? 4 : 3) < aside : up <= aside * 3;
    return goUp ? ImVec2(0, -std::min(up, std::max(y, 0.0f))) : ImVec2(-std::min(aside, std::max(x, 0.0f)), 0);
}

void PlaceSpeedo(ImDrawList* dl, int v0, float w, float h, int key, bool fit) {
    static float x0, y0, x1, y1;
    static int lastKey = -1;
    static double lastAt = 0;
    const int size = g_speedoSize.load(std::memory_order_relaxed);
    const float px = float(g_speedoX.load(std::memory_order_relaxed)), py = float(g_speedoY.load(std::memory_order_relaxed));
    key = key * 1000 + size;
    const double t = Now();
    if (key != lastKey || t - lastAt > 2 || dl->VtxBuffer.Size <= v0)
        x0 = y0 = 1e9f, x1 = y1 = -1e9f, lastKey = key;
    static float call = 0, text = 0, buttons = 0;  // 0 its own place, 1 out of that banner's way
    const int banner = g_banner.load(std::memory_order_relaxed);
    const float step = float(std::clamp(t - lastAt, 0.0, 0.1)) * 4;
    call = std::clamp(call + (banner == kCallBanner ? step : -step), 0.0f, 1.0f);
    text = std::clamp(text + (banner == kTextBanner ? step : -step), 0.0f, 1.0f);
    buttons = std::clamp(buttons + (banner == kButtons ? step : -step), 0.0f, 1.0f);
    lastAt = t;
    for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
        const ImVec2 p = dl->VtxBuffer[i].pos;
        x0 = std::min(x0, p.x), y0 = std::min(y0, p.y), x1 = std::max(x1, p.x), y1 = std::max(y1, p.y);
    }
    if (x1 < x0)
        return;
    if (fit && g_styleBoxSet)  // a built-in style's own layout box: glows and shades don't count
        x0 = g_styleBox.x, y0 = g_styleBox.y, x1 = g_styleBox.z, y1 = g_styleBox.w;
    // the built-in styles all come out the same size: their box fitted into one frame (Size scales the frame)
    const float u = h / 1080.0f * std::clamp(size, 50, 200) / 100.0f;
    // same visual weight: the box's area made that of a 320 x 320 square, no taller than 380, no wider than 560
    const float bw0 = std::max(1.0f, x1 - x0), bh0 = std::max(1.0f, y1 - y0);
    const float wt = fit && g_styleBoxSet ? g_styleWeight : 1.0f;
    const float s = fit ? wt * std::min({320 * u / std::sqrt(bw0 * bh0), 380 * u / bh0, 560 * u / bw0}) : 1.0f;
    const float bw = (x1 - x0) * s, bh = (y1 - y0) * s;
    // pixels from the left / top edge, or (negative) from the right / bottom edge; at least half of it stays on screen
    float X = std::clamp(px >= 0 ? px : w + px - bw, -bw * 0.5f, w - bw * 0.5f), Y = std::clamp(py >= 0 ? py : h + py - bh, -bh * 0.5f, h - bh * 0.5f);
    const ImVec2 c = BannerShift(X, Y, bw, bh, w, h, kCallBanner), m = BannerShift(X, Y, bw, bh, w, h, kTextBanner),
                 b = BannerShift(X, Y, bw, bh, w, h, kButtons);
    const float kc = call * call * (3 - 2 * call), km = text * text * (3 - 2 * text), kb = buttons * buttons * (3 - 2 * buttons);
    X += c.x * kc + m.x * km + b.x * kb, Y += c.y * kc + m.y * km + b.y * kb;
    for (int i = v0; i < dl->VtxBuffer.Size; ++i) {
        ImVec2& p = dl->VtxBuffer[i].pos;
        p = {X + (p.x - x0) * s, Y + (p.y - y0) * s};
    }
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
    d.top = ScaleTop(r), d.limit = r.limitRpm, d.upshift = r.shiftRpm;
    d.gear = r.gear, d.gears = r.gears;
    d.fuel = r.fuel, d.nitro = r.nitro, d.nitroOn = r.nitroOn, d.boost = r.boost;
    d.throttle = r.throttle, d.induction = r.induction, d.bike = r.bike;
    {
        Gauge g{};
        g.r = &r, g.top = d.top;
        d.redline = g.RedAt() * d.top;
    }
    d.showTurbo = g_speedoTurbo.load(std::memory_order_relaxed) && r.induction != 0;
    d.showNitro = g_speedoNitro.load(std::memory_order_relaxed) && r.nitro >= 0;
    d.showFuel = g_speedoFuel.load(std::memory_order_relaxed) && r.fuel >= 0;
    const Colours c = Palette(g_speedoStyle.load(std::memory_order_relaxed));  // a script style: the menu's accents + defaults
    const uint32_t v[] = {c.main, c.second, c.red, c.text, c.nos, c.fuel, c.boost, c.face, c.revs};
    std::copy(std::begin(v), std::end(v), d.colours);
    return true;
}

void SpeedoFake(float speedMs, float rpm, float maxRpm, int gear, int gears) {
    std::lock_guard lk(g_mu);
    g_now = Reading{speedMs, rpm, maxRpm, gear, gears, 1e18};
    g_fake = true;
}

void DrawSpeedo(ImDrawList* dl, float w, float h) {
#if SKYLINE_DEV
    // Offline pictures (a stand-in for PengVIn): SKYLINE_SPEEDO="style:kmh:m/s:rpm:limiter:gear:gears:fuel:nitro:nitroOn:boost"
    if (static const char* custom = getenv("SKYLINE_SPEEDO_CUSTOM"); custom) {  // preview the colour pickers
        static bool once = false;
        if (!once) {
            once = true;
            g_speedoColours = 2;
            const ImU32 v[] = {IM_COL32(255, 220, 0, 255), IM_COL32(0, 255, 255, 255), IM_COL32(255, 0, 255, 255), IM_COL32(255, 150, 150, 255),
                               IM_COL32(120, 255, 0, 255), IM_COL32(255, 128, 0, 255), IM_COL32(170, 90, 255, 255), IM_COL32(60, 20, 10, 255), IM_COL32(255, 255, 255, 255)};
            for (int i = 0; i < 9; ++i)
                kSpeedoColourSlots[i]->v.store(v[i]);
        }
    }
    if (static const char* fake = getenv("SKYLINE_SPEEDO"); fake) {
        float v[11]{};
        if (std::sscanf(fake, "%f:%f:%f:%f:%f:%f:%f:%f:%f:%f:%f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8], &v[9],
                        &v[10]) == 11) {
            g_speedo = true, g_speedoStyle = int(v[0]), g_speedoUnits = int(v[1]);
            std::lock_guard lk(g_mu);
            g_now = Reading{v[2], v[3], v[4], int(v[5]), int(v[6]), 1e18, v[7], v[8], v[9] != 0, v[10], v[4], false, 0, 1};  // maxRpm = the limiter, a turbo
            g_fake = true, g_fakeBanner = getenv("SKYLINE_BANNER") ? atoi(getenv("SKYLINE_BANNER")) : 0;
            if (g_fakeBanner)
                g_banner = g_fakeBanner;
        }
    }
    if (!g_speedo.load(std::memory_order_relaxed) || (!g_screenOk.load(std::memory_order_relaxed) && !g_fake))
        return;
#else
    if (!g_speedo.load(std::memory_order_relaxed) || !g_screenOk.load(std::memory_order_relaxed))
        return;
#endif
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
    // fading out (out of the car, a d-pad wheel, a cutscene): keep drawing the last real reading, not an empty one
    // (owner 2026-12-21: on a d-pad press it jumped into a default look and size while fading)
    static Reading last;
    if (live)
        last = r;
    else
        r = last;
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
    g_styleBoxSet = false;
    DrawStyle(dl, w, h, style, r, shownSpeed, shownRpm, fade, kmh, size);
    PlaceSpeedo(dl, v0, w, h, style, true);
}

void DrawStyle(ImDrawList* dl, float w, float h, int style, const Reading& r, float shownSpeed, float shownRpm, float fade, bool kmh,
               float size) {
    Gauge g{dl, h / 1080.0f * size, fade, static_cast<ImFont*>(menu::TitleFont()), static_cast<ImFont*>(menu::HeadingFont()),
            0, 0, &r, shownSpeed * (kmh ? 3.6f : 2.2369363f), shownRpm,
            ScaleTop(r), kmh,
            g_speedoTurbo.load(std::memory_order_relaxed) && r.induction != 0, g_speedoNitro.load(std::memory_order_relaxed) && r.nitro >= 0,
            g_speedoFuel.load(std::memory_order_relaxed) && r.fuel >= 0};
    if (!g.num)
        g.num = ImGui::GetFont();
    if (!g.label)
        g.label = ImGui::GetFont();
    const Colours pc = Palette(style);
    g.main = pc.main, g.second = pc.second, g.red = pc.red, g.text = pc.text, g.nos = pc.nos, g.fuelC = pc.fuel, g.boost = pc.boost,
    g.face = pc.face, g.revs = pc.revs;
    g.shadowAmt = std::clamp(g_speedoShadow.load(std::memory_order_relaxed), 0, 100) / 100.0f;
    const bool picked = g_speedoColours.load(std::memory_order_relaxed) == 2;
    if (picked)
        g.shadowRgb = g_speedoShadowC.get();
    glow::Tint tint{std::clamp(g_speedoGlow.load(std::memory_order_relaxed), 0, 100) / 100.0f, picked ? g_speedoGlowC.get() : 0u};
    glow::SetTint(&tint);
    struct Untint {
        ~Untint() { glow::SetTint(nullptr); }
    } untint;
    const ImVec2 c(w * 0.5f, h * 0.5f);  // anywhere: PlaceSpeedo moves it
    switch (style) {
    case 0: DrawSport(g, c); break;
    case 1: DrawStreet(g, c); break;
    case 2: DrawMinimal(g, c); break;
    case 3: DrawRaceDash(g, c); break;
    case 4: DrawClassic(g, c); break;
    default: DrawTuner(g, c); break;
    }
}


void SeedSpeedoColours() {
    for (menu::Colour* c : kSpeedoColourSlots)
        if (c->get() != c->def)
            return;
    if (g_speedoGlowC.get() != g_speedoGlowC.def || g_speedoShadowC.get() != g_speedoShadowC.def)
        return;
    const Colours sc = StyleColours(std::clamp(g_speedoStyle.load(), 0, int(kSpeedoStyles.size()) - 1));
    g_speedoGlowC.v.store(sc.main);  // the glow takes the scale's colour; shadows stay black
    const ImU32 v[] = {sc.main, sc.second, sc.red, sc.text, sc.nos, sc.fuel, sc.boost, sc.face, sc.revs};
    for (int i = 0; i < 9; ++i)
        kSpeedoColourSlots[i]->v.store(v[i]);
}

}  // namespace features
