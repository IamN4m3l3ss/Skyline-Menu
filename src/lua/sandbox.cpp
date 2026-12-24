// The Lua sandbox (see scripting.cpp): which of Lua's own functions a script gets.
#include "lua/sandbox.h"

#include "../../third_party/lua/lauxlib.h"
#include "../../third_party/lua/lualib.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <string>
#include <vector>

namespace lua::sandbox {
namespace {

// Keeps only `keep` in the table at the top of the stack.
void KeepOnly(lua_State* L, std::initializer_list<const char*> keep) {
    std::vector<std::string> drop;
    lua_pushnil(L);
    while (lua_next(L, -2)) {
        lua_pop(L, 1);
        if (lua_type(L, -1) == LUA_TSTRING) {
            const char* k = lua_tostring(L, -1);
            if (std::none_of(keep.begin(), keep.end(), [&](const char* w) { return !strcmp(w, k); }))
                drop.emplace_back(k);
        }
    }
    for (const auto& k : drop)
        lua_pushnil(L), lua_setfield(L, -2, k.c_str());
}

}  // namespace

void Open(lua_State* L) {
    const luaL_Reg libs[] = {{LUA_GNAME, luaopen_base},     {LUA_TABLIBNAME, luaopen_table}, {LUA_OSLIBNAME, luaopen_os},
                             {LUA_STRLIBNAME, luaopen_string}, {LUA_MATHLIBNAME, luaopen_math}, {LUA_UTF8LIBNAME, luaopen_utf8}};
    for (const luaL_Reg& l : libs) {
        luaL_requiref(L, l.name, l.func, 1);
        lua_pop(L, 1);
    }
    // base: nothing that loads code
    for (const char* k : {"dofile", "loadfile", "load"})
        lua_pushnil(L), lua_setglobal(L, k);
    // string: no bytecode
    lua_getglobal(L, "string");
    lua_pushnil(L), lua_setfield(L, -2, "dump");
    lua_pop(L, 1);
    // os: the clock only
    lua_getglobal(L, "os");
    KeepOnly(L, {"clock", "date", "difftime", "time"});
    lua_pop(L, 1);
}

}  // namespace lua::sandbox
