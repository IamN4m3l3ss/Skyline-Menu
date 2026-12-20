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
#include <unistd.h>

namespace core {
namespace {
const host::Loader* g_loader = nullptr;
std::atomic<bool> g_stopping{false};
}  // namespace

const host::Loader& L() { return *g_loader; }
const pengvin::Host& Pv() { return *g_loader->pv; }
double Now() { return g_loader->now(); }
bool Stopping() { return g_stopping.load(std::memory_order_relaxed); }
uint32_t ThreadId() { return uint32_t(gettid()); }
uintptr_t TitleBase() { return g_loader->pv->titleBase; }
uint32_t TitleSize() { return g_loader->pv->titleSize; }

std::filesystem::path Home() { return std::filesystem::path(std::string(Pv().dataDir.data, Pv().dataDir.len)); }
std::filesystem::path Db(std::string_view name) {
    return std::filesystem::path(std::string(Pv().modDir.data, Pv().modDir.len)) / "db" / (std::string(name) + ".json");
}

void Log(int level, const char* fmt, ...) {
    char b[2048];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    g_loader->log(level, b);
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
    if (!g_loader->setHandler(slot, fn, user)) {
        why = std::string(name) + ": the old handler is still running";
        return -1;
    }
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
    natives::Init();
    addr::Init();
    features::Init();
    radio::Init();
    overlay::Init();
    apu::Start();  // Skyline Station's music goes into the game's radio stream through it
#if SKYLINE_DEV
    mcp::Start();
#endif
    return true;
}

void Stop(char** state, size_t* n) {
    core::g_stopping = true;
#if SKYLINE_DEV
    mcp::Stop();
#endif
    apu::Stop();  // before radio::Shutdown: the tap reads the radio's engine
    vk::Stop();
    overlay::Shutdown();
    camera::Shutdown();   // first person request back before its hook handler goes
    station::Shutdown();  // the text hook handler before anything it reads goes
    radio::Shutdown();
    features::Shutdown();  // undoes what is applied, on the script thread
    *state = nullptr, *n = 0;
    LOG_I("core stopped");
}

void Tick(uint32_t, double, bool) { script::Tick(core::Stopping()); }
bool Script(uintptr_t thread, uint32_t) { return script::OnScript(thread, core::Stopping()); }

const host::Core kCore = {host::kVersion,
                          SKYLINE_VERSION ", built " __DATE__ " " __TIME__,
                          Start,
                          Stop,
                          Tick,
                          overlay::Draw,
                          overlay::OnKey,
                          overlay::OnMouse,
                          overlay::OnPad,
                          Script,
                          overlay::Canvases};

}  // namespace

extern "C" __attribute__((visibility("default"))) const host::Core* SkylineCore() { return &kCore; }
