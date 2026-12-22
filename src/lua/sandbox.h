// The Lua sandbox: scripts reach the game, not the computer.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

struct lua_State;

namespace lua::sandbox {
namespace fs = std::filesystem;

// Opens Lua's libraries without what reaches the computer: no programs, environment, locale or exit; files only inside
// `folder` (io.open / io.lines / require); text chunks only (no bytecode); debug.traceback only.
void Open(lua_State* L, const fs::path& folder);
// The scripts folder's file for a relative name, or empty if it would be outside it. For the current thread's folder.
fs::path SafePath(const char* name);
// Whether [a, a + n) is the game's memory: a writable, non-executable mapping in the title image, or an anonymous one
// below where the system puts native libraries, stacks and malloc's blocks.
bool GameMemory(uintptr_t a, size_t n, uintptr_t titleBase, uint32_t titleSize);
// Where native libraries start (see GameMemory).
constexpr uintptr_t kNativeFloor = 0x7E0000000000;
}  // namespace lua::sandbox
