#pragma once
// Player tab: god mode, stamina, wanted level and the other switches on the player; Focus.
#include "game/calls.h"
#include "game/native_list.h"

#include <atomic>

namespace features {

// Toggles that set a state on the player ped: applied on change, and again every second while on (a new ped after
// death or a mission switch starts without it).
struct PedToggle {
    const char* id;
    std::atomic<bool> want{false};
    bool applied = false;
    int lastFrame = -100000;
    Handle ped;
    void (*apply)(Handle ped, bool on);
};

inline PedToggle g_god{"god_mode", {}, false, -100000, {},
                [](Handle p, bool on) { Call(N_SET_ENTITY_INVINCIBLE, Args().h(p).b(on)); }};
inline PedToggle g_policeIgnore{"police_ignore", {}, false, -100000, {},
                         [](Handle p, bool on) { Call(N_SET_POLICE_IGNORE_PLAYER, Args().h(p).b(on)); }};
inline PedToggle g_everyoneIgnore{"everyone_ignore", {}, false, -100000, {},
                           [](Handle p, bool on) { Call(N_SET_EVERYONE_IGNORE_PLAYER, Args().h(p).b(on)); }};
inline PedToggle g_noRagdoll{"no_ragdoll", {}, false, -100000, {},
                      [](Handle p, bool on) { Call(N_SET_PED_CAN_RAGDOLL, Args().h(p).b(!on)); }};
inline PedToggle g_invisible{"invisible", {}, false, -100000, {},
                      [](Handle p, bool on) { Call(N_SET_ENTITY_VISIBLE, Args().h(p).b(!on)); }};

// PCF_InfiniteStamina = 540 (VISE, checked in the game code; SET_PED_CONFIG_FLAG bounds-checks the index <= 0x45B).
inline PedToggle g_stamina{"infinite_stamina", {}, false, -100000, {}, [](Handle p, bool on) {
                        Call(N_SET_PED_CONFIG_FLAG, Args().h(p).i(540).b(on));
                        Call(N_SET_STAMINA_DEPLETION, Args().h(p).f(on ? 0.0f : 1.0f));
                        Call(N_SET_STAMINA_RECHARGE, Args().h(p).f(on ? 10.0f : 1.0f));
                    }};

inline PedToggle g_infAmmo{"infinite_ammo", {}, false, -100000, {},
                    [](Handle p, bool on) { Call(N_SET_PED_INFINITE_AMMO_ALL, Args().h(p).b(on)); }};
inline PedToggle g_noReload{"no_reload", {}, false, -100000, {},
                     [](Handle p, bool on) { Call(N_SET_PED_INFINITE_AMMO_CLIP, Args().h(p).b(on)); }};
// SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE: 0 default, 1 never (stored in 3 bits at the ped component's +0xB08, read offline).
inline PedToggle g_stayOnBike{"stay_on_bike", {}, false, -100000, {},
                       [](Handle p, bool on) { Call(N_CAN_KNOCK_OFF, Args().h(p).i(on ? 1 : 0)); }};
inline PedToggle* kToggles[] = {&g_god,     &g_policeIgnore, &g_everyoneIgnore, &g_noRagdoll,
                         &g_invisible, &g_stamina,    &g_infAmmo,        &g_noReload, &g_stayOnBike};
inline std::atomic<bool> g_neverWanted{false};
inline std::atomic<bool> g_reqHeal{false}, g_reqTeleport{false}, g_reqArmour{false}, g_reqSavePlace{false}, g_reqBack{false};
inline std::atomic<int> g_reqPlace{-1};
inline std::atomic<int> g_wantedLevel{0};
inline std::atomic<bool> g_infFocus{false};

void FocusStep(Handle ped, int frame);
void FillArmour(Handle ped);

}  // namespace features
