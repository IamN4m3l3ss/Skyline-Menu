#pragma once
// The game's script threads, the only place natives may be called. Work from other threads (menu, dev tools) is queued.
#include <cstdint>
#include <functional>
#include <string>

namespace script {

// Queued for the next tick, not waited for. false: the queue is full.
bool Post(std::function<void()> fn);
// Runs fn at the next tick and waits. false: it threw (err), or didn't run within timeoutMs (it may still run later: it must
// own what it uses).
bool Run(std::function<void()> fn, int timeoutMs, std::string& err);

// The features' frame and queued work run inside one game script (pinned), as the game's own scripts' calls do: some
// natives act for "the current script" (who owns what it makes, what it may delete). Pin filter: which scripts suit
// (the spawner wants one whose program knows the vehicle task). Called on script threads: must be cheap.
using PinFilterFn = bool (*)(uintptr_t ctx);
void SetPinFilter(PinFilterFn fn);

uintptr_t Context();  // the pinned script's context while our frame runs in it, 0 outside
uint32_t IdOf(uintptr_t ctx);  // a script context's id (what owns the entities it makes), 0 if unreadable

std::string Describe();  // the pin and counts, for the dev tools

// core.cpp
void Tick(bool stopping);              // PengVIn's tick: runs our frame only while no game script has been seen
bool OnScript(uintptr_t thread, bool stopping);  // before each game script runs; true: call again for the next ones
using FrameFn = void (*)();
void SetFrame(FrameFn fn);

}  // namespace script
