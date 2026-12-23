// Lua scripts. Every script has its own lua_State and runs only on the game's script thread (Tick), where natives may
// be called. The menu (render thread) only sees a registry of items; what the player does there is queued and handed to
// the script at its next tick. Drawing is recorded during the tick and drawn by the overlay until the next one.
// The API is documented in LUA.md (keep the two in step).
#include "lua/scripting.h"

#include "lua/sandbox.h"

#include "core/core.h"
#include "features/speedo.h"
#include "game/calls.h"
#include "game/natives.h"
#include "game/mem.h"
#include "menu/menu.h"

// Lua is built as C++ (CMakeLists): its errors are exceptions, so they unwind our C++ objects and locks.
#include "../../third_party/lua/lauxlib.h"
#include "../../third_party/lua/lua.h"
#include "../../third_party/lua/lualib.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace lua {
namespace {

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// ------------------------------------------------------------------ menu registry (script thread writes, render reads)
constexpr int kPool = 32;  // pages scripts can claim (menu.page); made at build time, the menu has no pages added later
int g_tab = -1;
int g_pool[kPool];
std::string g_poolTitle[kPool];
int g_poolOwner[kPool];  // script id, 0 = free

struct Entry {
    int script = 0;  // id
    std::string scriptName;
    int page = -1;   // -1 = the script's part of the Scripts tab, else a pool slot
    menu::Item item;
    int ref = LUA_NOREF;  // the Lua callback
};
std::mutex g_menuMu;  // never call Lua while holding it: allocating can run a script's __gc, which may call menu.*
std::vector<Entry> g_entries;
std::map<int, std::pair<std::string, std::string>> g_status;  // script id -> name, error ("" = running)
std::atomic<bool> g_dirty{false};
// Values behind menu items live as long as the core: a page may still show an item of an unloaded script.
std::deque<std::atomic<bool>> g_flags;
std::deque<std::atomic<int>> g_ints;
std::deque<std::atomic<float>> g_floats;

struct Event {
    int script, ref, kind;  // kind: 0 action, 1 bool, 2 int, 3 float, 4 list
    bool b = false;
    int i = 0;
    float f = 0;
};
std::mutex g_eventMu;
std::vector<Event> g_events;
std::atomic<bool> g_reloadAll{false};
std::atomic<bool> g_closed{false};
std::timed_mutex g_runMu;  // held while scripts run or are closed: Shutdown may come from another thread than Tick

void Queue(const Event& e) {
    std::lock_guard lk(g_eventMu);
    if (g_events.size() < 256)
        g_events.push_back(e);
}

// ------------------------------------------------------------------ drawing
struct Shape {
    int kind;  // 0 text, 1 rect, 2 rect outline, 3 line, 4 circle, 5 circle outline
    float x, y, a, b, size, rounding;
    uint32_t col;
    std::string text;
    bool speedo = false;  // drawn by a speedometer style: placed like the built-in ones
};
bool g_inSpeedo = false;  // script thread: a style function is running

// Speedometer styles from scripts (script thread only)
struct Style {
    int script;
    std::string name;
    int ref;
};
std::vector<Style> g_styles;
bool g_stylesDirty = false;
std::mutex g_drawMu;
std::vector<Shape> g_drawn;   // published
std::vector<Shape> g_drawing;  // this tick (script thread)

ImU32 Col(uint32_t rgba) { return IM_COL32(rgba >> 24, (rgba >> 16) & 0xFF, (rgba >> 8) & 0xFF, rgba & 0xFF); }

// ------------------------------------------------------------------ scripts
struct Co {
    int ref;           // the thread in the registry
    lua_State* t;
    double wake = 0;
};
struct Script {
    int id = 0;
    std::string name;
    fs::path path;
    fs::file_time_type mtime{};
    uintmax_t size = 0;
    lua_State* L = nullptr;
    std::vector<int> ticks;  // on_tick refs
    std::vector<Co> cos;
    std::vector<std::pair<void*, size_t>> allocs;  // mem.alloc: start, size
    bool stopped = false;
    size_t bytes = 0;  // Lua's memory and the mem.alloc blocks, see Alloc
};
std::vector<std::unique_ptr<Script>> g_scripts;
int g_nextId = 1;
double g_lastScan = 0;
const char* kScriptKey = "skyline.script";

Script* Self(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kScriptKey);
    auto* s = static_cast<Script*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return s;
}

fs::path Folder() {
    return core::Home() / "scripts";
}

void Fail(Script& s, const std::string& what) {
    s.stopped = true;
    LOG_W("lua: %s stopped: %s", s.name.c_str(), what.c_str());
    menu::Notify("Script " + s.name + " stopped: " + what.substr(0, 90));
    std::lock_guard lk(g_menuMu);
    g_status[s.id] = {s.name, what};
    g_dirty = true;
}

// ------------------------------------------------------------------ limits
constexpr double kMaxRun = 1.0, kMaxClose = 0.25;  // seconds in one frame; while closing (features::Shutdown waits 1 s)
constexpr size_t kMaxBytes = 256u << 20;           // per script
constexpr int kCheckEvery = 10000;                 // Lua instructions between looks at the clock
// Script thread, or whoever closes the scripts.
double g_deadline = 0;
bool g_limitMemory = false;

void OnCount(lua_State* L, lua_Debug*) {
    if (Now() < g_deadline) {
        if (lua_gethookcount(L) != kCheckEvery)
            lua_sethook(L, OnCount, LUA_MASKCOUNT, kCheckEvery);  // stopped before, and kept by a pcall
        return;
    }
    lua_sethook(L, OnCount, LUA_MASKCOUNT, 1);  // so a pcall around it doesn't get far
    luaL_error(L, "ran too long without skyline.wait");
}
// While it lives L may run script code: with a time limit (new coroutines inherit the hook) and the memory limit. The
// memory limit only holds here: Lua ends the process when it runs out of memory outside a protected call.
struct Limits {
    Limits(lua_State* L, double until) {
        g_deadline = until, g_limitMemory = true;
        lua_sethook(L, OnCount, LUA_MASKCOUNT, kCheckEvery);
    }
    ~Limits() { g_limitMemory = false; }
    Limits(const Limits&) = delete;
};
void* Alloc(void* ud, void* p, size_t osize, size_t nsize) {  // osize is a type tag when p is null
    size_t& used = static_cast<Script*>(ud)->bytes;
    const size_t old = p ? osize : 0;
    if (!nsize) {
        free(p), used -= old;
        return nullptr;
    }
    if (g_limitMemory && nsize > old && used + (nsize - old) > kMaxBytes)
        return nullptr;
    void* q = realloc(p, nsize);
    if (q)
        used = used - old + nsize;
    return q;
}

int Traceback(lua_State* L) {
    const char* m = lua_tostring(L, 1);
    luaL_traceback(L, L, m ? m : "(error object)", 1);
    return 1;
}

// Calls the function on the stack top with n args; false + Fail on an error.
bool Protected(Script& s, lua_State* L, int nargs, double until = Now() + kMaxRun) {
    lua_pushcfunction(L, Traceback);
    lua_insert(L, -nargs - 2);
    const int base = lua_gettop(L) - nargs - 1;
    int st;
    {
        Limits limits(L, until);
        st = lua_pcall(L, nargs, 0, base);
    }
    if (st != LUA_OK) {
        Fail(s, lua_tostring(L, -1) ? lua_tostring(L, -1) : "error");
        lua_settop(L, base - 1);
        return false;
    }
    lua_settop(L, base - 1);
    return true;
}

// ------------------------------------------------------------------ handles, vectors
const char* kHandle = "Skyline.Handle";
void PushHandle(lua_State* L, features::Handle h) {
    auto* p = static_cast<features::Handle*>(lua_newuserdatauv(L, sizeof h, 0));
    *p = h;
    luaL_setmetatable(L, kHandle);
}
features::Handle* ToHandle(lua_State* L, int i) { return static_cast<features::Handle*>(luaL_testudata(L, i, kHandle)); }
features::Handle CheckHandle(lua_State* L, int i) {
    auto* h = ToHandle(L, i);
    if (!h)
        luaL_typeerror(L, i, "handle");
    return *h;
}
int HandleEq(lua_State* L) {
    auto *a = ToHandle(L, 1), *b = ToHandle(L, 2);
    lua_pushboolean(L, a && b && *a == *b);
    return 1;
}
int HandleStr(lua_State* L) {
    auto h = CheckHandle(L, 1);
    lua_pushfstring(L, "handle(%p:%p)", reinterpret_cast<void*>(h.lo), reinterpret_cast<void*>(h.hi));
    return 1;
}
int HandleValid(lua_State* L) {
    lua_pushboolean(L, bool(CheckHandle(L, 1)));
    return 1;
}
void PushVec(lua_State* L, float x, float y, float z) {
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, x), lua_setfield(L, -2, "x");
    lua_pushnumber(L, y), lua_setfield(L, -2, "y");
    lua_pushnumber(L, z), lua_setfield(L, -2, "z");
}
float Field(lua_State* L, int i, const char* k) {
    lua_getfield(L, i, k);
    const float v = float(lua_tonumber(L, -1));
    lua_pop(L, 1);
    return v;
}

// ------------------------------------------------------------------ what scripts may write
// Scripts reach the game, not the computer: they write only the game's memory and their own mem.alloc blocks, never the
// code or data of the native libraries (PengVIn's function tables, a GOT, ours) nor the C heap or stacks.
// For hosts before mod interface 1.6: the title image's writable, non-executable sections, from its own header.
bool TitleData(uintptr_t a, size_t n) {
    struct Area {
        uintptr_t lo, hi;
    };
    static const std::vector<Area> areas = [] {
        std::vector<Area> out;
        const uintptr_t base = core::TitleBase();
        uint32_t pe = 0, sig = 0;
        uint16_t count = 0, optional = 0;
        if (!mem::Rd(base + 0x3C, pe) || !mem::Rd(base + pe, sig) || sig != 0x4550 || !mem::Rd(base + pe + 6, count) || !mem::Rd(base + pe + 20, optional))
            return out;
        for (uint32_t i = 0; i < std::min<uint32_t>(count, 96); ++i) {
            const uintptr_t sec = base + pe + 24 + optional + i * 40;
            uint32_t size = 0, rva = 0, flags = 0;
            if (mem::Rd(sec + 8, size) && mem::Rd(sec + 12, rva) && mem::Rd(sec + 36, flags) && (flags & 0x80000000) && !(flags & 0x20000000) &&
                uint64_t(rva) + size <= core::TitleSize())
                out.push_back({base + rva, base + rva + size});
        }
        return out;
    }();
    return std::any_of(areas.begin(), areas.end(), [&](const Area& r) { return a >= r.lo && a + n <= r.hi; });
}
bool MayWrite(Script* s, uintptr_t a, size_t n) {
    if (a < 0x10000 || a + n < a)
        return false;
    if (s)
        for (auto& [p, size] : s->allocs)
            if (a >= uintptr_t(p) && a + n <= uintptr_t(p) + size)
                return true;
    const pengvin::Host& pv = core::Pv();
    if (pengvin::Has16(&pv)) {  // the host says whose memory it is
        pengvin::Region r{};
        if (!pv.regions.query(pv.regions.ctx, a, &r) || r.state != pengvin::kMemCommit || a + n > r.base + r.regionSize)
            return false;
        const uint32_t prot = r.protect & 0xFF;  // PAGE_READWRITE / PAGE_WRITECOPY only: nothing executable, nothing read-only
        const bool writable = prot == 0x04 || prot == 0x08;
        const uintptr_t tlo = core::TitleBase(), thi = tlo + core::TitleSize();
        return writable && (r.owner == pengvin::kRegionTitle || (r.owner == pengvin::kRegionImage && a >= tlo && a + n <= thi));
    }
    return TitleData(a, n);
}
// An argument slot that can only be an address must point where a script may write, with room for what the native reads or
// writes there: anywhere in a mem.alloc block (kArgReach more bytes follow its end), or kArgReach bytes of game memory.
bool PointerArgOk(Script* s, uint64_t v) {
    if (!sandbox::LooksLikeAddress(v))
        return true;
    if (s)
        for (auto& [p, size] : s->allocs)
            if (v >= uintptr_t(p) && v < uintptr_t(p) + size)
                return true;
    return MayWrite(s, uintptr_t(v), sandbox::kArgReach);
}

// ------------------------------------------------------------------ natives
// native.<kind>(name, args...): kind says how the result is read. Arguments: integers, floats (number with a
// fraction or written 1.0), booleans, strings, handles (2 slots), vectors {x, y, z} (2 slots), nil (0).
int CallNative(lua_State* L, int kind) {
    const char* name = luaL_checkstring(L, 1);
    const natives::Native* n = natives::Find(name);
    if (!n)
        return luaL_error(L, "unknown native %s", name);
    uint64_t slots[32] = {};
    int count = 0;
    std::vector<std::string> keep;
    keep.reserve(32);  // one per slot: the pointers in slots must stay valid
    auto put = [&](uint64_t v) {
        if (count >= 32) {
            luaL_error(L, "more than 32 argument slots");
            return;
        }
        slots[count++] = v;
    };
    const int top = lua_gettop(L);
    for (int i = 2; i <= top; ++i) {
        switch (lua_type(L, i)) {
        case LUA_TNIL: put(0); break;
        case LUA_TBOOLEAN: put(lua_toboolean(L, i) ? 1 : 0); break;
        case LUA_TNUMBER:
            if (lua_isinteger(L, i)) {
                const uint64_t v = uint64_t(lua_tointeger(L, i));
                if (!PointerArgOk(Self(L), v))
                    return luaL_argerror(L, i, "points outside the game's memory and the script's mem.alloc blocks");
                put(v);
            }
            else
                put(std::bit_cast<uint32_t>(float(lua_tonumber(L, i))));
            break;
        case LUA_TSTRING:
            keep.emplace_back(lua_tostring(L, i));
            keep.back().reserve(keep.back().size() + sandbox::kArgReach);  // a native may take it for a buffer
            put(reinterpret_cast<uint64_t>(keep.back().c_str()));
            break;
        case LUA_TUSERDATA:
            if (auto* h = ToHandle(L, i)) {
                put(h->lo), put(h->hi);
                break;
            }
            [[fallthrough]];
        case LUA_TTABLE:
            if (lua_type(L, i) == LUA_TTABLE) {
                const float x = Field(L, i, "x"), y = Field(L, i, "y"), z = Field(L, i, "z");
                // x and y share a slot: chosen bits could spell an address (y would be a denormal, never a real coordinate)
                const uint64_t xy = uint64_t(std::bit_cast<uint32_t>(x)) | uint64_t(std::bit_cast<uint32_t>(y)) << 32;
                if (!PointerArgOk(Self(L), xy))
                    return luaL_argerror(L, i, "this vector reads as an address outside the game's memory");
                put(xy);
                put(std::bit_cast<uint32_t>(z));
                break;
            }
            [[fallthrough]];
        default: return luaL_argerror(L, i, "can't pass this to a native");
        }
    }
    if (n->args >= 0 && count != n->args)
        return luaL_error(L, "%s takes %d argument slots, got %d (handles and vectors take 2)", n->name.c_str(), n->args, count);
    uint64_t r[natives::kResults] = {};
    if (!natives::Invoke(*n, slots, count, r))
        return luaL_error(L, "%s was refused (not on the script thread, or natives unavailable)", n->name.c_str());
    switch (kind) {
    case 0: lua_pushinteger(L, int32_t(uint32_t(r[0]))); return 1;
    case 1: lua_pushnumber(L, std::bit_cast<float>(uint32_t(r[0]))); return 1;
    case 2: lua_pushboolean(L, uint32_t(r[0]) != 0); return 1;
    case 3: PushHandle(L, features::Handle{r[0], r[1]}); return 1;
    case 4: PushVec(L, std::bit_cast<float>(uint32_t(r[0])), std::bit_cast<float>(uint32_t(r[0] >> 32)), std::bit_cast<float>(uint32_t(r[1]))); return 1;
    case 5: {
        char buf[1024] = {};
        if (!r[0] || !mem::Read(uintptr_t(r[0]), buf, sizeof buf - 1))
            lua_pushnil(L);
        else
            lua_pushstring(L, buf);
        return 1;
    }
    case 6: lua_pushinteger(L, lua_Integer(r[0])); return 1;
    default: return 0;
    }
}
int NInt(lua_State* L) { return CallNative(L, 0); }
int NFloat(lua_State* L) { return CallNative(L, 1); }
int NBool(lua_State* L) { return CallNative(L, 2); }
int NHandle(lua_State* L) { return CallNative(L, 3); }
int NVec(lua_State* L) { return CallNative(L, 4); }
int NString(lua_State* L) { return CallNative(L, 5); }
int NU64(lua_State* L) { return CallNative(L, 6); }
int NVoid(lua_State* L) { return CallNative(L, 7); }
int NExists(lua_State* L) {
    lua_pushboolean(L, natives::Find(luaL_checkstring(L, 1)) != nullptr);
    return 1;
}

// ------------------------------------------------------------------ memory
size_t TypeSize(const std::string& t) {
    if (t == "u8" || t == "i8") return 1;
    if (t == "u16" || t == "i16") return 2;
    if (t == "u32" || t == "i32" || t == "f32") return 4;
    if (t == "u64" || t == "i64" || t == "f64" || t == "ptr") return 8;
    return 0;
}
int MemRead(lua_State* L) {
    const uintptr_t a = uintptr_t(luaL_checkinteger(L, 1));
    const std::string t = luaL_checkstring(L, 2);
    const size_t n = TypeSize(t);
    if (!n)
        return luaL_argerror(L, 2, "type: u8 i8 u16 i16 u32 i32 u64 i64 f32 f64 ptr");
    uint64_t v = 0;
    if (a < 0x10000 || !mem::Read(a, &v, n)) {
        lua_pushnil(L);
        return 1;
    }
    if (t == "f32") lua_pushnumber(L, std::bit_cast<float>(uint32_t(v)));
    else if (t == "f64") lua_pushnumber(L, std::bit_cast<double>(v));
    else if (t == "i8") lua_pushinteger(L, int8_t(v));
    else if (t == "i16") lua_pushinteger(L, int16_t(v));
    else if (t == "i32") lua_pushinteger(L, int32_t(v));
    else lua_pushinteger(L, lua_Integer(v));
    return 1;
}
int MemWrite(lua_State* L) {
    const uintptr_t a = uintptr_t(luaL_checkinteger(L, 1));
    const std::string t = luaL_checkstring(L, 2);
    const size_t n = TypeSize(t);
    if (!n)
        return luaL_argerror(L, 2, "type: u8 i8 u16 i16 u32 i32 u64 i64 f32 f64 ptr");
    uint64_t v;
    if (t == "f32") v = std::bit_cast<uint32_t>(float(luaL_checknumber(L, 3)));
    else if (t == "f64") v = std::bit_cast<uint64_t>(double(luaL_checknumber(L, 3)));
    else v = uint64_t(luaL_checkinteger(L, 3));
    if (!MayWrite(Self(L), a, n))
        return luaL_error(L, "mem.write: 0x%llx is outside the game's memory and the script's mem.alloc blocks",
                          (unsigned long long)a);
    lua_pushboolean(L, mem::Write(a, &v, n));
    return 1;
}
int MemString(lua_State* L) {
    const uintptr_t a = uintptr_t(luaL_checkinteger(L, 1));
    const size_t max = size_t(std::clamp<lua_Integer>(luaL_optinteger(L, 2, 256), 1, 65536));
    std::string s(max, '\0');
    if (a < 0x10000 || !mem::Read(a, s.data(), max)) {
        lua_pushnil(L);
        return 1;
    }
    s.resize(strnlen(s.c_str(), max));
    lua_pushlstring(L, s.data(), s.size());
    return 1;
}
int MemAlloc(lua_State* L) {
    const size_t n = size_t(std::clamp<lua_Integer>(luaL_checkinteger(L, 1), 1, 1 << 20));
    Script* s = Self(L);
    const size_t room = ((n + 15) & ~size_t(15)) + sandbox::kArgReach;  // see PointerArgOk
    void* p = s->bytes + room <= kMaxBytes ? calloc(1, room) : nullptr;
    if (!p)
        return luaL_error(L, "out of memory");
    s->bytes += room;
    s->allocs.emplace_back(p, n);
    lua_pushinteger(L, lua_Integer(reinterpret_cast<uintptr_t>(p)));
    return 1;
}
int MemBase(lua_State* L) {
    lua_pushinteger(L, lua_Integer(core::TitleBase()));
    return 1;
}

// ------------------------------------------------------------------ skyline.*
int Log(lua_State* L) {
    std::string out;
    const int n = lua_gettop(L);
    for (int i = 1; i <= n; ++i) {
        if (i > 1)
            out += "\t";
        out += luaL_tolstring(L, i, nullptr);
        lua_pop(L, 1);
    }
    LOG_I("lua[%s]: %s", Self(L)->name.c_str(), out.c_str());
    return 0;
}
int Notify(lua_State* L) {
    menu::Notify(luaL_checkstring(L, 1));
    return 0;
}
int OnTick(lua_State* L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_pushvalue(L, 1);
    Self(L)->ticks.push_back(luaL_ref(L, LUA_REGISTRYINDEX));
    return 0;
}
int Thread(lua_State* L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    lua_State* t = lua_newthread(L);
    lua_pushvalue(L, 1);
    lua_xmove(L, t, 1);
    Self(L)->cos.push_back(Co{luaL_ref(L, LUA_REGISTRYINDEX), t, 0});
    return 0;
}
int Wait(lua_State* L) {
    if (!lua_isyieldable(L))
        return luaL_error(L, "skyline.wait only works inside skyline.thread");
    lua_settop(L, 1);
    return lua_yield(L, 1);
}
int PlayerPed(lua_State* L) {
    PushHandle(L, features::PlayerPed());
    return 1;
}
int PlayerVehicle(lua_State* L) {
    PushHandle(L, features::PlayerVehicle(features::PlayerPed()));
    return 1;
}
int JoaatL(lua_State* L) {
    lua_pushinteger(L, features::Joaat(luaL_checkstring(L, 1)));
    return 1;
}
int TimeL(lua_State* L) {
    lua_pushnumber(L, Now());
    return 1;
}
int FrameL(lua_State* L) {
    lua_pushinteger(L, features::g_frame.load());
    return 1;
}

// ------------------------------------------------------------------ draw.* (1920 x 1080 screen units; colour 0xRRGGBBAA)
void AddShape(lua_State* L, Shape s) {
    s.speedo = g_inSpeedo;
    if (g_drawing.size() < 20000)
        g_drawing.push_back(std::move(s));
}
uint32_t OptCol(lua_State* L, int i) { return uint32_t(luaL_optinteger(L, i, 0xFFFFFFFF)); }
int DText(lua_State* L) {
    AddShape(L, {0, float(luaL_checknumber(L, 2)), float(luaL_checknumber(L, 3)), 0, 0, float(luaL_optnumber(L, 4, 20)), 0,
                 OptCol(L, 5), luaL_checkstring(L, 1)});
    return 0;
}
int DRect(lua_State* L) {
    AddShape(L, {1, float(luaL_checknumber(L, 1)), float(luaL_checknumber(L, 2)), float(luaL_checknumber(L, 3)),
                 float(luaL_checknumber(L, 4)), 0, float(luaL_optnumber(L, 6, 0)), OptCol(L, 5), {}});
    return 0;
}
int DFrame(lua_State* L) {
    AddShape(L, {2, float(luaL_checknumber(L, 1)), float(luaL_checknumber(L, 2)), float(luaL_checknumber(L, 3)),
                 float(luaL_checknumber(L, 4)), float(luaL_optnumber(L, 6, 1)), float(luaL_optnumber(L, 7, 0)), OptCol(L, 5), {}});
    return 0;
}
int DLine(lua_State* L) {
    AddShape(L, {3, float(luaL_checknumber(L, 1)), float(luaL_checknumber(L, 2)), float(luaL_checknumber(L, 3)),
                 float(luaL_checknumber(L, 4)), float(luaL_optnumber(L, 6, 1)), 0, OptCol(L, 5), {}});
    return 0;
}
int DCircle(lua_State* L) {
    const bool filled = lua_isnone(L, 5) || lua_toboolean(L, 5);
    AddShape(L, {filled ? 4 : 5, float(luaL_checknumber(L, 1)), float(luaL_checknumber(L, 2)), float(luaL_checknumber(L, 3)), 0,
                 float(luaL_optnumber(L, 6, 1)), 0, OptCol(L, 4), {}});
    return 0;
}

// ------------------------------------------------------------------ speedo.*
int SpeedoStyle(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    for (const Style& st : g_styles)
        if (st.name == name)
            return luaL_error(L, "a speedometer style called \"%s\" exists already", name);
    for (const std::string& b : features::kSpeedoStyles)
        if (b == name)
            return luaL_error(L, "\"%s\" is a built-in style", name);
    lua_pushvalue(L, 2);
    g_styles.push_back({Self(L)->id, name, luaL_ref(L, LUA_REGISTRYINDEX)});
    g_stylesDirty = true;
    return 0;
}

uint32_t Rgba(uint32_t imCol) {  // ImU32 (ABGR) -> 0xRRGGBBAA
    return (imCol & 0xFF) << 24 | ((imCol >> 8) & 0xFF) << 16 | ((imCol >> 16) & 0xFF) << 8 | imCol >> 24;
}

// The chosen script style, once a tick while in a vehicle.
void RunStyle() {
    const int idx = features::SpeedoScriptStyle();
    if (idx < 0 || idx >= int(g_styles.size()))
        return;
    features::SpeedoData d;
    if (!features::SpeedoNow(d))
        return;
    const Style& st = g_styles[size_t(idx)];
    Script* s = nullptr;
    for (auto& sp : g_scripts)
        if (sp->id == st.script && sp->L && !sp->stopped)
            s = sp.get();
    if (!s)
        return;
    lua_State* L = s->L;
    g_deadline = Now() + kMaxRun;  // building the table can already run a finalizer
    const bool kmh = features::g_speedoUnits.load() == 1;
    lua_rawgeti(L, LUA_REGISTRYINDEX, st.ref);
    lua_createtable(L, 0, 12);
    lua_pushnumber(L, d.speedMs * (kmh ? 3.6f : 2.2369363f)), lua_setfield(L, -2, "speed");
    lua_pushnumber(L, d.speedMs), lua_setfield(L, -2, "speed_ms");
    lua_pushboolean(L, kmh), lua_setfield(L, -2, "kmh");
    lua_pushstring(L, kmh ? "KM/H" : "MPH"), lua_setfield(L, -2, "unit");
    lua_pushnumber(L, d.rpm), lua_setfield(L, -2, "rpm");
    lua_pushnumber(L, d.top), lua_setfield(L, -2, "max_rpm");
    if (d.limit > 0)
        lua_pushnumber(L, d.limit), lua_setfield(L, -2, "limiter");
    if (d.upshift > 0)
        lua_pushnumber(L, d.upshift), lua_setfield(L, -2, "upshift");
    if (d.gear >= 0)
        lua_pushinteger(L, d.gear), lua_setfield(L, -2, "gear");
    if (const std::string gt = features::GearText(d.gear); !gt.empty())
        lua_pushstring(L, gt.c_str()), lua_setfield(L, -2, "gear_text");
    lua_pushnumber(L, d.redline), lua_setfield(L, -2, "redline");
    if (d.throttle > -2)
        lua_pushnumber(L, d.throttle), lua_setfield(L, -2, "throttle");
    if (d.induction)
        lua_pushstring(L, d.induction == 2 ? "supercharger" : "turbo"), lua_setfield(L, -2, "induction");
    lua_pushboolean(L, d.bike), lua_setfield(L, -2, "bike");
    lua_createtable(L, 0, 3);
    lua_pushboolean(L, d.showTurbo), lua_setfield(L, -2, "boost");
    lua_pushboolean(L, d.showNitro), lua_setfield(L, -2, "nitro");
    lua_pushboolean(L, d.showFuel), lua_setfield(L, -2, "fuel");
    lua_setfield(L, -2, "show");
    {
        static const char* const names[9] = {"main", "second", "redline", "numbers", "nitro", "fuel", "boost", "face", "revs"};
        lua_createtable(L, 0, 9);
        for (int i = 0; i < 9; ++i)
            lua_pushinteger(L, Rgba(d.colours[i])), lua_setfield(L, -2, names[i]);
        lua_setfield(L, -2, "colours");
    }
    lua_pushinteger(L, d.gears), lua_setfield(L, -2, "gears");
    if (d.fuel >= 0)
        lua_pushnumber(L, d.fuel), lua_setfield(L, -2, "fuel");
    if (d.nitro >= 0)
        lua_pushnumber(L, d.nitro), lua_setfield(L, -2, "nitro");
    lua_pushboolean(L, d.nitroOn), lua_setfield(L, -2, "nitro_on");
    lua_pushnumber(L, d.boost), lua_setfield(L, -2, "boost");
    lua_pushnumber(L, std::clamp(features::g_speedoSize.load(), 50, 200) / 100.0), lua_setfield(L, -2, "size");
    uint32_t a = 0, b = 0;
    menu::Accents(a, b);
    lua_pushinteger(L, Rgba(a)), lua_setfield(L, -2, "accent");
    lua_pushinteger(L, Rgba(b)), lua_setfield(L, -2, "accent2");
    g_inSpeedo = true;
    Protected(*s, L, 1);
    g_inSpeedo = false;
}

// ------------------------------------------------------------------ menu.*
// A page object is a table {page = <-1 or pool slot>} with the item methods; menu.* are the same on the root.
int PageOf(lua_State* L, int& first) {
    first = 1;
    if (lua_istable(L, 1)) {
        lua_getfield(L, 1, "__page");
        if (lua_isinteger(L, -1)) {
            const int p = int(lua_tointeger(L, -1));
            lua_pop(L, 1);
            first = 2;
            return p;
        }
        lua_pop(L, 1);
    }
    return -1;
}
void PushItemHandle(lua_State* L, Entry& e);
int AddEntry(lua_State* L, Entry e, int fnArg) {
    Script* s = Self(L);
    e.script = s->id, e.scriptName = s->name;
    if (fnArg > 0 && lua_isfunction(L, fnArg)) {
        lua_pushvalue(L, fnArg);
        e.ref = luaL_ref(L, LUA_REGISTRYINDEX);
    }
    e.item.noSave = true;
    const int id = s->id, ref = e.ref;
    switch (e.item.kind) {
    case menu::Kind::Action: e.item.action = [id, ref] { Queue({id, ref, 0}); }; break;
    case menu::Kind::Toggle: {
        auto* f = e.item.flag;
        e.item.action = [id, ref, f] { Queue({id, ref, 1, f->load()}); };
        break;
    }
    case menu::Kind::Int: {
        auto* v = e.item.ivalue;
        e.item.action = [id, ref, v] { Queue({id, ref, 2, false, v->load()}); };
        break;
    }
    case menu::Kind::Float: {
        auto* v = e.item.fvalue;
        e.item.action = [id, ref, v] { Queue({id, ref, 3, false, 0, v->load()}); };
        break;
    }
    case menu::Kind::List: {
        auto* v = e.item.ivalue;
        e.item.action = [id, ref, v] { Queue({id, ref, 4, false, v->load()}); };
        break;
    }
    default: break;
    }
    PushItemHandle(L, e);
    std::lock_guard lk(g_menuMu);
    g_entries.push_back(std::move(e));
    g_dirty = true;
    return 1;
}
// item:get() / item:set(v)
int ItemGet(lua_State* L) {
    lua_getfield(L, 1, "__flag");
    if (auto* f = static_cast<std::atomic<bool>*>(lua_touserdata(L, -1))) {
        lua_pushboolean(L, f->load());
        return 1;
    }
    lua_getfield(L, 1, "__int");
    if (auto* v = static_cast<std::atomic<int>*>(lua_touserdata(L, -1))) {
        lua_getfield(L, 1, "__list");
        lua_pushinteger(L, v->load() + (lua_toboolean(L, -1) ? 1 : 0));
        return 1;
    }
    lua_getfield(L, 1, "__float");
    if (auto* v = static_cast<std::atomic<float>*>(lua_touserdata(L, -1))) {
        lua_pushnumber(L, v->load());
        return 1;
    }
    lua_pushnil(L);
    return 1;
}
int ItemSet(lua_State* L) {
    lua_getfield(L, 1, "__flag");
    if (auto* f = static_cast<std::atomic<bool>*>(lua_touserdata(L, -1)))
        f->store(lua_toboolean(L, 2));
    lua_getfield(L, 1, "__int");
    if (auto* v = static_cast<std::atomic<int>*>(lua_touserdata(L, -1))) {
        lua_getfield(L, 1, "__list");
        v->store(int(luaL_checkinteger(L, 2)) - (lua_toboolean(L, -1) ? 1 : 0));
    }
    lua_getfield(L, 1, "__float");
    if (auto* v = static_cast<std::atomic<float>*>(lua_touserdata(L, -1)))
        v->store(float(luaL_checknumber(L, 2)));
    return 0;
}
void PushItemHandle(lua_State* L, Entry& e) {
    lua_createtable(L, 0, 6);
    if (e.item.flag)
        lua_pushlightuserdata(L, e.item.flag), lua_setfield(L, -2, "__flag");
    if (e.item.ivalue)
        lua_pushlightuserdata(L, e.item.ivalue), lua_setfield(L, -2, "__int");
    if (e.item.fvalue)
        lua_pushlightuserdata(L, e.item.fvalue), lua_setfield(L, -2, "__float");
    if (e.item.kind == menu::Kind::List)
        lua_pushboolean(L, 1), lua_setfield(L, -2, "__list");
    lua_pushcfunction(L, ItemGet), lua_setfield(L, -2, "get");
    lua_pushcfunction(L, ItemSet), lua_setfield(L, -2, "set");
}
int MAction(lua_State* L) {
    int a;
    Entry e;
    e.page = PageOf(L, a);
    e.item.kind = menu::Kind::Action, e.item.label = luaL_checkstring(L, a);
    e.item.desc = luaL_optstring(L, a + 2, "");
    return AddEntry(L, std::move(e), a + 1);
}
int MToggle(lua_State* L) {
    int a;
    Entry e;
    e.page = PageOf(L, a);
    e.item.kind = menu::Kind::Toggle, e.item.label = luaL_checkstring(L, a);
    e.item.flag = &g_flags.emplace_back(lua_toboolean(L, a + 1));
    e.item.desc = luaL_optstring(L, a + 3, "");
    return AddEntry(L, std::move(e), a + 2);
}
int MNumber(lua_State* L) {  // label, min, max, step, default, fn, desc
    int a;
    Entry e;
    e.page = PageOf(L, a);
    e.item.kind = menu::Kind::Int, e.item.label = luaL_checkstring(L, a);
    e.item.imin = int(luaL_checkinteger(L, a + 1)), e.item.imax = int(luaL_checkinteger(L, a + 2));
    e.item.istep = std::max(1, int(luaL_optinteger(L, a + 3, 1)));
    e.item.ivalue = &g_ints.emplace_back(int(std::clamp<lua_Integer>(luaL_optinteger(L, a + 4, e.item.imin), e.item.imin, e.item.imax)));
    e.item.wrap = false;
    e.item.desc = luaL_optstring(L, a + 6, "");
    return AddEntry(L, std::move(e), a + 5);
}
int MSlider(lua_State* L) {  // label, min, max, step, default, fn, desc
    int a;
    Entry e;
    e.page = PageOf(L, a);
    e.item.kind = menu::Kind::Float, e.item.label = luaL_checkstring(L, a);
    e.item.fmin = float(luaL_checknumber(L, a + 1)), e.item.fmax = float(luaL_checknumber(L, a + 2));
    e.item.fstep = float(luaL_optnumber(L, a + 3, 0.1));
    e.item.fvalue = &g_floats.emplace_back(float(std::clamp<lua_Number>(luaL_optnumber(L, a + 4, e.item.fmin), e.item.fmin, e.item.fmax)));
    e.item.fmt = e.item.fstep >= 1 ? "%.0f" : e.item.fstep >= 0.1f ? "%.1f" : "%.2f";
    e.item.wrap = false;
    e.item.desc = luaL_optstring(L, a + 6, "");
    return AddEntry(L, std::move(e), a + 5);
}
int MList(lua_State* L) {  // label, {options}, default (1-based), fn, desc
    int a;
    Entry e;
    e.page = PageOf(L, a);
    e.item.kind = menu::Kind::List, e.item.label = luaL_checkstring(L, a);
    luaL_checktype(L, a + 1, LUA_TTABLE);
    for (lua_Integer i = 1, n = luaL_len(L, a + 1); i <= n; ++i) {
        lua_geti(L, a + 1, i);
        e.item.options.emplace_back(luaL_tolstring(L, -1, nullptr));
        lua_pop(L, 2);
    }
    if (e.item.options.empty())
        return luaL_argerror(L, a + 1, "no options");
    e.item.ivalue = &g_ints.emplace_back(int(std::clamp<lua_Integer>(luaL_optinteger(L, a + 2, 1), 1, lua_Integer(e.item.options.size())) - 1));
    e.item.desc = luaL_optstring(L, a + 4, "");
    return AddEntry(L, std::move(e), a + 3);
}
int MDivider(lua_State* L) {
    int a;
    Entry e;
    e.page = PageOf(L, a);
    e.item.kind = menu::Kind::Divider, e.item.label = luaL_checkstring(L, a);
    return AddEntry(L, std::move(e), 0);
}
void PushPage(lua_State* L, int slot);
int MPage(lua_State* L) {  // menu.page(title) -> page; menu.submenu(label, page) links it
    const char* title = luaL_checkstring(L, 1);
    Script* s = Self(L);
    int slot = -1;
    {
        std::lock_guard lk(g_menuMu);
        for (int i = 0; i < kPool && slot < 0; ++i)
            if (!g_poolOwner[i])
                g_poolOwner[i] = s->id, g_poolTitle[i] = title, slot = i;
    }
    if (slot >= 0) {
        PushPage(L, slot);
        return 1;
    }
    return luaL_error(L, "no page left (scripts can have %d pages together)", kPool);
}
int MSubmenu(lua_State* L) {
    int a;
    Entry e;
    e.page = PageOf(L, a);
    e.item.kind = menu::Kind::Submenu, e.item.label = luaL_checkstring(L, a);
    luaL_checktype(L, a + 1, LUA_TTABLE);
    lua_getfield(L, a + 1, "__page");
    const int slot = int(luaL_checkinteger(L, -1));
    lua_pop(L, 1);
    if (slot < 0 || slot >= kPool)
        return luaL_argerror(L, a + 1, "not a page from menu.page");
    e.item.page = g_pool[slot];
    e.item.desc = luaL_optstring(L, a + 2, "");
    return AddEntry(L, std::move(e), 0);
}
const luaL_Reg kItemFns[] = {{"action", MAction}, {"toggle", MToggle}, {"number", MNumber}, {"slider", MSlider}, {"list", MList},
                             {"divider", MDivider}, {"submenu", MSubmenu}, {nullptr, nullptr}};
void PushPage(lua_State* L, int slot) {
    lua_createtable(L, 0, 8);
    lua_pushinteger(L, slot), lua_setfield(L, -2, "__page");
    luaL_setfuncs(L, kItemFns, 0);
}

// ------------------------------------------------------------------ loading
void Unload(Script& s) {
    if (s.L) {
        Limits limits(s.L, Now() + kMaxClose);
        lua_close(s.L);  // first: its finalizers can still add menu items, styles and mem.alloc blocks
    }
    s.L = nullptr;
    {
        std::lock_guard lk(g_menuMu);
        std::erase_if(g_entries, [&](const Entry& e) { return e.script == s.id; });
        for (int i = 0; i < kPool; ++i)
            if (g_poolOwner[i] == s.id)
                g_poolOwner[i] = 0;
        g_status.erase(s.id);
        g_dirty = true;
    }
    if (std::erase_if(g_styles, [&](const Style& st) { return st.script == s.id; }))
        g_stylesDirty = true;
    for (auto& [p, n] : s.allocs)
        free(p);
    s.allocs.clear(), s.ticks.clear(), s.cos.clear();
    s.bytes = 0;
}

void Lib(lua_State* L, const char* name, const luaL_Reg* fns) {
    lua_newtable(L);
    luaL_setfuncs(L, fns, 0);
    lua_setglobal(L, name);
}

bool Load(Script& s) {
    s.id = g_nextId++, s.stopped = false;
    lua_State* L = s.L = luaL_newstate();
    if (!L)
        return false;
    lua_setallocf(L, Alloc, &s);  // luaL_newstate used realloc / free too
    s.bytes = size_t(lua_gc(L, LUA_GCCOUNT)) * 1024 + size_t(lua_gc(L, LUA_GCCOUNTB));
    sandbox::Open(L, Folder());
    lua_pushlightuserdata(L, &s), lua_setfield(L, LUA_REGISTRYINDEX, kScriptKey);
    luaL_newmetatable(L, kHandle);
    lua_pushcfunction(L, HandleEq), lua_setfield(L, -2, "__eq");
    lua_pushcfunction(L, HandleStr), lua_setfield(L, -2, "__tostring");
    lua_newtable(L);
    lua_pushcfunction(L, HandleValid), lua_setfield(L, -2, "valid");
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1);
    const luaL_Reg sky[] = {{"log", Log}, {"notify", Notify}, {"on_tick", OnTick}, {"thread", Thread}, {"wait", Wait},
                            {"player_ped", PlayerPed}, {"player_vehicle", PlayerVehicle}, {"joaat", JoaatL},
                            {"time", TimeL}, {"frame", FrameL}, {nullptr, nullptr}};
    Lib(L, "skyline", sky);
    lua_pushcfunction(L, Log), lua_setglobal(L, "print");
    const luaL_Reg nat[] = {{"call", NInt}, {"int", NInt}, {"float", NFloat}, {"bool", NBool}, {"handle", NHandle}, {"vec3", NVec},
                            {"string", NString}, {"u64", NU64}, {"void", NVoid}, {"exists", NExists}, {nullptr, nullptr}};
    Lib(L, "native", nat);
    const luaL_Reg mem[] = {{"read", MemRead}, {"write", MemWrite}, {"string", MemString}, {"alloc", MemAlloc}, {"base", MemBase}, {nullptr, nullptr}};
    Lib(L, "mem", mem);
    const luaL_Reg drw[] = {{"text", DText}, {"rect", DRect}, {"frame", DFrame}, {"line", DLine}, {"circle", DCircle}, {nullptr, nullptr}};
    Lib(L, "draw", drw);
    const luaL_Reg spd[] = {{"style", SpeedoStyle}, {nullptr, nullptr}};
    Lib(L, "speedo", spd);
    lua_newtable(L);
    luaL_setfuncs(L, kItemFns, 0);
    lua_pushcfunction(L, MPage), lua_setfield(L, -2, "page");
    lua_setglobal(L, "menu");
    {
        std::lock_guard lk(g_menuMu);
        g_status[s.id] = {s.name, ""};
        g_dirty = true;
    }
    const std::string file = s.path.string();
    if (luaL_loadfilex(L, file.c_str(), "t") != LUA_OK) {
        Fail(s, lua_tostring(L, -1) ? lua_tostring(L, -1) : "can't load");
        return false;
    }
    if (!Protected(s, L, 0))
        return false;
    LOG_I("lua: %s loaded", s.name.c_str());
    return true;
}

void Scan() {
    std::error_code ec;
    const fs::path dir = Folder();
    fs::create_directories(dir, ec);
    std::map<std::string, fs::path> found;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        if (std::error_code no; it->is_regular_file(no) && it->path().extension() == ".lua")
            found[it->path().filename().string()] = it->path();
    if (ec)
        return;  // not read to the end: nothing says the missing ones are gone
    // gone
    for (auto it = g_scripts.begin(); it != g_scripts.end();)
        if (!found.count((*it)->name)) {
            LOG_I("lua: %s removed", (*it)->name.c_str());
            Unload(**it);
            it = g_scripts.erase(it);
        } else {
            ++it;
        }
    const bool all = g_reloadAll.exchange(false);
    for (auto& [name, path] : found) {
        const auto mtime = fs::last_write_time(path, ec);
        const auto size = fs::file_size(path, ec);
        auto it = std::find_if(g_scripts.begin(), g_scripts.end(), [&](const auto& s) { return s->name == name; });
        if (it != g_scripts.end() && !all && (*it)->mtime == mtime && (*it)->size == size)
            continue;
        if (it == g_scripts.end())
            it = g_scripts.insert(g_scripts.end(), std::make_unique<Script>());
        Script& s = **it;
        if (s.L)
            Unload(s);
        s.name = name, s.path = path, s.mtime = mtime, s.size = size;
        Load(s);
    }
}

// Runs one Lua callback by ref with the event's value.
void Fire(Script& s, const Event& e) {
    if (s.stopped || e.ref == LUA_NOREF || e.ref == LUA_REFNIL)
        return;
    lua_State* L = s.L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, e.ref);
    int n = 0;
    switch (e.kind) {
    case 1: lua_pushboolean(L, e.b), n = 1; break;
    case 2: lua_pushinteger(L, e.i), n = 1; break;
    case 3: lua_pushnumber(L, e.f), n = 1; break;
    case 4: lua_pushinteger(L, e.i + 1), n = 1; break;
    default: break;
    }
    Protected(s, L, n);
}

}  // namespace

// ------------------------------------------------------------------ public
void BuildMenu(int tab) {
    g_tab = tab;
    for (int i = 0; i < kPool; ++i) {
        g_pool[i] = menu::AddPage("Script", "Scripts/Page " + std::to_string(i + 1));
        menu::SetOnEnter(g_pool[i], [i](menu::Page& p) {
            std::lock_guard lk(g_menuMu);
            p.title = g_poolTitle[i].empty() ? "Script" : g_poolTitle[i];
            p.items.clear();
            for (const Entry& e : g_entries)
                if (e.page == i && g_poolOwner[i] == e.script)
                    p.items.push_back(e.item);
            if (p.items.empty()) {
                menu::Item d;
                d.kind = menu::Kind::Divider, d.label = "Nothing here";
                p.items.push_back(d);
            }
        });
    }
    menu::SetOnEnter(tab, [](menu::Page& p) {
        p.items.clear();
        menu::Item reload;
        reload.kind = menu::Kind::Action, reload.label = "Reload Scripts", reload.noSave = true;
        reload.action = [] { g_reloadAll = true; };
        p.items.push_back(reload);
        std::lock_guard lk(g_menuMu);
        if (g_status.empty()) {
            menu::Item d;
            d.kind = menu::Kind::Divider, d.label = "No scripts in skyline/scripts";
            p.items.push_back(d);
        }
        std::vector<std::pair<std::string, int>> order;  // by name
        for (const auto& [id, st] : g_status)
            order.push_back({st.first, id});
        std::sort(order.begin(), order.end());
        for (const auto& [name, id] : order) {
            const std::string& err = g_status[id].second;
            menu::Item d;
            d.kind = menu::Kind::Divider, d.label = name.substr(0, name.size() - 4) + (err.empty() ? "" : "  (stopped)");
            p.items.push_back(d);
            if (!err.empty()) {
                menu::Item e;
                e.kind = menu::Kind::Action, e.label = "Error", e.noSave = true;
                e.desc = err.substr(0, 300);
                e.action = [] {};
                p.items.push_back(e);
            }
            for (const Entry& e : g_entries)
                if (e.script == id && e.page < 0)
                    p.items.push_back(e.item);
        }
    });
}

void Tick() {
    if (g_closed)
        return;
    std::lock_guard run(g_runMu);
    if (g_closed)
        return;
    const double now = Now();
    if (now - g_lastScan > 1.0 || g_reloadAll.load()) {
        g_lastScan = now;
        Scan();
    }
    std::vector<Event> events;
    {
        std::lock_guard lk(g_eventMu);
        events.swap(g_events);
    }
    for (const Event& e : events)
        for (auto& s : g_scripts)
            if (s->id == e.script && s->L)
                Fire(*s, e);
    g_drawing.clear();
    for (auto& sp : g_scripts) {
        Script& s = *sp;
        if (!s.L || s.stopped)
            continue;
        // One time limit for all of a script's work in a frame; what it adds meanwhile starts in the next one.
        const double until = Now() + kMaxRun;
        const auto inTime = [&] {
            if (!s.stopped && Now() >= until)
                Fail(s, "ran too long in one frame");
            return !s.stopped;
        };
        const size_t ticks = s.ticks.size();
        size_t threads = s.cos.size();
        for (size_t i = 0; i < ticks && inTime(); ++i) {
            lua_rawgeti(s.L, LUA_REGISTRYINDEX, s.ticks[i]);
            Protected(s, s.L, 0, until);
        }
        for (size_t i = 0; i < threads && inTime();) {
            const Co c = s.cos[i];  // a copy: the script may start threads while it runs, which moves the list
            if (now < c.wake) {
                ++i;
                continue;
            }
            int nres = 0;
            int st;
            {
                Limits limits(c.t, until);
                st = lua_resume(c.t, s.L, 0, &nres);
            }
            if (st == LUA_YIELD) {
                const double ms = nres > 0 && lua_isnumber(c.t, -1) ? lua_tonumber(c.t, -1) : 0;
                lua_pop(c.t, nres);
                s.cos[i].wake = now + ms / 1000.0;
                ++i;
                continue;
            }
            if (st != LUA_OK) {
                luaL_traceback(s.L, c.t, lua_tostring(c.t, -1), 0);
                Fail(s, lua_tostring(s.L, -1) ? lua_tostring(s.L, -1) : "error in a thread");
                lua_pop(s.L, 1);
                break;
            }
            luaL_unref(s.L, LUA_REGISTRYINDEX, c.ref);  // finished
            s.cos.erase(s.cos.begin() + ptrdiff_t(i)), --threads;
        }
    }
    if (g_stylesDirty) {
        g_stylesDirty = false;
        std::vector<std::string> names;
        for (const Style& st : g_styles)
            names.push_back(st.name);
        features::SetScriptSpeedoStyles(names);
    }
    RunStyle();
    {
        std::lock_guard lk(g_drawMu);
        g_drawn.swap(g_drawing);
    }
}

void Draw(ImDrawList* dl, float w, float h) {
    if (g_dirty.exchange(false) && menu::Open())
        menu::Refresh();
    std::vector<Shape> shapes;
    {
        std::lock_guard lk(g_drawMu);
        shapes = g_drawn;
    }
    if (shapes.empty())
        return;
    const float sx = w / 1920.0f, sy = h / 1080.0f;
    ImFont* font = static_cast<ImFont*>(menu::BodyFont());
    if (!font)
        font = ImGui::GetFont();
    int speedoV0 = -1;
    std::stable_partition(shapes.begin(), shapes.end(), [](const Shape& s) { return !s.speedo; });  // a style's shapes last
    for (const Shape& s : shapes) {
        if (s.speedo && speedoV0 < 0)
            speedoV0 = dl->VtxBuffer.Size;
        const ImU32 c = Col(s.col);
        const ImVec2 p(s.x * sx, s.y * sy);
        switch (s.kind) {
        case 0: dl->AddText(font, s.size * sy, p, c, s.text.c_str()); break;
        case 1: dl->AddRectFilled(p, {p.x + s.a * sx, p.y + s.b * sy}, c, s.rounding * sy); break;
        case 2: dl->AddRect(p, {p.x + s.a * sx, p.y + s.b * sy}, c, s.rounding * sy, 0, s.size * sy); break;
        case 3: dl->AddLine(p, {s.a * sx, s.b * sy}, c, s.size * sy); break;
        case 4: dl->AddCircleFilled(p, s.a * sy, c, 0); break;
        case 5: dl->AddCircle(p, s.a * sy, c, 0, s.size * sy); break;
        }
    }
    if (speedoV0 >= 0)
        features::PlaceSpeedo(dl, speedoV0, w, h, 100 + features::g_speedoStyle.load());
}

bool WantsOverlay() {
    std::lock_guard lk(g_drawMu);
    return !g_drawn.empty() || g_dirty.load();
}

// Can be called twice at once: features::Shutdown calls it itself when the script thread hasn't finished it in time.
void Shutdown() {
    g_closed = true;
    std::unique_lock run(g_runMu, std::chrono::seconds(5));
    if (!run.owns_lock()) {
        LOG_W("lua: a script is still inside a call after 5 s; the scripts are left open");
        return;
    }
    g_styles.clear();
    features::SetScriptSpeedoStyles({});
    for (auto& s : g_scripts)
        Unload(*s);
    g_scripts.clear();
    std::lock_guard lk(g_drawMu);
    g_drawn.clear();
}

}  // namespace lua
