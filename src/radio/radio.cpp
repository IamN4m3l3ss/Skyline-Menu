#include "radio/radio.h"
#include "radio/cover.h"

#include "core/core.h"
#include "menu/menu.h"

#include <windows.h>

#include <miniaudio/miniaudio.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <random>
#include <thread>

namespace radio {
namespace {

struct Track {
    std::wstring path;
    std::string name;  // shown: relative to the playlist folder (or the music folder for all songs)
    std::string list;  // first folder below the music folder, "" for songs right in it
    std::string full;  // relative to the music folder
};

std::mutex g_mu;  // g_all, g_tracks, g_playlist, g_queue, g_folder
std::vector<Track> g_all;  // every song in the folder
std::string g_playlist;    // "" = all songs
std::wstring g_folder;  // empty: the default
std::vector<Track> g_tracks;
std::deque<std::function<void()>> g_queue;
std::condition_variable g_cv;
std::thread g_worker;
std::atomic<bool> g_quit{false}, g_playing{false}, g_shuffle{false}, g_autoPaused{false};
std::atomic<bool (*)()> g_pauseProbe{nullptr};
bool g_gamePaused = false, g_stopped = false;  // worker thread: game paused; the sound is stopped by a pause
std::atomic<int> g_current{-1};
std::atomic<float> g_volume{0.6f};

// worker thread only
ma_engine g_engine;
bool g_engineOk = false;
ma_sound g_sound;
bool g_soundOk = false;
std::vector<int> g_history;  // played tracks, for Previous in shuffle mode
std::vector<uint8_t> g_cover;  // of the current track (g_mu)
uint32_t g_coverNo = 1;       // counts up with every track (g_mu)
std::mt19937 g_rng{std::random_device{}()};

std::string Utf8(const std::wstring& w) {
    if (w.empty())
        return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(std::max(n, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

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
    const std::filesystem::path dir = core::Path(Folder());
    if (Folder() == DefaultFolder())
        std::filesystem::create_directories(dir, ec);
    size_t visited = 0;  // a whole drive picked by mistake: stop after 50,000 entries
    for (auto it = std::filesystem::recursive_directory_iterator(
             dir, std::filesystem::directory_options::skip_permission_denied, ec);
         !ec && it != std::filesystem::recursive_directory_iterator() && ++visited < 50000 && found.size() < 10000;
         it.increment(ec)) {
        if (!it->is_regular_file(ec))
            continue;
        std::wstring ext = it->path().extension().wstring();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
        if (ext != L".mp3" && ext != L".flac" && ext != L".wav")
            continue;
        std::filesystem::path rel = std::filesystem::relative(it->path(), dir, ec);
        std::string list = std::distance(rel.begin(), rel.end()) > 1 ? Utf8(rel.begin()->wstring()) : std::string();
        std::string full = Utf8(std::filesystem::path(rel).replace_extension().wstring());
        found.push_back({it->path().wstring(), full, list, full});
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
    LOG_I("radio: %zu tracks in %s, playlist \"%s\" (%zu)", n, Utf8(Folder()).c_str(), pl.c_str(), inList);
}

bool EnsureEngine() {
    if (g_engineOk)
        return true;
    ma_engine_config cfg = ma_engine_config_init();
    ma_result r = ma_engine_init(&cfg, &g_engine);
    if (r != MA_SUCCESS) {
        LOG_W("radio: no audio device (miniaudio error %d)", int(r));
        menu::Notify("Radio: no audio device");
        return false;
    }
    g_engineOk = true;
    ma_engine_set_volume(&g_engine, g_volume.load());
    LOG_I("radio: audio device open (%s, %u Hz)", ma_engine_get_device(&g_engine)->playback.name,
          ma_engine_get_sample_rate(&g_engine));
    return true;
}

void CloseSound() {
    if (g_soundOk) {
        ma_sound_uninit(&g_sound);
        g_soundOk = false;
    }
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
#ifdef __linux__
        auto open = ma_sound_init_from_file;
        const std::string file = Utf8(t.path);
#else
        auto open = ma_sound_init_from_file_w;
        const std::wstring& file = t.path;
#endif
        ma_result r = open(&g_engine, file.c_str(),
                                                MA_SOUND_FLAG_STREAM | MA_SOUND_FLAG_NO_SPATIALIZATION |
                                                    MA_SOUND_FLAG_NO_PITCH,
                                                nullptr, nullptr, &g_sound);
        if (r != MA_SUCCESS) {
            LOG_W("radio: cannot play %s (miniaudio error %d)", t.name.c_str(), int(r));
            continue;
        }
        g_soundOk = true;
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
        auto cover = LoadCover(core::Path(t.path));
        std::lock_guard lk(g_mu);
        g_cover = std::move(cover), g_coverNo++;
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
    ScanNow();
    std::unique_lock lk(g_mu);
    while (!g_quit) {
        g_cv.wait_for(lk, std::chrono::milliseconds(200), [] { return g_quit || !g_queue.empty(); });
        while (!g_queue.empty() && !g_quit) {
            auto fn = std::move(g_queue.front());
            g_queue.pop_front();
            lk.unlock();
            fn();
            lk.lock();
        }
        if (g_quit)
            break;
        lk.unlock();
        if (auto probe = g_pauseProbe.load())
            g_gamePaused = probe();
        ApplyPause();
        if (g_playing && g_soundOk && !g_stopped && ma_sound_at_end(&g_sound))  // track finished: the next one
            Start(NextIndex());
        lk.lock();
    }
    lk.unlock();
    CloseSound();
    if (g_engineOk) {
        ma_engine_uninit(&g_engine);
        g_engineOk = false;
    }
}

}  // namespace

std::wstring DefaultFolder() {
#ifdef __linux__
    return std::wstring(core::Host()->home) + L"music/";
#else
    return std::wstring(core::Host()->home) + L"music\\";
#endif
}

std::wstring Folder() {
    std::lock_guard lk(g_mu);
    return g_folder.empty() ? DefaultFolder() : g_folder;
}

namespace {
std::wstring SettingsFile() { return std::wstring(core::Host()->home) + L"settings\\radio.ini"; }
}  // namespace

namespace {
void SaveSettings() {  // UTF-8 lines: Folder=<path>, Playlist=<name>
    std::string text = "Folder=" + Utf8(Folder()) + "\n";
    {
        std::lock_guard lk(g_mu);
        text += "Playlist=" + g_playlist + "\n";
    }
    if (FILE* f = _wfopen(SettingsFile().c_str(), L"wb")) {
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

void SetFolder(std::wstring dir) {
    if (!dir.empty() && dir.back() != L'\\')
        dir += L'\\';
    {
        std::lock_guard lk(g_mu);
        g_folder = dir == DefaultFolder() ? std::wstring() : dir;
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
        menu::Notify("Radio: " + std::to_string(TrackCount()) + " tracks in " + Utf8(Folder()));
        if (was && TrackCount())
            Start(g_shuffle.load() ? std::max(NextIndex(), 0) : 0);
    });
}

void Init() {
    g_quit = false;
    if (FILE* f = _wfopen(SettingsFile().c_str(), L"rb")) {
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
                s = s.substr(7);
                int w = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
                std::wstring d(size_t(std::max(w, 0)), L'\0');
                MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), d.data(), w);
                std::lock_guard lk(g_mu);
                g_folder = d == DefaultFolder() ? std::wstring() : d;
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

void SetPaused(bool paused) {
    if (g_autoPaused.exchange(paused) == paused)
        return;
    Post([] { ApplyPause(); });
}

void SetGamePausedProbe(bool (*probe)()) { g_pauseProbe = probe; }

bool Playing() { return g_playing.load(); }
int Current() { return g_current.load(); }

std::vector<std::string> Tracks() {
    std::lock_guard lk(g_mu);
    std::vector<std::string> v;
    v.reserve(g_tracks.size());
    for (auto& t : g_tracks)
        v.push_back(t.name);
    return v;
}

bool Cover(uint32_t& have, std::vector<uint8_t>& pixels) {
    std::lock_guard lk(g_mu);
    if (g_coverNo == have)
        return false;
    have = g_coverNo, pixels = g_cover;
    return true;
}

std::string Title() {
    std::lock_guard lk(g_mu);
    int i = g_current.load();
    return i >= 0 && i < int(g_tracks.size()) ? g_tracks[i].name : std::string();
}

}  // namespace radio
