// skyline.dll - loaded from <game folder>\mods\ by the mod loader (modloader/) before the game starts, never unloaded. Owns the log, finds the title image, and runs skyline.core.dll from a shadow copy
// (<home>\.shadow\core-<n>.dll), swapping it for a fresh copy on request. Owns the pre-call hooks (hooks.cpp):
// it writes to game code only when the core asks for a hook and the expected bytes match. Swaps a few the host
// import pointers and DXGI vtable slots for the overlay's Present and input filter (gfx.cpp).
#include "skyline_abi.h"
#include "loader/gfx.h"
#include "loader/hooks.h"
#include "version.h"

#include <windows.h>
#include <tlhelp32.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#if !SKYLINE_DEBUG
extern "C" const SkyCoreApi* SkylineCoreGetApi(uint32_t);  // stable: the core is in this DLL (core.cpp)
#endif

#define LOADER_BUILD __DATE__ " " __TIME__

namespace {

HMODULE g_self = nullptr;
std::wstring g_home, g_corePath, g_shadowDir;
SkyHostApi g_host{};
LARGE_INTEGER g_freq{}, g_t0{};

// ------------------------------------------------------------------ log
struct Entry {
    uint64_t seq;
    double time;
    int level;
    std::string text;
};
std::mutex g_logMutex;
std::deque<Entry> g_log;
uint64_t g_seq = 0;
FILE* g_logFile = nullptr;
constexpr size_t kLogKeep = 5000;

double Now() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return double(t.QuadPart - g_t0.QuadPart) / double(g_freq.QuadPart);
}

const char* LevelName(int l) { return l <= 0 ? "debug" : l == 1 ? "info" : l == 2 ? "warn" : "error"; }

void LogRaw(int level, const char* text) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    double t = Now();
    g_log.push_back({++g_seq, t, level, text});
    if (g_log.size() > kLogKeep)
        g_log.pop_front();
    if (g_logFile) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(g_logFile, "%02d:%02d:%02d.%03d [%9.3f] [%s] %s\n", st.wHour, st.wMinute, st.wSecond,
                st.wMilliseconds, t, LevelName(level), text);
        fflush(g_logFile);
    }
}

void Log(int level, const char* fmt, ...) __attribute__((format(gnu_printf, 2, 3)));
void Log(int level, const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    LogRaw(level, buf);
}
#define LOGI(...) Log(1, __VA_ARGS__)
#define LOGW(...) Log(2, __VA_ARGS__)
#define LOGE(...) Log(3, __VA_ARGS__)

uint64_t LogRead(uint64_t afterSeq, SkyLogReadFn cb, void* user) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    for (const Entry& e : g_log)
        if (e.seq > afterSeq)
            cb(user, e.seq, e.time, e.level, e.text.c_str());
    return g_seq;
}

void LogInit() {
    std::wstring logs = g_home + L"logs\\";
    std::wstring cur = logs + L"skyline.log", prev = logs + L"skyline.prev.log";
    DeleteFileW(prev.c_str());
    MoveFileW(cur.c_str(), prev.c_str());
    g_logFile = _wfopen(cur.c_str(), L"w");
}

// --------------------------------------------------------------- helpers
std::string Narrow(const std::wstring& w) {
    if (w.empty())
        return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring OwnDirectory() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_self, path, MAX_PATH);
    std::wstring p = path;
    size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L".\\" : p.substr(0, slash + 1);
}

// Home folder: [Paths] Home in skyline.ini beside skyline.dll, else <dll dir>\skyline\ (<game folder>\mods\skyline\).
std::wstring ResolveHome() {
    std::wstring dir = OwnDirectory();
    wchar_t buf[MAX_PATH] = {};
    GetPrivateProfileStringW(L"Paths", L"Home", L"", buf, MAX_PATH, (dir + L"skyline.ini").c_str());
    std::wstring home = buf[0] ? buf : dir + L"skyline\\";
    if (home.back() != L'\\' && home.back() != L'/')
        home += L'\\';
    return home;
}

#if SKYLINE_DEBUG
bool FileStamp(const std::wstring& path, FILETIME& out) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa))
        return false;
    out = fa.ftLastWriteTime;
    return true;
}

int CountThreads() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return -1;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    int n = 0;
    DWORD pid = GetCurrentProcessId();
    if (Thread32First(snap, &te)) {
        do {
            n += te.th32OwnerProcessID == pid;
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return n;
}
#endif

// ------------------------------------------------------------- the title
// The main title image is the loaded module that exports __XMemAllocationHooks__ (only the game exe has it; under
// the host it is mapped as a DLL). Headers of a mapped image are always readable.
bool ExportsName(uintptr_t base, const char* wanted) {
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return false;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return false;
    const IMAGE_DATA_DIRECTORY& d = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!d.VirtualAddress || !d.Size || d.VirtualAddress >= nt->OptionalHeader.SizeOfImage)
        return false;
    auto* exp = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*>(base + d.VirtualAddress);
    auto* names = reinterpret_cast<const uint32_t*>(base + exp->AddressOfNames);
    for (DWORD i = 0; i < exp->NumberOfNames && i < 100000; i++)
        if (strcmp(reinterpret_cast<const char*>(base + names[i]), wanted) == 0)
            return true;
    return false;
}

std::wstring g_titlePath;
bool FindTitle() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE)
        return false;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    bool found = false;
    if (Module32FirstW(snap, &me)) {
        do {
            uintptr_t base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
            if (me.modBaseSize > 0x1000000 && ExportsName(base, "__XMemAllocationHooks__")) {
                g_host.titleBase = base;
                g_host.titleSize = me.modBaseSize;
                g_titlePath = me.szExePath;
                g_host.titlePath = g_titlePath.c_str();
                found = true;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

void HostLog(int level, const char* text) { LogRaw(level, text); }

#if SKYLINE_DEBUG
// ------------------------------------------------------------------ core
struct LoadedCore {
    HMODULE mod = nullptr;
    const SkyCoreApi* api = nullptr;
    std::wstring path;
    std::string file;
};
LoadedCore g_core;
std::string g_coreFile, g_lastState;
unsigned g_shadowCounter = 0;
uint32_t g_reloads = 0;
bool g_everStarted = false;
FILETIME g_lastAttemptStamp{};
std::mutex g_reloadMutex;
std::atomic<bool> g_reloadRequested{false};
std::mutex g_reasonMutex;
std::string g_reloadReason;

void PrepareShadowDir() {
    CreateDirectoryW(g_shadowDir.c_str(), nullptr);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g_shadowDir + L"core-*.dll").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        DeleteFileW((g_shadowDir + fd.cFileName).c_str());
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// The system maps an image from its file, so the core is never run from the file a build overwrites: copy first.
bool LoadShadow(LoadedCore& out, std::string& err) {
    FILETIME stamp{};
    if (!FileStamp(g_corePath, stamp)) {
        err = "skyline.core.dll not found in " + Narrow(g_home);
        return false;
    }
    g_lastAttemptStamp = stamp;
    std::wstring shadow = g_shadowDir + L"core-" + std::to_wstring(++g_shadowCounter) + L".dll";
    if (!CopyFileW(g_corePath.c_str(), shadow.c_str(), FALSE)) {
        err = "copying skyline.core.dll failed (error " + std::to_string(GetLastError()) + ")";
        return false;
    }
    HMODULE m = LoadLibraryW(shadow.c_str());
    if (!m) {
        err = "LoadLibrary failed (error " + std::to_string(GetLastError()) + ")";
        DeleteFileW(shadow.c_str());
        return false;
    }
    auto get = reinterpret_cast<SkyCoreGetApiFn>(GetProcAddress(m, SKYLINE_CORE_EXPORT));
    const SkyCoreApi* api = get ? get(SKYLINE_ABI_VERSION) : nullptr;
    if (!api || api->abiVersion != SKYLINE_ABI_VERSION || api->structSize != sizeof(SkyCoreApi)) {
        err = !get ? std::string("not a Skyline core (no " SKYLINE_CORE_EXPORT " export)")
                   : "ABI mismatch: core " + std::to_string(api ? api->abiVersion : 0) + ", loader " +
                         std::to_string(SKYLINE_ABI_VERSION) + " - redeploy skyline.dll too and restart the game";
        FreeLibrary(m);
        DeleteFileW(shadow.c_str());
        return false;
    }
    out.mod = m;
    out.api = api;
    out.path = shadow;
    out.file = Narrow(shadow.substr(shadow.find_last_of(L"\\/") + 1));
    return true;
}

// [base, base+SizeOfImage) of a loaded module.
void ModuleRange(HMODULE m, uintptr_t& lo, uintptr_t& hi) {
    lo = reinterpret_cast<uintptr_t>(m);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(lo);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(lo + dos->e_lfanew);
    hi = lo + nt->OptionalHeader.SizeOfImage;
}

std::vector<LoadedCore> g_zombies;  // cores that may still run: never unmapped (CLAUDE.md rule 4)

void UnloadShadow(LoadedCore& c) {
    if (!c.mod)
        return;
    uintptr_t lo, hi;
    ModuleRange(c.mod, lo, hi);
    bool gfxReleased = gfx::ReleaseRange(lo, hi);
    if (!hooks::ReleaseRange(lo, hi) || !gfxReleased) {
        LOGE("%s: a game thread is still inside its hook handler; leaving it mapped (zombie)", c.file.c_str());
        g_zombies.push_back(c);
        c = LoadedCore{};
        return;
    }
    FreeLibrary(c.mod);
    if (GetModuleHandleW(c.path.c_str()))
        LOGW("%s is still mapped after FreeLibrary (something holds a reference)", c.file.c_str());
    else if (!DeleteFileW(c.path.c_str()))
        LOGW("could not delete %s (error %lu)", c.file.c_str(), GetLastError());
    c = LoadedCore{};
}

void* BlobAlloc(size_t n) { return malloc(n); }

// Load-new-first: a core that fails to load leaves the running one alone.
void ReloadLocked(const std::string& reason) {
    double t0 = Now();
    bool first = !g_everStarted;
    LOGI("%s core (%s)", first ? "loading" : "reloading", reason.c_str());
    LoadedCore next;
    std::string err;
    if (!LoadShadow(next, err)) {
        LOGE("core %s failed: %s%s", first ? "load" : "reload", err.c_str(),
             g_core.api ? " - keeping the running core" : "");
        return;
    }
    if (g_core.api) {
        double ts = Now();
        SkyStateBlob blob{nullptr, 0, BlobAlloc};
        g_core.api->Shutdown(&blob);
        if (blob.data) {
            g_lastState.assign(blob.data, blob.size);
            free(blob.data);
        }
        std::string oldFile = g_core.file;
        UnloadShadow(g_core);
        LOGI("old core %s shut down and unloaded in %.0f ms (threads with no core loaded: %d)", oldFile.c_str(),
             (Now() - ts) * 1000.0, CountThreads());
    }
    g_core = next;
    g_coreFile = g_core.file;
    g_host.coreFile = g_coreFile.c_str();
    g_host.reloadCount = first ? 0 : g_reloads + 1;
    LOGI("starting core %s: Skyline %s, built %s", g_core.file.c_str(), g_core.api->version, g_core.api->buildTime);
    if (!g_core.api->Init(&g_host, g_lastState.empty() ? nullptr : g_lastState.data(), g_lastState.size())) {
        LOGE("core %s failed to start; unloading it (fix it and reload again)", g_core.file.c_str());
        SkyStateBlob blob{nullptr, 0, BlobAlloc};
        g_core.api->Shutdown(&blob);
        free(blob.data);
        UnloadShadow(g_core);
        return;
    }
    if (!first)
        g_reloads++;
    g_everStarted = true;
    LOGI("core %s running (%.0f ms), threads %d", g_core.file.c_str(), (Now() - t0) * 1000.0, CountThreads());
}

void HostRequestReload(const char* reason) {
    {
        std::lock_guard<std::mutex> lock(g_reasonMutex);
        g_reloadReason = reason && *reason ? reason : "request";
    }
    g_reloadRequested = true;
}
#endif

DWORD WINAPI MainThread(LPVOID) {
    g_home = ResolveHome();
    for (const wchar_t* sub : {L"", L"settings\\", L"logs\\", L"db\\"})
        CreateDirectoryW((g_home + sub).c_str(), nullptr);
#if SKYLINE_DEBUG
    g_corePath = g_home + L"skyline.core.dll";
    g_shadowDir = g_home + L".shadow\\";
#endif
    LogInit();
    LOGI("Skyline loader %s (built %s, ABI %u), pid %lu, home %s", SKYLINE_VERSION, LOADER_BUILD, SKYLINE_ABI_VERSION,
         (unsigned long)GetCurrentProcessId(), Narrow(g_home).c_str());
    gfx::SetLog(HostLog);
    gfx::HookFactories();
#if SKYLINE_DEBUG
    PrepareShadowDir();
#endif

    g_host.abiVersion = SKYLINE_ABI_VERSION;
    g_host.structSize = sizeof(SkyHostApi);
    g_host.home = g_home.c_str();
    g_host.loaderVersion = SKYLINE_VERSION;
    g_host.loaderBuild = LOADER_BUILD;
    g_host.coreFile = "";
    g_host.Log = HostLog;
    g_host.Now = Now;
    g_host.LogRead = LogRead;
#if SKYLINE_DEBUG
    g_host.RequestReload = HostRequestReload;
#endif
    g_host.HookPreCall = hooks::PreCall;
    g_host.HookSetHandler = hooks::SetHandler;
    g_host.SetPresentHandler = gfx::SetPresentHandler;
    g_host.GetGfxInfo = gfx::GetInfo;
    g_host.SetInputBlock = gfx::SetInputBlock;
    g_host.HookReplace = hooks::Replace;
    g_host.HookSetReplace = hooks::SetReplace;
    g_host.hookInside = 1;

    // the host loads mods before it maps the title: wait for it (up to 15 minutes: shader compilation can be long
    // before the title starts, but the image is mapped early).
    double waitStart = Now();
    while (!FindTitle()) {
        if (Now() - waitStart > 900) {
            LOGE("title image not found after 15 min (no module exports __XMemAllocationHooks__); starting the core "
                 "anyway, title-specific tools will say so");
            break;
        }
        Sleep(250);
    }
    if (g_host.titleBase) {
        LOGI("title image at 0x%llX, size 0x%X, file %s (found after %.1f s)", (unsigned long long)g_host.titleBase,
             g_host.titleSize, Narrow(g_titlePath).c_str(), Now() - waitStart);
        hooks::Init(g_host.titleBase, g_host.titleSize, HostLog);
        // the host binds imports and applies its own title patches right after mapping; give it a moment.
        Sleep(3000);
    }

#if SKYLINE_DEBUG
    {
        std::lock_guard<std::mutex> lock(g_reloadMutex);
        ReloadLocked("startup");
    }
    // Service loop: reloads requested by the core (MCP) run here, never on a core thread. With no core running,
    // watch for a new skyline.core.dll and start it.
    for (;;) {
        Sleep(100);
        if (g_reloadRequested.exchange(false)) {
            std::string reason;
            {
                std::lock_guard<std::mutex> lock(g_reasonMutex);
                reason = g_reloadReason;
            }
            std::lock_guard<std::mutex> lock(g_reloadMutex);
            ReloadLocked(reason);
        } else if (!g_core.api) {
            FILETIME st{};
            static double next = 0;
            if (Now() > next && FileStamp(g_corePath, st) && CompareFileTime(&st, &g_lastAttemptStamp) != 0) {
                next = Now() + 2.0;
                std::lock_guard<std::mutex> lock(g_reloadMutex);
                ReloadLocked("skyline.core.dll appeared or changed");
            }
        }
    }
#else
    if (!SkylineCoreGetApi(SKYLINE_ABI_VERSION)->Init(&g_host, nullptr, 0))
        LOGE("Skyline failed to start");
#endif
    return 0;
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        // Installed twice (an old copy in another mods folder): the first one runs.
        wchar_t name[64];
        swprintf(name, 64, L"Local\\Skyline-%lu", (unsigned long)GetCurrentProcessId());
        HANDLE once = CreateMutexW(nullptr, FALSE, name);
        if (once && GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(once);
            return FALSE;
        }
        g_self = module;
        QueryPerformanceFrequency(&g_freq);
        QueryPerformanceCounter(&g_t0);
        DisableThreadLibraryCalls(module);
        // Pointer swaps only (no allocation, no threads): before the host creates its DXGI factory and polls input.
        gfx::InstallImports();
        // No work under the loader lock: everything happens on this thread.
        HANDLE t = CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr);
        if (t)
            CloseHandle(t);
    }
    return TRUE;
}
