#include "radio/radio.h"
#include "radio/cover.h"

#include "core/core.h"
#include "menu/menu.h"


#include <miniaudio/miniaudio.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <map>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <random>
#include <thread>
#include <utility>

#include <sys/resource.h>
#include <unistd.h>

namespace radio {
namespace {

struct Track {
    std::string path;
    std::string name;  // shown: relative to the playlist folder (or the music folder for all songs)
    std::string list;  // first folder below the music folder, "" for songs right in it
    std::string full;  // relative to the music folder
};

std::mutex g_mu;  // g_all, g_tracks, g_playlist, g_queue, g_folder
std::vector<Track> g_all;  // every song in the folder
std::string g_playlist;    // "" = all songs
std::string g_folder;  // empty: the default
std::vector<Track> g_tracks;
std::deque<std::function<void()>> g_queue;
std::condition_variable g_cv;
std::thread g_worker;
std::atomic<bool> g_quit{false}, g_playing{false}, g_shuffle{false}, g_autoPaused{false};
std::atomic<bool (*)()> g_pauseProbe{nullptr};
bool g_gamePaused = false;
std::atomic<bool> g_stopped{false};
std::atomic<uint64_t> g_short{0};
std::atomic<bool> g_soundOk{false};  // worker thread: game paused; the sound is stopped by a pause
std::atomic<int> g_current{-1};
std::atomic<float> g_volume{0.6f};

// The engine has no device of its own (2026-12-22): its output is pulled either by our speaker device (g_device) or,
// while Skyline Station plays in the car, by the game's audio tap (ReadForGame, apu.cpp). One reader at a time.
ma_engine g_engine;
std::atomic<bool> g_engineOk{false};
ma_device g_device;
bool g_deviceOk = false;   // worker thread
std::mutex g_readMu;       // around every engine read, and the engine's init / uninit
std::atomic<bool> g_toGame{false}, g_normalize{true};

// Even loudness: one gain per song, from the whole file. A new song plays at once, a little quieter than a loud one would,
// while another thread measures it (seconds for a long file), then it fades to its own gain. Loudness as ITU-R BS.1770 /
// EBU R128 measure it (2026-12-21; plain mean square made bass-heavy songs read loud): K-weighting (high shelf
// +4 dB at 1.68 kHz, high-pass 38 Hz, at the file's rate), both channels, 400 ms blocks, gated at -70 LUFS and then
// 10 LU under that mean. The gain brings it to the level chosen in the menu (LUFS), within -15..+9 dB, and never so
// far that the song's highest sample goes past 0.95 of full scale (boosting quiet songs into the limiter clipped).
struct Loudness {
    double lufs = 0, peak = 0;  // 0 lufs = silent
    bool guess = false;         // not measured yet
};
constexpr Loudness kGuess{-9.0, 0.0, true};  // what most songs of today measure
struct Measured {
    int64_t size = -1, time = 0;  // of the file then: another one under the same name is measured again
    Loudness l;
};
std::atomic<float> g_songGain{1.0f}, g_levelDb{-12.0f};
std::atomic<float> g_gainNow{1.0f};  // on its way to g_songGain (Normalize)
std::mutex g_measureMu;                      // the four below
std::condition_variable g_measureCv;
Loudness g_song;
std::map<std::string, Measured> g_measured;  // file -> measured, also in settings/loudness.txt
std::string g_measureWant;                   // the song to measure
std::atomic<uint32_t> g_measureNo{0};        // counts up with every song: a result for an older one doesn't count
std::thread g_measurer;                      // worker thread starts and joins it

bool FileNow(const std::string& path, Measured& m) {
    std::error_code a, b;
    m.size = int64_t(std::filesystem::file_size(path, a));
    m.time = int64_t(std::filesystem::last_write_time(path, b).time_since_epoch().count());
    return !a && !b;
}

std::optional<Loudness> Known(const std::string& path) {
    Measured now;
    if (!FileNow(path, now))
        return {};
    std::lock_guard lk(g_measureMu);
    auto it = g_measured.find(path);
    if (it == g_measured.end() || it->second.size != now.size || it->second.time != now.time)
        return {};
    return it->second.l;
}

// settings/loudness.txt: size, time, LUFS, peak and the path, with tabs between; a later line for a file counts.
std::filesystem::path LoudnessFile() { return core::Home() / "settings" / "loudness.txt"; }
std::string LoudnessLine(const std::string& path, const Measured& m) {
    return std::format("{}\t{}\t{}\t{}\t{}\n", m.size, m.time, m.l.lufs, m.l.peak, path);
}
void LoadLoudness() {
    std::map<std::string, Measured> all;
    size_t lines = 0;
    {
        std::ifstream f(LoudnessFile(), std::ios::binary);
        for (std::string s; std::getline(f, s); ++lines) {
            Measured m;
            const char *p = s.data(), *end = p + s.size();
            auto field = [&](auto& v) {
                auto [q, e] = std::from_chars(p, end, v);
                const bool ok = e == std::errc() && q != end && *q == '\t';
                p = ok ? q + 1 : end;
                return ok;
            };
            if (field(m.size) && field(m.time) && field(m.l.lufs) && field(m.l.peak) && p != end && std::isfinite(m.l.lufs) && std::isfinite(m.l.peak))
                all[std::string(p, end)] = m;
        }
    }
    if (lines > all.size() + 200 || all.size() > 20000) {  // written over many times: only what counts, of files still there
        std::erase_if(all, [](const auto& e) { std::error_code ec; return !std::filesystem::exists(e.first, ec); });
        const auto to = LoudnessFile(), part = std::filesystem::path(to.string() + ".new");
        std::ofstream f(part, std::ios::binary);
        for (const auto& [path, m] : all)
            f << LoudnessLine(path, m);
        f.close();
        std::error_code ec;
        if (f)
            std::filesystem::rename(part, to, ec);
    }
    std::lock_guard lk(g_measureMu);
    g_measured = std::move(all);
}

// The whole file; nothing if it can't be read, or once `stop` says so.
template <class Stop>
std::optional<Loudness> MeasureFile(const std::string& path, Stop stop) {
    ma_decoder_config dc = ma_decoder_config_init(ma_format_f32, 2, 0);
    ma_decoder dec;
    if (ma_decoder_init_file(path.c_str(), &dc, &dec) != MA_SUCCESS)
        return {};
    bool stopped = false;
    const double rate = dec.outputSampleRate ? double(dec.outputSampleRate) : 48000.0;
    // K-weighting stages for this rate (the BS.1770 filters re-derived, as libebur128 does).
    struct Bq {
        double b0, b1, b2, a1, a2, z[2][2] = {};
        double Run(int c, double x) {
            double y = b0 * x + z[c][0];
            z[c][0] = b1 * x - a1 * y + z[c][1];
            z[c][1] = b2 * x - a2 * y;
            return y;
        }
    };
    Bq shelf{}, hp{};
    {
        const double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
        const double K = std::tan(M_PI * f0 / rate), Vh = std::pow(10.0, G / 20.0), Vb = std::pow(Vh, 0.4996667741545416);
        const double a0 = 1.0 + K / Q + K * K;
        shelf.b0 = (Vh + Vb * K / Q + K * K) / a0, shelf.b1 = 2.0 * (K * K - Vh) / a0, shelf.b2 = (Vh - Vb * K / Q + K * K) / a0;
        shelf.a1 = 2.0 * (K * K - 1.0) / a0, shelf.a2 = (1.0 - K / Q + K * K) / a0;
    }
    {
        const double f0 = 38.13547087602444, Q = 0.5003270373238773, K = std::tan(M_PI * f0 / rate);
        const double a0 = 1.0 + K / Q + K * K;
        hp.b0 = 1.0, hp.b1 = -2.0, hp.b2 = 1.0, hp.a1 = 2.0 * (K * K - 1.0) / a0, hp.a2 = (1.0 - K / Q + K * K) / a0;
    }
    const size_t block = std::max<size_t>(size_t(rate * 0.4), 1);
    std::vector<float> buf(2 * 8192);
    std::vector<double> blocks;
    double sum = 0, peak = 0;
    size_t n = 0;
    while (!(stopped = stop())) {
        ma_uint64 got = 0;
        if (ma_decoder_read_pcm_frames(&dec, buf.data(), buf.size() / 2, &got) != MA_SUCCESS || !got)
            break;
        for (ma_uint64 k = 0; k < got; k++) {
            for (int c = 0; c < 2; c++) {
                double x = buf[2 * k + c];
                peak = std::max(peak, std::fabs(x));
                x = hp.Run(c, shelf.Run(c, x));
                sum += x * x;
            }
            if (++n == block)
                blocks.push_back(sum / double(n)), sum = 0, n = 0;
        }
    }
    ma_decoder_uninit(&dec);
    if (stopped)
        return {};
    auto gated = [&](double floor) {
        double t = 0;
        size_t c = 0;
        for (double b : blocks)
            if (b > floor)
                t += b, c++;
        return c ? t / double(c) : 0.0;
    };
    auto lufs = [](double ms) { return -0.691 + 10 * std::log10(ms); };
    const double absFloor = std::pow(10.0, (-70 + 0.691) / 10);
    double ms = gated(absFloor);
    if (ms > 0)
        ms = gated(ms * 0.1);  // -10 LU
    Loudness l;
    if (ms > 0)
        l.lufs = lufs(ms), l.peak = peak;
    return l;
}

float GainFor(const Loudness& l) {
    if (l.lufs == 0)
        return 1.0f;
    double db = std::clamp(double(g_levelDb.load()) - l.lufs, -15.0, 9.0);
    if (l.peak > 0)
        db = std::min(db, 20 * std::log10(0.95 / l.peak));
    if (l.guess)
        db -= 2;
    return float(std::pow(10.0, db / 20));
}

void LogMeasured(const std::string& name, const Loudness& l) {
    LOG_I("radio: %s measured %.1f LUFS, peak %.1f dBFS, even loudness %+.1f dB", name.c_str(), l.lufs,
          l.peak > 0 ? 20 * std::log10(l.peak) : -99.0, 20 * std::log10(GainFor(l)));
}

// The measuring thread: one song at a time, the newest one asked for. Leaves the song it is in at the next one or at the end.
void Measurer() {
    setpriority(PRIO_PROCESS, id_t(gettid()), 10);  // the game comes first
    std::unique_lock lk(g_measureMu);
    while (!g_quit) {
        if (g_measureWant.empty()) {
            g_measureCv.wait(lk);
            continue;
        }
        const std::string path = std::exchange(g_measureWant, {});
        const uint32_t no = g_measureNo;
        lk.unlock();
        Measured m;
        const bool there = FileNow(path, m);
        const auto l = MeasureFile(path, [&] { return g_quit || g_measureNo != no; });
        if (l)
            LogMeasured(std::filesystem::path(path).stem().string(), *l);
        lk.lock();
        if (!l)
            continue;
        if (g_measureNo == no)
            g_song = *l, g_songGain = GainFor(*l);
        m.l = *l;
        if (!there || path.find('\n') != std::string::npos)
            continue;
        g_measured[path] = m;
        std::ofstream(LoudnessFile(), std::ios::binary | std::ios::app) << LoudnessLine(path, m);
    }
}

// Worker: the gain of the song about to start (empty: none plays, nothing to measure).
void SongGain(const std::string& path) {
    const auto known = path.empty() ? std::optional<Loudness>(Loudness{}) : Known(path);
    {
        std::lock_guard lk(g_measureMu);
        ++g_measureNo;
        g_song = known.value_or(kGuess);
        g_gainNow = g_songGain = GainFor(g_song);
        g_measureWant = known ? std::string() : path;
    }
    if (!known)
        g_measureCv.notify_one();
}

// The song's gain, half way to a new one in about half a second; the soft limiter only on our own device (through the game, apu.cpp limits after the EQ).
void Normalize(float* s, size_t frames, bool limit) {
    const double to = g_songGain.load(std::memory_order_relaxed);
    float was = g_gainNow.load(std::memory_order_relaxed);
    double g = was;
    for (size_t i = 0; i < 2 * frames; i++) {
        if (!(i & 1))
            g += (to - g) * (1.0 / (0.7 * 48000));
        double y = s[i] * g, a = std::fabs(y);
        if (limit && a > 0.9)  // soft knee: never past 1.0
            y = std::copysign(0.9 + 0.1 * std::tanh((a - 0.9) / 0.1), y);
        s[i] = float(y);
    }
    if (std::fabs(to - g) < 1e-4)
        g = to;
    g_gainNow.compare_exchange_strong(was, float(g), std::memory_order_relaxed);  // unless the next song began meanwhile
}

// Pulls `frames` stereo frames of our music (silence when nothing plays).
void Pull(float* out, size_t frames) {
    ma_uint64 got = 0;
    {
        std::lock_guard lk(g_readMu);
        if (g_engineOk.load(std::memory_order_acquire))
            ma_engine_read_pcm_frames(&g_engine, out, frames, &got);
    }
    if (got < frames && g_soundOk.load(std::memory_order_relaxed) && !g_stopped.load(std::memory_order_relaxed))
        g_short.fetch_add(frames - got, std::memory_order_relaxed);  // the file's decoder hadn't caught up
    std::fill(out + 2 * got, out + 2 * frames, 0.0f);
    if (g_normalize.load(std::memory_order_relaxed) && got)
        Normalize(out, size_t(got), !g_toGame.load(std::memory_order_relaxed));
}

void DeviceData(ma_device*, void* out, const void*, ma_uint32 frames) {
    core::Guard("sound output", [&] {
        auto* f = static_cast<float*>(out);
        if (g_toGame.load(std::memory_order_relaxed))
            std::fill(f, f + 2 * size_t(frames), 0.0f);
        else
            Pull(f, frames);
    });
}

// worker thread only
ma_sound g_sound;
std::vector<int> g_history;  // played tracks, for Previous in shuffle mode
std::vector<uint8_t> g_cover;  // of the current track (g_mu)
Tags g_tags;  // the current song's title and artist (g_mu)
uint32_t g_coverNo = 1;       // counts up with every track (g_mu)
std::mt19937 g_rng{std::random_device{}()};

void Post(std::function<void()> fn) {
    {
        std::lock_guard lk(g_mu);
        g_queue.push_back(std::move(fn));
    }
    g_cv.notify_one();
}

// g_tracks = the current playlist's songs (g_mu held). A playlist that is gone falls back to all songs.
void FilterLocked() {
    g_tracks.clear();
    if (!g_playlist.empty() &&
        std::none_of(g_all.begin(), g_all.end(), [](const Track& t) { return t.list == g_playlist; }))
        g_playlist.clear();
    for (const Track& t : g_all) {
        if (g_playlist.empty()) {
            g_tracks.push_back(t);
        } else if (t.list == g_playlist) {
            Track c = t;
            c.name = t.full.substr(std::min(t.full.size(), t.list.size() + 1));  // without "<playlist>\"
            g_tracks.push_back(std::move(c));
        }
    }
}

void ScanNow() {
    std::vector<Track> found;
    std::error_code ec;
    const std::filesystem::path dir = Folder();
    if (Folder() == DefaultFolder())
        std::filesystem::create_directories(dir, ec);
    size_t visited = 0;  // a whole drive picked by mistake: stop after 50,000 entries
    for (auto it = std::filesystem::recursive_directory_iterator(
             dir, std::filesystem::directory_options::skip_permission_denied, ec);
         !ec && it != std::filesystem::recursive_directory_iterator() && ++visited < 50000 && found.size() < 10000;
         it.increment(ec)) {
        if (!it->is_regular_file(ec))
            continue;
        std::string ext = it->path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (ext != ".mp3" && ext != ".flac" && ext != ".wav")
            continue;
        std::filesystem::path rel = std::filesystem::relative(it->path(), dir, ec);
        std::string list = std::distance(rel.begin(), rel.end()) > 1 ? rel.begin()->string() : std::string();
        std::string full = std::filesystem::path(rel).replace_extension().string();
        found.push_back({it->path().string(), full, list, full});
    }
    std::sort(found.begin(), found.end(), [](const Track& a, const Track& b) { return a.full < b.full; });
    size_t n = found.size(), inList;
    std::string pl;
    {
        std::lock_guard lk(g_mu);
        g_all = std::move(found);
        FilterLocked();
        inList = g_tracks.size(), pl = g_playlist;
    }
    LOG_I("radio: %zu tracks in %s, playlist \"%s\" (%zu)", n, Folder().c_str(), pl.c_str(), inList);
}

bool EnsureEngine() {
    if (g_engineOk)
        return true;
    ma_engine_config cfg = ma_engine_config_init();
    cfg.noDevice = MA_TRUE;
    cfg.channels = 2;
    cfg.sampleRate = 48000;  // the game's streams are 48 kHz stereo
    ma_result r;
    {
        std::lock_guard lk(g_readMu);
        r = ma_engine_init(&cfg, &g_engine);
        g_engineOk.store(r == MA_SUCCESS, std::memory_order_release);
    }
    if (r != MA_SUCCESS) {
        LOG_W("radio: no audio engine (miniaudio error %d)", int(r));
        menu::Notify("Radio: no audio engine");
        return false;
    }
    ma_engine_set_volume(&g_engine, g_volume.load());
    ma_device_config dc = ma_device_config_init(ma_device_type_playback);
    dc.playback.format = ma_format_f32;
    dc.playback.channels = 2;
    dc.sampleRate = 48000;
    dc.dataCallback = DeviceData;
    if (ma_device_init(nullptr, &dc, &g_device) == MA_SUCCESS && ma_device_start(&g_device) == MA_SUCCESS) {
        g_deviceOk = true;
        LOG_I("radio: audio device open (%s)", g_device.playback.name);
    } else {
        LOG_W("radio: no audio device of our own (in the car the music still plays through the game)");
    }
    return true;
}

void CloseSound() {
    if (g_soundOk) {
        ma_sound_uninit(&g_sound);
        g_soundOk = false;
    }
    SongGain({});  // what was being measured doesn't matter any more
}

size_t TrackCount() {
    std::lock_guard lk(g_mu);
    return g_tracks.size();
}

// Opens and starts track i (worker). Unplayable files are skipped, at most a full lap.
void Start(int i) {
    size_t n = TrackCount();
    if (n == 0) {
        g_playing = false;
        g_current = -1;
        menu::Notify("Radio: no music files. Put MP3, FLAC or WAV files in skyline\\music");
        return;
    }
    if (!EnsureEngine()) {
        g_playing = false;
        return;
    }
    for (size_t tries = 0; tries < n; tries++, i = int((i + 1) % n)) {
        i = int(((i % int(n)) + int(n)) % int(n));
        Track t;
        {
            std::lock_guard lk(g_mu);
            t = g_tracks[size_t(i)];
        }
        CloseSound();
        auto open = ma_sound_init_from_file;
        const std::string& file = t.path;
        ma_result r = open(&g_engine, file.c_str(),
                                                MA_SOUND_FLAG_STREAM | MA_SOUND_FLAG_NO_SPATIALIZATION |
                                                    MA_SOUND_FLAG_NO_PITCH,
                                                nullptr, nullptr, &g_sound);
        if (r != MA_SUCCESS) {
            LOG_W("radio: cannot play %s (miniaudio error %d)", t.name.c_str(), int(r));
            continue;
        }
        g_soundOk = true;
        SongGain(file);
        g_stopped = g_autoPaused.load() || g_gamePaused;
        if (!g_stopped)
            ma_sound_start(&g_sound);
        g_current = i;
        g_playing = true;
        if (g_history.empty() || g_history.back() != i)
            g_history.push_back(i);
        if (g_history.size() > 200)
            g_history.erase(g_history.begin());
        LOG_I("radio: playing %s", t.name.c_str());
        menu::Notify("Now playing: " + t.name);
        auto cover = LoadCover(std::filesystem::path(t.path));
        Tags tags = LoadTags(std::filesystem::path(t.path));
        std::lock_guard lk(g_mu);
        g_cover = std::move(cover), g_coverNo++;
        g_tags = std::move(tags);
        return;
    }
    g_playing = false;
    menu::Notify("Radio: none of the files could be played");
}

int NextIndex() {
    size_t n = TrackCount();
    if (n == 0)
        return -1;
    int cur = g_current.load();
    if (g_shuffle.load() && n > 1) {
        int j;
        do
            j = int(std::uniform_int_distribution<size_t>(0, n - 1)(g_rng));
        while (j == cur);
        return j;
    }
    return int((cur + 1) % int(n));
}

// Worker: start/stop the sound for the auto pause (not tuned to our station) and the game's pause.
void ApplyPause() {
    bool want = g_autoPaused.load() || g_gamePaused;
    if (!g_soundOk || want == g_stopped)
        return;
    if (want)
        ma_sound_stop(&g_sound);  // keeps the position
    else
        ma_sound_start(&g_sound);
    g_stopped = want;
}

void Worker() {
    core::Guard("radio", LoadLoudness);
    core::Guard("radio", [] { g_measurer = std::thread([] { core::Guard("song loudness", Measurer); }); });
    core::Guard("radio", ScanNow);
    std::unique_lock lk(g_mu);
    while (!g_quit) {
        g_cv.wait_for(lk, std::chrono::milliseconds(200), [] { return g_quit || !g_queue.empty(); });
        while (!g_queue.empty() && !g_quit) {
            auto fn = std::move(g_queue.front());
            g_queue.pop_front();
            lk.unlock();
            core::Guard("radio", fn);
            lk.lock();
        }
        if (g_quit)
            break;
        lk.unlock();
        core::Guard("radio", [] {
            if (auto probe = g_pauseProbe.load())
                g_gamePaused = probe();
            ApplyPause();
            if (g_playing && g_soundOk && !g_stopped && ma_sound_at_end(&g_sound))  // track finished: the next one
                Start(NextIndex());
        });
        lk.lock();
    }
    lk.unlock();
    {
        std::lock_guard mk(g_measureMu);  // it either waits or sees g_quit
    }
    g_measureCv.notify_one();
    if (g_measurer.joinable())
        g_measurer.join();
    if (g_deviceOk) {
        ma_device_uninit(&g_device);  // stops its callback first
        g_deviceOk = false;
    }
    CloseSound();
    if (g_engineOk) {
        std::lock_guard rk(g_readMu);  // no tap read inside the engine while it goes
        g_engineOk = false;
        ma_engine_uninit(&g_engine);
    }
}

}  // namespace

std::string DefaultFolder() { return (core::Home() / "music").string() + "/"; }

std::string Folder() {
    std::lock_guard lk(g_mu);
    return g_folder.empty() ? DefaultFolder() : g_folder;
}

namespace {
std::filesystem::path SettingsFile() { return core::Home() / "settings" / "radio.ini"; }
}  // namespace

namespace {
void SaveSettings() {  // UTF-8 lines: Folder=<path>, Playlist=<name>
    std::string text = "Folder=" + Folder() + "\n";
    {
        std::lock_guard lk(g_mu);
        text += "Playlist=" + g_playlist + "\n";
    }
    if (FILE* f = fopen(SettingsFile().c_str(), "wb")) {
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
    }
}
}  // namespace


std::vector<std::pair<std::string, int>> Playlists() {
    std::lock_guard lk(g_mu);
    std::vector<std::pair<std::string, int>> v;
    for (const Track& t : g_all) {
        if (t.list.empty())
            continue;
        auto it = std::find_if(v.begin(), v.end(), [&](auto& p) { return p.first == t.list; });
        if (it == v.end())
            v.push_back({t.list, 1});
        else
            it->second++;
    }
    return v;  // g_all is sorted by path, so these are in name order
}

int TotalTracks() {
    std::lock_guard lk(g_mu);
    return int(g_all.size());
}

std::string Playlist() {
    std::lock_guard lk(g_mu);
    return g_playlist;
}

void SetPlaylist(const std::string& name) {
    {
        std::lock_guard lk(g_mu);
        g_playlist = name;
    }
    Post([] {
        bool was = g_playing.load();
        CloseSound();
        g_playing = false;
        g_current = -1;
        g_history.clear();
        size_t n;
        std::string pl;
        {
            std::lock_guard lk(g_mu);
            FilterLocked();
            n = g_tracks.size();
            pl = g_playlist;
        }
        SaveSettings();
        LOG_I("radio: playlist \"%s\", %zu tracks", pl.c_str(), n);
        menu::Notify("Playlist: " + (pl.empty() ? std::string("All Songs") : pl) + " (" + std::to_string(n) + ")");
        if (was && n)
            Start(g_shuffle.load() ? std::max(NextIndex(), 0) : 0);
    });
}

void SetFolder(std::string dir) {
    if (!dir.empty() && dir.back() != '/')
        dir += '/';
    {
        std::lock_guard lk(g_mu);
        g_folder = dir == DefaultFolder() ? std::string() : dir;
        g_playlist.clear();
    }
    SaveSettings();
    Post([] {
        bool was = g_playing.load();
        CloseSound();
        g_playing = false;
        g_current = -1;
        g_history.clear();
        ScanNow();
        menu::Notify("Radio: " + std::to_string(TrackCount()) + " tracks in " + Folder());
        if (was && TrackCount())
            Start(g_shuffle.load() ? std::max(NextIndex(), 0) : 0);
    });
}

void Init() {
    g_quit = false;
    if (FILE* f = fopen(SettingsFile().c_str(), "rb")) {
        char buf[2048] = {};
        size_t n = fread(buf, 1, sizeof buf - 1, f);
        fclose(f);
        std::string all(buf, n);
        for (size_t pos = 0; pos < all.size();) {
            size_t eol = all.find('\n', pos);
            std::string s = all.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
            pos = eol == std::string::npos ? all.size() : eol + 1;
            while (!s.empty() && s.back() == '\r')
                s.pop_back();
            if (s.rfind("Folder=", 0) == 0) {
                std::string d = s.substr(7);
                std::lock_guard lk(g_mu);
                g_folder = d == DefaultFolder() ? std::string() : d;
            } else if (s.rfind("Playlist=", 0) == 0) {
                std::lock_guard lk(g_mu);
                g_playlist = s.substr(9);
            }
        }
    }
    g_worker = std::thread(Worker);
}

void Shutdown() {
    if (!g_worker.joinable())
        return;
    {
        std::lock_guard lk(g_mu);
        g_quit = true;
        g_queue.clear();
    }
    g_cv.notify_one();
    g_worker.join();
    g_playing = false;
    LOG_I("radio: stopped");
}

void Play(int track) {
    Post([track] {
        int i = track >= 0 ? track : g_current.load();
        if (i < 0)
            i = g_shuffle.load() ? std::max(NextIndex(), 0) : 0;
        Start(i);
    });
}

void Stop() {
    Post([] {
        CloseSound();
        g_playing = false;
        LOG_I("radio: stopped by the user");
    });
}

void Next() {
    Post([] { Start(NextIndex()); });
}

void Previous() {
    Post([] {
        if (g_soundOk) {  // more than 3 s in: back to the start of this track
            float t = 0;
            if (ma_sound_get_cursor_in_seconds(&g_sound, &t) == MA_SUCCESS && t > 3.0f) {
                ma_sound_seek_to_pcm_frame(&g_sound, 0);
                return;
            }
        }
        if (g_history.size() >= 2) {
            g_history.pop_back();
            int prev = g_history.back();
            g_history.pop_back();
            Start(prev);
            return;
        }
        size_t n = TrackCount();
        if (n)
            Start(int((g_current.load() - 1 + int(n)) % int(n)));
    });
}

void Rescan() {
    Post([] {
        ScanNow();
        menu::Notify("Radio: " + std::to_string(TrackCount()) + " tracks");
    });
}

void SetVolume(float v) {
    g_volume = std::clamp(v, 0.0f, 1.0f);
    Post([] {
        if (g_engineOk)
            ma_engine_set_volume(&g_engine, g_volume.load());
    });
}

void SetShuffle(bool on) { g_shuffle = on; }
void SetNormalize(bool on) { g_normalize = on; }
void SetLevel(float db) {
    g_levelDb = std::clamp(db, -24.0f, -6.0f);
    std::lock_guard lk(g_measureMu);
    g_songGain = GainFor(g_song);
}
uint64_t ShortFrames() { return g_short.load(); }
void SetToGame(bool on) {
    if (g_toGame.exchange(on) != on)
        LOG_I("radio: music %s", on ? "through the game's car radio" : "through our own audio device");
}

bool ReadForGame(float* s, uint32_t channels, size_t frames, float gain) {
    if (!g_toGame.load(std::memory_order_relaxed) || !channels)
        return false;
    thread_local std::vector<float> buf;
    buf.resize(2 * frames);
    Pull(buf.data(), frames);
    for (size_t i = 0; i < frames; i++) {
        float l = buf[2 * i] * gain, r = buf[2 * i + 1] * gain;
        float* o = s + i * channels;
        if (channels == 1) {
            o[0] = 0.5f * (l + r);
        } else {
            o[0] = l, o[1] = r;
            for (uint32_t c = 2; c < channels; c++)
                o[c] = 0;
        }
    }
    return true;
}

void SetPaused(bool paused) {
    if (g_autoPaused.exchange(paused) == paused)
        return;
    Post([] { ApplyPause(); });
}

void SetGamePausedProbe(bool (*probe)()) { g_pauseProbe = probe; }

bool Playing() { return g_playing.load(); }
int Current() { return g_current.load(); }

std::vector<std::string> Tracks(std::vector<std::string>* full) {
    std::lock_guard lk(g_mu);
    std::vector<std::string> v;
    v.reserve(g_tracks.size());
    for (auto& t : g_tracks) {
        v.push_back(t.name);
        if (full)
            full->push_back(t.full);
    }
    return v;
}

bool Cover(uint32_t& have, std::vector<uint8_t>& pixels) {
    std::lock_guard lk(g_mu);
    if (g_coverNo == have)
        return false;
    have = g_coverNo, pixels = g_cover;
    return true;
}

Tags Song() {
    std::lock_guard lk(g_mu);
    return g_current.load() >= 0 ? g_tags : Tags{};
}

std::string Title() {
    std::lock_guard lk(g_mu);
    int i = g_current.load();
    return i >= 0 && i < int(g_tracks.size()) ? g_tracks[i].name : std::string();
}

}  // namespace radio
