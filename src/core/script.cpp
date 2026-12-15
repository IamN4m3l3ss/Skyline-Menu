#include "core/script.h"

#include "core/core.h"
#include "core/probe.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace script {
namespace {

// The script VM interpreter (rage scrThread run loop) in 1.0.2.1: 30,299 bytes at title+0x3DE2550 (VISE profile
// "script_tick"); rcx = the script thread context, whose byte at +0x10 is 1 while it runs (its first check).
// Signature: prologue + the first instructions with relative displacements wildcarded; unique in .text.
constexpr const char* kInterpreterSig =
    "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC D8 04 00 00 C5 F9 7F B4 24 C0 04 00 00 80 79 10 01 "
    "0F 85 ?? ?? ?? ?? 48 8B 41 48 48 89 CD C4 E2 79 79 35 ?? ?? ?? ?? 48 8B 08 48 8B 40 08";
constexpr uint32_t kPrologueLen = 19;  // push r15..rbx, sub rsp,0x4D8: handed to the loader as expected bytes

struct Task {
    std::function<void()> fn;
    HANDLE done = nullptr;
    std::atomic<bool> ran{false};
    ~Task() {
        if (done)
            CloseHandle(done);
    }
};

std::mutex g_mutex;  // queue
std::deque<std::shared_ptr<Task>> g_queue;
std::atomic<bool> g_pending{false};
std::atomic<TickFn> g_tick{nullptr};
int32_t g_slot = -1;
uintptr_t g_target = 0;
std::string g_why = "not initialised";
std::atomic<uint64_t> g_ticks{0}, g_runningTicks{0}, g_tasksRun{0};
std::atomic<DWORD> g_lastTid{0};
std::atomic<uint64_t> g_tidChanges{0}, g_busySkips{0};
// Tasks and the tick never run twice at once: several interpreter threads, or the interpreter re-entered from inside
// a native we call, would otherwise run them in parallel (seen 2026-12-12: one spawn submitted twice).
std::atomic<bool> g_busy{false};
// All Skyline work runs inside one script (the "pinned" script thread context): entities made mission entities belong
// to the script running at that moment, and only that script can delete them. Running on whichever script happened
// to tick left spawned/preview vehicles undeletable (2026-12-12 22:19). A new context is pinned only when the pinned
// one has not run for 1 s (its script ended or waits long).
std::atomic<uintptr_t> g_pinned{0};
std::atomic<double> g_pinnedSeen{0};
std::atomic<uint64_t> g_pinChanges{0};
std::atomic<uint32_t> g_pinnedId{0}, g_tickId{0};
// Set by features: whether a script context suits us (e.g. its program has the vehicle create task type). The pin
// moves once from an unsuitable context to the first suitable one that runs, then stays.
std::atomic<PinFilterFn> g_pinFilter{nullptr};
std::atomic<bool> g_pinnedSuits{false};
std::atomic<uint64_t> g_tickIdZero{0};

// The script id the game uses for ownership: [[ctx+8]+0x348] (title+0x4F61F00 reads it through the current-script
// record, which title+0x3DE1F10 sets to the interpreter's rcx). Some contexts have an all-zero record there (id 0 =
// "no script": nothing can be owned or deleted from them), so only contexts with an id are pinned.
uint32_t ScriptIdOf(uintptr_t ctx) {
    uintptr_t thread = 0;
    uint32_t id = 0;
    if (!probe::Read(ctx + 8, &thread, 8) || thread < 0x10000)
        return 0;
    if (!probe::Read(thread + 0x348, &id, 4))
        return 0;
    return id;
}
// What the game thinks the current script is when our tick runs: title TLS block (TLS index 0, gs:0x58 -> [0]) +0x1478
// -> record, [record+8] = script thread context (title+0x4F61F00). Ownership checks (DELETE_VEHICLE's
// title+0x1D291E0, mission entities) use that, not the context the interpreter is about to run.
std::atomic<uint64_t> g_curMatch{0}, g_curOther{0}, g_curNone{0};
std::atomic<uintptr_t> g_curLast{0};

// LARP maps the title as a DLL, so its TLS index is not 0: every title `mov r64, gs:[0x58]` became a call to a thunk
// returning gs:[0x58] + 8*index (larp-loader tls.rs). The slot offset is read from that thunk, reached through the
// patched load in title+0x4F61F00 (the game's "current script id" helper), after checking both byte sequences.
std::atomic<int> g_tlsSlot{-2};  // -2 unresolved, -1 failed, else byte offset into the TLS array
std::string g_tlsWhy;

void ResolveTitleTls() {
    probe::Module t;
    if (!probe::Title(t)) {
        g_tlsWhy = "no title image";
        g_tlsSlot = -1;
        return;
    }
    uintptr_t at = t.base + 0x4F61F00;
    static const uint8_t kShipped[] = {0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0, 0x48, 0x8B, 0x00,
                                       0x48, 0x8B, 0x90, 0x78, 0x14, 0x00, 0x00};
    uint8_t shipped[sizeof kShipped], live[sizeof kShipped], thunk[17];
    if (!probe::PristineRead(at, shipped, sizeof shipped) || memcmp(shipped, kShipped, sizeof kShipped) != 0) {
        g_tlsWhy = "title+0x4F61F00 is not the expected current-script helper";
        g_tlsSlot = -1;
        return;
    }
    if (!probe::Read(at, live, sizeof live) || live[0] != 0xE8 || memcmp(live + 9, kShipped + 9, 10) != 0) {
        g_tlsWhy = "the TLS load at title+0x4F61F00 is not LARP's call form";
        g_tlsSlot = -1;
        return;
    }
    int32_t rel;
    memcpy(&rel, live + 1, 4);
    uintptr_t th = at + 5 + intptr_t(rel);
    static const uint8_t kThunk[] = {0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0, 0x48, 0x8D, 0x80};
    if (!probe::Read(th, thunk, sizeof thunk) || memcmp(thunk, kThunk, sizeof kThunk) != 0 || thunk[16] != 0xC3) {
        g_tlsWhy = "LARP's TLS thunk has unexpected bytes";
        g_tlsSlot = -1;
        return;
    }
    int32_t off;
    memcpy(&off, thunk + 12, 4);
    if (off < 0 || off > 0x1000 || off % 8) {
        g_tlsWhy = "LARP's TLS thunk offset out of range";
        g_tlsSlot = -1;
        return;
    }
    g_tlsSlot = off;
}

uintptr_t CurrentScriptCtx() {
    int slot = g_tlsSlot.load(std::memory_order_relaxed);
    if (slot == -2) {
        ResolveTitleTls();
        slot = g_tlsSlot.load();
    }
    if (slot < 0)
        return 0;
    uintptr_t tlsArray = __readgsqword(0x58);
    if (!tlsArray)
        return 0;
    uintptr_t block = *reinterpret_cast<uintptr_t*>(tlsArray + slot);
    if (!block)
        return 0;
    // title+0x3DE1F10, the only way into the interpreter, stores the object it passes as rcx here for the run.
    return *reinterpret_cast<uintptr_t*>(block + 0x1478);
}
std::atomic<double> g_firstTick{0}, g_lastTaskTick{0};

void OnTick(void*, const SkyPreCallRegs* regs) {
    g_ticks.fetch_add(1, std::memory_order_relaxed);
    // The interpreter itself reads [rcx+0x10] first, so rcx is a readable script thread context here.
    if (*reinterpret_cast<const volatile uint8_t*>(regs->rcx + 0x10) != 1)
        return;
    if (g_runningTicks.fetch_add(1, std::memory_order_relaxed) == 0)
        g_firstTick = core::Host()->Now();
    {
        double now = core::Host()->Now();
        uintptr_t ctx = regs->rcx, pinned = g_pinned.load(std::memory_order_relaxed);
        if (ctx != pinned) {
            PinFilterFn filter = g_pinFilter.load(std::memory_order_acquire);
            bool fresh = pinned && now - g_pinnedSeen.load(std::memory_order_relaxed) < 1.0;
            if (fresh && (!filter || g_pinnedSuits.load(std::memory_order_relaxed)))
                return;
            uint32_t id = ScriptIdOf(ctx);
            if (!id)
                return;
            bool suits = !filter || filter(ctx);
            if (fresh && !suits)
                return;  // keep the current pin until a suitable script runs
            if (!g_pinned.compare_exchange_strong(pinned, ctx))
                return;
            g_pinnedId.store(id, std::memory_order_relaxed);
            g_pinnedSuits.store(suits, std::memory_order_relaxed);
            g_pinChanges.fetch_add(1, std::memory_order_relaxed);
        }
        g_pinnedSeen.store(now, std::memory_order_relaxed);
    }
    {
        uintptr_t cur = CurrentScriptCtx();
        g_curLast.store(cur, std::memory_order_relaxed);
        (cur == regs->rcx ? g_curMatch : cur ? g_curOther : g_curNone).fetch_add(1, std::memory_order_relaxed);
        uint32_t id = ScriptIdOf(regs->rcx);
        g_tickId.store(id, std::memory_order_relaxed);
        if (!id)
            g_tickIdZero.fetch_add(1, std::memory_order_relaxed);
    }
    DWORD tid = GetCurrentThreadId();
    if (g_lastTid.exchange(tid, std::memory_order_relaxed) != tid)
        g_tidChanges.fetch_add(1, std::memory_order_relaxed);
    if (g_busy.exchange(true, std::memory_order_acquire)) {
        g_busySkips.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    struct Release {
        ~Release() { g_busy.store(false, std::memory_order_release); }
    } release;
    if (g_pending.load(std::memory_order_acquire)) {
        std::deque<std::shared_ptr<Task>> work;
        {
            std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
            if (lock.owns_lock()) {
                work.swap(g_queue);
                g_pending.store(false, std::memory_order_release);
            }
        }
        for (auto& t : work) {
            t->fn();
            t->ran.store(true, std::memory_order_release);
            g_tasksRun.fetch_add(1, std::memory_order_relaxed);
            if (t->done)
                SetEvent(t->done);
        }
        if (!work.empty())
            g_lastTaskTick = core::Host()->Now();
    }
    if (TickFn f = g_tick.load(std::memory_order_acquire))
        f();
}

}  // namespace

bool Init() {
    const SkyHostApi* h = core::Host();
    if (!SKY_HOST_HAS(h, HookPreCall) || !SKY_HOST_HAS(h, HookSetHandler)) {
        g_why = "the running loader has no hook support (restart the game with the new skyline.dll)";
        LOG_W("script: %s", g_why.c_str());
        return false;
    }
    // 1. Unique signature. After a core reload the entry holds our own jmp: then the signature minus its first 5
    //    bytes must be unique, the shipped bytes there must match all of it, and the loader must already own the
    //    target (HookPreCall returns its slot; for anyone else's patch the live bytes won't match and it refuses).
    std::string sig = kInterpreterSig;
    json scan = probe::Scan("title", sig, true, 4);
    bool rehook = false;
    if (scan.value("count", 0) == 0) {
        scan = probe::Scan("title", "?? ?? ?? ?? ?? " + sig.substr(15), true, 4);
        rehook = true;
    }
    if (scan.value("count", 0) != 1) {
        g_why = "the script interpreter's signature matched " + std::to_string(scan.value("count", 0)) +
                " times (expected exactly 1: another build?)";
        LOG_W("script: %s", g_why.c_str());
        return false;
    }
    uintptr_t target = std::stoull(scan["matches"][0]["abs"].get<std::string>(), nullptr, 16);
    // 2. The shipped bytes match the whole signature; without a previous hook, the live ones equal them.
    std::vector<int> pat = probe::ParsePattern(sig);
    std::vector<uint8_t> shipped(pat.size()), live(pat.size());
    if (!probe::PristineRead(target, shipped.data(), shipped.size()) || !probe::Read(target, live.data(), live.size())) {
        g_why = "can't read the interpreter's bytes (live or shipped)";
        LOG_W("script: %s", g_why.c_str());
        return false;
    }
    for (size_t i = 0; i < pat.size(); i++)
        if (pat[i] >= 0 && shipped[i] != uint8_t(pat[i])) {
            g_why = "the shipped bytes at the interpreter don't match its signature";
            LOG_W("script: %s", g_why.c_str());
            return false;
        }
    if (!rehook && memcmp(live.data(), shipped.data(), live.size()) != 0) {
        g_why = "the script interpreter's entry differs from the shipped image (patched by someone else?)";
        LOG_W("script: %s", g_why.c_str());
        return false;
    }
    if (rehook && live[0] != 0xE9) {
        g_why = "the interpreter's entry is patched, and not with a jmp";
        LOG_W("script: %s", g_why.c_str());
        return false;
    }
    // 3. Nothing branches into the bytes the jump replaces (target+1 .. +18).
    if (!rehook) {
        json xr = probe::XrefsTo(target + 1, kPrologueLen - 1, 4);
        if (xr.value("count", 0) != 0) {
            g_why = "code branches into the interpreter's prologue: " + xr["xrefs"].dump();
            LOG_W("script: %s", g_why.c_str());
            return false;
        }
    }
    char err[512] = {};
    int32_t slot = h->HookPreCall(target, shipped.data(), kPrologueLen, "script interpreter", err, sizeof(err));
    if (slot < 0) {
        g_why = std::string("hook refused: ") + err;
        LOG_W("script: %s", g_why.c_str());
        return false;
    }
    g_slot = slot;
    g_target = target;
    if (!h->HookSetHandler(slot, OnTick, nullptr)) {
        g_why = "could not set the tick handler";
        LOG_W("script: %s", g_why.c_str());
        g_slot = -1;
        return false;
    }
    g_why.clear();
    LOG_I("script: tick on the interpreter at %s (slot %d%s)", probe::Describe(target).c_str(), slot,
          rehook ? ", re-attached after a core reload" : "");
    return true;
}

void Shutdown() {
    if (g_slot >= 0)
        core::Host()->HookSetHandler(g_slot, nullptr, nullptr);
    g_slot = -1;
    g_tick = nullptr;
    std::lock_guard<std::mutex> lock(g_mutex);
    for (auto& t : g_queue)
        if (t->done)
            SetEvent(t->done);  // waiters return (as not run)
    g_queue.clear();
}

bool Available(std::string* why) {
    if (why)
        *why = g_why;
    return g_slot >= 0;
}

json Status() {
    double now = core::Host()->Now();
    json j{{"available", g_slot >= 0},
           {"ticks", g_ticks.load()},
           {"running_ticks", g_runningTicks.load()},
           {"tasks_run", g_tasksRun.load()},
           {"script_thread_id", g_lastTid.load()},
           {"thread_changes", g_tidChanges.load()},
           {"busy_skips", g_busySkips.load()},
           {"pinned_context", g_pinned.load()},
           {"pin_changes", g_pinChanges.load()},
           {"pinned_script_id", g_pinnedId.load()},
           {"pinned_suits", g_pinnedSuits.load()},
           {"script_id_at_tick", g_tickId.load()},
           {"ticks_with_id_0", g_tickIdZero.load()},
           {"current_script_matches", g_curMatch.load()},
           {"current_script_other", g_curOther.load()},
           {"current_script_none", g_curNone.load()},
           {"current_script_last", g_curLast.load()},
           {"title_tls_slot", g_tlsSlot.load()}};
    if (g_slot >= 0)
        j["interpreter"] = probe::Describe(g_target);
    else
        j["why"] = g_why;
    if (g_firstTick.load() > 0)
        j["first_running_tick_s_ago"] = now - g_firstTick.load();
    return j;
}

bool Run(std::function<void()> fn, int timeoutMs, std::string& err) {
    if (g_slot < 0) {
        err = "script thread unavailable: " + g_why;
        return false;
    }
    auto t = std::make_shared<Task>();
    t->fn = std::move(fn);
    t->done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_queue.push_back(t);
        g_pending.store(true, std::memory_order_release);
    }
    if (WaitForSingleObject(t->done, DWORD(timeoutMs)) != WAIT_OBJECT_0) {
        err = "no running script tick within " + std::to_string(timeoutMs) +
              " ms (still loading, paused, or in a menu?); the call may still run later";
        return false;
    }
    if (!t->ran.load(std::memory_order_acquire)) {
        err = "cancelled (core shutting down)";
        return false;
    }
    return true;
}

bool Post(std::function<void()> fn) {
    if (g_slot < 0)
        return false;
    auto t = std::make_shared<Task>();
    t->fn = std::move(fn);
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_queue.size() >= 256)
        return false;
    g_queue.push_back(std::move(t));
    g_pending.store(true, std::memory_order_release);
    return true;
}

void SetTick(TickFn fn) { g_tick.store(fn, std::memory_order_release); }
void SetPinFilter(PinFilterFn fn) {
    g_pinnedSuits.store(false);
    g_pinFilter.store(fn, std::memory_order_release);
}

// The id the game gives the running script (what title+0x4F61E80 returns), read from the current-script record.
// Only meaningful on the script thread inside our tick; 0 if unknown.
// The title's TLS block on this OS thread (script thread only; 0 if the TLS slot is unknown).
uintptr_t TitleTlsBlock() {
    int slot = g_tlsSlot.load(std::memory_order_relaxed);
    if (slot == -2) {
        ResolveTitleTls();
        slot = g_tlsSlot.load();
    }
    if (slot < 0)
        return 0;
    uintptr_t tlsArray = __readgsqword(0x58);
    uintptr_t block = 0;
    if (!tlsArray || !probe::Read(tlsArray + slot, &block, 8))
        return 0;
    return block;
}

uint32_t CurrentScriptId() {
    uintptr_t cur = CurrentScriptCtx();
    return cur ? ScriptIdOf(cur) : 0;
}

}  // namespace script
