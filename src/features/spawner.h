#pragma once
// Spawn Vehicle: the pages, the spawn itself, and the model cache.
#include "game/calls.h"

#include <atomic>
#include <cstdint>
#include <string>

namespace features {

void CacheModel(uint64_t h);
void ModelCacheStep(double now);

inline std::atomic<int> g_reqSpawn{-1};

void AirStep();

inline Handle g_lastSpawned;
inline uint32_t g_lastState = 0;  // the stored vehicle it is a copy of, 0 = none

inline struct Spawn {
    int stage = 0;  // 0 idle, 1 model loading, 2 waiting for the vehicle
    int idx = -1, frames = 0;
    float x = 0, y = 0, z = 0, heading = 0;
    int task = -1;  // g_tasks slot while the vehicle is being made
    Handle ped;
    int air = 0;  // 1 helicopter, 2 plane: made in the air, flying
    uint32_t state = 0;  // personal vehicle: stored state to put on it (parts, paint, plate)
    int mine = 0;        // My Cars: the saved car to put on it
    double since = g_playTime;  // of this stage
} g_sp;

uint64_t SpawningModel();
void SpawnStart(Handle ped, int idx, uint32_t state = 0, int mine = 0);
std::string PopInfo(Handle e);
void SpawnStep();
void BuildSpawnerMenu(int page);

}  // namespace features
