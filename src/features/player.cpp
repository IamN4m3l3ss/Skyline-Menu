#include "features/player.h"

#include "core/core.h"
#include "game/calls.h"
#include "game/native_list.h"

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

}  // namespace features
