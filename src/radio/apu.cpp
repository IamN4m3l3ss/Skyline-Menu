#include "radio/apu.h"

#include "core/core.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <thread>

namespace apu {

// AudioApi (PengVIn mod ABI 1.4, Host.audio): [0] ctx ... [20] register_apu_tap, [21] unregister_apu_tap.
// The tap's second argument is the stream id (the ABI names it rate; pengvin-hle apu.rs passes command.id.stream).
using TapFn = void (*)(uintptr_t user, uint32_t stream, uint16_t channels, float* samples, size_t frames);
using RegFn = uint64_t (*)(uintptr_t ctx, TapFn fn, uintptr_t user);
using UnregFn = bool (*)(uintptr_t ctx, uint64_t handle);

constexpr int kSlots = 512;
struct Stat {
    uint32_t id = 0;
    bool used = false;
    uint16_t channels = 0;
    uint64_t calls = 0, frames = 0;
    double energy = 0, first = 0, last = 0;
    uint64_t windowFrames = 0;
    double windowEnergy = 0, windowStart = 0;
    uint64_t lastFrames = 0;
    double lastEnergy = 0, lastSpan = 0;
};
static Stat g_stats[kSlots];
static std::mutex g_mutex;
static std::atomic<int> g_inside{0};
static std::atomic<bool> g_on{false};
static std::atomic<int64_t> g_mute{-1};
static uint64_t g_handle = 0;

static void Tap(uintptr_t, uint32_t stream, uint16_t channels, float* s, size_t frames) {
    g_inside.fetch_add(1, std::memory_order_acquire);
    if (g_on.load(std::memory_order_relaxed) && s && channels && frames) {
        const size_t n = frames * channels;
        double e = 0;
        for (size_t i = 0; i < n; ++i)
            e += double(s[i]) * s[i];
        if (g_mute.load(std::memory_order_relaxed) == int64_t(stream))
            for (size_t i = 0; i < n; ++i)
                s[i] = 0;
        const double now = core::Now();
        std::lock_guard lock(g_mutex);
        Stat* st = nullptr;
        for (int k = 0; k < kSlots; ++k) {
            Stat& c = g_stats[(stream * 2654435761u + k) % kSlots];
            if (!c.used || c.id == stream) {
                st = &c;
                break;
            }
        }
        if (st) {
            if (!st->used) {
                st->used = true;
                st->id = stream;
                st->first = st->windowStart = now;
            }
            st->channels = channels;
            st->calls++;
            st->frames += frames;
            st->energy += e;
            st->last = now;
            st->windowFrames += frames;
            st->windowEnergy += e / double(channels);
            if (now - st->windowStart >= 1.0) {  // a one-second window: frames a second, level
                st->lastFrames = st->windowFrames;
                st->lastEnergy = st->windowEnergy;
                st->lastSpan = now - st->windowStart;
                st->windowFrames = 0;
                st->windowEnergy = 0;
                st->windowStart = now;
            }
        }
    }
    g_inside.fetch_sub(1, std::memory_order_release);
}

void Start() {
    void* const* a = core::Pv().audio;
    if (!a[0] || !a[20]) {
        LOG_W("apu: the host has no audio taps");
        return;
    }
    g_on = true;
    g_handle = reinterpret_cast<RegFn>(a[20])(reinterpret_cast<uintptr_t>(a[0]), Tap, 0);
    if (!g_handle) {
        g_on = false;
        LOG_W("apu: the host refused the tap (all tap places taken)");
        return;
    }
    LOG_I("apu: tap registered (%llu)", (unsigned long long)g_handle);
}

void Stop() {
    g_on = false;
    if (!g_handle)
        return;
    void* const* a = core::Pv().audio;
    const bool ok = reinterpret_cast<UnregFn>(a[21])(reinterpret_cast<uintptr_t>(a[0]), g_handle);
    g_handle = 0;
    // The host copies a tap's entry under its lock and calls it after: a call may still start just after this.
    for (int i = 0; i < 40 && g_inside.load(std::memory_order_acquire) > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    LOG_I("apu: tap removed (%s)", ok ? "ok" : "the host didn't know it");
}

void Mute(int64_t stream) {
    g_mute = stream;
    LOG_I("apu: muting stream %lld", (long long)stream);
}

std::string Streams(double seconds) {
    const double now = core::Now();
    std::string out = "[";
    std::lock_guard lock(g_mutex);
    for (const Stat& c : g_stats) {
        if (!c.used || now - c.last > seconds)
            continue;
        const double perSec = c.lastSpan > 0 ? c.lastFrames / c.lastSpan : 0;
        const double rms = c.lastFrames ? std::sqrt(c.lastEnergy / double(c.lastFrames)) : 0;
        char buf[256];
        snprintf(buf, sizeof buf,
                 "%s{\"id\":%u,\"channels\":%u,\"frames_per_s\":%.0f,\"db\":%.1f,\"age_s\":%.1f,\"since_s\":%.1f}",
                 out.size() > 1 ? "," : "", c.id, c.channels, perSec, rms > 0 ? 20 * std::log10(rms) : -200.0,
                 now - c.last, now - c.first);
        out += buf;
    }
    return out + "]";
}

}  // namespace apu
