# Where things are

| Folder | What is in it |
|---|---|
| `loader/` | Gets into the game: finds it, owns the log and the code hooks, draws into its window, starts the rest |
| `core/` | Startup and shutdown order, logging, settings |
| `game/` | Everything that knows the game: calling natives, the script thread, memory checks, camera, people |
| `features/` | One file per feature: `aim`, `chams`, `esp`, `spawner`, `garage`, `money`, `teleport`, `wardrobe`, ... |
| `features/features.cpp` | Starts the features and runs them once per game frame |
| `menu/menu.cpp` | The menu itself: drawing, input, hotkeys, saved values |
| `menu/pages.cpp` | What is on each tab |
| `render/` | The overlay, the chams shader, the hook on the game's drawing |
| `radio/` | Skyline Radio: the player, and the station on the car radio wheel |
| `pengvin/` | The version for PengVIn: its host table, drawing and input, and stand-ins for the few Windows calls |
| `debug/` | Debug version only: MCP server, research tools |

**Add a switch:** put its `g_...` variable and its code in the feature's file, then one `menu::Add...` line in `menu/pages.cpp`.
**Add a feature:** new `features/<name>.cpp` and `.h`, its step function called from `OnFrame` in `features/features.cpp`.
**Use a place in the game (function or data):** its name in `game/addresses.h`, its location in `db/addresses-<version>.json`. Never a bare address in a feature. It is checked at startup; `addr::Need({...}, why)` tells whether it can be used.
**Add a native:** one line in `game/native_list.h` (and in `kAll` below it).

A header lists only what other files use; everything `static` in a `.cpp` is private to it.
`./build.sh` makes the debug version, `./build.sh stable` the menu only. Debug-only code is inside `#if SKYLINE_DEBUG`.
