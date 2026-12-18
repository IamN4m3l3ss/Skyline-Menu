// skyline.so: the menu as a PengVIn mod. This file is what the loader (src/loader) is on Windows: it hands the core its
// SkyHostApi, with hooks, log and input coming from PengVIn. Release build: the core is linked in. Dev build
// (SKYLINE_PV_DEV): the core is skyline.core.so beside this file, run from a copy and loaded again whenever the file
// changes; hooks, the script callback, drawing and input stay registered here and are forwarded to it.
#include "pengvin/host.h"

#include "pengvin/pengvin.h"
#include "skyline_abi.h"
#include "version.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#if SKYLINE_PV_DEV
#include <dlfcn.h>
#include <link.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fstream>
#include <thread>
#else
extern "C" const SkyCoreApi* SkylineCoreGetApi(uint32_t);
#endif

// compat.cpp: ReadProcessMemory / WriteProcessMemory go through these once the host is known.
extern bool (*g_pvRead)(uintptr_t, uint8_t*, size_t);
extern bool (*g_pvWrite)(uintptr_t, const uint8_t*, size_t);

namespace {

const pengvin::Host* g_pv = nullptr;
std::wstring g_home;
const auto g_start = std::chrono::steady_clock::now();

double Now();

// The last lines, for MCP log_tail (kept here, so they outlive a core reload).
struct Entry {
    uint64_t seq;
    double time;
    int level;
    std::string text;
};
std::mutex g_logMutex;
std::deque<Entry> g_log;
uint64_t g_seq = 0;

void Log(int level, const char* text) {
    static const uint8_t kLevels[] = {3, 2, 1, 0};
    g_pv->log(g_pv->ctx, kLevels[level & 3], {text, strlen(text)});
    std::lock_guard lock(g_logMutex);
    g_log.push_back({++g_seq, Now(), level, text});
    if (g_log.size() > 4000)
        g_log.pop_front();
}

uint64_t LogRead(uint64_t afterSeq, SkyLogReadFn cb, void* user) {
    std::lock_guard lock(g_logMutex);
    for (const Entry& e : g_log)
        if (e.seq > afterSeq)
            cb(user, e.seq, e.time, e.level, e.text.c_str());
    return g_seq;
}
void HLog(int level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void HLog(int level, const char* fmt, ...) {
    char b[1024];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    Log(level, b);
}
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count(); }

std::wstring Wide(pengvin::Text t) {  // UTF-8 -> UTF-32
    std::wstring w;
    for (size_t i = 0; i < t.len;) {
        const uint8_t c = uint8_t(t.data[i]);
        const int n = c < 0x80 ? 1 : c >> 5 == 6 ? 2 : c >> 4 == 14 ? 3 : 4;
        uint32_t v = n == 1 ? c : c & (0x3F >> (n - 1));
        for (int k = 1; k < n && i + k < t.len; ++k)
            v = v << 6 | (uint8_t(t.data[i + k]) & 0x3F);
        w += wchar_t(v);
        i += n;
    }
    return w;
}

// ------------------------------------------------------------------ hooks
struct Slot {
    uintptr_t target = 0;
    uintptr_t original = 0;  // written by PengVIn before its jump is in place
    std::atomic<SkyPreCallFn> fn{nullptr};
    std::atomic<void*> user{nullptr};
    std::atomic<int> inside{0};
};
Slot g_slots[16];  // 0: the script interpreter, which PengVIn hooks itself
int g_slotCount = 1;
std::mutex g_hookMutex;

void Run(Slot* s, const SkyPreCallRegs* regs) {
    s->inside.fetch_add(1, std::memory_order_acquire);
    if (SkyPreCallFn fn = s->fn.load(std::memory_order_acquire))
        fn(s->user.load(std::memory_order_acquire), regs);
    s->inside.fetch_sub(1, std::memory_order_release);
}

bool OnScript(uintptr_t, uintptr_t thread, uint32_t) {
    SkyPreCallRegs regs{};
    regs.rcx = thread;
    Run(&g_slots[0], &regs);
    return true;  // script.cpp picks the script it works in: it has to see all of them
}

// Entered by the game's caller with its registers (Win64): keep all of them over Run (System V), then the original.
uintptr_t MakeStub(Slot* s) {
    std::vector<uint8_t> c;
    auto put = [&](std::initializer_list<int> b) { c.insert(c.end(), b.begin(), b.end()); };
    auto imm = [&](const void* p) {
        const uint64_t v = reinterpret_cast<uint64_t>(p);
        for (int i = 0; i < 8; ++i)
            c.push_back(uint8_t(v >> (8 * i)));
    };
    put({0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, 0x50});  // push rcx rdx r8 r9 r10 r11 rax = SkyPreCallRegs
    put({0x57, 0x56, 0x55});                                                  // push rdi rsi rbp
    put({0x48, 0x89, 0xE5});                                                  // mov rbp, rsp
    put({0x48, 0x81, 0xEC, 0x00, 0x01, 0, 0});                                // sub rsp, 0x100
    put({0x48, 0x83, 0xE4, 0xF0});                                            // and rsp, -16
    auto xmm = [&](int op) {                                                  // movaps [rsp + 16 n], xmm n (0x29) / back (0x28)
        for (int n = 0; n < 16; ++n) {
            if (n >= 8)
                c.push_back(0x44);
            put({0x0F, op, 0x84 | (n & 7) << 3, 0x24, (16 * n) & 0xFF, 0, 0, 0});
        }
    };
    xmm(0x29);
    put({0x48, 0xBF}), imm(s);                                // mov rdi, slot
    put({0x48, 0x8D, 0x75, 24});                              // lea rsi, [rbp + 24]
    put({0x48, 0xB8}), imm(reinterpret_cast<void*>(&Run));    // mov rax, Run
    put({0xFF, 0xD0});                                        // call rax
    xmm(0x28);
    put({0x48, 0x89, 0xEC, 0x5D, 0x5E, 0x5F});                                            // mov rsp, rbp; pop rbp rsi rdi
    put({0x58, 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});              // pop rax r11 r10 r9 r8 rdx rcx
    put({0x50, 0x50, 0x48, 0xA1}), imm(&s->original);                                     // push rax twice; mov rax, [original]
    put({0x48, 0x89, 0x44, 0x24, 0x08, 0x58, 0xC3});                                      // mov [rsp + 8], rax; pop rax; ret
    return g_pv->hooks.code(c.data(), c.size());
}

int32_t HookPreCall(uintptr_t target, const uint8_t* expected, uint32_t len, const char* name, char* err, uint32_t errLen) {
    std::lock_guard lock(g_hookMutex);
    if (!strcmp(name, "script interpreter")) {  // script.cpp's name for it (the dev loader has no address list)
        static const uint64_t id = g_pv->memoryExt.observeScripts(g_pv->memoryExt.ctx, OnScript, 0);
        g_slots[0].target = target;
        return id ? 0 : (snprintf(err, errLen, "the host refused the script callback"), -1);
    }
    for (int i = 1; i < g_slotCount; ++i)
        if (g_slots[i].target == target)
            return i;
    std::vector<uint8_t> live(len);
    if (!ReadProcessMemory(nullptr, reinterpret_cast<void*>(target), live.data(), len, nullptr) || memcmp(live.data(), expected, len) != 0)
        return snprintf(err, errLen, "the code there isn't the expected one"), -1;
    if (g_slotCount == int(std::size(g_slots)))
        return snprintf(err, errLen, "no slot left"), -1;
    Slot& s = g_slots[g_slotCount];
    const uintptr_t stub = MakeStub(&s);
    if (!stub || !g_pv->hooks.detour(g_pv->hooks.ctx, target, nullptr, 0, stub, &s.original))
        return snprintf(err, errLen, "the host refused the hook"), -1;
    s.target = target;
    HLog(0, "hook: %s", name);
    return g_slotCount++;
}

bool HookSetHandler(int32_t slot, SkyPreCallFn fn, void* user) {
    if (slot < 0 || slot >= int(std::size(g_slots)))
        return false;
    Slot& s = g_slots[slot];
    s.fn.store(nullptr, std::memory_order_release);
    for (int i = 0; s.inside.load(std::memory_order_acquire) && i < 5000; ++i)
        Sleep(1);
    if (s.inside.load())
        return false;
    s.user.store(user);
    s.fn.store(fn, std::memory_order_release);
    return true;
}

#if SKYLINE_PV_DEV
// Clears every handler inside [lo, hi) and waits for the threads in it. False: one is still inside (keep the core mapped).
bool ReleaseRange(uintptr_t lo, uintptr_t hi) {
    bool ok = true;
    for (Slot& s : g_slots) {
        const uintptr_t fn = reinterpret_cast<uintptr_t>(s.fn.load());
        if (fn >= lo && fn < hi && !HookSetHandler(int32_t(&s - g_slots), nullptr, nullptr))
            ok = false;
    }
    return ok;
}
#endif

// ------------------------------------------------------------------ the rest of the table
std::atomic<uint64_t> g_presents{0};
void GetGfxInfo(SkyGfxInfo* out) {
    *out = {};
    out->structSize = sizeof *out;
    out->presents = g_presents.load(std::memory_order_relaxed);
}

SkyHostApi g_host{};

// ------------------------------------------------------------------ the core
struct Core {
    void* mod = nullptr;  // dev build: the dlopen handle
    const SkyCoreApi* api = nullptr;
    void (*attach)(const pengvin::Host*) = nullptr;
    const SkyPvOverlay* overlay = nullptr;
    std::string path, file;
};
Core g_core;

// The overlay and input callbacks run on PengVIn's threads: they go to the core through this, counted like hooks.
std::atomic<const SkyPvOverlay*> g_overlay{nullptr};
std::atomic<int> g_overlayInside{0};
struct Inside {
    const SkyPvOverlay* o;
    Inside() : o((g_overlayInside.fetch_add(1, std::memory_order_acquire), g_overlay.load(std::memory_order_acquire))) {}
    ~Inside() { g_overlayInside.fetch_sub(1, std::memory_order_release); }
};
#if SKYLINE_PV_DEV
bool ReleaseOverlay() {
    g_overlay.store(nullptr, std::memory_order_release);
    for (int i = 0; g_overlayInside.load(std::memory_order_acquire) && i < 5000; ++i)
        Sleep(1);
    return !g_overlayInside.load();
}
#endif

// Canvases of unloaded cores (their fonts): freed at the next frame, the only place PengVIn takes it.
std::mutex g_orphanMutex;
std::vector<uint32_t> g_orphans;

void OnOverlay(uintptr_t, const pengvin::Surface* s) {
    g_presents.fetch_add(1, std::memory_order_relaxed);
    if (s->size > offsetof(pengvin::Surface, canvasDestroy)) {
        std::lock_guard lock(g_orphanMutex);
        for (uint32_t id : g_orphans)
            s->canvasDestroy(s->ctx, id);
        g_orphans.clear();
    }
    Inside in;
    if (in.o && s->size > offsetof(pengvin::Surface, drawMesh))
        in.o->draw(*s);
}
bool OnKey(uintptr_t u, uint8_t vk, bool down, uint16_t repeats, uint8_t mods) {
    Inside in;
    return in.o && in.o->key(u, vk, down, repeats, mods);
}
bool OnMouse(uintptr_t u, uint8_t buttons, int32_t dx, int32_t dy, int32_t wheel) {
    Inside in;
    return in.o && in.o->mouse(u, buttons, dx, dy, wheel);
}
uint32_t OnPad(uintptr_t u, uint32_t slot, bool connected, pengvin::Pad* pad) {
    Inside in;
    return in.o ? in.o->pad(u, slot, connected, pad) : 0;
}

#if SKYLINE_PV_DEV
// The game's file, for the research tools' compare with the shipped code: the file mapped at the title, else the .exe in
// PengVIn's game folder (~/.config/PengVIn/config.toml "game") with the running title's PE timestamp.
std::wstring TitleFile() {
    std::ifstream maps("/proc/self/maps");
    for (std::string line; std::getline(maps, line);) {
        unsigned long long lo = 0, hi = 0;
        int name = 0;
        if (sscanf(line.c_str(), "%llx-%llx %*s %*x %*s %*u %n", &lo, &hi, &name) >= 2 && name > 0 && size_t(name) < line.size() &&
            lo <= g_pv->titleBase && g_pv->titleBase < hi && line[name] == '/')
            return Wide({line.c_str() + name, line.size() - name});
    }
    const char* home = getenv("XDG_CONFIG_HOME");
    std::string cfg = home && *home ? std::string(home) : std::string(getenv("HOME") ? getenv("HOME") : "") + "/.config";
    std::ifstream f(cfg + "/PengVIn/config.toml");
    std::string game;
    for (std::string line; std::getline(f, line);)
        if (line.rfind("game", 0) == 0 && line.find('=') != std::string::npos && line.find('"') != std::string::npos) {
            game = line.substr(line.find('"') + 1);
            game = game.substr(0, game.find('"'));
            break;
        }
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(game, ec)) {
        if (e.path().extension() != ".exe")
            continue;
        std::ifstream exe(e.path(), std::ios::binary);
        uint8_t h[0x400] = {};
        exe.read(reinterpret_cast<char*>(h), sizeof h);
        uint32_t pe = 0, stamp = 0;
        memcpy(&pe, h + 0x3C, 4);
        if (pe + 12 <= sizeof h && (memcpy(&stamp, h + pe + 8, 4), stamp == g_pv->titleTime))
            return e.path().wstring();
    }
    return L"";
}
std::wstring g_titleFile;

std::string g_corePath, g_shadowDir;
std::vector<Core> g_zombies;  // cores that may still run: never unmapped (CLAUDE.md rule 4)
std::string g_state;          // what the last core handed over at shutdown
std::mutex g_reloadMutex;
std::atomic<bool> g_reloadRequested{false}, g_quit{false};
std::thread g_watcher;
int g_shadows = 0;
uint32_t g_reloads = 0;
std::string g_coreFile;

bool Load(Core& out, std::string& err) {
    std::error_code ec;
    const std::string shadow = g_shadowDir + "core-" + std::to_string(++g_shadows) + ".so";
    if (!std::filesystem::copy_file(g_corePath, shadow, std::filesystem::copy_options::overwrite_existing, ec))
        return err = "copying skyline.core.so failed: " + ec.message(), false;
    void* m = dlopen(shadow.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!m) {
        err = std::string("dlopen: ") + dlerror();
        std::filesystem::remove(shadow, ec);
        return false;
    }
    auto get = reinterpret_cast<SkyCoreGetApiFn>(dlsym(m, "SkylineCoreGetApi"));
    auto attach = reinterpret_cast<void (*)(const pengvin::Host*)>(dlsym(m, "SkylinePengvinAttach"));
    auto overlay = reinterpret_cast<const SkyPvOverlay* (*)()>(dlsym(m, "SkylinePengvinOverlay"));
    const SkyCoreApi* api = get ? get(SKYLINE_ABI_VERSION) : nullptr;
    if (!api || !attach || !overlay || api->abiVersion != SKYLINE_ABI_VERSION || api->structSize != sizeof(SkyCoreApi)) {
        err = !get || !attach || !overlay ? "not a Skyline core for PengVIn" : "ABI mismatch: deploy skyline.so too and restart the game";
        dlclose(m);
        std::filesystem::remove(shadow, ec);
        return false;
    }
    out = {m, api, attach, overlay(), shadow, shadow.substr(shadow.find_last_of('/') + 1)};
    return true;
}

// [lo, hi) of the loaded file's segments.
bool Range(const Core& c, uintptr_t& lo, uintptr_t& hi) {
    struct Find {
        const std::string* path;
        uintptr_t lo = ~uintptr_t(0), hi = 0;
    } f{&c.path};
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

void Unload(Core& c) {
    {
        uint32_t ids[16];
        const size_t n = c.overlay->canvases(ids, std::size(ids));
        std::lock_guard lock(g_orphanMutex);
        g_orphans.insert(g_orphans.end(), ids, ids + n);
    }
    uintptr_t lo = 0, hi = 0;
    const bool released = ReleaseOverlay() && Range(c, lo, hi) && ReleaseRange(lo, hi);
    if (!released) {
        HLog(3, "%s: a thread is still inside it; leaving it loaded (zombie)", c.file.c_str());
        g_zombies.push_back(c);
    } else {
        dlclose(c.mod);
        std::error_code ec;
        std::filesystem::remove(c.path, ec);
    }
    c = Core{};
}

void* BlobAlloc(size_t n) { return malloc(n); }

void Stop(Core& c) {
    SkyStateBlob blob{nullptr, 0, BlobAlloc};
    c.api->Shutdown(&blob);
    if (blob.data) {
        g_state.assign(blob.data, blob.size);
        free(blob.data);
    }
}

// Load the new core first: one that doesn't load leaves the running one alone.
void ReloadLocked(const char* reason) {
    const double t0 = Now();
    const bool first = !g_core.api && !g_reloads && g_shadows == 0;
    HLog(1, "%s core (%s)", first ? "loading" : "reloading", reason);
    Core next;
    std::string err;
    if (!Load(next, err)) {
        HLog(3, "core %s failed: %s%s", first ? "load" : "reload", err.c_str(), g_core.api ? "; keeping the running core" : "");
        return;
    }
    if (g_core.api) {
        const std::string old = g_core.file;
        Stop(g_core);
        Unload(g_core);
        HLog(1, "old core %s shut down", old.c_str());
    }
    g_core = next;
    g_coreFile = g_core.file;
    g_host.coreFile = g_coreFile.c_str();
    g_host.reloadCount = first ? 0 : g_reloads + 1;
    g_core.attach(g_pv);
    g_overlay.store(g_core.overlay, std::memory_order_release);
    HLog(1, "starting core %s: Skyline %s, built %s", g_core.file.c_str(), g_core.api->version, g_core.api->buildTime);
    if (!g_core.api->Init(&g_host, g_state.empty() ? nullptr : g_state.data(), g_state.size())) {
        HLog(3, "core %s failed to start; unloading it", g_core.file.c_str());
        Stop(g_core);
        Unload(g_core);
        return;
    }
    if (!first)
        g_reloads++;
    HLog(1, "core %s running (%.0f ms)", g_core.file.c_str(), (Now() - t0) * 1000.0);
}

void RequestReload(const char*) { g_reloadRequested = true; }

int64_t Stamp(const std::string& path, int64_t& size) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0)
        return size = -1, 0;
    size = st.st_size;
    return int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
}

// Reloads when skyline.core.so changes (once its size and time have held still for half a second) or on request.
void Watch() {
    int64_t size = 0, seen = Stamp(g_corePath, size), seenSize = size, pending = 0;
    while (!g_quit.load()) {
        Sleep(250);
        const int64_t now = Stamp(g_corePath, size);
        const bool requested = g_reloadRequested.exchange(false);
        bool go = requested;
        if (size > 0 && (now != seen || size != seenSize)) {
            if (pending == now) {
                go = true;
                seen = now, seenSize = size;
            }
            pending = now;
        }
        if (go && !g_quit.load()) {
            std::lock_guard lock(g_reloadMutex);
            ReloadLocked(requested ? "requested" : "skyline.core.so changed");
        }
    }
}

void StartCore() {
    g_corePath = std::filesystem::path(std::string(g_pv->modDir.data, g_pv->modDir.len)) / "skyline.core.so";
    g_shadowDir = std::string(g_pv->dataDir.data, g_pv->dataDir.len) + "/.shadow/";
    std::error_code ec;
    std::filesystem::remove_all(g_shadowDir, ec);  // copies of earlier sessions
    std::filesystem::create_directories(g_shadowDir, ec);
    {
        std::lock_guard lock(g_reloadMutex);
        ReloadLocked("startup");
    }
    g_watcher = std::thread(Watch);
}

void OnShutdown(uintptr_t) {
    g_quit = true;
    if (g_watcher.joinable())
        g_watcher.join();
    std::lock_guard lock(g_reloadMutex);
    if (g_core.api)
        Stop(g_core);
    ReleaseOverlay();
}
#else
void RequestReload(const char*) {}

bool StartCore() {
    g_core.api = SkylineCoreGetApi(SKYLINE_ABI_VERSION);
    g_core.attach = SkylinePengvinAttach;
    g_core.overlay = SkylinePengvinOverlay();
    g_core.attach(g_pv);
    g_overlay.store(g_core.overlay);
    return g_core.api->Init(&g_host, nullptr, 0);
}

void OnShutdown(uintptr_t) { g_core.api->Shutdown(nullptr); }
#endif

}  // namespace

extern "C" __attribute__((visibility("default"))) bool pengvin_mod_entry(const pengvin::Host* host, pengvin::Callbacks* cb) {
    if (host->abi != 1 || host->size < sizeof(pengvin::Host))
        return false;
    g_pv = host;
    g_pvRead = host->memory.read;
    g_pvWrite = host->memory.write;
    g_home = Wide(host->dataDir) + L"/";
    std::error_code ec;
    for (const char* dir : {"settings", "music"})
        std::filesystem::create_directories(std::filesystem::path(std::string(host->dataDir.data, host->dataDir.len)) / dir, ec);

    g_host.abiVersion = SKYLINE_ABI_VERSION;
    g_host.structSize = sizeof g_host;
    g_host.home = g_home.c_str();
    g_host.loaderVersion = SKYLINE_VERSION;
    g_host.loaderBuild = __DATE__;
    g_host.coreFile = "skyline.so";
    g_host.titleBase = host->titleBase;
    g_host.titleSize = host->titleSize;
#if SKYLINE_PV_DEV
    g_titleFile = TitleFile();
    g_host.titlePath = g_titleFile.c_str();
#else
    g_host.titlePath = L"";
#endif
    g_host.Log = Log;
    g_host.Now = Now;
    g_host.LogRead = LogRead;
    g_host.RequestReload = RequestReload;
    g_host.HookPreCall = HookPreCall;
    g_host.HookSetHandler = HookSetHandler;
    g_host.GetGfxInfo = GetGfxInfo;
    g_host.hookInside = 1;
    HLog(1, "Skyline " SKYLINE_VERSION "%s", SKYLINE_PV_DEV ? " (dev: skyline.core.so reloads when it changes)" : "");

    cb->size = sizeof *cb;
    cb->overlay = OnOverlay;
    cb->key = OnKey;
    cb->mouse = OnMouse;
    cb->gamepad = OnPad;
    cb->shutdown = OnShutdown;
#if SKYLINE_PV_DEV
    StartCore();
    return true;  // without a core yet it waits for one
#else
    return StartCore();
#endif
}
