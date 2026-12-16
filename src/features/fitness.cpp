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

constexpr int kGymStats[] = {0, 1, 3};  // health, stamina, Focus
static const char* const kGymNames[] = {"health", "stamina", "focus"};

// Sets health, stamina and Focus to rank 100 where they are lower; logs what changed.
// The levels live in the story's script save data, record type ScriptCharacterPhysique (Save Garage, GPL-3, NotHGM:
// engine/levels.py and docs/physique-notes.md, facts only; the game loads its levels from this copy). Found live
// 2026-12-14 in the script object heap ([title+0xABCE178] base, size [title+0xABCE1B0], VISE): one record per
// character, Jason's and Lucia's 0x80 apart, 4-byte fields as the save schema "LSCH" lists them:
//   +00 character key (Jason 072B3FF4, Lucia D058819F: their PERSCHAR hashes) +04 body value (4 x strength + weight)
//   +10 calorie balance (float) +14/+18/+1C strength level/points/sessions +20/+24/+28 cardio +2C/+30 focus
// Levels count from 0 (the app shows level + 1). Tops (Save Garage): Lucia strength 4, Jason 3, cardio and focus 3.
// The pair is used only when exactly one is found and each record's levels equal the game's own stats
// (STAT_ID_GET_INT currentlevel muscle/cardio/focus char<name>).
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
            why = "the records don't match the game's stats";
            LOG_W("features: fitness: %s record %u/%u/%u, stats %d/%d/%d", who[i], f.str, f.cardio, f.focus, s, c, fo);
            return false;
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

// Script thread: read the current character's levels into the menu values.
void FitRefresh() {
    uintptr_t a[2];
    std::string why;
    int w = FitWho();
    g_fitWho = w;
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
    LOG_I("features: fitness: %s strength %u->%u cardio %u->%u focus %u->%u body %u->%u", w ? "Lucia" : "Jason",
          before.str, after.str, before.cardio, after.cardio, before.focus, after.focus, before.body, after.body);
    g_fitStr = int(after.str) + 1, g_fitCardio = int(after.cardio) + 1, g_fitFocus = int(after.focus) + 1;
    menu::Notify("Fitness: strength " + std::to_string(after.str + 1) + ", cardio " +
                 std::to_string(after.cardio + 1) + ", focus " + std::to_string(after.focus + 1));
}

void GymMax(Handle ped, bool always) {
    std::string what;
    for (int i = 0; i < 3; i++) {
        int before = int(CallInt(N_GET_ATTR_RANK, Args().h(ped).i(kGymStats[i])));
        if (before >= 100 && !always)
            continue;
        Call(N_SET_ATTR_RANK, Args().h(ped).i(kGymStats[i]).i(100));
        int after = int(CallInt(N_GET_ATTR_RANK, Args().h(ped).i(kGymStats[i])));
        if (after != before)
            what += std::string(what.empty() ? "" : ", ") + kGymNames[i] + " " + std::to_string(before) + " -> " +
                    std::to_string(after);
    }
    if (!what.empty())
        LOG_I("features: gym stats: %s", what.c_str());
}

}  // namespace features
