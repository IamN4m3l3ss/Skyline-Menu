#include "loader/gfx.h"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <xinput.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace gfx {
namespace {

std::atomic<void (*)(int, const char*)> g_log{nullptr};
char g_installNote[256];
void Log(int level, const char* fmt, ...) {
    auto log = g_log.load(std::memory_order_acquire);
    if (!log)
        return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    log(level, buf);
}

std::atomic<uint32_t> g_flags{0};
std::atomic<void*> g_swapChain{nullptr};
std::atomic<ID3D12CommandQueue*> g_queue{nullptr};  // AddRef'd
std::atomic<HWND> g_window{nullptr};
std::atomic<uint64_t> g_presents{0};

// Present handler gate: inflight is raised before the handler is read (see hooks.cpp).
std::atomic<SkyPresentFn> g_present{nullptr};
std::atomic<SkySwapChainResetFn> g_reset{nullptr};
std::atomic<void*> g_user{nullptr};
std::atomic<int32_t> g_inflight{0};

std::atomic<uint8_t> g_blockKeys[256];
std::atomic<uint16_t> g_blockPad{0};
std::atomic<uint32_t> g_blockPadFlags{0};

// ------------------------------------------------------------------ patching
bool InModule(void* p, const wchar_t* module) {
    HMODULE m = GetModuleHandleW(module);
    if (!m || !p)
        return false;
    auto base = reinterpret_cast<uintptr_t>(m);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(m)->e_lfanew);
    auto a = reinterpret_cast<uintptr_t>(p);
    return a >= base && a < base + nt->OptionalHeader.SizeOfImage;
}

bool WritePointer(void** where, void* value) {
    DWORD old;
    if (!VirtualProtect(where, sizeof(void*), PAGE_READWRITE, &old))
        return false;
    reinterpret_cast<std::atomic<void*>*>(where)->store(value, std::memory_order_release);
    DWORD ignored;
    VirtualProtect(where, sizeof(void*), old, &ignored);
    return true;
}

// The IAT entry of `dll!func` in `mod`, or null.
void** FindImport(HMODULE mod, const char* dll, const char* func) {
    auto base = reinterpret_cast<uintptr_t>(mod);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(mod)->e_lfanew);
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress)
        return nullptr;
    for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; d++) {
        if (_stricmp(reinterpret_cast<const char*>(base + d->Name), dll) != 0 || !d->OriginalFirstThunk)
            continue;
        auto* names = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + d->OriginalFirstThunk);
        auto* iat = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal))
                continue;
            auto* byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(byName->Name), func) == 0)
                return reinterpret_cast<void**>(&iat->u1.Function);
        }
    }
    return nullptr;
}

// Vtable slots, patched once per distinct vtable; the original is looked up by the object's vtable at call time.
struct VSlot {
    void** vtable;
    int index;
    void* original;
};
constexpr int kMaxVSlots = 32;
VSlot g_vslots[kMaxVSlots];
std::atomic<int> g_vcount{0};
SRWLOCK g_vlock = SRWLOCK_INIT;

void* OriginalOf(void* obj, int index) {
    void** vt = *reinterpret_cast<void***>(obj);
    int n = g_vcount.load(std::memory_order_acquire);
    for (int i = 0; i < n; i++)
        if (g_vslots[i].vtable == vt && g_vslots[i].index == index)
            return g_vslots[i].original;
    return nullptr;
}

// Points slot `index` of obj's vtable at hook, if the slot currently points into dxgi.dll (the only owner we expect).
bool PatchVtable(void* obj, int index, void* hook, const char* what) {
    void** vt = *reinterpret_cast<void***>(obj);
    AcquireSRWLockExclusive(&g_vlock);
    bool ok = false;
    int n = g_vcount.load();
    for (int i = 0; i < n; i++)
        if (g_vslots[i].vtable == vt && g_vslots[i].index == index) {
            ReleaseSRWLockExclusive(&g_vlock);
            return true;  // already ours
        }
    void* cur = vt[index];
    if (cur == hook) {
        ok = true;
    } else if (!InModule(cur, L"dxgi.dll")) {
        Log(2, "gfx: %s slot %d points outside dxgi.dll (%p): not hooked", what, index, cur);
    } else if (n == kMaxVSlots) {
        Log(2, "gfx: no free vtable slot record for %s", what);
    } else {
        g_vslots[n] = {vt, index, cur};
        g_vcount.store(n + 1, std::memory_order_release);
        ok = WritePointer(&vt[index], hook);
        Log(1, "gfx: %s hooked (vtable %p slot %d)%s", what, (void*)vt, index, ok ? "" : " - write FAILED");
    }
    ReleaseSRWLockExclusive(&g_vlock);
    return ok;
}

// ------------------------------------------------------------------ detours
using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ResizeBuffers1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT,
                                                     const UINT*, IUnknown* const*);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using CreateSwapChainForHwndFn = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND,
                                                             const DXGI_SWAP_CHAIN_DESC1*,
                                                             const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*,
                                                             IDXGISwapChain1**);
using CreateFactory1Fn = HRESULT(WINAPI*)(REFIID, void**);
using CreateFactory2Fn = HRESULT(WINAPI*)(UINT, REFIID, void**);
using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

CreateFactory1Fn g_realFactory1 = nullptr;
CreateFactory2Fn g_realFactory2 = nullptr;
GetAsyncKeyStateFn g_realKey = nullptr;
XInputGetStateFn g_realPad = nullptr;

void CallPresentHandler(void* sc) {
    g_presents.fetch_add(1, std::memory_order_relaxed);
    if (!(g_flags.load(std::memory_order_relaxed) & 8))
        g_flags.fetch_or(8);
    g_inflight.fetch_add(1, std::memory_order_seq_cst);
    if (SkyPresentFn fn = g_present.load(std::memory_order_seq_cst))
        fn(g_user.load(std::memory_order_acquire), sc, g_queue.load(std::memory_order_acquire));
    g_inflight.fetch_sub(1, std::memory_order_release);
}

HRESULT STDMETHODCALLTYPE HkPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (!(flags & DXGI_PRESENT_TEST))
        CallPresentHandler(sc);
    auto orig = reinterpret_cast<PresentFn>(OriginalOf(sc, 8));
    return orig ? orig(sc, sync, flags) : E_FAIL;
}

HRESULT STDMETHODCALLTYPE HkPresent1(IDXGISwapChain1* sc, UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* p) {
    if (!(flags & DXGI_PRESENT_TEST))
        CallPresentHandler(sc);
    auto orig = reinterpret_cast<Present1Fn>(OriginalOf(sc, 22));
    return orig ? orig(sc, sync, flags, p) : E_FAIL;
}

void CallResetHandler() {
    g_inflight.fetch_add(1, std::memory_order_seq_cst);
    if (SkySwapChainResetFn reset = g_reset.load(std::memory_order_seq_cst))
        reset(g_user.load(std::memory_order_acquire));
    g_inflight.fetch_sub(1, std::memory_order_release);
}

HRESULT STDMETHODCALLTYPE HkResizeBuffers(IDXGISwapChain* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl) {
    CallResetHandler();
    auto orig = reinterpret_cast<ResizeBuffersFn>(OriginalOf(sc, 13));
    HRESULT hr = orig ? orig(sc, n, w, h, f, fl) : E_FAIL;
    Log(SUCCEEDED(hr) ? 1 : 2, "gfx: ResizeBuffers(%u, %ux%u, format %d) -> 0x%08lX", n, w, h, int(f), (unsigned long)hr);
    return hr;
}

HRESULT STDMETHODCALLTYPE HkResizeBuffers1(IDXGISwapChain3* sc, UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT fl,
                                           const UINT* mask, IUnknown* const* queues) {
    CallResetHandler();
    auto orig = reinterpret_cast<ResizeBuffers1Fn>(OriginalOf(sc, 39));
    HRESULT hr = orig ? orig(sc, n, w, h, f, fl, mask, queues) : E_FAIL;
    Log(SUCCEEDED(hr) ? 1 : 2, "gfx: ResizeBuffers1(%u, %ux%u, format %d) -> 0x%08lX", n, w, h, int(f), (unsigned long)hr);
    return hr;
}

// IDXGISwapChain slots: Present 8, ResizeBuffers 13; IDXGISwapChain1::Present1 22; IDXGISwapChain3::ResizeBuffers1 39.
void HookSwapChain(IUnknown* sc, bool is3) {
    bool ok = PatchVtable(sc, 8, reinterpret_cast<void*>(&HkPresent), "IDXGISwapChain::Present") &&
              PatchVtable(sc, 13, reinterpret_cast<void*>(&HkResizeBuffers), "IDXGISwapChain::ResizeBuffers") &&
              PatchVtable(sc, 22, reinterpret_cast<void*>(&HkPresent1), "IDXGISwapChain1::Present1");
    if (is3)
        ok = ok && PatchVtable(sc, 39, reinterpret_cast<void*>(&HkResizeBuffers1), "IDXGISwapChain3::ResizeBuffers1");
    if (ok)
        g_flags.fetch_or(4);
}

HRESULT STDMETHODCALLTYPE HkCreateSwapChainForHwnd(IDXGIFactory2* f, IUnknown* device, HWND hwnd,
                                                   const DXGI_SWAP_CHAIN_DESC1* desc,
                                                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fs, IDXGIOutput* out,
                                                   IDXGISwapChain1** result) {
    // A new swapchain on the same window fails while the old one is still referenced: let the core let go first.
    CallResetHandler();

    auto orig = reinterpret_cast<CreateSwapChainForHwndFn>(OriginalOf(f, 15));
    HRESULT hr = orig ? orig(f, device, hwnd, desc, fs, out, result) : E_FAIL;
    if (SUCCEEDED(hr) && result && *result) {
        ID3D12CommandQueue* q = nullptr;
        if (device && SUCCEEDED(device->QueryInterface(__uuidof(ID3D12CommandQueue), reinterpret_cast<void**>(&q))))
            if (ID3D12CommandQueue* old = g_queue.exchange(q))
                old->Release();
        g_swapChain = *result;
        g_window = hwnd;
        IDXGISwapChain3* sc3 = nullptr;  // the host presents and resizes through IDXGISwapChain3
        if (SUCCEEDED((*result)->QueryInterface(__uuidof(IDXGISwapChain3), reinterpret_cast<void**>(&sc3))) && sc3) {
            HookSwapChain(sc3, true);
            if (static_cast<void*>(sc3) != static_cast<void*>(*result))
                HookSwapChain(*result, false);
            sc3->Release();
        } else {
            HookSwapChain(*result, false);
        }
        Log(1, "gfx: swapchain %p created on window %p (%ux%u, %u buffers, format %u), queue %p", (void*)*result,
            (void*)hwnd, desc ? desc->Width : 0, desc ? desc->Height : 0, desc ? desc->BufferCount : 0,
            desc ? unsigned(desc->Format) : 0, (void*)q);
    }
    return hr;
}

void HookFactory(void* factory) {
    IUnknown* unk = static_cast<IUnknown*>(factory);
    IDXGIFactory2* f2 = nullptr;
    if (FAILED(unk->QueryInterface(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(&f2))) || !f2)
        return;
    if (PatchVtable(f2, 15, reinterpret_cast<void*>(&HkCreateSwapChainForHwnd), "IDXGIFactory2::CreateSwapChainForHwnd"))
        g_flags.fetch_or(2);
    f2->Release();
}

HRESULT WINAPI HkCreateDXGIFactory1(REFIID riid, void** out) {
    HRESULT hr = g_realFactory1(riid, out);
    if (SUCCEEDED(hr) && out && *out)
        HookFactory(*out);
    return hr;
}

HRESULT WINAPI HkCreateDXGIFactory2(UINT flags, REFIID riid, void** out) {
    HRESULT hr = g_realFactory2(flags, riid, out);
    if (SUCCEEDED(hr) && out && *out)
        HookFactory(*out);
    return hr;
}

SHORT WINAPI HkGetAsyncKeyState(int vk) {
    SHORT v = g_realKey(vk);
    if (vk >= 0 && vk < 256 && g_blockKeys[vk].load(std::memory_order_relaxed))
        return 0;
    return v;
}

DWORD WINAPI HkXInputGetState(DWORD index, XINPUT_STATE* s) {
    DWORD r = g_realPad(index, s);
    if (r == ERROR_SUCCESS && s) {
        uint16_t mask = g_blockPad.load(std::memory_order_relaxed);
        uint32_t fl = g_blockPadFlags.load(std::memory_order_relaxed);
        s->Gamepad.wButtons &= ~mask;
        if (fl & SKY_PAD_LEFT_STICK)
            s->Gamepad.sThumbLX = s->Gamepad.sThumbLY = 0;
        if (fl & SKY_PAD_RIGHT_STICK)
            s->Gamepad.sThumbRX = s->Gamepad.sThumbRY = 0;
        if (fl & SKY_PAD_TRIGGERS)
            s->Gamepad.bLeftTrigger = s->Gamepad.bRightTrigger = 0;
    }
    return r;
}

template <class F>
bool HookImport(HMODULE exe, const char* dll, const char* func, F hook, F& real) {
    void** slot = FindImport(exe, dll, func);
    size_t n = strlen(g_installNote);
    if (!slot || !*slot) {
        snprintf(g_installNote + n, sizeof(g_installNote) - n, " %s:missing", func);
        return false;
    }
    real = reinterpret_cast<F>(*slot);
    bool ok = WritePointer(slot, reinterpret_cast<void*>(hook));
    snprintf(g_installNote + n, sizeof(g_installNote) - n, " %s:%s", func, ok ? "ok" : "write-failed");
    return ok;
}

}  // namespace

void InstallImports() {
    for (auto& k : g_blockKeys)
        k.store(0);
    HMODULE exe = GetModuleHandleW(nullptr);
    int ok = 0;
    ok += HookImport(exe, "dxgi.dll", "CreateDXGIFactory1", &HkCreateDXGIFactory1, g_realFactory1);
    ok += HookImport(exe, "dxgi.dll", "CreateDXGIFactory2", &HkCreateDXGIFactory2, g_realFactory2);
    ok += HookImport(exe, "user32.dll", "GetAsyncKeyState", &HkGetAsyncKeyState, g_realKey);
    ok += HookImport(exe, "xinput1_4.dll", "XInputGetState", &HkXInputGetState, g_realPad);
    if (ok == 4)
        g_flags.fetch_or(1);
}

// Loaded as a mod, the factory the window's swapchain comes from may exist already. All factories share one method
// table, so a factory of our own is enough to hook it.
void HookFactories() {
    if ((g_flags.load() & 2) || !g_realFactory1)
        return;
    IUnknown* f = nullptr;
    HRESULT hr = g_realFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&f));
    if (SUCCEEDED(hr) && f) {
        HookFactory(f);
        f->Release();
    }
    if (!(g_flags.load() & 2))
        Log(3, "gfx: no factory to hook (0x%08lX): the menu can't be drawn", (unsigned long)hr);
}

void SetLog(void (*log)(int, const char*)) {
    g_log.store(log, std::memory_order_release);
    Log((g_flags.load() & 1) ? 1 : 3, "gfx: the host imports filtered from DllMain:%s", g_installNote);
}

bool SetPresentHandler(SkyPresentFn present, SkySwapChainResetFn reset, void* user) {
    g_present.store(nullptr, std::memory_order_seq_cst);
    g_reset.store(nullptr, std::memory_order_seq_cst);
    for (int waited = 0; g_inflight.load(std::memory_order_acquire) != 0; waited++) {
        if (waited >= 5000) {
            Log(3, "gfx: a Present is still inside the old handler after 5 s");
            return false;
        }
        Sleep(1);
    }
    if (present || reset) {
        g_user.store(user, std::memory_order_release);
        g_reset.store(reset, std::memory_order_seq_cst);
        g_present.store(present, std::memory_order_seq_cst);
    }
    return true;
}

void GetInfo(SkyGfxInfo* out) {
    if (!out || out->structSize < sizeof(SkyGfxInfo))
        return;
    out->flags = g_flags.load();
    out->swapChain = g_swapChain.load();
    out->queue = g_queue.load();
    out->window = g_window.load();
    out->presents = g_presents.load();
}

void SetInputBlock(const uint8_t* keys, uint16_t padButtons, uint32_t padFlags) {
    for (int i = 0; i < 256; i++)
        g_blockKeys[i].store(keys ? keys[i] : 0, std::memory_order_relaxed);
    g_blockPad.store(padButtons, std::memory_order_relaxed);
    g_blockPadFlags.store(padFlags, std::memory_order_relaxed);
}

bool ReleaseRange(uintptr_t lo, uintptr_t hi) {
    auto in = [&](void* p) { return uintptr_t(p) >= lo && uintptr_t(p) < hi; };
    bool owned = in(reinterpret_cast<void*>(g_present.load())) || in(reinterpret_cast<void*>(g_reset.load())) ||
                 in(g_user.load());
    if (owned) {
        Log(2, "gfx: the unloading core still had a Present handler; cleared");
        SetInputBlock(nullptr, 0, 0);
        return SetPresentHandler(nullptr, nullptr, nullptr);
    }
    return true;
}

}  // namespace gfx
