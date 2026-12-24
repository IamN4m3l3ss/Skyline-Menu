#pragma once
// What every part of the core uses: the host, the time, the log, where files are, hooks.
#include "host/loader.h"

#include <filesystem>
#include <string>
#include <string_view>

// Game functions we call, and our functions the game calls back, use the game's (Win64) calling convention.
#define GAMECALL __attribute__((ms_abi))

namespace addr {
struct Address;
}

namespace core {

const host::Loader& L();
const pengvin::Host& Pv();
double Now();  // seconds since the game started Skyline
bool Stopping();
uint32_t ThreadId();

std::filesystem::path ModFolder();               // the folder skyline.so is in
std::filesystem::path Home();                    // Skyline's data folder: settings/, music/, scripts/, themes/
std::filesystem::path Db(std::string_view name);  // a list that comes with Skyline: <mod folder>/db/<name>.json
uintptr_t TitleBase();
uint32_t TitleSize();

void Log(int level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

// A hook on a checked address (addr::Address with "hook": true in the list). Gives the slot (>= 0), or -1 and why.
// The handler runs on the game's thread before the function: it may change the registers or skip the function.
int32_t Hook(const addr::Address& a, const char* name, host::HookFn fn, void* user, std::string& why);
void Unhook(int32_t& slot);  // takes our handler away (the jump stays: the loader owns it); waits for threads in it

// For everything the game or PengVIn calls, and our threads: an exception must not get out into them. Guard runs f; one that
// is thrown is logged (at most every 5 s per place) and the result is the default value.
void Caught(const char* where) noexcept;  // inside a catch block
template <class F> auto Guard(const char* where, F&& f) noexcept -> decltype(f()) {
    try {
        return f();
    } catch (...) {
        Caught(where);
        return decltype(f())();
    }
}

}  // namespace core

#define LOG_D(...) ::core::Log(0, __VA_ARGS__)
#define LOG_I(...) ::core::Log(1, __VA_ARGS__)
#define LOG_W(...) ::core::Log(2, __VA_ARGS__)
#define LOG_E(...) ::core::Log(3, __VA_ARGS__)
