#pragma once
// Making and deleting vehicles through the game's own script tasks.
#include "game/calls.h"
#include "game/probe.h"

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
    bool used = false, orphan = false;
    int frames = 0;
    std::string what;
};

inline CreateTask g_tasks[8];

int StartCreate(uint64_t model, float x, float y, float z, float heading, const std::string& what, std::string& why);

// 0 still running, 1 done (out = the vehicle), -1 failed. A finished task is released; one that runs past the
// timeout is left held (leaked) and the slot stays taken.
int PollCreate(int slot, Handle& out, std::string& why, int timeoutFrames = 600);
void OrphanStep();

// Script thread. PED::GET_PED_NEARBY_VEHICLES writes a pointer to a game array into slot 0 of the buffer. Layout seen
// in game (2026-12-12): +0x08 low dword = count, +0x10 = capacity, 16-byte handles from +0x28 (VISE reads the
// capacity as the count). The array is a reused game buffer: read it right away, with probe::Read only.
std::vector<Handle> NearbyVehicles(Handle ped, uint64_t* arrOut = nullptr, uint64_t* countOut = nullptr);
bool DeleteVehicle(Handle v);
void DeleteCheckStep(int frame);

inline struct PendingDelete {
    Handle veh;
    int frames = 0;
} g_pendingDelete;

void DeletePendingStep();

}  // namespace features
