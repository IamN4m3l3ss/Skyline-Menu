// The Lua sandbox: which of Lua's own functions a script gets.
#pragma once

struct lua_State;

namespace lua::sandbox {

// Opens what a speedometer style needs of Lua's libraries: base (without loading code), table, string, math, utf8 and
// the clock of os. No files, modules, debug library or coroutines.
void Open(lua_State* L);

}  // namespace lua::sandbox
