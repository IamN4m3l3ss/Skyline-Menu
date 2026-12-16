#include "features/story.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/probe.h"
#include "game/title.h"
#include "menu/menu.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace features {

static int g_relLocked = -1;
static double g_relNextLock = 0;

uintptr_t StoryObject() {
    probe::Module t;
    uint64_t obj = 0;
    return Rd(addr::relationship_story.at, obj) && obj >= 0x10000 ? uintptr_t(obj) : 0;
}

static int RelGrade(int v) { return v < 21 ? 0 : v < 61 ? 1 : v < 86 ? 2 : 3; }

// Kerosene src/relationship.cpp (MIT; method from oakboat/gta6master, MIT): widen the story range and clear the
// "no changes" byte, set, put both back at once (the value stays), then the matching grade.
bool RelSet(int v, bool quiet) {
    v = std::clamp(v, 0, 100);
    uintptr_t o = StoryObject();
    int hi = 0, lo = 0;
    uint8_t b190 = 0, b191 = 0;
    if (!o || !Rd(o + 0x188, hi) || !Rd(o + 0x18C, lo) || !Rd(o + 0x190, b190) || !Rd(o + 0x191, b191) || lo < 0 ||
        hi > 100 || lo > hi || b191 > 1) {
        if (!quiet)
            menu::Notify("The relationship can't be changed right now");
        return false;
    }
    if (b190) {
        if (!quiet)
            menu::Notify("The story has the relationship switched off right now");
        return false;
    }
    bool widened = Wr(o + 0x188, std::max(hi, v)) && Wr(o + 0x18C, std::min(lo, v)) && Wr(o + 0x191, uint8_t(0));
    if (widened) {
        Call(N_SET_RELATIONSHIP, Args().i(v).i(0));
        Call(N_SET_RELATIONSHIP_STATE, Args().i(RelGrade(v)));
    }
    Wr(o + 0x188, hi);
    Wr(o + 0x18C, lo);
    Wr(o + 0x191, b191);
    float now = CallFloat(N_GET_RELATIONSHIP, {}, -1);
    int state = 0;
    Rd(o + 0x194, state);
    bool ok = widened && std::fabs(now - float(v)) < 0.5f;
    if (!quiet || !ok)
        LOG_I("features: relationship %d (story range %d..%d) -> reads %.0f, grade %d%s", v, lo, hi, double(now), state,
              ok ? "" : " (didn't take)");
    if (!quiet)
        menu::Notify(ok ? "Relationship set to " + std::to_string(v)
                        : "The relationship didn't change (reads " + std::to_string(int(now)) + ")");
    return ok;
}

void RelStep(double now) {
    if (!g_relLock.load(std::memory_order_relaxed)) {
        g_relLocked = -1;
        return;
    }
    if (now < g_relNextLock)
        return;
    g_relNextLock = now + 2.0;
    float v = CallFloat(N_GET_RELATIONSHIP, {}, -1);
    if (g_relLocked < 0) {
        g_relLocked = int(std::lround(v));
        LOG_I("features: relationship locked on %d", g_relLocked);
    } else if (std::fabs(v - float(g_relLocked)) >= 0.5f) {
        LOG_I("features: relationship moved to %.0f while locked: back to %d", double(v), g_relLocked);
        RelSet(g_relLocked, true);
    }
}

// Criminal profile, per story character (Kerosene src/criminal.cpp, MIT: natives from its contributors' research,
// scores per profile from oakboat/gta6master). Profiles by score: Professional > -11, Hardened > -41,
// Violent > -71, Psycho below; Irredeemable is condition 3 shown over it.
static const uint32_t kStoryKey[2] = {0x257E5BAC, 0x2FE5AF54};  // joaat("jason"), joaat("lucia")

static const float kProfileScore[4] = {0.0f, -26.0f, -56.0f, -85.0f};
static double g_profileNextLock = 0;

int ProfileOf(int who) {
    uint32_t key = kStoryKey[who];
    if (CallInt(N_GET_TEMPERAMENT_COND, Args().i(key)) == 3)
        return 4;
    float score = CallFloat(N_GET_TEMPERAMENT, Args().i(key));
    return score > -11 ? 0 : score > -41 ? 1 : score > -71 ? 2 : 3;
}

bool ProfileSet(int who, int pick, bool quiet) {
    if (!StoryObject()) {  // the game's lookup reads it without a check
        if (!quiet)
            menu::Notify("The criminal profile isn't available right now");
        return false;
    }
    uint32_t key = kStoryKey[who];
    int before = ProfileOf(who);
    if (pick == 4) {
        Call(N_SET_TEMPERAMENT_COND, Args().i(key).i(3));
    } else {
        Call(N_SET_TEMPERAMENT, Args().i(key).f(kProfileScore[pick]));
        if (CallInt(N_GET_TEMPERAMENT_COND, Args().i(key)) == 3)
            Call(N_SET_TEMPERAMENT_COND, Args().i(key).i(0));
    }
    int after = ProfileOf(who);
    int level = CallInt(N_GET_TEMPERAMENT_LEVEL, Args().i(key));
    LOG_I("features: criminal profile %s: %s -> %s (level %d, score %.1f)", kStoryName[who], kProfileName[before],
          kProfileName[after], level, double(CallFloat(N_GET_TEMPERAMENT, Args().i(key))));
    if (!quiet)
        menu::Notify(after == pick ? std::string(kStoryName[who]) + ": " + kProfileName[pick]
                                   : std::string("The profile didn't change (") + kProfileName[after] + ")");
    return after == pick;
}

void ProfileStep(double now) {
    if (!g_profileLock.load(std::memory_order_relaxed)) {
        g_profileLocked[0] = g_profileLocked[1] = -1;
        return;
    }
    if (now < g_profileNextLock || !StoryObject())
        return;
    g_profileNextLock = now + 1.0;
    for (int who = 0; who < 2; ++who) {
        int cur = ProfileOf(who);
        if (g_profileLocked[who] < 0)
            g_profileLocked[who] = cur;
        else if (cur != g_profileLocked[who]) {
            LOG_I("features: %s's profile moved to %s while locked", kStoryName[who], kProfileName[cur]);
            ProfileSet(who, g_profileLocked[who], true);
        }
    }
}

}  // namespace features
