#pragma once
// The vehicle you are in: god mode, speed, repair, locks, trackers.
#include "game/calls.h"

#include <atomic>
#include <string>

namespace features {

// An effect lives on the vehicle the player is in: applied when they get in (or change it), undone on that vehicle
// when they get out or turn it off.
struct VehEffect {
    const char* id;
    Handle on;          // vehicle it is applied to
    int level = 0;      // applied level, 0 = off
    int frame = -100000;
    int refresh;        // frames between re-applies while on, 0 = only on change
    void (*apply)(Handle veh, int level);  // level 0 undoes
};

void VehGodApply(Handle v, int level);

// MODIFY_VEHICLE_TOP_SPEED stores an absolute percentage change (clamped by the game to [-99, 100], 0 = stock) in
// the vehicle (title+0x3D52930). SET_VEHICLE_CHEAT_POWER_INCREASE writes float 0 of the script's power-modifier
// block, which the game ADDS to the other modifiers (title+0x515DA80, vaddps): 0 is stock, so pass mult - 1.
// (VISE resets with 1.0, which leaves +1.0 power on: the "Normal doesn't go back" bug.)
void VehSpeedApply(Handle v, int level);

void FuelApply(Handle v, int level);
void NitroApply(Handle v, int level);  // gives a tank to vehicles without one, taken back at level 0

void TyresApply(Handle v, int level);  // SET_VEHICLE_TYRES_CAN_BURST off
void DriftApply(Handle v, int level);  // SET_VEHICLE_REDUCE_GRIP

inline std::atomic<bool> g_vehGod{false}, g_infFuel{false}, g_infNitro{false}, g_tyres{false}, g_drift{false};
inline std::atomic<int> g_vehSpeed{0};
inline VehEffect g_vehGodFx{"vehicle_god", {}, 0, -100000, 60, VehGodApply};
inline VehEffect g_vehSpeedFx{"vehicle_speed", {}, 0, -100000, 0, VehSpeedApply};
inline VehEffect g_fuelFx{"vehicle_fuel", {}, 0, -100000, 300, FuelApply};
inline VehEffect g_nitroFx{"vehicle_nitro", {}, 0, -100000, 15, NitroApply};
inline VehEffect g_tyresFx{"vehicle_tyres", {}, 0, -100000, 60, TyresApply};
inline VehEffect g_driftFx{"vehicle_drift", {}, 0, -100000, 60, DriftApply};
inline VehEffect* const g_vehFx[] = {&g_vehGodFx, &g_vehSpeedFx, &g_fuelFx, &g_nitroFx, &g_tyresFx, &g_driftFx};

void SyncVeh(VehEffect& e, int want, Handle veh, int frame);

// Queue a tracker check/removal on a vehicle `delay` frames from now. loud: notify "no tracker" too.
void QueueTrackerJob(Handle veh, const std::string& label, int delay, bool loud);
void TrackerStep(int frame);
void RemoveTracker();
void RepairVehicle();
void Refuel();
void FlipVehicle();
void FlipStep(int frame);
void UnlockVehicle();
void SetVehicleSpeed(float add, bool stop);

}  // namespace features
