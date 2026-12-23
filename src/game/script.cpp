#include "game/script.h"

#include "core/core.h"
#include "game/mem.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>

namespace script {
namespace {

struct Task {
    std::function<void()> fn;
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    std::string err;  // what fn threw
};
std::mutex g_mutex;
std::deque<std::shared_ptr<Task>> g_queue;
std::atomic<FrameFn> g_frame{nullptr};
std::atomic<PinFilterFn> g_filter{nullptr};

// The pinned script: kept while it keeps running (seen within a second); a suitable one replaces an unsuitable one.
std::atomic<uintptr_t> g_pinned{0};
std::atomic<bool> g_pinnedSuits{false};
std::atomic<double> g_pinnedSeen{-10};
std::atomic<bool> g_busy{false};
std::atomic<uint64_t> g_steps{0}, g_skips{0}, g_pins{0};  // scripts run on several threads at once: one frame of ours at a time
thread_local uintptr_t g_context = 0;

void RunTask(Task& t) {
    std::string err;
    try {
        t.fn();
    } catch (const std::exception& e) {
        err = e.what()[0] ? e.what() : "exception";
        core::Caught("queued work");
    } catch (...) {
        err = "exception";
        core::Caught("queued work");
    }
    std::lock_guard lock(t.m);
    t.err = std::move(err);
    t.done = true;
    t.cv.notify_all();
}

// Queued work, then (unless stopping) the features' frame. Skipped while another thread is inside.
void Step(uintptr_t ctx, bool stopping) {
    if (g_busy.exchange(true, std::memory_order_acquire)) {
        g_skips.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    struct Busy {  // over on every way out, or no frame of ours would run again
        ~Busy() {
            g_context = 0;
            g_busy.store(false, std::memory_order_release);
        }
    } busy;
    g_steps.fetch_add(1, std::memory_order_relaxed);
    g_context = ctx;
    std::deque<std::shared_ptr<Task>> work;
    {
        std::lock_guard lock(g_mutex);
        work.swap(g_queue);
    }
    for (auto& t : work)
        RunTask(*t);
    if (FrameFn f = g_frame.load(std::memory_order_acquire); f && !stopping)
        core::Guard("features", f);
}

}  // namespace

bool Post(std::function<void()> fn) {
    std::lock_guard lock(g_mutex);
    if (g_queue.size() > 256)
        return false;
    auto t = std::make_shared<Task>();
    t->fn = std::move(fn);
    g_queue.push_back(std::move(t));
    return true;
}

bool Run(std::function<void()> fn, int timeoutMs, std::string& err) {
    auto t = std::make_shared<Task>();
    t->fn = std::move(fn);
    {
        std::lock_guard lock(g_mutex);
        g_queue.push_back(t);
    }
    std::unique_lock lock(t->m);
    if (!t->cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return t->done; })) {
        err = "no game script tick within " + std::to_string(timeoutMs) + " ms (loading, paused or in a menu?); it may still run later";
        return false;
    }
    err = t->err;
    return err.empty();
}

void SetPinFilter(PinFilterFn fn) {
    g_pinnedSuits.store(false);
    g_filter.store(fn, std::memory_order_release);
}

uintptr_t Context() { return g_context; }

uint32_t IdOf(uintptr_t ctx) {
    uintptr_t thread = 0;
    uint32_t id = 0;
    return ctx && mem::Rd(ctx + 8, thread) && mem::Rd(thread + 0x348, id) ? id : 0;
}

void Tick(bool stopping) {
    if (core::Now() - g_pinnedSeen.load(std::memory_order_relaxed) > 1.0)
        Step(0, stopping);  // no game script running (loading?): queued work still gets done
}

bool OnScript(uintptr_t ctx, bool stopping) {
    uint8_t state = 0;  // 1 while the script runs (the interpreter reads it first)
    if (!mem::Rd(ctx + 0x10, state) || state != 1)
        return true;
    const double now = core::Now();
    uintptr_t pinned = g_pinned.load(std::memory_order_relaxed);
    if (ctx != pinned) {
        const PinFilterFn filter = g_filter.load(std::memory_order_acquire);
        const bool fresh = pinned && now - g_pinnedSeen.load(std::memory_order_relaxed) < 1.0;
        if (fresh && (!filter || g_pinnedSuits.load(std::memory_order_relaxed)))
            return true;
        if (!IdOf(ctx))
            return true;  // not a running script with an id
        const bool suits = !filter || filter(ctx);
        if (fresh && !suits)
            return true;  // keep the current pin until a suitable script runs
        if (!g_pinned.compare_exchange_strong(pinned, ctx))
            return true;
        g_pinnedSuits.store(suits, std::memory_order_relaxed);
        g_pins.fetch_add(1, std::memory_order_relaxed);
        LOG_D("script: pinned context 0x%llx (id %u%s)", (unsigned long long)ctx, IdOf(ctx), suits ? "" : ", no suitable one yet");
    }
    g_pinnedSeen.store(now, std::memory_order_relaxed);
    Step(ctx, stopping);
    return true;  // the pin has to see every script
}

void SetFrame(FrameFn fn) { g_frame.store(fn, std::memory_order_release); }

std::string Describe() {
    const uintptr_t p = g_pinned.load();
    char b[256];
    snprintf(b, sizeof b, "pinned 0x%llx (id %u, %s), seen %.2f s ago, %llu pins, %llu frames run, %llu skipped (busy)",
             (unsigned long long)p, p ? IdOf(p) : 0, g_pinnedSuits.load() ? "suits" : "no suitable one",
             core::Now() - g_pinnedSeen.load(), (unsigned long long)g_pins.load(), (unsigned long long)g_steps.load(),
             (unsigned long long)g_skips.load());
    return b;
}

}  // namespace script
