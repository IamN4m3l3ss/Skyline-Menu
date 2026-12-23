#pragma once
// Making and deleting vehicles through the game's own script tasks.
#include "game/calls.h"
#include "game/mem.h"

#include <cstdint>
#include <string>
#include <vector>

namespace features {

inline bool g_create = false;
inline std::string g_createWhy = "not located yet";

void LocateCreate();
bool ScriptSuits(uintptr_t ctx);

// Task holders never move (the pin is handed their address).
struct CreateTask {
    uint64_t holder[4] = {};
    bool used = false, orphan = false, give = false, object = false;  // give: an item given to a ped, no vehicle comes back
    double since = g_playTime;
    std::string what;
};

inline CreateTask g_tasks[8];

// WEAPON::_GIVE_WEAPON_TO_PED_WITH_OPTIONS (Kerosene's VI_GIVE_ITEM_TO_PED_ASYNC): the handler (title+0x4A87F20, read
// offline) copies the ped, a 48-byte request {0, 0, item, count | -1 << 32, reason << 32, fit} and passes a cancel
// token and the script's task token (the same task type as vehicle creation) to title+0x192CE10; it returns a task.
// fit (Kerosene, MIT, src/weapons.cpp): 0 = equip if there's room; 1 | 2 << 32 = take the place of one of that kind,
// which is removed (not dropped). -1: not started (why). -2: done at once (nothing to poll).
int StartGive(Handle ped, uint32_t item, uint64_t fit, std::string& why);
// 0 running, 1 done, -1 refused / not in time. Releases the task when done.
int PollGive(int slot, std::string& why, double timeout = 4);  // seconds

// WEAPON::_CREATE_WEAPON_OBJECT_ASYNC: the handler (title+0x4A803B0) copies a 0x90-byte request from the
// arguments, then cancel (+0x90) and token (+0x98) to title+0x4AB7250, which returns a task like the vehicle create.
// Request (title+0x4AB7600, read offline): +0x00 owner ped (empty = none), +0x10 weapon hash (looked up in the
// weapon table, unknown = refused), +0x14 preset, +0x18 / +0x20 other sources (0), +0x28 inventory guid (0),
// +0x40 position, +0x50 rotation, +0x60 rotation order. The result is read like the vehicle's (PollCreate).
int StartWeaponObject(uint32_t weapon, float x, float y, float z, const std::string& what, std::string& why);
void DeleteObject(Handle obj);

int StartCreate(uint64_t model, float x, float y, float z, float heading, const std::string& what, std::string& why);

// 0 still running, 1 done (out = the vehicle), -1 failed. A finished task is released; one that runs past the
// timeout is left held (leaked) and the slot stays taken.
int PollCreate(int slot, Handle& out, std::string& why, double timeout = 20);  // seconds
void OrphanStep();

// Script thread. PED::GET_PED_NEARBY_VEHICLES writes a pointer to a game array into slot 0 of the buffer. Layout seen
// in game (2026-12-12): +0x08 low dword = count, +0x10 = capacity, 16-byte handles from +0x28 (VISE reads the
// capacity as the count). The array is a reused game buffer: read it right away, with mem::Read only.
std::vector<Handle> NearbyVehicles(Handle ped, uint64_t* arrOut = nullptr, uint64_t* countOut = nullptr);
bool DeleteVehicle(Handle v);
void DeleteCheckStep(int frame);

inline struct PendingDelete {
    Handle veh;
    double since = g_playTime;
    uint32_t state = 0;  // the stored vehicle it is a copy of
} g_pendingDelete;

void DeletePendingStep();

}  // namespace features
