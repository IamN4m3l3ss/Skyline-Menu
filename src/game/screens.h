#pragma once
// The game's own HUD screens (quick select wheels, phone, shop, pause menu, ...): which of them show right now.
// The game keeps them in one table sorted by name hash; the test is the game's own (it asks it the same way itself).
#include <cstdint>

namespace screens {

constexpr uint32_t kQuickSelect = 0x2C790E9C;  // the radio / car wheel (the other d-pad menus are no screens)
constexpr uint32_t kCellphone = 0xC44A10D7;
constexpr uint32_t kShopMenu = 0x4CE02008;  // a shop's menu, the car customization shops' too

bool Ready();              // the table is there; false: Shown says nothing
bool Shown(uint32_t name);
#if SKYLINE_DEV
void LogChanges();  // every screen that comes or goes, for finding out which is which
#endif

}  // namespace screens
