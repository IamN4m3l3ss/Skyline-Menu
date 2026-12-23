#pragma once
// A vehicle's fitted parts and plate, and fitting stored parts to it.
#include "game/calls.h"

#include <cstdint>
#include <string>
#include <vector>

namespace features {

void LocateVehMods();
void QueueEquip(Handle veh, uint32_t state, const char* what);
void EquipStep();
// The vehicle has a mods component (title+0x4E68150 mirrored with checked reads): the mod-item natives that read
// it unchecked are called only after this.
bool VehHasMods(Handle veh);
struct Fitted {
    uint32_t model = 0;  // joaat of the model's name
    std::vector<uint32_t> parts;
};
bool ReadFitted(Handle veh, Fitted& out);
// The parts waiting to go on, or to come off. A shop's set (a stance, tires, paint) is here as the parts it is made of.
bool ReadWaiting(Handle veh, bool off, std::vector<uint32_t>& out);
std::string PlateOf(Handle veh);  // script thread
std::vector<uint32_t> StoredParts(uint32_t stateId);  // the parts in a stored vehicle's record

}  // namespace features
