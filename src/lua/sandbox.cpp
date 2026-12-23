// The Lua sandbox (see scripting.cpp): what a script may reach outside the game.
#include "lua/sandbox.h"

#include "../../third_party/lua/lauxlib.h"
#include "../../third_party/lua/lualib.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace lua::sandbox {
namespace {

fs::path g_folder;  // the scripts folder. Not per thread: the game's script, and with it ours, moves between threads

// Scripts reach the game, not the computer: they write only the game's memory and their own mem.alloc blocks, never the
// code or data of the native libraries (PengVIn's function tables, a GOT, ours) nor the C heap or stacks. Game memory =
// a writable, non-executable mapping inside the title image, or an anonymous one below kNativeFloor: the system puts native
// libraries, thread stacks and malloc's mmap blocks at the top of the address space (0x7Fxx... with 1 TiB of ASLR room).
struct Area {
    uintptr_t lo, hi;
};
std::vector<Area> g_writable;  // script thread only (the game's memory map, last read)
double g_writableAt = -1;

void ReadAreas(uintptr_t tlo, uintptr_t thi) {
    g_writable.clear();
    FILE* f = fopen("/proc/self/maps", "re");
    if (!f)
        return;
    
    char line[512];
    while (fgets(line, sizeof line, f)) {
        unsigned long long lo = 0, hi = 0, off = 0, inode = 0;
        char perms[8] = {}, dev[16] = {};
        int pathAt = 0;
        if (sscanf(line, "%llx-%llx %7s %llx %15s %llu %n", &lo, &hi, perms, &off, dev, &inode, &pathAt) < 6)
            continue;
        if (perms[0] != 'r' || perms[1] != 'w' || perms[2] == 'x')
            continue;
        const char* path = pathAt > 0 ? line + pathAt : "";
        // anonymous, or the host's memory files for the game (memfd, named anonymous memory)
        const bool anon = *path == '\0' || *path == '\n' || !strncmp(path, "/memfd:", 7) || !strncmp(path, "[anon:", 6);
        const bool image = tlo && lo >= tlo && hi <= thi;
        if (image || (anon && hi <= kNativeFloor))
            g_writable.push_back({uintptr_t(lo), uintptr_t(hi)});
    }
    fclose(f);
}
bool InAreas(uintptr_t a, size_t n) {
    for (const Area& r : g_writable)
        if (a >= r.lo && a + n <= r.hi)
            return true;
    return false;
}
// Scripts get the game (natives, memory as MayWrite allows, drawing, menu) but not the computer: no programs, no files
// outside the scripts folder, no native libraries, no precompiled bytecode (it can crash Lua itself), no environment, no
// debug library past tracebacks, no locale or exit.

// The scripts folder's file for a relative name, or empty: no absolute paths, no "..", nothing that resolves outside it
// (symbolic links included).
}  // namespace

fs::path SafePath(const char* name) {
    if (!name || !*name || std::strlen(name) > 200)
        return {};
    const fs::path rel(name);
    if (rel.is_absolute() || rel.has_root_name() || rel.has_root_directory())
        return {};
    for (const auto& part : rel)
        if (part == "..")
            return {};
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(g_folder, ec);
    if (ec || root.empty())
        return {};
    const fs::path full = fs::weakly_canonical(root / rel, ec);
    if (ec)
        return {};
    auto [r, f] = std::mismatch(root.begin(), root.end(), full.begin(), full.end());
    return r == root.end() && f != full.end() ? full : fs::path{};
}

namespace {

// io.open(name, mode) / io.lines(name, ...) inside the scripts folder; upvalue 1 = Lua's own.
int SafeOpen(lua_State* L) {
    const fs::path p = SafePath(luaL_checkstring(L, 1));
    if (p.empty())
        return luaL_argerror(L, 1, "files must be inside the scripts folder (a relative name, no \"..\")");
    const int n = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushstring(L, p.string().c_str());
    for (int i = 2; i <= n; ++i)
        lua_pushvalue(L, i);
    lua_call(L, n, LUA_MULTRET);
    return lua_gettop(L) - n;
}
// load(chunk, name, mode, env): text only.
int SafeLoadChunk(lua_State* L) {
    lua_settop(L, 4);
    lua_pushstring(L, "t"), lua_replace(L, 3);
    lua_pushvalue(L, lua_upvalueindex(1)), lua_insert(L, 1);
    lua_call(L, 4, LUA_MULTRET);
    return lua_gettop(L);
}
// require's only file searcher: <scripts>/<name with . as />.lua, text only.
int SafeSearcher(lua_State* L) {
    std::string name = luaL_checkstring(L, 1);
    for (char& c : name) {
        if (c == '.')
            c = '/';
        else if (!std::isalnum(uint8_t(c)) && c != '_' && c != '-')
            return lua_pushfstring(L, "\n\tmodule names are letters, digits, _ - and ."), 1;
    }
    const fs::path p = SafePath((name + ".lua").c_str());
    std::error_code ec;
    if (p.empty() || !fs::is_regular_file(p, ec))
        return lua_pushfstring(L, "\n\tno file '%s.lua' in the scripts folder", name.c_str()), 1;
    if (luaL_loadfilex(L, p.string().c_str(), "t") != LUA_OK)
        return luaL_error(L, "error loading module '%s':\n\t%s", lua_tostring(L, 1), lua_tostring(L, -1));
    lua_pushstring(L, p.string().c_str());
    return 2;
}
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

void Open(lua_State* L, const fs::path& folder) {
    g_folder = folder;
    const luaL_Reg libs[] = {{LUA_GNAME, luaopen_base},       {LUA_LOADLIBNAME, luaopen_package}, {LUA_COLIBNAME, luaopen_coroutine},
                             {LUA_TABLIBNAME, luaopen_table},   {LUA_IOLIBNAME, luaopen_io},        {LUA_OSLIBNAME, luaopen_os},
                             {LUA_STRLIBNAME, luaopen_string},  {LUA_MATHLIBNAME, luaopen_math},    {LUA_UTF8LIBNAME, luaopen_utf8},
                             {LUA_DBLIBNAME, luaopen_debug}};
    for (const luaL_Reg& l : libs) {
        luaL_requiref(L, l.name, l.func, 1);
        lua_pop(L, 1);
    }
    // base: no files, text-only load
    lua_pushnil(L), lua_setglobal(L, "dofile");
    lua_pushnil(L), lua_setglobal(L, "loadfile");
    lua_getglobal(L, "load");
    lua_pushcclosure(L, SafeLoadChunk, 1), lua_setglobal(L, "load");
    // os: the clock only
    lua_getglobal(L, "os");
    KeepOnly(L, {"clock", "date", "difftime", "time"});
    lua_pop(L, 1);
    // io: files in the scripts folder; io.write / io.read stay on the host's console
    lua_getglobal(L, "io");
    lua_getfield(L, -1, "open"), lua_pushcclosure(L, SafeOpen, 1), lua_setfield(L, -2, "open");
    lua_getfield(L, -1, "lines"), lua_pushcclosure(L, SafeOpen, 1), lua_setfield(L, -2, "lines");
    KeepOnly(L, {"open", "lines", "read", "write", "type", "stdout", "stderr"});
    lua_pop(L, 1);
    // debug: tracebacks only
    lua_getglobal(L, "debug");
    KeepOnly(L, {"traceback"});
    lua_pop(L, 1);
    // package: Lua files from the scripts folder only (no C libraries, no loadlib, no search paths to change)
    lua_getglobal(L, "package");
    lua_newtable(L);
    lua_getfield(L, -2, "searchers");
    lua_rawgeti(L, -1, 1);  // the preload searcher
    lua_rawseti(L, -3, 1);
    lua_pop(L, 1);
    lua_pushcfunction(L, SafeSearcher), lua_rawseti(L, -2, 2);
    lua_setfield(L, -2, "searchers");
    KeepOnly(L, {"loaded", "preload", "searchers", "config"});
    lua_pop(L, 1);
}


bool GameMemory(uintptr_t a, size_t n, uintptr_t titleBase, uint32_t titleSize) {
    if (a < 0x10000 || a + n < a)
        return false;
    if (InAreas(a, n))
        return true;
    // the game maps memory as it goes: look again, at most 10 times a second
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (now - g_writableAt < 0.1)
        return false;
    g_writableAt = now;
    ReadAreas(titleBase, titleBase + titleSize);
    return InAreas(a, n);
}

}  // namespace lua::sandbox
