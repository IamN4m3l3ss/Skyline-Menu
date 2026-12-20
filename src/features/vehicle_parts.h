#pragma once
// Fitting stored parts to a vehicle.
#include "game/calls.h"

#include <cstdint>

namespace features {

void LocateVehMods();
void QueueEquip(Handle veh, uint32_t state, const char* what);
void EquipStep();
// The vehicle has a mods component (title+0x4E68150 mirrored with checked reads): the mod-item natives that read
// it unchecked are called only after this.
bool VehHasMods(Handle veh);

}  // namespace features
