#pragma once
// Which of the player's own cars a vehicle is, and writing its parts into the game's record of it.
#include "game/calls.h"

#include <cstdint>
#include <string>

namespace features {

struct OwnedCar {
    uint32_t record = 0;  // id in the game's list of stored vehicles, 0 = not one of yours (or not sure)
    std::string why;      // record 0: only when it might be yours but can't be told for certain
};
OwnedCar FindOwned(Handle veh);  // script thread

// Script thread. Makes the game record the vehicle again under `record`, then reads the record back.
struct OwnedSave {
    std::string why;       // empty = done
    bool asked = false;    // the game was asked to write; before that nothing has changed
    bool changed = false;  // and it did, even when it isn't what the car has
};
OwnedSave SaveOwned(Handle veh, uint32_t record);

}  // namespace features
