#pragma once
// The tabs and what is on them. Features with a page of their own build it in their own file.
#include "game/native_list.h"

#include <initializer_list>
#include <string>

namespace features {

std::string Missing(std::initializer_list<const Nat*> ns);
void ApplyMenuLook();

// The pages. Reorganised 2026-12-15 (owner: cluttered). Items keep the ids they had before (Page::key, Item::key), so
// menu.ini and hotkeys.ini from older builds still apply, and an older core can read the files too.
void BuildMenu();

}  // namespace features
