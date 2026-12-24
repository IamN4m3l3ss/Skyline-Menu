// The core: start and stop in order, and what the loader calls (SkylineCore).
#include "core/core.h"

#include "features/features.h"
#include "game/addresses.h"
#include "game/camera.h"
#include "game/natives.h"
#include "game/script.h"
#include "gpu/vk.h"
#include "menu/overlay.h"
#include "radio/radio.h"
#include "radio/apu.h"
#include "radio/station.h"
#include "version.h"
#if SKYLINE_DEV
#include "debug/mcp.h"
#endif

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <utility>
#include <unistd.h>

namespace core {
namespace {
const host::Loader* g_loader = nullptr;
std::atomic<bool> g_stopping{false};

struct Handler {  // of a hook slot; written only while no thread can be in it
    host::HookFn fn = nullptr;
    void* user = nullptr;
    const char* name = "";
} g_handlers[64];
void CallHandler(void* user, host::Regs* r) {
    const Handler& h = *static_cast<const Handler*>(user);
    Guard(h.name, [&] { h.fn(h.user, r); });
}
}  // namespace

const host::Loader& L() { return *g_loader; }
const pengvin::Host& Pv() { return *g_loader->pv; }
double Now() { return g_loader->now(); }
bool Stopping() { return g_stopping.load(std::memory_order_relaxed); }
uint32_t ThreadId() { return uint32_t(gettid()); }
uintptr_t TitleBase() { return g_loader->pv->titleBase; }
uint32_t TitleSize() { return g_loader->pv->titleSize; }

std::filesystem::path ModFolder() { return std::filesystem::path(std::string(Pv().modDir.data, Pv().modDir.len)); }
std::filesystem::path Home() { return std::filesystem::path(std::string(Pv().dataDir.data, Pv().dataDir.len)); }
std::filesystem::path Db(std::string_view name) {
    return ModFolder() / "db" / (std::string(name) + ".json");
}

void Log(int level, const char* fmt, ...) {
    char b[2048];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    g_loader->log(level, b);
}

void Caught(const char* where) noexcept {
    try {
        std::string what = "unknown exception";
        try {
            throw;
        } catch (const std::exception& e) {
            what = e.what();
        } catch (...) {
        }
        static std::mutex mu;
        static std::map<std::string, std::pair<double, int>> seen;  // place: last logged, not logged since
        int more = 0;
        {
            std::lock_guard lk(mu);
            auto [it, first] = seen.try_emplace(where, 0.0, 0);
            if (!first && Now() - it->second.first < 5) {
                ++it->second.second;
                return;
            }
            more = std::exchange(it->second.second, 0);
            it->second.first = Now();
        }
        LOG_E("%s: exception: %s%s", where, what.c_str(), more ? (" (and " + std::to_string(more) + " more since the last line)").c_str() : "");
    } catch (...) {  // no memory for the line
    }
}

int32_t Hook(const addr::Address& a, const char* name, host::HookFn fn, void* user, std::string& why) {
    if (!a) {
        why = a.why;
        return -1;
    }
    if (!a.hook || a.bytes.size() < 5) {
        why = std::string(a.name) + " is not marked as a place for a hook in the address list";
        return -1;
    }
    char err[256] = {};
    const int32_t slot = g_loader->hook(a.at, a.bytes.data(), a.bytes.size(), name, err, sizeof err);
    if (slot < 0) {
        why = std::string(name) + ": " + err;
        return -1;
    }
    if (size_t(slot) >= std::size(g_handlers) || !g_loader->setHandler(slot, nullptr, nullptr)) {
        why = std::string(name) + ": the old handler is still running";
        return -1;
    }
    g_handlers[slot] = {fn, user, name};
    g_loader->setHandler(slot, CallHandler, &g_handlers[slot]);
    return slot;
}

void Unhook(int32_t& slot) {
    if (slot >= 0 && !g_loader->setHandler(slot, nullptr, nullptr))
        LOG_E("hook %d: a thread is still in our handler after 5 s", slot);
    slot = -1;
}

}  // namespace core

namespace {

bool Start(const host::Loader* l, const char*, size_t) {
    core::g_loader = l;
    core::g_stopping = false;
    std::error_code ec;
    for (const char* dir : {"settings", "music", "scripts", "themes"})
        std::filesystem::create_directories(core::Home() / dir, ec);
    // Each on its own: one that fails doesn't take the rest with it.
    core::Guard("start: natives", [] { natives::Init(); });
    core::Guard("start: addresses", [] { addr::Init(); });
    core::Guard("start: features", [] { features::Init(); });
    core::Guard("start: radio", [] { radio::Init(); });
    core::Guard("start: menu", [] { overlay::Init(); });
    core::Guard("start: car radio", [] { apu::Start(); });  // Skyline Station's music goes into the game's radio stream through it
#if SKYLINE_DEV
    core::Guard("start: dev tools", [] { mcp::Start(); });
#endif
    return true;
}

void Stop(char** state, size_t* n) {
    core::g_stopping = true;
#if SKYLINE_DEV
    core::Guard("stop: dev tools", [] { mcp::Stop(); });
#endif
    core::Guard("stop: car radio", [] { apu::Stop(); });  // before radio::Shutdown: the tap reads the radio's engine
    core::Guard("stop: chams", [] { vk::Stop(); });
    core::Guard("stop: menu", [] { overlay::Shutdown(); });
    core::Guard("stop: camera", [] { camera::Shutdown(); });    // first person request back before its hook handler goes
    core::Guard("stop: station", [] { station::Shutdown(); });  // the text hook handler before anything it reads goes
    core::Guard("stop: radio", [] { radio::Shutdown(); });
    core::Guard("stop: features", [] { features::Shutdown(); });  // undoes what is applied, on the script thread
    *state = nullptr, *n = 0;
    LOG_I("core stopped");
}

// What the loader forwards from PengVIn.
void Tick(uint32_t, double, bool) {
    core::Guard("tick", [] { script::Tick(core::Stopping()); });
}
bool Script(uintptr_t thread, uint32_t) {
    core::Guard("script tick", [&] { script::OnScript(thread, core::Stopping()); });
    return true;  // the next ones too: the pin has to see every script
}
void Draw(const pengvin::Surface* s) {
    core::Guard("overlay", [&] { overlay::Draw(s); });
}
bool Key(uint8_t vk, bool down, uint16_t repeats, uint8_t mods) {
    return core::Guard("key", [&] { return overlay::OnKey(vk, down, repeats, mods); });
}
bool Mouse(uint8_t buttons, int32_t dx, int32_t dy, int32_t wheel) {
    return core::Guard("mouse", [&] { return overlay::OnMouse(buttons, dx, dy, wheel); });
}
uint32_t Pad(uint32_t slot, bool connected, pengvin::Pad* pad) {
    return core::Guard("controller", [&] { return overlay::OnPad(slot, connected, pad); });
}

const host::Core kCore = {host::kVersion,
#if SKYLINE_DEV
                          SKYLINE_VERSION ", built " __DATE__ " " __TIME__,
#else
                          SKYLINE_VERSION,  // no time: the same source gives the same file
#endif
                          Start,
                          Stop,
                          Tick,
                          Draw,
                          Key,
                          Mouse,
                          Pad,
                          Script,
                          overlay::Canvases};

}  // namespace

extern "C" __attribute__((visibility("default"))) const host::Core* SkylineCore() { return &kCore; }
