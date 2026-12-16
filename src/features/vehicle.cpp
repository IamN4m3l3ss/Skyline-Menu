#include "features/vehicle.h"

#include "core/core.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "menu/menu.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

namespace features {

void VehGodApply(Handle v, int level) {
    bool on = level != 0;
    Call(N_SET_ENTITY_INVINCIBLE, Args().h(v).b(on));
    Call(N_SET_VEHICLE_STRONG, Args().h(v).b(on));
    Call(N_SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED, Args().h(v).b(!on));
    Call(N_SET_VEHICLE_DEFORMATION_DISABLED, Args().h(v).b(on));
    Call(N_SHIELD_VEHICLE_PROOFS, Args().h(v).b(!on));
    Call(N_SET_VEHICLE_TYRES_CAN_BURST, Args().h(v).b(!on));
}

static const float kSpeedMult[] = {1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 5.0f};

// MODIFY_VEHICLE_TOP_SPEED stores an absolute percentage change (clamped by the game to [-99, 100], 0 = stock) in
// the vehicle (title+0x3D52930). SET_VEHICLE_CHEAT_POWER_INCREASE writes float 0 of the script's power-modifier
// block, which the game ADDS to the other modifiers (title+0x515DA80, vaddps): 0 is stock, so pass mult - 1.
// (VISE resets with 1.0, which leaves +1.0 power on: the "Normal doesn't go back" bug.)
void VehSpeedApply(Handle v, int level) {
    float m = kSpeedMult[std::clamp(level, 0, int(std::size(kSpeedMult)) - 1)];
    Call(N_MODIFY_VEHICLE_TOP_SPEED, Args().h(v).f(std::clamp((m - 1.0f) * 100.0f, -99.0f, 100.0f)));
    Call(N_SET_VEHICLE_CHEAT_POWER_INCREASE, Args().h(v).f(m - 1.0f));
}

void SyncVeh(VehEffect& e, int want, Handle veh, int frame) {
    if (e.on && (!(e.on == veh) || want == 0)) {
        if (Exists(e.on))
            e.apply(e.on, 0);
        e.on = {};
        e.level = 0;
    }
    if (want && veh &&
        (!(e.on == veh) || e.level != want || (e.refresh > 0 && frame - e.frame >= e.refresh))) {
        e.apply(veh, want);
        e.on = veh;
        e.level = want;
        e.frame = frame;
    }
}

// Tracker items in the TRACKER mod slot (joaat names; tiers 2 and 4 binary-verified by VISE).
constexpr uint32_t kTrackerSlot = 0x8C570222;  // joaat("TRACKER")

constexpr uint32_t kTrackers[] = {0x8BC8BE8D /*BASIC_TRACKER*/, 0x3A402C7E, 0xBCD8A25F /*ADVANCED_TRACKER*/,
                                  0x2147F71C, 0x6CFDDD3E /*MILITARY_TRACKER*/};

struct TrackerJob {
    Handle veh;
    std::string label;
    uint32_t item = 0;
    int due = -1, tries = 0;
    bool loud = false, removing = false;
};

static TrackerJob g_trackerJobs[4];

// The removal is queued on the vehicle (title+0x3D1E200 appends the item to a pending list) and applied later, so
// the slot is read back a second later, up to 5 times, removing again each time (Kerosene's trackers.cpp, MIT, does the
// same and also passes the slot name "tracker", as the game's own scripts do; it reports this works in game).
// _REMOVE_MOD_ITEM_FROM_VEHICLE dereferences the vehicle's mod component without a null check: it is only called after
// the (null-checked) slot read found a known tracker, i.e. the component exists.
static void TrackerRemoveCalls(Handle veh, uint32_t item) {
    Call(N_REMOVE_MOD_ITEM, Args().h(veh).i(item));
    Call(N_REMOVE_MOD_ITEM, Args().h(veh).i(kTrackerSlot));
}

// Queue a tracker check/removal on a vehicle `delay` frames from now. loud: notify "no tracker" too.
void QueueTrackerJob(Handle veh, const std::string& label, int delay, bool loud) {
    for (TrackerJob& j : g_trackerJobs)
        if (j.due >= 0 && j.veh == veh)
            return;  // already on it
    for (TrackerJob& j : g_trackerJobs)
        if (j.due < 0) {
            j = TrackerJob{veh, label, 0, g_frame.load() + delay, 0, loud, false};
            return;
        }
    LOG_W("features: tracker: too many checks at once, %s skipped", label.c_str());
}

void TrackerStep(int frame) {
    for (TrackerJob& j : g_trackerJobs) {
        if (j.due < 0 || frame < j.due)
            continue;
        if (!Exists(j.veh)) {
            j = TrackerJob{};
            continue;
        }
        uint32_t now = uint32_t(CallInt(N_GET_MOD_ITEM_IN_SLOT, Args().h(j.veh).i(kTrackerSlot), -1));
        bool tracker = std::find(std::begin(kTrackers), std::end(kTrackers), now) != std::end(kTrackers);
        if (!j.removing) {
            if (now == 0 || now == 0xFFFFFFFF) {
                if (j.loud)
                    menu::Notify("No tracker on " + j.label);
                LOG_I("features: tracker: %s has none", j.label.c_str());
                j = TrackerJob{};
                continue;
            }
            if (!tracker) {
                char b[128];
                snprintf(b, sizeof b, "Unknown item 0x%08X in the tracker slot of %s: left alone", now, j.label.c_str());
                menu::Notify(b);
                LOG_W("features: %s", b);
                j = TrackerJob{};
                continue;
            }
            j.item = now;
            j.removing = true;
            TrackerRemoveCalls(j.veh, now);
            LOG_I("features: tracker 0x%08X on %s: removal queued", now, j.label.c_str());
            j.due = frame + 60;
            continue;
        }
        if (!tracker) {
            LOG_I("features: tracker 0x%08X on %s: removed (slot now 0x%08X) after %d check(s)", j.item,
                  j.label.c_str(), now, j.tries + 1);
            menu::Notify("Tracker removed from " + j.label);
            j = TrackerJob{};
            continue;
        }
        if (++j.tries >= 5) {
            char b[128];
            snprintf(b, sizeof b, "Tracker still on %s after 5 tries (0x%08X)", j.label.c_str(), now);
            menu::Notify(b);
            LOG_W("features: %s", b);
            j = TrackerJob{};
            continue;
        }
        TrackerRemoveCalls(j.veh, now);
        j.due = frame + 60;
    }
}

void RemoveTracker() {
    Handle veh = PlayerVehicle(PlayerPed());
    if (!veh) {
        menu::Notify("Not in a vehicle");
        return;
    }
    QueueTrackerJob(veh, "this vehicle", 0, true);
}

void RepairVehicle() {
    Handle veh = PlayerVehicle(PlayerPed());
    if (!veh) {
        menu::Notify("Not in a vehicle");
        return;
    }
    Call(N_SET_VEHICLE_FIXED, Args().h(veh));
    for (int t = 0; t < 6; ++t)  // wheel table index 0..5 -> wheel bones (title data, checked)
        Call(N_SET_VEHICLE_TYRE_FIXED, Args().h(veh).i(t));
    Call(N_SET_VEHICLE_ENGINE_HEALTH, Args().h(veh).f(1.0f));  // normalized on this build
    Call(N_SET_VEHICLE_BODY_HEALTH, Args().h(veh).f(1.0f));
    Call(N_SET_VEHICLE_PETROL_TANK_HEALTH, Args().h(veh).f(1.0f));
    Call(N_SET_VEHICLE_DIRT_LEVEL, Args().h(veh).f(0.0f));
    menu::Notify("Vehicle repaired and cleaned");
}

void UnlockVehicle() {
    Handle veh = PlayerVehicle(PlayerPed());
    if (!veh) {
        menu::Notify("Not in a vehicle");
        return;
    }
    Call(N_SET_VEHICLE_DOORS_LOCKED, Args().h(veh).i(1));
    Call(N_SET_VEHICLE_NEEDS_KEYS, Args().h(veh).b(false));
    Call(N_SET_VEHICLE_NEVER_UNLOCKS, Args().h(veh).b(false));
    menu::Notify("Vehicle unlocked, no keys needed");
}

void SetVehicleSpeed(float add, bool stop) {
    Handle veh = PlayerVehicle(PlayerPed());
    if (!veh) {
        menu::Notify("Not in a vehicle");
        return;
    }
    float v = stop ? 0.0f : CallFloat(N_GET_ENTITY_SPEED, Args().h(veh)) + add;
    if (!std::isfinite(v))
        return;
    Call(N_SET_VEHICLE_FORWARD_SPEED, Args().h(veh).f(v).b(false));
}

}  // namespace features
