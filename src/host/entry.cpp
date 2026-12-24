// What PengVIn loads: pengvin_mod_entry. Keeps what outlives a core (loader.h) and forwards PengVIn's callbacks to the
// core. Dev builds (SKYLINE_DEV): the core is skyline.core.so beside skyline.so, run from a copy in
// <data>/.shadow/ and loaded again whenever the file changes (new core first; a core a thread is still inside of is
// left mapped, never unloaded).
#include "host/hooks.h"
#include "host/loader.h"
#include "version.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if SKYLINE_DEV
#include <dlfcn.h>
#include <link.h>
#include <sys/stat.h>

#include <filesystem>
#endif

namespace host {
namespace {

const pengvin::Host* g_pv = nullptr;
const auto g_start = std::chrono::steady_clock::now();

// Nothing may be thrown into PengVIn. The core catches its own (core::Guard).
void LogF(int level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
template <class F> bool Guard(const char* where, F&& f) noexcept {
    try {
        f();
        return true;
    } catch (const std::exception& e) {
        LogF(3, "%s: exception: %s", where, e.what());
    } catch (...) {
        LogF(3, "%s: exception", where);
    }
    return false;
}

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count(); }

// ------------------------------------------------------------------ log: PengVIn's file + the last lines for the dev tools
struct Line {
    uint64_t seq;
    double time;
    int level;
    std::string text;
};
std::mutex g_logMutex;
std::deque<Line> g_lines;
uint64_t g_seq = 0;

void Log(int level, const char* text) {
    static const uint8_t kLevels[] = {3, 2, 1, 0};  // ours: 0 debug .. 3 error; PengVIn's: 0 error .. 3 debug
    g_pv->log(g_pv->ctx, kLevels[level & 3], {text, strlen(text)});
    std::lock_guard lock(g_logMutex);
    g_lines.push_back({++g_seq, Now(), level, text});
    if (g_lines.size() > 4000)
        g_lines.pop_front();
}
void LogF(int level, const char* fmt, ...) {
    char b[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    Log(level, b);
}
uint64_t LogRead(uint64_t after, LogReadFn fn, void* user) {
    std::lock_guard lock(g_logMutex);
    for (const Line& l : g_lines)
        if (l.seq > after)
            fn(user, l.seq, l.time, l.level, l.text.c_str());
    return g_seq;
}

// ------------------------------------------------------------------ hooks
Slot g_slots[32];
int g_slotCount = 0;
std::mutex g_hookMutex;

int32_t Hook(uintptr_t target, const uint8_t* expected, size_t n, const char* name, char* err, size_t errLen) {
    std::lock_guard lock(g_hookMutex);
    for (int i = 0; i < g_slotCount; ++i)
        if (g_slots[i].target == target)
            return i;
    if (!target || !expected || n < 5)
        return snprintf(err, errLen, "no address or bytes to check"), -1;
    if (g_slotCount == int(std::size(g_slots)))
        return snprintf(err, errLen, "no hook slot left"), -1;
    Slot& s = g_slots[g_slotCount];
    uint8_t thunk[kThunkSize];
    ThunkBytes(&s, thunk);
    const uintptr_t code = g_pv->hooks.nearCode(thunk, sizeof thunk);
    if (!code)
        return snprintf(err, errLen, "the host gave no memory for the hook"), -1;
    uint8_t now[64];
    if (n > sizeof now)
        return snprintf(err, errLen, "signature too long"), -1;
    if (pengvin::Has16(g_pv)) {
        // Mod interface 1.6: a link in the function's detour chain, beside other mods' hooks (VISE's, radio mods'). The
        // signature is compared with the title's own bytes from its file: another mod's jump may sit there already. PengVIn
        // isn't given it: it would move exactly those bytes, and refuses when they end inside an instruction or hold a call.
        if (!g_pv->detoursMore.originalBytes(g_pv->detoursMore.ctx, target, now, n))
            return snprintf(err, errLen, "can't read the title's own code there"), -1;
        if (memcmp(now, expected, n) != 0)
            return snprintf(err, errLen, "the title's code there isn't the expected one (another game version?)"), -1;
        pengvin::DetourDesc d{};
        d.target = target, d.detour = code, d.original = &s.original;
        s.handle = 0;
        const uint32_t r = g_pv->detours.install(g_pv->detours.ctx, &d, &s.handle);
        if (r != pengvin::kHookOk || !s.original)
            return snprintf(err, errLen, "the host refused the hook (code %u: %s)", r,
                            r == pengvin::kHookTaken ? "a mod holds this function alone" : r == pengvin::kHookBytesDiffer ? "bytes differ" : r == 3 ? "its first instructions can't be moved" : "see PengVIn's log"),
                   -1;
    } else {
        // Older hosts: one detour per function. PengVIn moves the expected bytes into its trampoline (whole instructions, at most
        // 32), so it gets none and takes the shortest whole-instruction head of 5+ bytes itself; we compare the signature.
        if (!g_pv->memory.read(target, now, n))
            return snprintf(err, errLen, "can't read the code there"), -1;
        if (memcmp(now, expected, n) != 0)
            return snprintf(err, errLen, "the code there isn't the expected one (hooked by another mod?)"), -1;
        if (!g_pv->hooks.detour(g_pv->hooks.ctx, target, nullptr, 0, code, &s.original) || !s.original)
            return snprintf(err, errLen, "the host refused the hook (another mod hooks it, or its first instructions can't be moved)"), -1;
        if (!g_pv->memory.read(target, now, 1) || (now[0] != 0xE9 && now[0] != 0xFF))
            LogF(2, "hook: %s: no jump at the function after the host said yes (byte %02X)", name, now[0]);
    }
    s.target = target;
    s.name = name;
    LogF(1, "hook: %s at title+0x%llx%s", name, (unsigned long long)(target - g_pv->titleBase), pengvin::Has16(g_pv) ? " (detour chain)" : "");
    return g_slotCount++;
}
// The title is closing: takes our jumps out again. After the core stopped and nobody is in it.
void RemoveHooks() {
    std::lock_guard lock(g_hookMutex);
    int out = 0;
    for (int i = 0; i < g_slotCount; ++i) {
        Slot& s = g_slots[i];
        const bool idle = SetHandler(s, nullptr, nullptr);  // else a thread is in our handler, and comes back through the jump
        if (idle && (s.handle ? g_pv->detours.remove(g_pv->detours.ctx, s.handle) == pengvin::kHookOk
                              : !pengvin::Has16(g_pv) && g_pv->hooks.undetour(g_pv->hooks.ctx, s.target)))
            ++out;
        else
            LogF(2, "hook: %s stays", s.name);
    }
    LogF(1, "hook: %d of %d taken out", out, g_slotCount);
}
bool SetHandlerAt(int32_t slot, HookFn fn, void* user) {
    return slot >= 0 && slot < g_slotCount && SetHandler(g_slots[slot], fn, user);
}
bool Hooked(uintptr_t target) {
    std::lock_guard lock(g_hookMutex);
    for (int i = 0; i < g_slotCount; ++i)
        if (g_slots[i].target == target)
            return true;
    return false;
}

// ------------------------------------------------------------------ the core and PengVIn's callbacks
Loader g_loader{};
std::atomic<const Core*> g_core{nullptr};
std::atomic<int> g_inside{0};  // threads in a core callback; seq_cst here and in Quiesce, as in SetHandler (hooks.cpp)
struct Inside {
    const Core* c;
    Inside() : c((g_inside.fetch_add(1), g_core.load())) {}
    ~Inside() { g_inside.fetch_sub(1, std::memory_order_release); }
};
// No core callback is running or will start. False: a thread is still in one after 5 s.
bool Quiesce() {
    g_core.store(nullptr);
    for (int i = 0; g_inside.load(); ++i) {  // seen at 0 once is enough: who comes in later finds no core
        if (i == 5000)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

// Overlay pictures of cores that are gone (their fonts): freed in the next overlay callback, the only place PengVIn takes it.
std::mutex g_orphanMutex;
std::vector<uint32_t> g_orphans;

void OnTick(uintptr_t, uint32_t frame, double dt, bool ready) {
    Inside in;
    if (in.c)
        in.c->tick(frame, dt, ready);
}
void OnOverlay(uintptr_t, const pengvin::Surface* s) {
    {
        std::lock_guard lock(g_orphanMutex);
        for (uint32_t id : g_orphans)
            s->canvasDestroy(s->ctx, id);
        g_orphans.clear();
    }
    Inside in;
    if (in.c)
        in.c->overlay(s);
}
bool OnKey(uintptr_t, uint8_t vk, bool down, uint16_t repeats, uint8_t mods) {
    Inside in;
    return in.c && in.c->key(vk, down, repeats, mods);
}
bool OnMouse(uintptr_t, uint8_t buttons, int32_t dx, int32_t dy, int32_t wheel) {
    Inside in;
    return in.c && in.c->mouse(buttons, dx, dy, wheel);
}
uint32_t OnPad(uintptr_t, uint32_t slot, bool connected, pengvin::Pad* pad) {
    Inside in;
    return in.c ? in.c->pad(slot, connected, pad) : 0;
}
bool OnScript(uintptr_t, uintptr_t thread, uint32_t frame) {
    Inside in;
    return in.c && in.c->script(thread, frame);
}

std::string g_state;  // what the last core handed over at stop

void Stop(const Core* c) {
    char* state = nullptr;
    size_t n = 0;
    c->stop(&state, &n);
    if (state) {
        g_state.assign(state, n);
        free(state);
    } else {
        g_state.clear();
    }
}

bool Start(const Core* c) {
    if (c->version != kVersion) {
        LogF(3, "core interface %u, loader %u: restart the game with the new skyline.so", c->version, kVersion);
        return false;
    }
    if (!c->start(&g_loader, g_state.empty() ? nullptr : g_state.data(), g_state.size()))
        return false;
    g_core.store(c, std::memory_order_release);
    return true;
}

#if SKYLINE_DEV
// ------------------------------------------------------------------ dev: hot reload
struct Loaded {
    void* lib = nullptr;
    const Core* core = nullptr;
    std::string path, file;
};
Loaded g_running;
std::vector<Loaded> g_zombies;  // a thread was still inside: never unmapped (it may still run)
std::mutex g_reloadMutex;
std::atomic<bool> g_reloadWanted{false}, g_quit{false};
std::thread g_watcher;
std::string g_corePath, g_shadowDir;
int g_shadows = 0;

bool Load(Loaded& out, std::string& err) {
    std::error_code ec;
    const std::string shadow = g_shadowDir + "core-" + std::to_string(++g_shadows) + ".so";
    if (!std::filesystem::copy_file(g_corePath, shadow, std::filesystem::copy_options::overwrite_existing, ec))
        return err = "copying skyline.core.so: " + ec.message(), false;
    void* lib = dlopen(shadow.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        err = std::string("dlopen: ") + dlerror();
        std::filesystem::remove(shadow, ec);
        return false;
    }
    auto get = reinterpret_cast<const Core* (*)()>(dlsym(lib, "SkylineCore"));
    if (!get || !get()) {
        err = "not a Skyline core";
        dlclose(lib);
        std::filesystem::remove(shadow, ec);
        return false;
    }
    out = {lib, get(), shadow, shadow.substr(shadow.find_last_of('/') + 1)};
    return true;
}

// [lo, hi) of a loaded library's segments.
bool Range(const Loaded& l, uintptr_t& lo, uintptr_t& hi) {
    struct Find {
        const std::string* path;
        uintptr_t lo = ~uintptr_t(0), hi = 0;
    } f{&l.path};
    dl_iterate_phdr(
        [](dl_phdr_info* info, size_t, void* user) {
            auto* f = static_cast<Find*>(user);
            if (!info->dlpi_name || *f->path != info->dlpi_name)
                return 0;
            for (int i = 0; i < info->dlpi_phnum; ++i)
                if (info->dlpi_phdr[i].p_type == PT_LOAD) {
                    const uintptr_t a = info->dlpi_addr + info->dlpi_phdr[i].p_vaddr;
                    f->lo = std::min(f->lo, a), f->hi = std::max(f->hi, a + info->dlpi_phdr[i].p_memsz);
                }
            return 1;
        },
        &f);
    lo = f.lo, hi = f.hi;
    return hi > lo;
}

// After Stop: no more callbacks, takes the core's hook handlers away and unmaps it, or keeps it mapped when a thread may still be in it.
void Unload(Loaded& l) {
    uint32_t ids[64];
    const size_t n = l.core->canvases(ids, std::size(ids));
    {
        std::lock_guard lock(g_orphanMutex);
        g_orphans.insert(g_orphans.end(), ids, ids + n);
    }
    uintptr_t lo = 0, hi = 0;
    bool ok = Quiesce() && Range(l, lo, hi);
    for (int i = 0; ok && i < g_slotCount; ++i) {
        const uintptr_t fn = reinterpret_cast<uintptr_t>(g_slots[i].fn.load());
        if (fn >= lo && fn < hi && !SetHandler(g_slots[i], nullptr, nullptr))
            ok = false;
    }
    if (ok) {
        dlclose(l.lib);
        std::error_code ec;
        std::filesystem::remove(l.path, ec);
    } else {
        LogF(3, "%s: a thread is still inside it; it stays loaded", l.file.c_str());
        g_zombies.push_back(l);
    }
    l = {};
}

void ReloadLocked(const char* why) {
    const double t0 = Now();
    const bool first = !g_running.core && g_shadows == 0;
    LogF(1, "%s core (%s)", first ? "loading" : "reloading", why);
    Loaded next;
    std::string err;
    if (!Load(next, err)) {
        LogF(3, "core %s failed: %s%s", first ? "load" : "reload", err.c_str(), g_running.core ? "; the running core stays" : "");
        return;
    }
    if (g_running.core) {
        Stop(g_running.core);  // still ticked while it stops: its clean-up runs on the script thread
        Unload(g_running);
    }
    g_running = next;
    g_loader.coreFile = g_running.file.c_str();
    if (!Start(g_running.core)) {
        LogF(3, "core %s did not start", g_running.file.c_str());
        Stop(g_running.core);
        Unload(g_running);
        return;
    }
    if (!first)
        g_loader.reloads++;
    LogF(1, "core %s running (%s, %.0f ms)", g_running.file.c_str(), g_running.core->build, (Now() - t0) * 1000.0);
}

int64_t Stamp(const std::string& path, int64_t& size) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0)
        return size = -1, 0;
    size = st.st_size;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}

// Reloads once skyline.core.so has changed and then held still for a quarter second, or on request.
void Watch() {
    int64_t size = 0, seen = Stamp(g_corePath, size), seenSize = size, pending = 0;
    while (!g_quit.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        const int64_t now = Stamp(g_corePath, size);
        bool go = g_reloadWanted.exchange(false);
        const char* why = go ? "asked for" : "skyline.core.so changed";
        if (size > 0 && (now != seen || size != seenSize)) {
            if (pending == now)
                go = true, seen = now, seenSize = size;
            pending = now;
        }
        if (go && !g_quit.load()) {
            std::lock_guard lock(g_reloadMutex);
            Guard("reload", [&] { ReloadLocked(why); });
        }
    }
}

void RequestReload() { g_reloadWanted = true; }

bool StartCore() {
    g_corePath = std::string(g_pv->modDir.data, g_pv->modDir.len) + "/skyline.core.so";
    g_shadowDir = std::string(g_pv->dataDir.data, g_pv->dataDir.len) + "/.shadow/";
    std::error_code ec;
    std::filesystem::remove_all(g_shadowDir, ec);  // copies from earlier sessions
    std::filesystem::create_directories(g_shadowDir, ec);
    {
        std::lock_guard lock(g_reloadMutex);
        ReloadLocked("start");
    }
    g_watcher = std::thread(Watch);
    return true;  // without a core yet it waits for one
}

void OnShutdown(uintptr_t) {
    g_quit = true;
    if (g_watcher.joinable())
        g_watcher.join();
    std::lock_guard lock(g_reloadMutex);
    if (const Core* c = g_running.core) {
        Stop(c);
        if (Quiesce())
            RemoveHooks();
    }
}
#else
void RequestReload() {}

bool StartCore() {
    g_loader.coreFile = "skyline.so";
    return Start(SkylineCore());
}

void OnShutdown(uintptr_t) {
    if (const Core* c = g_core.load()) {
        Stop(c);
        if (Quiesce())
            RemoveHooks();
    }
}
#endif

}  // namespace
}  // namespace host

extern "C" __attribute__((visibility("default"))) bool pengvin_mod_entry(const pengvin::Host* pv, pengvin::Callbacks* cb) {
    using namespace host;
    if (!pv || !cb || pv->abi != 1 || pv->size < pengvin::kHostSize12 || cb->size < sizeof(pengvin::Callbacks))
        return false;
    g_pv = pv;
    g_loader = {kVersion, pv, 0, "", Log, Now, Hook, SetHandlerAt, Hooked, LogRead, RequestReload};
    LogF(1, "Skyline " SKYLINE_VERSION "%s", SKYLINE_DEV ? " (dev: skyline.core.so is loaded again when it changes)" : "");
    if (!pv->memoryExt.observeScripts(pv->memoryExt.ctx, OnScript, 0))
        LogF(2, "the host gave no script callback; spawning vehicles won't work");
    cb->user = 0;
    cb->tick = OnTick;
    cb->overlay = OnOverlay;
    cb->key = OnKey;
    cb->mouse = OnMouse;
    cb->gamepad = OnPad;
    cb->shutdown = OnShutdown;
    bool ok = false;
    return Guard("start", [&] { ok = StartCore(); }) && ok;
}
