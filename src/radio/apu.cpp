#include "radio/apu.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/mem.h"
#include "radio/eq.h"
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
    uint32_t start;  // the mixer tick its song started at (voice +0xD0; 256 frames a tick)
    float gain;  // the song's headroom, which the game takes off later (voice +0xEC, dB; desktop-radio's finding)
};
static std::mutex g_carrierMu;
static std::vector<Carrier> g_carriers;
static std::atomic<double> g_statsUntil{0};
static std::atomic<uint64_t> g_written{0}, g_repeats{0};

// EQ (2026-12-22): any number of biquads (RBJ cookbook) and a preamp: the 10-band graphic EQ and an AutoEQ preset
// (radio/eq.h), on our music and, if chosen, on every station's streams. Then a soft limiter. Filter memory per stream
// in a thread_local map: PengVIn decodes each stream on one fixed worker.
struct Bq {
    float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
};
struct Eq {
    std::vector<Bq> filters;
    float preamp = 1;
    bool on = false, all = false;
};
static std::mutex g_eqMu;
static Eq g_eq;
static std::atomic<uint32_t> g_eqVer{1};
static std::vector<uint32_t> g_radio;  // every station's streams, sorted (g_carrierMu)

static Bq Make(const eq::Band& b) {
    const double A = std::pow(10.0, b.gain / 40.0), w = 2 * M_PI * std::min(b.fc, 23000.0) / 48000.0;
    const double c = std::cos(w), al = std::sin(w) / (2 * b.q), k = 2 * std::sqrt(A) * al;
    double b0 = 1, b1 = 0, b2 = 0, a0 = 1, a1 = 0, a2 = 0;
    switch (b.kind) {
    case 'P':
        b0 = 1 + al * A, b1 = -2 * c, b2 = 1 - al * A, a0 = 1 + al / A, a1 = -2 * c, a2 = 1 - al / A;
        break;
    case 'L':
        b0 = A * ((A + 1) - (A - 1) * c + k), b1 = 2 * A * ((A - 1) - (A + 1) * c), b2 = A * ((A + 1) - (A - 1) * c - k);
        a0 = (A + 1) + (A - 1) * c + k, a1 = -2 * ((A - 1) + (A + 1) * c), a2 = (A + 1) + (A - 1) * c - k;
        break;
    case 'H':
        b0 = A * ((A + 1) + (A - 1) * c + k), b1 = -2 * A * ((A - 1) + (A + 1) * c), b2 = A * ((A + 1) + (A - 1) * c - k);
        a0 = (A + 1) - (A - 1) * c + k, a1 = 2 * ((A - 1) - (A + 1) * c), a2 = (A + 1) - (A - 1) * c - k;
        break;
    case 'l':
        b0 = (1 - c) / 2, b1 = 1 - c, b2 = (1 - c) / 2, a0 = 1 + al, a1 = -2 * c, a2 = 1 - al;
        break;
    case 'h':
        b0 = (1 + c) / 2, b1 = -(1 + c), b2 = (1 + c) / 2, a0 = 1 + al, a1 = -2 * c, a2 = 1 - al;
        break;
    case 'N':
        b0 = 1, b1 = -2 * c, b2 = 1, a0 = 1 + al, a1 = -2 * c, a2 = 1 - al;
        break;
    }
    return {float(b0 / a0), float(b1 / a0), float(b2 / a0), float(a1 / a0), float(a2 / a0)};
}

void SetEq(const std::vector<eq::Band>& bands, float preampDb, bool allStations) {
    Eq e;
    for (const eq::Band& b : bands)
        if (b.gain != 0 || b.kind == 'l' || b.kind == 'h' || b.kind == 'N')
            e.filters.push_back(Make(b));
    e.preamp = std::pow(10.0f, preampDb / 20.0f);
    e.on = !e.filters.empty() || preampDb != 0;
    e.all = allStations;
    std::lock_guard lk(g_eqMu);
    g_eq = std::move(e);
    g_eqVer.fetch_add(1, std::memory_order_release);
}

// The meter: what our station hands the game, after everything (as heard: the song's headroom taken off).
static std::mutex g_meterMu;
static double g_mSum = 0, g_mStart = 0;
static size_t g_mN = 0;
static float g_mPeak = 0;
static uint32_t g_mClips = 0;
static float g_rmsDb = -120, g_peakDb = -120, g_lastAt = 0;
static uint32_t g_clipWin[10] = {};
static unsigned g_clipAt = 0;

static void Measure(const float* s, uint16_t channels, size_t frames, float scale, uint32_t clips) {
    double sum = 0;
    float peak = 0;
    const uint16_t used = std::min<uint16_t>(channels, 2);
    for (size_t i = 0; i < frames; i++)
        for (uint16_t c = 0; c < used; c++) {
            float x = s[i * channels + c] * scale;
            sum += double(x) * x;
            peak = std::max(peak, std::fabs(x));
        }
    const double now = core::Now();
    std::lock_guard lk(g_meterMu);
    g_mSum += sum, g_mN += frames * used, g_mPeak = std::max(g_mPeak, peak), g_mClips += clips;
    if (now - g_mStart >= 0.3) {  // a 0.3 s window
        g_rmsDb = g_mN ? float(10 * std::log10(g_mSum / double(g_mN) + 1e-12)) : -120.0f;
        g_peakDb = float(20 * std::log10(g_mPeak + 1e-9));
        g_clipWin[g_clipAt++ % 10] = g_mClips;
        g_lastAt = float(now);
        g_mSum = 0, g_mN = 0, g_mPeak = 0, g_mClips = 0, g_mStart = now;
    }
}

bool Meter(float& rmsDb, float& peakDb, uint32_t& clips) {
    std::lock_guard lk(g_meterMu);
    rmsDb = g_rmsDb, peakDb = g_peakDb;
    clips = 0;
    for (uint32_t c : g_clipWin)
        clips += c;
    return core::Now() - g_lastAt < 1.0;
}

// EQ (if on for this stream), then the limiter: soft knee from 0.9 x `ceiling`, never past `ceiling`. Returns how many
// samples were over the ceiling before it (would have clipped).
static uint32_t Finish(uint32_t stream, uint16_t channels, float* s, size_t frames, bool ours, float ceiling) {
    thread_local Eq eq;
    thread_local uint32_t ver = 0;
    if (uint32_t v = g_eqVer.load(std::memory_order_acquire); v != ver) {
        std::lock_guard lk(g_eqMu);
        eq = g_eq, ver = v;
    }
    const bool doEq = eq.on && (ours || eq.all);
    if (!doEq && !ours)
        return 0;
    struct State {
        float z[32][2][2] = {};
    };
    thread_local std::unordered_map<uint32_t, State> states;
    if (states.size() > 512)
        states.clear();
    State* st = doEq ? &states[stream] : nullptr;
    const uint16_t used = std::min<uint16_t>(channels, 2);
    const size_t nf = std::min<size_t>(eq.filters.size(), 32);
    const float knee = 0.9f * ceiling, room = 0.1f * ceiling;
    uint32_t over = 0;
    for (size_t i = 0; i < frames; i++)
        for (uint16_t c = 0; c < used; c++) {
            float x = s[i * channels + c];
            if (doEq) {
                x *= eq.preamp;
                for (size_t b = 0; b < nf; b++) {
                    const Bq& q = eq.filters[b];
                    float* z = st->z[b][c];
                    float y = q.b0 * x + z[0];
                    z[0] = q.b1 * x - q.a1 * y + z[1];
                    z[1] = q.b2 * x - q.a2 * y;
                    x = y;
                }
            }
            float a = std::fabs(x);
            if (a > ceiling)
                over++;
            if (a > knee)
                x = std::copysign(knee + room * std::tanh((a - knee) / room), x);
            s[i * channels + c] = x;
        }
    return over;
}

// Our music on one timeline (2026-12-22). At song changes the station plays several streams at once (old song fading out,
// the DJ, the new song fading in; up to 4 seen): giving only one of them our music cut it out with the old song's fade.
// Now every stream of ours gets the same music: each is anchored, when it starts, to where the most advanced running
// stream of ours is, and reads its frames from a ring of the music pulled so far. The game's fades then add up to our
// music again. A stream starting when none runs continues where the music stopped. Anchors use the clock (see Carry).
constexpr int64_t kRing = int64_t(1) << 19;  // frames (~10.9 s)
static std::mutex g_ringMu;
static std::vector<float> g_ring(size_t(kRing) * 2);
static int64_t g_head = 0;  // music frames pulled so far (g_ringMu)
static int64_t g_offset = 0;  // mixer frame - music frame (g_ringMu)
static bool g_offsetSet = false;
static int g_lineLogs = 0;
struct Timeline {
    int64_t anchor = 0, count = 0;  // music frame of the stream's frame 0; frames given
    double seen = 0, start = 0;     // last packet, first packet (clock)
    bool anchored = false;
};
static std::unordered_map<uint32_t, Timeline> g_lines;  // g_ringMu

// Returns true if the stream is one of ours (then it now holds our music, or silence); `gain` = its headroom.
static bool Carry(uint32_t stream, uint16_t channels, float* s, size_t frames, bool& radio, float& gain) {
    uint32_t start = 0;
    {
        std::lock_guard lk(g_carrierMu);
        radio = std::binary_search(g_radio.begin(), g_radio.end(), stream);
        auto it = std::find_if(g_carriers.begin(), g_carriers.end(), [&](const Carrier& c) { return c.stream == stream; });
        if (it == g_carriers.end())
            return false;
        gain = it->gain;
        start = it->start;
    }
    const double now = core::Now();
    thread_local std::vector<float> pulled;
    std::lock_guard lk(g_ringMu);
    auto line = g_lines.find(stream);
    if (line == g_lines.end()) {
        line = g_lines.emplace(stream, Timeline{0, 0, now, now}).first;
        if (g_lines.size() > 64)
            for (auto it = g_lines.begin(); it != g_lines.end();)
                it = now - it->second.seen > 10 && it->first != stream ? g_lines.erase(it) : std::next(it);
    }
    Timeline& l = line->second;
    if (!l.anchored) {
        // On the game's mixer clock (2026-12-22; by decode time it echoed: the game decodes ahead by varying amounts).
        // Voice +0xD0 = the mixer tick its song starts at (0xFFFFFFFF until the game schedules it); the mixer plays
        // 256 frames a tick, so the stream's frame k plays at mixer frame 256 x start + k. Until the start is known the
        // stream gets silence (the first moments of a fade-in). Joined mid-song (core loaded): from now on.
        uintptr_t mixer = 0;
        uint32_t tick = 0;
        const bool clock = mem::Rd(addr::audio_mixer.at, mixer) && mixer && mem::Rd(mixer + 0x1548, tick);
        const bool known = clock && start != 0xFFFFFFFFu && int64_t(start) < int64_t(tick) + 48000 / 256 * 30;
        if (known || !clock || now - l.start > 2.0) {
            int64_t mixAtCount;  // the mixer frame where this stream's next frame plays
            if (known && int64_t(start) + 2 * 48000 / 256 > int64_t(tick))
                mixAtCount = 256 * int64_t(start) + l.count;
            else
                mixAtCount = 256 * int64_t(tick);
            bool running = false;
            for (auto& [id, t] : g_lines)
                running = running || (t.anchored && now - t.seen < 0.25);
            if (!running || !g_offsetSet)
                g_offset = mixAtCount - g_head, g_offsetSet = true;  // continue where the music is
            l.anchor = mixAtCount - g_offset - l.count;
            l.anchored = true;
            if (g_lineLogs < 200) {
                g_lineLogs++;
                LOG_I("apu: stream %u on the mixer clock (song start tick %u, now %u, %lld frames silent), music frame "
                      "%lld, head %lld%s", stream, start, tick, (long long)l.count, (long long)(l.anchor + l.count),
                      (long long)g_head, running ? "" : ", none running");
            }
        } else {
            for (size_t k = 0; k < frames * channels; k++)
                s[k] = 0;
            l.count += int64_t(frames);
            l.seen = now;
            return true;
        }
    }
    if (const int64_t ahead = l.anchor + l.count - g_head; ahead > kRing / 2) {
        LOG_W("apu: stream %u is %.1f s ahead of the music, timeline moved", stream, double(ahead) / 48000);
        g_offset += ahead;
        for (auto& [id, t] : g_lines)
            t.anchor -= ahead;
    }
    const int64_t from = l.anchor + l.count, to = from + int64_t(frames);
    if (to > g_head) {  // new music from the engine
        const size_t n = size_t(to - g_head);
        pulled.resize(n * 2);
        if (!radio::ReadForGame(pulled.data(), 2, n, 1.0f))
            std::fill(pulled.begin(), pulled.end(), 0.0f);
        else
            g_written.fetch_add(n, std::memory_order_relaxed);
        for (size_t k = 0; k < n; k++) {
            const size_t r = size_t((g_head + int64_t(k)) & (kRing - 1)) * 2;
            g_ring[r] = pulled[2 * k], g_ring[r + 1] = pulled[2 * k + 1];
        }
        g_head = to;
    }
    for (size_t k = 0; k < frames; k++) {
        const int64_t f = from + int64_t(k);
        float L = 0, R = 0;
        if (f >= 0 && f > g_head - kRing) {
            const size_t r = size_t(f & (kRing - 1)) * 2;
            L = g_ring[r] * gain, R = g_ring[r + 1] * gain;
        }
        float* o = s + k * channels;
        if (channels == 1) {
            o[0] = 0.5f * (L + R);
        } else {
            o[0] = L, o[1] = R;
            for (uint16_t c = 2; c < channels; c++)
                o[c] = 0;
        }
    }
    l.count += int64_t(frames);
    l.seen = now;
    return true;
}

static void Tap(uintptr_t, uint32_t stream, uint16_t channels, float* s, size_t frames) {
    g_inside.fetch_add(1, std::memory_order_acquire);
    if (g_on.load(std::memory_order_relaxed) && s && channels && frames) {
        bool radio = false;
        float gain = 1;
        bool ours = Carry(stream, channels, s, frames, radio, gain);
        if (ours || radio) {
            uint32_t over = Finish(stream, channels, s, frames, ours, ours ? gain : 1.0f);
            if (ours && gain > 0)
                Measure(s, channels, frames, 1.0f / gain, over);
        }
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
                uint32_t start;
                std::memcpy(&start, v + 0xD0, 4);
                found.push_back({stream, start, std::pow(10.0f, headroom / 20.0f)});
            }
    }
    std::sort(radio.begin(), radio.end());
    std::lock_guard lk(g_carrierMu);
    g_radio = std::move(radio);
    bool same = found.size() == g_carriers.size() &&
                std::equal(found.begin(), found.end(), g_carriers.begin(),
                           [](const Carrier& a, const Carrier& b) { return a.stream == b.stream && a.gain == b.gain && a.start == b.start; });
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
