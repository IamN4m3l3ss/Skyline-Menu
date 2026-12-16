#pragma once
// The C ABI between the loader (skyline.dll: never unloaded, owns the log and the core's lifecycle) and the core
// (skyline.core.dll: probe + MCP server, reloadable while the game runs).
//
// Rules: only C types cross this boundary (each DLL has its own static CRT/libstdc++). Bump SKYLINE_ABI_VERSION on
// any change; the loader refuses a core with another version and keeps the running one.
#include <windows.h>

#include <cstddef>
#include <cstdint>

#define SKYLINE_ABI_VERSION 2u  // bump only for breaking changes; SkyHostApi grows at the end (SKY_HOST_HAS)
#define SKYLINE_CORE_EXPORT "SkylineCoreGetApi"

extern "C" {

typedef void (*SkyLogReadFn)(void* user, uint64_t seq, double time, int level, const char* text);

// Argument registers of a hooked call, as saved by the loader's pre-call stub (read-only for handlers).
struct SkyPreCallRegs {
    uint64_t rax, r11, r10, r9, r8, rdx, rcx;
};
// Runs on the thread that called the hooked function, before it runs. Must not throw; keep it short.
typedef void (*SkyPreCallFn)(void* user, const SkyPreCallRegs* regs);
// Replace hook handler: return true to skip the original and return *ret (rax) to the caller, false to run the
// original. Runs before the original, like SkyPreCallFn; no core code is on the stack once it returns.
typedef bool (*SkyReplaceFn)(void* user, const SkyPreCallRegs* regs, uint64_t* ret);

// Graphics: the host's swapchain Present (on its present thread, before the original runs). swapChain is the
// IDXGISwapChain* being presented, queue the ID3D12CommandQueue* it was created with (null if not D3D12).
typedef void (*SkyPresentFn)(void* user, void* swapChain, void* queue);
// Before the swapchain's buffers are made again (ResizeBuffers/ResizeBuffers1) or a new swapchain is created: wait for
// your GPU work and release every back-buffer reference (and, on a new swapchain, the old swapchain itself).
typedef void (*SkySwapChainResetFn)(void* user);

struct SkyGfxInfo {
    uint32_t structSize;
    uint32_t flags;  // 1 imports filtered, 2 factory hooked, 4 swapchain hooked, 8 Present seen
    void* swapChain;
    void* queue;
    HWND window;
    uint64_t presents;
};
// Input filter in the host's GetAsyncKeyState / XInputGetState imports: blocked keys read as up, blocked pad buttons
// as released. padFlags: 1 left stick at rest, 2 right stick at rest, 4 triggers released.
#define SKY_PAD_LEFT_STICK 1u
#define SKY_PAD_RIGHT_STICK 2u
#define SKY_PAD_TRIGGERS 4u

// Provided by the loader; lives as long as the process.
struct SkyHostApi {
    uint32_t abiVersion;  // SKYLINE_ABI_VERSION
    uint32_t structSize;  // sizeof(SkyHostApi)
    const wchar_t* home;  // Skyline home folder, trailing backslash (settings\, logs\, mods\, .shadow\)
    const char* loaderVersion;
    const char* loaderBuild;
    const char* coreFile;  // shadow copy being run, e.g. "core-3.dll"
    uint32_t reloadCount;  // 0 for the first core of this game session

    // The title image as the loader found it (0 if not found yet).
    uintptr_t titleBase;
    uint32_t titleSize;
    const wchar_t* titlePath;  // the mapped file (the host's pristine prepared copy)

    // Log owned by the loader (survives core reloads). level: 0 debug, 1 info, 2 warn, 3 error.
    void (*Log)(int level, const char* text);
    double (*Now)();  // seconds since the loader started
    // Calls cb for every entry with seq > afterSeq, oldest first (under the log lock: don't log from cb).
    uint64_t (*LogRead)(uint64_t afterSeq, SkyLogReadFn cb, void* user);

    // The reload runs later on the loader's service thread (never on a core thread).
    void (*RequestReload)(const char* reason);

    // Pre-call hooks, owned by the loader and permanent for the process (the core only borrows them).
    // HookPreCall: installs (once per target) `jmp` -> loader stub -> handler -> original. Refuses unless the live
    // bytes at target equal `expected` (len 5..32) and the displaced whole instructions are position-independent.
    // Returns a slot id >= 0, or -1 with a reason in err. Installing again on the same target returns the same slot.
    int32_t (*HookPreCall)(uintptr_t target, const uint8_t* expected, uint32_t len, const char* name, char* err,
                           uint32_t errLen);
    // Sets the slot's handler (null clears it). Clearing waits until no thread is inside the old handler and
    // returns false if one still is after 5 s. The loader also clears every handler inside an unloading core.
    bool (*HookSetHandler)(int32_t slot, SkyPreCallFn fn, void* user);

    // Present handler (null clears; clearing waits for a running call to finish, false after 5 s).
    bool (*SetPresentHandler)(SkyPresentFn present, SkySwapChainResetFn reset, void* user);
    void (*GetGfxInfo)(SkyGfxInfo* out);
    // keys: 256 bytes, nonzero = blocked (null = none). Takes effect at the host's next poll.
    void (*SetInputBlock)(const uint8_t* keys, uint16_t padButtons, uint32_t padFlags);

    // Replace hooks (same rules as HookPreCall; a target is either a pre-call or a replace hook, never both).
    int32_t (*HookReplace)(uintptr_t target, const uint8_t* expected, uint32_t len, const char* name, char* err,
                           uint32_t errLen);
    bool (*HookSetReplace)(int32_t slot, SkyReplaceFn fn, void* user);

    // Nonzero: a pre-call hook may also sit inside a function, past its first instructions (any stack alignment).
    uintptr_t hookInside;
};

// True when the running loader's table includes `field` (older loaders have a shorter table).
#define SKY_HOST_HAS(h, field) \
    ((h)->structSize >= offsetof(SkyHostApi, field) + sizeof(((SkyHostApi*)0)->field) && (h)->field)

// Filled by the core on shutdown, handed to the next core's Init.
struct SkyStateBlob {
    char* data;
    size_t size;
    void* (*alloc)(size_t);  // the loader's allocator; the loader frees data
};

struct SkyCoreApi {
    uint32_t abiVersion;
    uint32_t structSize;
    const char* version;
    const char* buildTime;
    // state may be null (first load).
    bool (*Init)(const SkyHostApi* host, const char* state, size_t stateLen);
    // Stop every thread, close every socket, undo everything. The DLL is unloaded right after.
    void (*Shutdown)(SkyStateBlob* out);
};

typedef const SkyCoreApi* (*SkyCoreGetApiFn)(uint32_t hostAbiVersion);

}  // extern "C"
