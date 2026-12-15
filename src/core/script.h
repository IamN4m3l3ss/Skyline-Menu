#pragma once
// The game's script thread. Natives may only be called there: the core gets onto it with a pre-call hook on the
// script VM interpreter (located by a unique signature, bytes checked against the shipped image) and runs queued
// work at the start of the next interpreter call whose script context is running.
#include <nlohmann/json.hpp>

#include <functional>
#include <string>

namespace script {

using json = nlohmann::json;

bool Init();      // never fatal: if anything doesn't verify, script work is unavailable with a reason
void Shutdown();  // clears the handler and waits for it to drain
bool Available(std::string* why = nullptr);
json Status();

// Runs fn on the script thread at its next tick. false: unavailable, or not run within timeoutMs (fn may then still
// run later, so it must own everything it touches).
bool Run(std::function<void()> fn, int timeoutMs, std::string& err);

// Queues fn for the next running tick without waiting (render/input threads). false: unavailable or queue full.
bool Post(std::function<void()> fn);

// Called from game code on every script-thread tick (after Run's work): register per-tick work (mods/features).
using TickFn = void (*)();
void SetTick(TickFn fn);
// Which script contexts our work may be pinned to (called on interpreter threads, concurrently: must be cheap and
// thread-safe). nullptr = any context with a script id.
using PinFilterFn = bool (*)(uintptr_t ctx);
void SetPinFilter(PinFilterFn fn);
// Script id of the script our tick runs in (title's own notion, used for entity ownership); script thread only.
uint32_t CurrentScriptId();
// The title's static TLS block on the calling thread (the host's slot, read from its thunk); 0 if unknown.
uintptr_t TitleTlsBlock();

}  // namespace script
