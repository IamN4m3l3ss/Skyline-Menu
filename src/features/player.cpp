#include "features/player.h"

#include "core/core.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "menu/menu.h"

#include <cmath>

namespace features {

static bool g_focusLogged = false;

void FocusStep(Handle ped, int frame) {
    if (!g_infFocus.load(std::memory_order_relaxed) || frame % 10 != 0)
        return;
    if (!(CallInt(N_ABILITY_ENABLED, Args().h(ped).i(0)) & 0xFF))
        return;  // no Focus on this character (story lock): left alone
    float was = CallFloat(N_ABILITY_METER, Args().h(ped).i(0));
    float first = was;
    for (int i = 0; i < 12; ++i) {  // each charge is capped by the game: charge until it stops rising
        Call(N_ABILITY_CHARGE, Args().h(ped).i(0).f(100.0f).b(true).b(false));
        float now = CallFloat(N_ABILITY_METER, Args().h(ped).i(0));
        if (!(now > was + 0.01f))
            break;
        was = now;
    }
    if (!g_focusLogged) {
        g_focusLogged = true;
        LOG_I("features: focus meter %.2f -> %.2f", double(first), double(was));
    }
}

// Armour is per body part (0-5); a part has a maximum only while the ped wears armour (a vest): without one, every
// _GET_PED_MAX_ARMOUR_ON_BODY_PART is -1 (read live 2026-12-20 on Lucia; Kerosene saw the same: armour comes with the
// vest). _FORCE_SET_PED_ARMOUR_ON_BODY_PART(ped, value, part, 0) sets it (title+0x4BE2490, null-checked, flag 0 = set).
void FillArmour(Handle ped) {
    int filled = 0;
    for (int part = 0; part < 6; ++part) {
        const float max = CallFloat(N_ARMOUR_MAX, Args().h(ped).i(part), -1.0f);
        if (!(max > 0) || !std::isfinite(max))
            continue;
        const float was = CallFloat(N_ARMOUR_GET, Args().h(ped).i(part), -1.0f);
        Call(N_ARMOUR_SET, Args().h(ped).f(max).i(part).i(0));
        LOG_I("features: armour part %d: %.0f -> %.0f (max %.0f)", part, double(was),
              double(CallFloat(N_ARMOUR_GET, Args().h(ped).i(part), -1.0f)), double(max));
        ++filled;
    }
    menu::Notify(filled ? "Armour filled" : "No armour worn");
}

}  // namespace features
