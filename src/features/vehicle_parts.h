#pragma once
// Fitting stored parts to a vehicle.
#include "game/calls.h"

#include <cstdint>

namespace features {

void LocateVehMods();
void QueueEquip(Handle veh, uint32_t state, const char* what);
void EquipStep();

}  // namespace features
