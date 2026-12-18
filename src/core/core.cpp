// skyline.core.dll entry: SkylineCoreGetApi, Init/Shutdown, settings.
#define _CRT_RAND_S  // rand_s (before any CRT header)
#include "render/gpu.h"
#include "core/core.h"
#include "game/addresses.h"
#include "game/camera.h"
#include "features/features.h"
#include "render/overlay.h"

#include "game/natives.h"
#include "game/script.h"
#include "game/probe.h"
#include "radio/radio.h"
#include "radio/station.h"
#include "version.h"
#if SKYLINE_MCP
#include "debug/mcp.h"
#endif

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

#define CORE_BUILD __DATE__ " " __TIME__

namespace core {

static const SkyHostApi* g_host = nullptr;
static std::atomic<bool> g_stopping{false};
Settings g;

const SkyHostApi* Host() { return g_host; }
bool Stopping() { return g_stopping.load(); }

std::string Narrow(const wchar_t* w) {
    if (!w || !*w)
        return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n > 0 ? n - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s) {
    if (s.empty())
        return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(size_t(n > 0 ? n - 1 : 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

std::filesystem::path Path(std::wstring file) {
#ifdef __linux__
    for (wchar_t& c : file)
        if (c == L'\\')
            c = L'/';
    return Narrow(file.c_str());
#else
    return file;
#endif
}

#ifndef __linux__  // there the lists come with the package, apart from the settings (pengvin/host.cpp)
std::wstring DbDir() { return std::wstring(g_host->home) + L"db\\"; }
#endif

std::string HomeA() { return Narrow(g_host ? g_host->home : L""); }

void Log(int level, const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (g_host)
        g_host->Log(level, buf);
}

#if SKYLINE_MCP
static std::string RandomToken() {
    std::string t;
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        unsigned v = 0;
        rand_s(&v);
        t += hex[v & 15];
    }
    return t;
}

void LoadSettings() {  // only the MCP server has settings here; the menu keeps its own
    std::wstring ini = std::wstring(g_host->home) + L"settings\\skyline.ini";
    wchar_t buf[256];
    GetPrivateProfileStringW(L"MCP", L"Enabled", L"1", buf, 256, ini.c_str());
    g.mcpEnabled = wcstol(buf, nullptr, 10) != 0;
    GetPrivateProfileStringW(L"MCP", L"Port", L"27020", buf, 256, ini.c_str());
    g.mcpPort = int(wcstol(buf, nullptr, 10));
    GetPrivateProfileStringW(L"MCP", L"Token", L"", buf, 256, ini.c_str());
    g.mcpToken = Narrow(buf);
    if (g.mcpToken.size() < 16) {
        g.mcpToken = RandomToken();
        WritePrivateProfileStringW(L"MCP", L"Token", Widen(g.mcpToken).c_str(), ini.c_str());
        LOG_I("generated a new MCP token (settings\\skyline.ini)");
    }
    WritePrivateProfileStringW(L"MCP", L"Enabled", g.mcpEnabled ? L"1" : L"0", ini.c_str());
    WritePrivateProfileStringW(L"MCP", L"Port", std::to_wstring(g.mcpPort).c_str(), ini.c_str());
    GetPrivateProfileStringW(L"MCP", L"NativeCalls", L"0", buf, 256, ini.c_str());
    g.mcpNativeCalls = wcstol(buf, nullptr, 10) != 0;
    WritePrivateProfileStringW(L"MCP", L"NativeCalls", g.mcpNativeCalls ? L"1" : L"0", ini.c_str());
}
#endif

}  // namespace core

namespace {

bool CoreInit(const SkyHostApi* host, const char*, size_t) {
    core::g_host = host;
    core::g_stopping = false;
#if SKYLINE_MCP
    core::LoadSettings();
#endif
    probe::Init();
    natives::Init();
    addr::Init();
    script::Init();
    features::Init();
    radio::Init();
    overlay::Init();
#if SKYLINE_MCP
    if (core::g.mcpEnabled)
        mcp::Start();
    else
        LOG_I("MCP server disabled ([MCP] Enabled=0)");
#endif
    return true;
}

void CoreShutdown(SkyStateBlob*) {
    core::g_stopping = true;
#if SKYLINE_MCP
    mcp::Stop();
#endif
    gpu::Shutdown();  // before the menu it notifies
    overlay::Shutdown();
    camera::Shutdown();   // first person request back before the hook handler goes
    station::Shutdown();  // text hook handler off before anything it reads goes away
    radio::Shutdown();
    features::Shutdown();
    script::Shutdown();
    probe::Shutdown();
    LOG_I("core shut down");
}

const SkyCoreApi kApi = {SKYLINE_ABI_VERSION, sizeof(SkyCoreApi), SKYLINE_VERSION, CORE_BUILD, CoreInit, CoreShutdown};

}  // namespace

#if SKYLINE_DEBUG
extern "C" __declspec(dllexport)  // the loader finds it in skyline.core.dll
#elif SKYLINE_PV_DEV
extern "C" __attribute__((visibility("default")))  // PengVIn dev build: skyline.so finds it in skyline.core.so
#else
extern "C"  // the loader is in the same DLL
#endif
const SkyCoreApi* SkylineCoreGetApi(uint32_t) { return &kApi; }
