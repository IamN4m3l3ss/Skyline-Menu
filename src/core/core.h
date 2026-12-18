#pragma once
// The MCP server and research tools: the Windows debug build, and the PengVIn dev build (no GPU tools there).
#ifndef SKYLINE_MCP
#define SKYLINE_MCP SKYLINE_DEBUG
#endif
// Core-wide helpers: the host (loader) API, logging through the loader's log, settings.
#include "skyline_abi.h"

#include <filesystem>
#include <string>

namespace core {

const SkyHostApi* Host();
bool Stopping();
std::string Narrow(const wchar_t* w);
std::wstring Widen(const std::string& s);
std::filesystem::path Path(std::wstring file);  // for opening it: our paths use backslashes everywhere
std::wstring DbDir();                           // the game lists, trailing backslash
std::string HomeA();  // host home folder, UTF-8, trailing backslash

void Log(int level, const char* fmt, ...) __attribute__((format(gnu_printf, 2, 3)));

struct Settings {
    bool mcpEnabled = true;
    int mcpPort = 27020;
    std::string mcpToken;
    bool mcpNativeCalls = false;  // native_call tool: runs game code, off unless [MCP] NativeCalls=1
};
extern Settings g;
void LoadSettings();  // <home>\settings\skyline.ini; creates a token if there is none

}  // namespace core

#define LOG_D(...) ::core::Log(0, __VA_ARGS__)
#define LOG_I(...) ::core::Log(1, __VA_ARGS__)
#define LOG_W(...) ::core::Log(2, __VA_ARGS__)
#define LOG_E(...) ::core::Log(3, __VA_ARGS__)
