// Lua scripts: speedometer styles. Every script has its own lua_State and runs only on the game's script thread (Tick).
// A style draws with draw.*: recorded during the tick, drawn by the overlay until the next one.
// The API is documented in LUA.md (keep the two in step).
#include "lua/scripting.h"

#include "lua/sandbox.h"

#include "core/core.h"
#include "features/speedo.h"
#include "menu/menu.h"

// Lua is built as C++ (CMakeLists): its errors are exceptions, so they unwind our C++ objects and locks.
#include "../../third_party/lua/lauxlib.h"
#include "../../third_party/lua/lua.h"
#include "../../third_party/lua/lualib.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace fs = std::filesystem;

namespace lua {
namespace {

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// ------------------------------------------------------------------ status (script thread writes, render reads)
std::mutex g_statusMu;
std::map<int, std::pair<std::string, std::string>> g_status;  // script id -> name, error ("" = running)
std::atomic<bool> g_dirty{false};
std::atomic<bool> g_reloadAll{false};
std::atomic<bool> g_closed{false};
std::timed_mutex g_runMu;  // held while scripts run or are closed: Shutdown may come from another thread than Tick

// ------------------------------------------------------------------ drawing
struct Shape {
    int kind = 0;  // 0 text, 1 rect, 2 rect outline, 3 line, 4 circle, 5 circle outline
    float x, y, a, b, size, rounding;
    uint32_t col;
    std::string text;
};
bool g_inStyle = false;  // script thread: a style function is running, draw.* works

// Script thread only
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
struct Script {
    int id = 0;
    std::string name;
    fs::path path;
    fs::file_time_type mtime{};
    uintmax_t size = 0;
    lua_State* L = nullptr;
    bool stopped = false;
    size_t bytes = 0;  // Lua's memory, see Alloc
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

void Fail(Script& s, std::string what) {
    s.stopped = true;
    if (std::erase_if(g_styles, [&](const Style& st) { return st.script == s.id; }))
        g_stylesDirty = true;  // nothing would draw them
    LOG_W("lua: %s stopped: %s", s.name.c_str(), what.c_str());
    menu::Notify("Script " + s.name + " stopped: " + what.substr(0, 90));
    std::lock_guard lk(g_statusMu);
    g_status[s.id] = {s.name, what};
    g_dirty = true;
}

// ------------------------------------------------------------------ limits
constexpr double kMaxRun = 1.0, kMaxClose = 0.25;  // seconds in one frame; while closing (features::Shutdown waits 1 s)
constexpr size_t kMaxBytes = 256u << 20;           // per script
constexpr int kCheckEvery = 1000;                  // Lua instructions between looks at the clock; loops in Lua's own functions count too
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
    luaL_error(L, "ran too long");
}
// While it lives L may run script code: with a time limit and the memory limit. The memory limit only holds here: Lua
// ends the process when it runs out of memory outside a protected call.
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

// ------------------------------------------------------------------ skyline.*
constexpr size_t kMaxLine = 1500;  // characters; the log cuts a line at 2,000
int Log(lua_State* L) {
    std::string out;
    const int n = lua_gettop(L);
    for (int i = 1; i <= n && out.size() < kMaxLine; ++i) {
        if (i > 1)
            out += "\t";
        size_t len;
        const char* t = luaL_tolstring(L, i, &len);
        out.append(t, std::min(len, kMaxLine));
        lua_pop(L, 1);
    }
    LOG_I("lua[%s]: %s", Self(L)->name.c_str(), out.c_str());
    return 0;
}
int TimeL(lua_State* L) {
    lua_pushnumber(L, Now());
    return 1;
}

// ------------------------------------------------------------------ draw.* (1920 x 1080 screen units; colour 0xRRGGBBAA)
constexpr size_t kMaxShapes = 4000, kMaxText = 20000;  // in one frame; characters
size_t g_drawnText = 0;
void AddShape(lua_State* L, Shape s) {
    if (!g_inStyle)
        luaL_error(L, "draw.* only works inside a speedo.style function");
    // What the drawing code can't take: nan, and sizes far off any screen.
    for (float* v : {&s.x, &s.y, &s.a, &s.b})
        *v = std::isfinite(*v) ? std::clamp(*v, -8000.0f, 8000.0f) : 0;
    s.size = std::isfinite(s.size) ? std::clamp(s.size, 0.0f, 400.0f) : 0;
    s.rounding = std::isfinite(s.rounding) ? std::clamp(s.rounding, 0.0f, 2000.0f) : 0;
    if (g_drawing.size() >= kMaxShapes || g_drawnText + s.text.size() > kMaxText)
        return;
    g_drawnText += s.text.size();
    g_drawing.push_back(std::move(s));
}
uint32_t OptCol(lua_State* L, int i) { return uint32_t(luaL_optinteger(L, i, 0xFFFFFFFF)); }
int DText(lua_State* L) {
    size_t len;
    const char* text = luaL_checklstring(L, 1, &len);
    AddShape(L, {0, float(luaL_checknumber(L, 2)), float(luaL_checknumber(L, 3)), 0, 0, float(luaL_optnumber(L, 4, 20)), 0,
                 OptCol(L, 5), std::string(text, std::min<size_t>(len, 500))});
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
    const std::string_view n = name;  // shown in the menu and saved by name, a line each
    if (n.empty() || n.size() > 40 || std::any_of(n.begin(), n.end(), [](char c) { return uint8_t(c) < 0x20; }))
        return luaL_argerror(L, 1, "a name of 1 to 40 characters");
    if (g_styles.size() >= 200)
        return luaL_error(L, "too many speedometer styles");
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

// Arguments: the SpeedoData, the style function's ref. Called by Lua itself, so that building the table is protected and
// limited too: it can run a finalizer, or out of memory.
int CallStyle(lua_State* L) {
    const features::SpeedoData& d = *static_cast<const features::SpeedoData*>(lua_touserdata(L, 1));
    const lua_Integer ref = lua_tointeger(L, 2);
    const bool kmh = features::g_speedoUnits.load() == 1;
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
    lua_createtable(L, 0, 24);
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
    g_inStyle = true;
    lua_call(L, 1, 0);
    return 0;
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
    lua_pushcfunction(L, CallStyle);
    lua_pushlightuserdata(L, &d);
    lua_pushinteger(L, st.ref);
    if (!Protected(*s, L, 2))
        g_drawing.clear();
    g_inStyle = false;
}

// ------------------------------------------------------------------ what older scripts used
// Scripts written for Skyline before 0.5.1 stop with a sentence that says why, not with "attempt to index a nil value".
int Gone(lua_State* L) {  // upvalue 1: the table's name
    const char* k = lua_type(L, 2) == LUA_TSTRING ? lua_tostring(L, 2) : "?";
    return luaL_error(L, "%s.%s isn't part of Skyline's Lua any more: scripts add speedometer styles (LUA.md)",
                      lua_tostring(L, lua_upvalueindex(1)), k);
}
void GoneFields(lua_State* L, const char* name) {  // the table on the top of the stack
    lua_createtable(L, 0, 1);
    lua_pushstring(L, name), lua_pushcclosure(L, Gone, 1), lua_setfield(L, -2, "__index");
    lua_setmetatable(L, -2);
}
int GoneCall(lua_State* L) {  // upvalue 1: the function's name
    return luaL_error(L, "%s isn't part of Skyline's Lua: scripts add speedometer styles (LUA.md)", lua_tostring(L, lua_upvalueindex(1)));
}

// ------------------------------------------------------------------ loading
void Unload(Script& s) {
    if (s.L) {
        Limits limits(s.L, Now() + kMaxClose);
        lua_close(s.L);  // first: its finalizers can still add styles
    }
    s.L = nullptr;
    {
        std::lock_guard lk(g_statusMu);
        g_status.erase(s.id);
        g_dirty = true;
    }
    if (std::erase_if(g_styles, [&](const Style& st) { return st.script == s.id; }))
        g_stylesDirty = true;
    s.bytes = 0;
}

void Lib(lua_State* L, const char* name, const luaL_Reg* fns) {
    lua_newtable(L);
    luaL_setfuncs(L, fns, 0);
    GoneFields(L, name);
    lua_setglobal(L, name);
}

// Without what Lua's own file loader skips: a byte order mark, and a first line that starts with #.
std::string ReadScript(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::string t(std::istreambuf_iterator<char>(f), {});
    if (t.starts_with("\xEF\xBB\xBF"))
        t.erase(0, 3);
    if (t.starts_with("#"))
        t.erase(0, std::min(t.find('\n'), t.size()));
    return t;
}

bool Load(Script& s) {
    s.id = g_nextId++, s.stopped = false;
    lua_State* L = s.L = luaL_newstate();
    if (!L)
        return false;
    lua_setallocf(L, Alloc, &s);  // luaL_newstate used realloc / free too
    s.bytes = size_t(lua_gc(L, LUA_GCCOUNT)) * 1024 + size_t(lua_gc(L, LUA_GCCOUNTB));
    sandbox::Open(L);
    lua_pushlightuserdata(L, &s), lua_setfield(L, LUA_REGISTRYINDEX, kScriptKey);
    const luaL_Reg none[] = {{nullptr, nullptr}};
    const luaL_Reg sky[] = {{"log", Log}, {"time", TimeL}, {nullptr, nullptr}};
    Lib(L, "skyline", sky);
    lua_pushcfunction(L, Log), lua_setglobal(L, "print");
    const luaL_Reg drw[] = {{"text", DText}, {"rect", DRect}, {"frame", DFrame}, {"line", DLine}, {"circle", DCircle}, {nullptr, nullptr}};
    Lib(L, "draw", drw);
    const luaL_Reg spd[] = {{"style", SpeedoStyle}, {nullptr, nullptr}};
    Lib(L, "speedo", spd);
    for (const char* gone : {"native", "mem", "menu", "io", "coroutine", "debug", "package"})
        Lib(L, gone, none);
    for (const char* gone : {"require", "load", "loadfile", "dofile"})
        lua_pushstring(L, gone), lua_pushcclosure(L, GoneCall, 1), lua_setglobal(L, gone);
    {
        std::lock_guard lk(g_statusMu);
        g_status[s.id] = {s.name, ""};
        g_dirty = true;
    }
    LOG_I("lua: loading %s", s.name.c_str());  // before it runs: a script that hangs the game is named in the log
    const std::string text = ReadScript(s.path);
    if (luaL_loadbufferx(L, text.data(), text.size(), ("@" + s.name).c_str(), "t") != LUA_OK) {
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

}  // namespace

// ------------------------------------------------------------------ public
void BuildMenu(int page) {
    menu::SetOnEnter(page, [](menu::Page& p) {
        p.items.clear();
        menu::Item reload;
        reload.kind = menu::Kind::Action, reload.label = "Reload Scripts", reload.noSave = true;
        reload.action = [] { g_reloadAll = true; };
        p.items.push_back(reload);
        std::lock_guard lk(g_statusMu);
        if (g_status.empty()) {
            menu::Item d;
            d.kind = menu::Kind::Divider, d.label = "No scripts in skyline/scripts";
            p.items.push_back(d);
        }
        std::vector<std::pair<std::string, std::string>> all;  // by name
        for (const auto& [id, st] : g_status)
            all.push_back(st);
        std::sort(all.begin(), all.end());
        for (const auto& [name, err] : all) {
            menu::Item it;
            it.kind = menu::Kind::Action, it.noSave = it.noHotkey = true;
            it.label = name.substr(0, name.size() - 4);
            it.desc = err.substr(0, 300);
            it.right = [ok = err.empty()] { return std::string(ok ? "Running" : "Stopped"); };
            it.action = [] {};
            p.items.push_back(it);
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
    g_drawing.clear();
    g_drawnText = 0;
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
    const int v0 = dl->VtxBuffer.Size;
    for (const Shape& s : shapes) {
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
    features::PlaceSpeedo(dl, v0, w, h, 100 + features::g_speedoStyle.load());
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
        LOG_W("lua: a script is still running after 5 s; the scripts are left open");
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
