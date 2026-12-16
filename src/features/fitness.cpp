#include "features/fitness.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/probe.h"
#include "game/title.h"
#include "menu/menu.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace features {

// The levels live in the story's script save data, record type ScriptCharacterPhysique (Save Garage, GPL-3, NotHGM:
// engine/levels.py and docs/physique-notes.md, facts only; the game loads its levels from this copy). Found live
// 2026-12-14 in the script object heap ([title+0xABCE178] base, size [title+0xABCE1B0], VISE): one record per
// character, Jason's and Lucia's 0x80 apart, 4-byte fields as the save schema "LSCH" lists them:
//   +00 character key (Jason 072B3FF4, Lucia D058819F: their PERSCHAR hashes) +04 body value (4 x strength + weight)
//   +10 calorie balance (float) +14/+18/+1C strength level/points/sessions +20/+24/+28 cardio +2C/+30 focus
// Levels count from 0 (the app shows level + 1). Tops (Save Garage): Lucia strength 4, Jason 3, cardio and focus 3.
// The pair is used only when exactly one is found. The game keeps each level a second time in its stats (currentlevel
// muscle/cardio/focus char<name>): both are set.
constexpr uint32_t kFitJason = 0x072B3FF4u, kFitLucia = 0xD058819Fu;

constexpr uint32_t kFitBody = 0x04, kFitStr = 0x14, kFitCardio = 0x20, kFitFocus = 0x2C;

struct FitLevels {
    uint32_t body = 0, str = 0, strPts = 0, strSess = 0, cardio = 0, cardioPts = 0, cardioSess = 0, focus = 0,
             focusPts = 0;
};

static bool FitRead(uintptr_t a, uint32_t key, FitLevels& f) {
    uint32_t v[15];
    if (!probe::Read(a, v, sizeof v) || v[0] != key || v[2] || v[3] || !v[13])
        return false;
    float cal;
    std::memcpy(&cal, &v[4], 4);
    f = {v[1], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12]};
    return f.body <= 19 && f.str <= 4 && f.cardio <= 3 && f.focus <= 3 && f.strSess <= 3 && f.cardioSess <= 3 &&
           f.strPts < 100000 && f.cardioPts < 100000 && f.focusPts < 100000 && std::isfinite(cal) &&
           std::fabs(cal) <= 10000;
}

static int FitStat(const char* base, const char* perm, const char* who) {
    alignas(16) uint32_t id[4] = {Joaat(base), Joaat(perm), Joaat(std::string("char") + who), 0};
    alignas(16) int64_t out = -1;
    if (!N_STAT_GET_INT.n || !(CallInt(N_STAT_GET_INT, Args().p(id).p(&out)) & 0xFF))
        return -1;
    return int(int32_t(out));
}

// The game applies it a frame later: reading it back right away still gives the old value (2026-12-16).
static bool FitStatSet(const char* base, const char* perm, int who, int v) {
    alignas(16) uint32_t id[4] = {Joaat(base), Joaat(perm), Joaat(who ? "charlucia" : "charjason"), 0};
    return N_STAT_SET_INT.n && (CallInt(N_STAT_SET_INT, Args().p(id).i(v)) & 0xFF);
}

// Script thread. addr[0] Jason, addr[1] Lucia.
static bool FitFind(uintptr_t addr[2], std::string& why) {
    probe::Module t;
    uint64_t heap = 0, size = 0;
    if (!probe::Title(t) || !Rd(addr::script_heap.at, heap) || !Rd(addr::script_heap_size.at, size) || !heap || !size ||
        size > (64ull << 20)) {
        why = "the script heap isn't where expected";
        return false;
    }
    std::vector<uint8_t> buf(size);
    for (uint64_t o = 0; o < size; o += 1 << 20)
        if (!probe::Read(heap + o, buf.data() + o, std::min<uint64_t>(1 << 20, size - o))) {
            why = "the script heap can't be read";
            return false;
        }
    int pairs = 0;
    for (uint64_t o = 0; o + 0x80 + 0x3C <= size; o += 4) {
        uint32_t k;
        std::memcpy(&k, &buf[o], 4);
        if (k != kFitJason)
            continue;
        for (int64_t d : {0x80ll, -0x80ll}) {
            int64_t lo = int64_t(o) + d;
            if (lo < 0 || uint64_t(lo) + 0x3C > size)
                continue;
            FitLevels j, l;
            if (FitRead(heap + o, kFitJason, j) && FitRead(heap + lo, kFitLucia, l)) {
                if (++pairs == 1)
                    addr[0] = heap + o, addr[1] = heap + lo;
            }
        }
    }
    if (pairs != 1) {
        why = pairs ? "more than one set of records found" : "the records weren't found";
        return false;
    }
    // each record's levels must be the game's own stats
    const char* who[2] = {"jason", "lucia"};
    uint32_t keys[2] = {kFitJason, kFitLucia};
    for (int i = 0; i < 2; i++) {
        FitLevels f;
        FitRead(addr[i], keys[i], f);
        int s = FitStat("currentlevel", "muscle", who[i]), c = FitStat("currentlevel", "cardio", who[i]),
            fo = FitStat("currentlevel", "focus", who[i]);
        if (s != int(f.str) || c != int(f.cardio) || fo != int(f.focus)) {
            if (s < 0 || c < 0 || fo < 0) {
                why = "the game's stats can't be read";
                return false;
            }
            // Older Skyline versions set the record alone. Setting a level puts both right.
            LOG_W("features: fitness: %s record %u/%u/%u, stats %d/%d/%d", who[i], f.str, f.cardio, f.focus, s, c, fo);
        }
    }
    return true;
}

// Set one character's levels (-1 = keep) as a level-up leaves them: points and sessions 0, the body value
// 4 x strength + weight (weight 0 beside the top strength, as the game's saves hold it).
static bool FitSet(uintptr_t a, uint32_t key, int str, int cardio, int focus, std::string& why) {
    FitLevels f;
    if (!FitRead(a, key, f)) {
        why = "the record changed";
        return false;
    }
    int top = key == kFitLucia ? 4 : 3;
    bool ok = true;
    if (str >= 0 && uint32_t(str) != f.str) {
        str = std::clamp(str, 0, top);
        uint32_t weight = str == top ? 0 : f.body % 4;
        ok &= Wr(a + kFitStr, uint32_t(str)) && Wr(a + kFitStr + 4, 0u) && Wr(a + kFitStr + 8, 0u) &&
              Wr(a + kFitBody, uint32_t(4 * str) + weight);
    }
    if (cardio >= 0 && uint32_t(cardio) != f.cardio)
        ok &= Wr(a + kFitCardio, uint32_t(std::clamp(cardio, 0, 3))) && Wr(a + kFitCardio + 4, 0u) &&
              Wr(a + kFitCardio + 8, 0u);
    if (focus >= 0 && uint32_t(focus) != f.focus)
        ok &= Wr(a + kFitFocus, uint32_t(std::clamp(focus, 0, 3))) && Wr(a + kFitFocus + 4, 0u);
    if (!ok)
        why = "a write failed";
    return ok;
}

static std::atomic<int> g_fitWho{-1};                                   // 0 Jason, 1 Lucia, -1 unknown

static int FitWho() {
    Handle ped = PlayerPed();
    uint32_t ch = 0;
    if (ped && N_PERSCHAR_OF_PED.n && N_PERSCHAR_HASH.n)
        if (Handle pc = CallHandle(N_PERSCHAR_OF_PED, Args().h(ped)))
            ch = uint32_t(CallInt(N_PERSCHAR_HASH, Args().h(pc)));
    return ch == kFitJason ? 0 : ch == kFitLucia ? 1 : -1;
}

// The bars, 0..100. The game keeps each one four times: as attribute n and n + 30 of the ped, and as points and rank in
// the character's stats (all read and set live 2026-12-16; numbers and names: Save Garage, facts only).
struct GymBar {
    int attr, mirror;
    const char* stat;
};
constexpr GymBar kGym[kGymBars] = {{0, 30, "healthmax"}, {1, 31, "staminamax"}, {2, 32, "meleestaminamax"},
                                   {3, 33, "specialabilitymax"}};
static int g_gymHeld[2][kGymBars] = {{-1, -1, -1, -1}, {-1, -1, -1, -1}};  // locked, Jason / Lucia

static int GymRead(Handle ped, int attr) { return int(CallInt(N_GET_ATTR_RANK, Args().h(ped).i(attr), -1)); }

static void GymWrite(Handle ped, int who, int bar, int v) {
    const GymBar& b = kGym[bar];
    Call(N_SET_ATTR_RANK, Args().h(ped).i(b.attr).i(v));
    Call(N_SET_ATTR_RANK, Args().h(ped).i(b.mirror).i(v));
    FitStatSet("points", b.stat, who, v), FitStatSet("rank", b.stat, who, v);
}

// Script thread, from the menu: one bar, or all (bar -1).
void GymSet(int bar, int v) {
    Handle ped = PlayerPed();
    int who = FitWho();
    if (!ped || who < 0)
        return menu::Notify("Fitness: can't tell whether you are Jason or Lucia");
    for (int i = bar < 0 ? 0 : bar; i <= (bar < 0 ? kGymBars - 1 : bar); i++) {
        GymWrite(ped, who, i, v);
        int now = GymRead(ped, kGym[i].attr);
        if (now != v)
            LOG_W("features: fitness: attribute %d is %d after setting it to %d", kGym[i].attr, now, v);
        g_gymBar[i] = v;
        g_gymHeld[who][i] = g_gymLock.load() ? v : -1;
    }
}

// Every second: the lock puts back what the game changed. Each character holds their own values.
void GymStep(Handle ped) {
    static double next = 0;
    double now = core::Host()->Now();
    if (now < next)
        return;
    next = now + 1.0;
    if (!g_gymLock.load()) {
        for (auto& c : g_gymHeld)
            std::fill(std::begin(c), std::end(c), -1);
        return;
    }
    int who = FitWho();
    if (who < 0)
        return;
    for (int i = 0; i < kGymBars; i++) {
        int& held = g_gymHeld[who][i];
        int v = GymRead(ped, kGym[i].attr);
        if (held < 0)
            held = v;
        else if (v >= 0 && (v != held || GymRead(ped, kGym[i].mirror) != held)) {
            LOG_I("features: fitness: attribute %d moved to %d while locked: back to %d", kGym[i].attr, v, held);
            GymWrite(ped, who, i, held);
        }
    }
}

// Script thread: read the current character's values into the menu.
void FitRefresh() {
    uintptr_t a[2];
    std::string why;
    int w = FitWho();
    g_fitWho = w;
    if (Handle ped = PlayerPed())
        for (int i = 0; i < kGymBars; i++)
            if (int v = GymRead(ped, kGym[i].attr); v >= 0)
                g_gymBar[i] = v;
    static bool logged = false;
    bool found = w >= 0 && FitFind(a, why);
    if (!logged) {  // once per core start: whether the records are found (read only)
        logged = true;
        FitLevels j, l;
        if (found && FitRead(a[0], kFitJason, j) && FitRead(a[1], kFitLucia, l))
            LOG_I("features: fitness: records at %p / %p, Jason %u/%u/%u, Lucia %u/%u/%u (0-based), you are %s",
                  reinterpret_cast<void*>(a[0]), reinterpret_cast<void*>(a[1]), j.str, j.cardio, j.focus, l.str,
                  l.cardio, l.focus, w ? "Lucia" : "Jason");
        else
            LOG_W("features: fitness: UNAVAILABLE: %s", w < 0 ? "can't tell who you are" : why.c_str());
    }
    if (!found)
        return;
    FitLevels f;
    if (FitRead(a[w], w ? kFitLucia : kFitJason, f)) {
        g_fitStr = int(f.str) + 1, g_fitCardio = int(f.cardio) + 1, g_fitFocus = int(f.focus) + 1;
    }
}

// Script thread: str/cardio/focus 1-based as the app shows them, 0 = keep; max = every level to its top.
void FitApply(int str, int cardio, int focus, bool max) {
    uintptr_t a[2];
    std::string why;
    int w = FitWho();
    if (w < 0)
        return menu::Notify("Fitness: can't tell whether you are Jason or Lucia");
    if (!FitFind(a, why)) {
        LOG_W("features: fitness: UNAVAILABLE: %s", why.c_str());
        return menu::Notify("Fitness: " + why);
    }
    uint32_t key = w ? kFitLucia : kFitJason;
    FitLevels before, after;
    FitRead(a[w], key, before);
    int top = w ? 4 : 3;
    if (max)
        str = top + 1, cardio = 4, focus = 4;
    if (!FitSet(a[w], key, str - 1, cardio - 1, focus - 1, why))
        return menu::Notify("Fitness: " + why);
    FitRead(a[w], key, after);
    // the copy in the stats, with the level-ups it counts; and the muscle that goes with the strength
    auto stat = [w](const char* perm, uint32_t was, uint32_t is) {
        if (FitStat("currentlevel", perm, w ? "lucia" : "jason") != int(is))
            FitStatSet("currentlevel", perm, w, int(is));
        if (was == is)
            return;
        const char* count = is > was ? "numlevelups" : "numleveldowns";
        int n = FitStat(count, perm, w ? "lucia" : "jason");
        if (n >= 0)
            FitStatSet(count, perm, w, n + int(is > was ? is - was : was - is));
    };
    stat("muscle", before.str, after.str);
    stat("cardio", before.cardio, after.cardio);
    stat("focus", before.focus, after.focus);
    // The muscle that goes with the strength: level, look, body fat (the game's own table, read live 2026-12-16). The body
    // itself, and "Muscle" in the app, is a MetaPed kit the game picks by the body value when the save loads.
    if (before.str != after.str || max) {
        constexpr int kLook[2][5] = {{40, 60, 80, 100, 100}, {40, 60, 80, 90, 100}}, kFat[4] = {40, 60, 80, 100};
        Handle ped = PlayerPed();
        Call(N_SET_ATTR_RANK, Args().h(ped).i(28).i(int(after.str)));
        Call(N_SET_ATTR_RANK, Args().h(ped).i(29).i(kLook[w][std::min(after.str, 4u)]));
        Call(N_SET_ATTR_RANK, Args().h(ped).i(14).i(kFat[after.body % 4]));
    }
    LOG_I("features: fitness: %s strength %u->%u cardio %u->%u focus %u->%u body %u->%u", w ? "Lucia" : "Jason",
          before.str, after.str, before.cardio, after.cardio, before.focus, after.focus, before.body, after.body);
    g_fitStr = int(after.str) + 1, g_fitCardio = int(after.cardio) + 1, g_fitFocus = int(after.focus) + 1;
    menu::Notify("Fitness: strength " + std::to_string(after.str + 1) + ", cardio " +
                 std::to_string(after.cardio + 1) + ", focus " + std::to_string(after.focus + 1));
}

}  // namespace features
