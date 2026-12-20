#include "radio/apu.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/mem.h"
#include "radio/radio.h"

#include <algorithm>
#include <atomic>
#include <unordered_map>
#include <cstring>
#include <vector>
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

// Skyline Station's streams ("carriers": the game streams a stock song for our station, we write over it). One of them,
// the primary, gets our music; others of the station (a song starting while the last one ends) get silence.
struct Carrier {
    uint32_t stream;
    float gain;  // the song's headroom, which the game takes off later (voice +0xEC, dB; desktop-radio's finding)
};
static std::mutex g_carrierMu;
static std::vector<Carrier> g_carriers;
static int64_t g_primary = -1;   // g_carrierMu
static double g_primarySeen = 0;  // g_carrierMu
static std::atomic<double> g_statsUntil{0};
static std::atomic<uint64_t> g_written{0}, g_repeats{0};

// EQ (2026-12-22): low shelf 120 Hz, peak 1 kHz, high shelf 8 kHz (RBJ cookbook), on our music and, if chosen, on every
// station's streams. Filter memory per stream in a thread_local map: PengVIn decodes each stream on one fixed worker.
struct Bq {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
};
struct Eq {
    Bq band[3];
    bool on = false, all = false;
};
static std::mutex g_eqMu;
static Eq g_eq;
static std::atomic<uint32_t> g_eqVer{1};
static std::vector<uint32_t> g_radio;  // every station's streams, sorted (g_carrierMu)

static Bq Shelf(bool high, double f0, double db) {
    const double A = std::pow(10.0, db / 40.0), w = 2 * M_PI * f0 / 48000.0, c = std::cos(w);
    const double al = std::sin(w) / 2 * std::sqrt(2.0), k = 2 * std::sqrt(A) * al;  // slope 1
    double b0, b1, b2, a0, a1, a2;
    if (!high) {
        b0 = A * ((A + 1) - (A - 1) * c + k), b1 = 2 * A * ((A - 1) - (A + 1) * c), b2 = A * ((A + 1) - (A - 1) * c - k);
        a0 = (A + 1) + (A - 1) * c + k, a1 = -2 * ((A - 1) + (A + 1) * c), a2 = (A + 1) + (A - 1) * c - k;
    } else {
        b0 = A * ((A + 1) + (A - 1) * c + k), b1 = -2 * A * ((A - 1) + (A + 1) * c), b2 = A * ((A + 1) + (A - 1) * c - k);
        a0 = (A + 1) - (A - 1) * c + k, a1 = 2 * ((A - 1) - (A + 1) * c), a2 = (A + 1) - (A - 1) * c - k;
    }
    return {float(b0 / a0), float(b1 / a0), float(b2 / a0), float(a1 / a0), float(a2 / a0)};
}
static Bq Peak(double f0, double q, double db) {
    const double A = std::pow(10.0, db / 40.0), w = 2 * M_PI * f0 / 48000.0, c = std::cos(w), al = std::sin(w) / (2 * q);
    const double a0 = 1 + al / A;
    return {float((1 + al * A) / a0), float(-2 * c / a0), float((1 - al * A) / a0), float(-2 * c / a0), float((1 - al / A) / a0)};
}

void SetEq(float bass, float mid, float treble, bool allStations) {
    Eq e;
    e.band[0] = Shelf(false, 120, bass), e.band[1] = Peak(1000, 0.9, mid), e.band[2] = Shelf(true, 8000, treble);
    e.on = bass != 0 || mid != 0 || treble != 0;
    e.all = allStations;
    std::lock_guard lk(g_eqMu);
    g_eq = e;
    g_eqVer.fetch_add(1, std::memory_order_release);
}

static void ApplyEq(uint32_t stream, uint16_t channels, float* s, size_t frames, bool ours) {
    thread_local Eq eq;
    thread_local uint32_t ver = 0;
    if (uint32_t v = g_eqVer.load(std::memory_order_acquire); v != ver) {
        std::lock_guard lk(g_eqMu);
        eq = g_eq, ver = v;
    }
    if (!eq.on || (!ours && !eq.all))
        return;
    struct State {
        float z[3][2][2] = {};
    };
    thread_local std::unordered_map<uint32_t, State> states;
    if (states.size() > 512)
        states.clear();
    State& st = states[stream];
    const uint16_t used = std::min<uint16_t>(channels, 2);
    for (size_t i = 0; i < frames; i++)
        for (uint16_t c = 0; c < used; c++) {
            float x = s[i * channels + c];
            for (int b = 0; b < 3; b++) {
                const Bq& q = eq.band[b];
                float* z = st.z[b][c];
                float y = q.b0 * x + z[0];
                z[0] = q.b1 * x - q.a1 * y + z[1];
                z[1] = q.b2 * x - q.a2 * y;
                x = y;
            }
            s[i * channels + c] = x;
        }
}

// Returns true if the stream is one of ours (then it now holds our music or silence).
static bool Carry(uint32_t stream, uint16_t channels, float* s, size_t frames, bool& radio) {
    float gain = 0;
    bool primary = false;
    {
        std::lock_guard lk(g_carrierMu);
        radio = std::binary_search(g_radio.begin(), g_radio.end(), stream);
        auto it = std::find_if(g_carriers.begin(), g_carriers.end(), [&](const Carrier& c) { return c.stream == stream; });
        if (it == g_carriers.end())
            return false;
        const double now = core::Now();
        if (g_primary == int64_t(stream) || now - g_primarySeen > 0.15) {
            if (g_primary != int64_t(stream))
                g_primary = stream;
            g_primarySeen = now;
            primary = true;
        }
        gain = it->gain;
    }
    if (!primary) {
        std::fill(s, s + frames * channels, 0.0f);
        return true;
    }
    // A packet the game decodes again (same decoded audio) gets the same music again, not the next piece: else ours
    // jumps ahead (heard as skipping). Fingerprint = FNV-1a of the original samples; silent packets aren't kept.
    uint64_t h = 0xcbf29ce484222325ull;
    bool silent = true;
    for (size_t i = 0; i < frames * channels; i++) {
        uint32_t bits;
        std::memcpy(&bits, &s[i], 4);
        silent = silent && (bits & 0x7FFFFFFF) == 0;
        h = (h ^ bits) * 0x100000001b3ull;
    }
    h ^= uint64_t(frames) << 48 ^ uint64_t(stream) << 32;
    thread_local struct Seen {
        uint64_t hash = 0;
        std::vector<float> pcm;
    } seen[256];
    thread_local unsigned next = 0;
    if (!silent)
        for (const Seen& e : seen)
            if (e.hash == h && e.pcm.size() == frames * channels) {
                std::memcpy(s, e.pcm.data(), frames * channels * 4);
                g_repeats.fetch_add(frames, std::memory_order_relaxed);
                return true;
            }
    if (!radio::ReadForGame(s, channels, frames, gain)) {
        std::fill(s, s + frames * channels, 0.0f);
        return true;
    }
    g_written.fetch_add(frames, std::memory_order_relaxed);
    if (!silent) {
        Seen& e = seen[next++ % 256];
        e.hash = h;
        e.pcm.assign(s, s + frames * channels);
    }
    return true;
}

static void Tap(uintptr_t, uint32_t stream, uint16_t channels, float* s, size_t frames) {
    g_inside.fetch_add(1, std::memory_order_acquire);
    if (g_on.load(std::memory_order_relaxed) && s && channels && frames) {
        bool radio = false;
        bool ours = Carry(stream, channels, s, frames, radio);
        if (ours || radio)
            ApplyEq(stream, channels, s, frames, ours);
    }
    if (g_on.load(std::memory_order_relaxed) && s && channels && frames &&
        core::Now() < g_statsUntil.load(std::memory_order_relaxed)) {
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

bool Ready() { return g_handle != 0; }

uint64_t Written() { return g_written.load(); }
uint64_t Repeats() { return g_repeats.load(); }

// Script thread, every frame. Voices: +0x34 u16 = their station's sound id (station +0x8), +0x60 decoder (its +0x5B58 =
// the stream id the tap sees), +0xEC headroom in dB. Ours (sound id `ours`, 0 = none) get our music; those of `stations`
// get the EQ if it is on for all stations.
size_t Scan(uint16_t ours, const std::vector<uint16_t>& stations) {
    std::vector<Carrier> found;
    std::vector<uint32_t> radio;
    uintptr_t pool = 0;
    uint32_t count = 0, step = 0;
    if ((ours || !stations.empty()) && mem::Rd(addr::voice_pool.at, pool) && pool && mem::Rd(addr::voice_count.at, count) &&
        mem::Rd(addr::voice_step.at, step) && count && count <= 8192 && step >= 0xF0 && step <= 0x1000) {
        std::vector<uint8_t> bits((count + 7) / 8);
        if (mem::Read(addr::voice_bits.at, bits.data(), bits.size()))
            for (uint32_t i = 0; i < count; i++) {
                if (!(bits[i / 8] >> (i % 8) & 1))
                    continue;
                uint8_t v[0xF0];
                if (!mem::Read(pool + uintptr_t(i) * step, v, sizeof v))
                    continue;
                uintptr_t vt, dec;
                uint16_t sid;
                float headroom;
                std::memcpy(&vt, v, 8), std::memcpy(&sid, v + 0x34, 2), std::memcpy(&dec, v + 0x60, 8);
                std::memcpy(&headroom, v + 0xEC, 4);
                uint32_t stream = 0;
                if (vt != addr::voice_vtable.at || sid == 0xFFFF || !dec)
                    continue;
                const bool mine = ours && sid == ours;
                if (!mine && std::find(stations.begin(), stations.end(), sid) == stations.end())
                    continue;
                if (!mem::Rd(dec + 0x5B58, stream))
                    continue;
                radio.push_back(stream);
                if (!mine || found.size() >= 4)
                    continue;
                if (!std::isfinite(headroom) || headroom < -24 || headroom > 24)
                    headroom = 0;
                found.push_back({stream, std::pow(10.0f, headroom / 20.0f)});
            }
    }
    std::sort(radio.begin(), radio.end());
    std::lock_guard lk(g_carrierMu);
    g_radio = std::move(radio);
    bool same = found.size() == g_carriers.size() &&
                std::equal(found.begin(), found.end(), g_carriers.begin(),
                           [](const Carrier& a, const Carrier& b) { return a.stream == b.stream && a.gain == b.gain; });
    if (!same) {
        std::string list;
        for (auto& c : found)
            list += (list.empty() ? "" : ", ") + std::to_string(c.stream) + " (x" + std::to_string(c.gain).substr(0, 4) + ")";
        LOG_I("apu: Skyline Station streams: %s", list.empty() ? "none" : list.c_str());
        g_carriers = std::move(found);
    }
    return g_carriers.size();
}

void Mute(int64_t stream) {
    g_statsUntil = core::Now() + 60;
    g_mute = stream;
    LOG_I("apu: muting stream %lld", (long long)stream);
}

std::string Streams(double seconds) {
    g_statsUntil = core::Now() + 60;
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
