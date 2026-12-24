#pragma once
// Customize (the parts and paint of the vehicle you're in) and My Cars (cars kept by Skyline).
// Where changes are kept:
//   - a car you own: in the game's own record of it, which the game's save holds (owned_cars.cpp);
//   - a car spawned from My Cars: in settings/cars.ini, in its entry, or the one it was saved to last. Putting another entry's parts on a
//     car takes it off its own entry; neither changes until it is saved again;
//   - any other car: on the car. Registering it makes the game record what is fitted.
#include "game/calls.h"

namespace features {

void LoadCustomize();  // names, saved cars
void BuildCustomizeMenu(int page);
void BuildMyCarsMenu(int page);
void CustomizeStep(Handle ped);             // script thread, every frame
// Script thread: Skyline made this one. savedCar: put this saved car on it (0 = none); copy: of a stored vehicle, plate and all.
void CarSpawned(Handle veh, int savedCar, bool copy);
void DressPreview(Handle veh, int savedCar);  // script thread: a saved car's parts on the menu's preview, nothing kept

}  // namespace features
