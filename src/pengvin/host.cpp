// skyline.so: the menu as a PengVIn mod. This file is what the loader (src/loader) is on Windows: it hands the core its
// SkyHostApi, with hooks, log and input coming from PengVIn.
#include "pengvin/host.h"

#include "core/core.h"
#include "game/addresses.h"
#include "pengvin/pengvin.h"
#include "menu/menu.h"
#include "version.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

extern "C" const SkyCoreApi* SkylineCoreGetApi(uint32_t);

namespace {

const pengvin::Host* g_pv = nullptr;
std::wstring g_home, g_db;
const auto g_start = std::chrono::steady_clock::now();

void Log(int level, const char* text) {
    static const uint8_t kLevels[] = {3, 2, 1, 0};
    g_pv->log(g_pv->ctx, kLevels[level & 3], {text, strlen(text)});
}
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - g_start).count(); }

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
    if (target == addr::script_interpreter.at) {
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
    LOG_D("hook: %s", name);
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

// ------------------------------------------------------------------ the rest of the table
std::atomic<uint64_t> g_presents{0};
void GetGfxInfo(SkyGfxInfo* out) {
    *out = {};
    out->structSize = sizeof *out;
    out->presents = g_presents.load(std::memory_order_relaxed);
}
uint64_t LogRead(uint64_t, SkyLogReadFn, void*) { return 0; }
void RequestReload(const char*) {}

SkyHostApi g_host{};

void OnOverlay(uintptr_t, const pengvin::Surface* s) {
    g_presents.fetch_add(1, std::memory_order_relaxed);
    if (s->size > offsetof(pengvin::Surface, drawMesh))
        overlay::Draw(*s);
}
void OnShutdown(uintptr_t) { SkylineCoreGetApi(SKYLINE_ABI_VERSION)->Shutdown(nullptr); }

std::wstring Wide(pengvin::Text t) { return core::Widen(std::string(t.data, t.len)); }

}  // namespace

namespace script {
uintptr_t HostTls() { return g_pv->memory.titleTls(); }
}  // namespace script

namespace core {
std::wstring DbDir() { return g_db; }
}  // namespace core

extern "C" __attribute__((visibility("default"))) bool pengvin_mod_entry(const pengvin::Host* host, pengvin::Callbacks* cb) {
    if (host->abi != 1 || host->size < sizeof(pengvin::Host))
        return false;
    g_pv = host;
    g_home = Wide(host->dataDir) + L"/";
    g_db = Wide(host->modDir) + L"/db/";
    std::error_code ec;
    for (const wchar_t* dir : {L"settings", L"music"})
        std::filesystem::create_directories(core::Path(g_home + dir), ec);

    g_host.abiVersion = SKYLINE_ABI_VERSION;
    g_host.structSize = sizeof g_host;
    g_host.home = g_home.c_str();
    g_host.loaderVersion = SKYLINE_VERSION;
    g_host.loaderBuild = __DATE__;
    g_host.coreFile = "skyline.so";
    g_host.titleBase = host->titleBase;
    g_host.titleSize = host->titleSize;
    g_host.titlePath = L"";
    g_host.Log = Log;
    g_host.Now = Now;
    g_host.LogRead = LogRead;
    g_host.RequestReload = RequestReload;
    g_host.HookPreCall = HookPreCall;
    g_host.HookSetHandler = HookSetHandler;
    g_host.GetGfxInfo = GetGfxInfo;
    g_host.hookInside = 1;
    LOG_I("Skyline " SKYLINE_VERSION);

    cb->size = sizeof *cb;
    cb->overlay = OnOverlay;
    cb->key = overlay::OnKey;
    cb->mouse = overlay::OnMouse;
    cb->gamepad = overlay::OnPad;
    cb->shutdown = OnShutdown;
    overlay::g_focused = host->input.focused;
    return SkylineCoreGetApi(SKYLINE_ABI_VERSION)->Init(&g_host, nullptr, 0);
}
