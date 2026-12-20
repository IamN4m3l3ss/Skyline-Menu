#include "features/world.h"

#include "core/core.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/mem.h"
#include "game/title.h"
#include "menu/menu.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

namespace features {

// The game's weather types: count and array found through SET_CURR_WEATHER_STATE's own code, so nothing here is a
// hardcoded address. Every instruction on the way is compared with the shipped bytes first.
//   handler+0x1E  mov rax,[rsi] ... call A                       (handler from the native database)
//   A             push rsi/rdi/rbx; sub rsp,30h; ...; call B     (B: weather hash -> index)
//   B+0x28        mov edx,[rip+count] ...  B+0x38 mov r9,[rip+array]; entries 0x38 bytes, hash first
static struct WeatherTable {
    bool tried = false, ok = false;
    std::string why;
    uintptr_t countAddr = 0, arrayAddr = 0;
} g_wt;

static std::mutex g_wtLock;

static void ResolveWeatherTable() {
    std::lock_guard lk(g_wtLock);
    if (g_wt.tried)
        return;
    g_wt.tried = true;
    if (!N_SET_CURR_WEATHER_STATE.n || !N_SET_CURR_WEATHER_STATE.n->rva) {
        g_wt.why = "SET_CURR_WEATHER_STATE's handler is not in the native list";
        return;
    }
    uintptr_t h = core::TitleBase() + N_SET_CURR_WEATHER_STATE.n->rva;
    if (!Match(h + 0x1E, "48 8B 06 C5 FA 10 50 10 83 78 18 00 8B 08 8B 50 08 41 0F 95 C1 E8")) {
        g_wt.why = "SET_CURR_WEATHER_STATE handler bytes differ";
        return;
    }
    uintptr_t a = RelTarget(h + 0x34, h + 0x38);
    if (!a || !Match(a, "56 57 53 48 83 EC 30 C5 F8 29 74 24 20 44 89 CB C5 F8 28 F2 89 D6 E8")) {
        g_wt.why = "weather setter bytes differ";
        return;
    }
    uintptr_t b = RelTarget(a + 0x17, a + 0x1B);
    if (!b || !Match(b, "8B 05 ?? ?? ?? ?? 48 85 C0 74 1D 48 8B 15 ?? ?? ?? ?? 45 31 C0 42 39 0C C2 75 05 42 8B 4C C2 "
                        "04 49 FF C0 4C 39 C0 75 ED 8B 15 ?? ?? ?? ?? B8 FF FF FF FF 48 85 D2 74 1B 4C 8B 0D ?? ?? ?? "
                        "?? 45 31 C0 41 39 09 74 0D 49 FF C0 49 83 C1 38 4C 39 C2 75 EF C3")) {
        g_wt.why = "weather lookup bytes differ";
        return;
    }
    g_wt.countAddr = RelTarget(b + 0x2A, b + 0x2E);
    g_wt.arrayAddr = RelTarget(b + 0x3B, b + 0x3F);
    g_wt.ok = g_wt.countAddr && g_wt.arrayAddr;
    if (!g_wt.ok)
        g_wt.why = "weather table addresses unreadable";
    else
        LOG_I("features: weather table: count at %s, array pointer at %s", mem::Describe(g_wt.countAddr).c_str(),
              mem::Describe(g_wt.arrayAddr).c_str());
}

// Hashes of the weather types the game has loaded (any thread; reads only).
std::vector<uint32_t> WeatherHashes(std::string* why) {
    ResolveWeatherTable();
    std::vector<uint32_t> out;
    if (!g_wt.ok) {
        if (why)
            *why = g_wt.why;
        return out;
    }
    uint32_t count = 0;
    uint64_t arr = 0;
    if (!mem::Read(g_wt.countAddr, &count, 4) || !mem::Read(g_wt.arrayAddr, &arr, 8) || !arr) {
        if (why)
            *why = "weather table not loaded yet";
        return out;
    }
    count = std::min<uint32_t>(count, 256);  // 168 in the supported version
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t hsh = 0;
        if (mem::Read(uintptr_t(arr) + i * 0x38, &hsh, 4) && hsh)
            out.push_back(hsh);
    }
    return out;
}

std::string WeatherLabel(uint32_t h) {
    static const char* kNames[] = {
        "EXTRASUNNY", "SUNNY",   "SUN",       "CLEAR",    "CLEARING", "CLOUDS",       "CLOUDY",   "PARTLY_CLOUDY",
        "OVERCAST",   "OVERCASTDARK", "RAIN", "DRIZZLE",  "SHOWER",   "SHOWERS",      "THUNDER",  "THUNDERSTORM",
        "STORM",      "TROPICAL_STORM", "HURRICANE", "FOG", "FOGGY",  "MIST",         "MISTY",    "HAZE",
        "HAZY",       "SMOG",    "HUMID",     "WIND",     "WINDY",    "HAIL",         "SNOW",     "SNOWLIGHT",
        "BLIZZARD",   "XMAS",    "HALLOWEEN", "NEUTRAL",  "HIGHPRESSURE", "LOWPRESSURE", "HEATWAVE", "SANDSTORM",
        "SPRINKLE",   "SUNNY_HAZY"};
    for (const char* n : kNames)
        if (Joaat(n) == h) {
            std::string s;
            bool up = true;
            for (const char* c = n; *c; ++c) {
                if (*c == '_') {
                    s += ' ';
                    up = true;
                } else {
                    s += up ? *c : char(std::tolower(uint8_t(*c)));
                    up = false;
                }
            }
            return s;
        }
    char b[32];
    snprintf(b, sizeof b, "Weather 0x%08X", h);
    return b;
}

void SetWeather(uint32_t h, std::string label) {
    Post([h, label] {
        // Re-check against the live table: an unknown hash would be stored as the requested weather anyway.
        std::vector<uint32_t> now = WeatherHashes();
        if (std::find(now.begin(), now.end(), h) == now.end()) {
            menu::Notify("That weather type is no longer loaded");
            return;
        }
        if (Call(N_SET_CURR_WEATHER_STATE, Args().i(h).i(h).f(0.0f).b(true))) {
            LOG_I("features: weather -> %s (0x%08X)", label.c_str(), h);
            menu::Notify("Weather: " + label);
        }
    });
}

}  // namespace features
