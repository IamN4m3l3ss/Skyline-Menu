#include "features/skyline_radio.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/calls.h"
#include "game/native_list.h"
#include "game/mem.h"
#include "game/title.h"
#include "menu/menu.h"
#include "radio/apu.h"
#include "radio/eq.h"
#include "radio/radio.h"
#include "radio/station.h"


#include <algorithm>
#include <strings.h>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace features {

static double g_nextRadio = 0;
static double g_lastWrittenLog = 0;  // script thread
static uint16_t g_carrierId = 0;                // script thread: our station's sound id (0 = none)
static std::vector<uint16_t> g_stationIds;      // script thread: every other station's sound id
static size_t g_carrierCount = 0;               // script thread: our station's streams right now
static bool g_stationTuned = false;             // script thread
static double g_nextStation = 0;                // script thread: next publish/restore attempt
static double g_worldReadySince = -1;           // script thread: since when no loading screen and the screen faded in
static std::string g_stationWhy;
static std::string g_label;                     // script thread: what the wheel shows for our station ("" = not set yet)
static std::string g_iconWhy;
static uint64_t g_iconAsked = 0;
static uint32_t g_coverNo = 0;  // the song whose cover is in the wheel
static std::string g_textWhy;                   // last text hook failure (logged once)
static uint64_t g_lastLookups = ~0ull;

static bool RadioManagerOk() {
    uint64_t m = 0;
    return Rd(addr::radio_manager.at, m) && m;
}

// The song that plays, else the station's name. "~" starts a colour code in the game's texts; long names are cut.
static std::string Cut(std::string s, size_t most) {  // at most `most` bytes, not inside a UTF-8 character
    std::replace(s.begin(), s.end(), '~', '-');
    if (s.size() > most) {
        size_t n = most - 3;
        while (n && (uint8_t(s[n]) & 0xC0) == 0x80)
            n--;
        s = s.substr(0, n) + "...";
    }
    return s;
}
// The station's name in the wheel (owner 2026-12-20: the song goes in the song line): "Skyline Station", or the playlist.
static std::string StationLabel() {
    if (g_stationLabel.load() == 1)
        if (std::string p = radio::Playlist(); !p.empty())
            return Cut(p, 48);
    return "Skyline Station";
}
// EQ: the 10 graphic bands (peaks, Q 1.41) and the AutoEQ preset, if one is picked (settings/eq.ini "Preset=").
static eq::Preset g_presetLoaded;
static std::filesystem::path EqIni() { return core::Home() / "settings" / "eq.ini"; }

void ApplyEq() {
    static const double kFc[10] = {31.25, 62.5, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};
    std::vector<eq::Band> bands = g_presetLoaded.bands;
    for (int b = 0; b < 10; b++)
        if (int g = g_eqBand[b].load())
            bands.push_back({'P', kFc[b], double(g), 1.41});
    apu::SetEq(bands, float(g_presetLoaded.preamp), g_eqAll.load());
}

bool SetEqPreset(const std::string& name, std::string& why) {
    eq::Preset p;
    if (!name.empty() && !eq::Load(name, p, why))
        return false;
    g_presetLoaded = std::move(p);
    g_eqPreset = name;
    if (FILE* f = fopen(EqIni().c_str(), "wb")) {
        fprintf(f, "Preset=%s\n", name.c_str());
        fclose(f);
    }
    ApplyEq();
    LOG_I("features: radio: EQ preset %s (%zu filters, preamp %.1f dB)", name.empty() ? "none" : name.c_str(),
          g_presetLoaded.bands.size(), g_presetLoaded.preamp);
    return true;
}

void LoadEqPreset() {
    char line[512] = {};
    if (FILE* f = fopen(EqIni().c_str(), "rb")) {
        if (fgets(line, sizeof line, f)) {
            std::string l(line);
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r'))
                l.pop_back();
            if (l.rfind("Preset=", 0) == 0 && l.size() > 7) {
                std::string why;
                if (!SetEqPreset(l.substr(7), why))
                    LOG_W("features: radio: EQ preset: %s", why.c_str());
            }
        }
        fclose(f);
    }
    ApplyEq();
}

static std::string g_lineTitle, g_lineArtist;
static bool g_lineSet = false;  // script thread: what the song / artist lines were last given
static std::string g_linesWhy;

// One rule (owner 2026-12-14, the modes + car-radio muting fought the wheel): with Skyline Station in the wheel the
// music plays exactly while the car radio is tuned to it; without it Skyline Radio is a plain player from the menu.
// Nothing here turns the game's radio off or changes its volume.
void RadioStep(Handle ped) {
    double now = core::Now();
    // Every frame: which of the game's streams are ours (a song of the copied station starting) and which are stations'.
    g_carrierCount = apu::Ready() ? apu::Scan(g_carrierId, g_stationIds) : 0;
    if (now < g_nextRadio)
        return;
    g_nextRadio = now + 0.25;
    station::SetFullRecord(apu::Ready());  // before the Outdated check below
    // The game's station init faults while a save is loading (crashes.log 2026-12-14 20:32/20:33: title+0x242EE00 from
    // Publish, reading uncommitted memory): the station is published only after 15 s with no loading screen and the
    // screen faded in. Unknown state (natives missing) = not ready.
    bool ready = N_LOADING_SCREEN.n && N_FADED_IN.n && !(CallInt(N_LOADING_SCREEN, Args()) & 0xFF) &&
                 (CallInt(N_FADED_IN, Args()) & 0xFF);
    if (ready)
        menu::InGame();
    g_screenOk.store(ready, std::memory_order_relaxed);
    if (!ready)
        g_worldReadySince = -1;
    else if (g_worldReadySince < 0)
        g_worldReadySince = now;
    bool settled = g_worldReadySince >= 0 && now - g_worldReadySince >= 15.0;
    // A save loading while ours is in the wheel: the stock station goes back for the load (a pointer swap under the
    // native lock), ours comes back once the world has settled again.
    if (station::Published() && N_LOADING_SCREEN.n && (CallInt(N_LOADING_SCREEN, Args()) & 0xFF)) {
        std::string why;
        if (station::Restore(why))
            LOG_I("features: radio: loading screen, Skyline Station out of the wheel until it is over");
    }
    // Second crash (20:37, same init, ~45 s after start with the gate above passed): the stations' data is there once
    // the radio has been used (the 19:23 publish was mid-session after driving). So: only in a vehicle with its radio
    // on. Not proven sufficient; the toggle is never saved, so a load can't start with it.
    Handle sveh = settled ? PlayerVehicle(ped) : Handle{};
    bool radioUp = sveh && N_ENTITY_RADIO_ON.n && RadioManagerOk() &&
                   (CallInt(N_ENTITY_RADIO_ON, Args().h(sveh).b(true)) & 0xFF);
    if (now >= g_nextStation && ((settled && radioUp) || station::Published())) {  // publish / restore, every 5 s
        g_nextStation = now + 5.0;
        bool want = g_stationWant.load(), have = station::Published();
        std::string why;
        if (want && !have) {
            if (station::Publish(why))
                menu::Notify("Skyline Station is in the radio wheel");
            else if (why != g_stationWhy) {
                LOG_W("features: radio: Skyline Station not added: %s", why.c_str());
                menu::Notify("Skyline Station: " + why);
            }
        } else if (want && have && station::Outdated()) {  // built by an older core: rebuild (out now, in next step)
            if (station::Restore(why))
                LOG_I("features: radio: Skyline Station from an older core taken out, rebuilding it");
            else
                LOG_W("features: radio: old Skyline Station not removed: %s", why.c_str());
            g_nextStation = now + 0.5;
        } else if (want && have) {
            station::KeepOnWheel();  // a station unlocked after ours may have pushed it off the wheel
        } else if (!want && have) {
            if (station::Restore(why))
                menu::Notify("Skyline Station removed, the game station is back");
            else
                LOG_W("features: radio: Skyline Station not removed: %s", why.c_str());
        }
        g_stationWhy = why;
        if (want) {
            std::string twhy;
            if (!station::HookText(twhy) && twhy != g_textWhy) {
                LOG_W("features: radio: station name UNAVAILABLE: %s", twhy.c_str());
                g_textWhy = twhy;
            }
            std::string lwhy;
            if (!station::HookLines(lwhy) && lwhy != g_linesWhy) {
                LOG_W("features: radio: song line UNAVAILABLE: %s", lwhy.c_str());
                g_linesWhy = lwhy;
            }
        }
        bool pub = station::Published();
        if (!pub)
            g_label.clear(), g_coverNo = 0;
        if (std::string iwhy; !station::ShowIcon(iwhy) && iwhy != g_iconWhy) {
            LOG_W("features: radio: station picture UNAVAILABLE: %s", iwhy.c_str());
            g_iconWhy = iwhy;
        }
        if (uint64_t n = station::IconAsked(); n != g_iconAsked) {
            if (!g_iconAsked)
                LOG_I("features: radio: the wheel took our picture");
            g_iconAsked = n;
        }
        if (pub && g_label.empty())
            station::SetLabel(g_label = StationLabel());
        uint64_t lookups = 0, served = 0;
        station::TextStats(lookups, served);
        if (lookups != g_lastLookups) {  // does the wheel ask the text lookup for our key? (VISE: unverified)
            LOG_I("features: radio: station name lookups %llu, answered %llu", (unsigned long long)lookups,
                  (unsigned long long)served);
            g_lastLookups = lookups;
        }
    }
    {  // the song and artist lines: the current song's tags, for the player's vehicle only
        Handle lv = PlayerVehicle(ped);
        station::SetPlayerVehicle(lv.lo, lv.hi);
        radio::Tags t = radio::Playing() ? radio::Song() : radio::Tags{};
        if (t.title.empty())
            t.title = "Skyline Radio";
        t.title = Cut(t.title, 120), t.artist = Cut(t.artist, 120);
        if (station::Published() && (t.title != g_lineTitle || t.artist != g_lineArtist || !g_lineSet)) {
            station::SetLines(t.title, t.artist);
            g_lineTitle = t.title, g_lineArtist = t.artist, g_lineSet = true;
        } else if (!station::Published()) {
            g_lineSet = false;
        }
        static uint64_t asked = 0;
        if (uint64_t n = station::LinesAsked(); n && !asked)
            LOG_I("features: radio: the wheel took our song line (\"%s\" / \"%s\")", g_lineTitle.c_str(), g_lineArtist.c_str()), asked = n;
    }
    if (!g_label.empty() && station::Published())
        if (std::string l = StationLabel(); l != g_label)  // another name chosen
            station::SetLabel(g_label = l);
    if (uint32_t no = g_coverNo; station::Published()) {
        std::vector<uint8_t> px;
        if (radio::Cover(no, px) && station::SetCover(px)) {
            g_coverNo = no;
            LOG_I("features: radio: %s in the wheel", px.empty() ? "our own picture" : "the song's cover");
        }
    }
    // Through the game (2026-12-22): our station keeps the stock record, so the game streams a song for it, and the
    // audio tap writes our music over that stream (apu.cpp): car speakers, distance, the game's radio volume.
    {
        // Our station's sound id (station +0x8), only once it is in the table and no other station has it (while it is
        // being rebuilt the id read can belong to stock stations: 8 of the game's streams matched, 2026-12-22).
        uint16_t id = 0;
        std::vector<uint16_t> others;
        uintptr_t st = station::Object(), m = 0;
        uint32_t n = 0;
        if (apu::Ready() && Rd(addr::radio_manager.at, m) && m && Rd(m + 0x840, n) && n && n <= 256) {
            std::vector<uint64_t> table(n);
            if (mem::Read(m + 0x40, table.data(), n * 8))
                for (uint64_t other : table) {
                    uint16_t oid = 0;
                    if (other && Rd(other + 8, oid) && oid && oid != 0xFFFF) {
                        if (other == st)
                            id = oid;
                        else
                            others.push_back(oid);
                    }
                }
            if (id && std::find(others.begin(), others.end(), id) != others.end())
                id = 0;
        }
        g_carrierId = id;
        g_stationIds = std::move(others);
    }
    uint32_t key = station::Key();
    if (!key) {  // plain player
        radio::SetToGame(false);
        if (g_stationTuned)
            g_stationTuned = false;
        radio::SetPaused(false);
        if (g_radioOn.load() && !radio::Playing() && radio::Current() < 0)
            g_radioOn = false;  // nothing to play (no files)
        return;
    }
    Handle veh = PlayerVehicle(ped);
    bool tuned = N_RADIO_STATION.n && N_ENTITY_RADIO_ON.n && RadioManagerOk() && veh &&
                 (CallInt(N_ENTITY_RADIO_ON, Args().h(veh).b(true)) & 0xFF) &&
                 uint32_t(CallInt(N_RADIO_STATION, Args())) == key;
    if (tuned != g_stationTuned) {
        g_stationTuned = tuned;
        LOG_I("features: radio: %s Skyline Station (at %.1f s)", tuned ? "tuned to" : "off", core::Now());
        if (tuned && !radio::Playing())
            radio::Play();
    }
    // Heard: tuned in the car, or the game still streams our station (the parked car's radio, heard from outside).
    const bool heard = tuned || g_carrierCount > 0;
    radio::SetToGame(heard && apu::Ready());
    radio::SetPaused(!heard);
    g_radioOn = radio::Playing();
    if (static uint64_t last = 0, lastShort = 0; tuned && now - g_lastWrittenLog > 10) {  // is ours reaching the game?
        uint64_t w = apu::Written(), sh = radio::ShortFrames();
        LOG_I("features: radio: %.2f s of music given to the game in %.2f s; %.2f s silence (decoder behind)",
              (w - last) / 48000.0, g_lastWrittenLog ? now - g_lastWrittenLog : 0.0, (sh - lastShort) / 48000.0);
        last = w, lastShort = sh, g_lastWrittenLog = now;
    }
}

// Folder browser (render thread): a folder ending in a slash.
static std::string g_browse;

static void BuildFolderPage(menu::Page& pg) {
    pg.items.clear();
    auto add = [&](menu::Kind kind, std::string label, std::string desc, std::function<void()> fn) {
        menu::Item it;
        it.kind = kind, it.label = std::move(label), it.desc = std::move(desc), it.action = std::move(fn);
        pg.items.push_back(std::move(it));
    };
    auto go = [](std::string dir) {
        return [dir] {
            g_browse = dir;
            menu::Refresh();
        };
    };
    if (g_browse.empty() || g_browse[0] != '/')
        g_browse = std::string(getenv("HOME") ? getenv("HOME") : "") + "/";
    add(menu::Kind::Divider, g_browse, "", {});
    pg.title = "Music Folder";
    add(menu::Kind::Action, "Use This Folder", "", [] { radio::SetFolder(g_browse); });
    add(menu::Kind::Action, "Rescan", "", [] { radio::Rescan(); });
    add(menu::Kind::Action, "Back to Default", "", [] { radio::SetFolder(radio::DefaultFolder()); });
    const std::string up = g_browse.substr(0, g_browse.size() - 1);  // without the trailing slash
    const size_t cut = up.find_last_of('/');
    add(menu::Kind::Action, ".. (Up)", "", go(cut == std::string::npos ? "/" : up.substr(0, cut + 1)));
    std::vector<std::string> dirs;
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator(g_browse, std::filesystem::directory_options::skip_permission_denied, ec);
         !ec && it != std::filesystem::directory_iterator() && dirs.size() < 1000; it.increment(ec)) {
        std::string name = it->path().filename().string();
        if (!name.empty() && name[0] != '.' && it->is_directory(ec))
            dirs.push_back(name);
    }
    std::sort(dirs.begin(), dirs.end(), [](const std::string& a, const std::string& b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
    if (!dirs.empty())
        add(menu::Kind::Divider, "Folders", "", {});
    for (const std::string& d : dirs)
        add(menu::Kind::Action, d, "", go(g_browse + d + "/"));
    pg.selected = 1;
}

// Item::key from a file or folder name, without the "> " and counts of the label. "#" starts a list's choice in
// hotkeys.ini and a line ends an entry: both (and "%") are written as %XX.
static std::string KeyFor(const char* page, const std::string& name) {
    std::string key = std::string(page) + "/";
    for (char c : name) {
        char b[4] = {c, 0};
        if (c == '%' || c == '#' || uint8_t(c) < 0x20)
            snprintf(b, sizeof b, "%%%02X", unsigned(uint8_t(c)));
        key += b;
    }
    return key;
}

void BuildRadioMenu(int page) {
    menu::AddDivider(page, "Music");
    menu::AddToggle(page, "Skyline Radio", "", &g_radioOn, [] {
        if (g_radioOn.load())
            radio::Play();
        else
            radio::Stop();
    }).noSave = true;
    menu::AddAction(page, "Next Track", "", [] {
        radio::Next();
        g_radioOn = true;
    });
    menu::AddAction(page, "Previous Track", "", [] {
        radio::Previous();
        g_radioOn = true;
    });
    int tracks = menu::AddPage("Tracks");
    menu::AddSubmenu(page, "Tracks", "", tracks).right = [] { return std::to_string(radio::Tracks().size()); };
    menu::SetAnytime(tracks);
    menu::SetOnEnter(tracks, [](menu::Page& pg) {
        pg.items.clear();
        std::vector<std::string> full;
        auto names = radio::Tracks(&full);
        int cur = radio::Current();
        if (names.empty()) {
            menu::Item it;
            it.kind = menu::Kind::Divider;
            it.label = "No music files";
            pg.items.push_back(std::move(it));
            return;
        }
        for (size_t i = 0; i < names.size(); i++) {
            menu::Item it;
            it.label = (int(i) == cur && radio::Playing() ? "> " : "") + names[i];
            it.key = KeyFor("Tracks", full[i]);
            it.action = [i] {
                radio::Play(int(i));
                g_radioOn = true;
            };
            pg.items.push_back(std::move(it));
        }
        pg.selected = std::clamp(cur, 0, int(names.size()) - 1);
    });
    int lists = menu::AddPage("Playlists");
    menu::AddSubmenu(page, "Playlist", "Folders in your music folder", lists).right = [] {
        std::string p = radio::Playlist();
        return p.empty() ? std::string("All Songs") : p;
    };
    menu::SetAnytime(lists);
    menu::SetOnEnter(lists, [](menu::Page& pg) {
        pg.items.clear();
        std::string cur = radio::Playlist();
        auto add = [&](const std::string& name, const std::string& label, int count) {
            menu::Item it;
            it.label = (name == cur ? "> " : "") + label + "  (" + std::to_string(count) + ")";
            it.key = KeyFor("Playlists", name.empty() ? "All Songs" : name);
            it.action = [name] {
                radio::SetPlaylist(name);
                menu::Refresh();
            };
            pg.items.push_back(std::move(it));
        };
        auto lists = radio::Playlists();
        add("", "All Songs", radio::TotalTracks());
        menu::Item div;
        div.kind = menu::Kind::Divider;
        div.label = lists.empty() ? "No subfolders in the music folder" : "Folders";
        pg.items.push_back(std::move(div));
        for (auto& l : lists)
            add(l.first, l.first, l.second);
        int sel = 0;
        for (size_t i = 0; i < pg.items.size(); i++)
            if (pg.items[i].label.rfind("> ", 0) == 0)
                sel = int(i);
        pg.selected = sel;
    });
    int folder = menu::AddPage("Music Folder");
    menu::SetOnEnter(folder, BuildFolderPage);
    menu::AddSubmenu(page, "Music Folder", "", folder).action = [] {
        g_browse = radio::Folder();
        if (std::error_code ec; !std::filesystem::is_directory(g_browse, ec))
            g_browse.clear();
    };
    menu::AddDivider(page, "Sound");
    menu::AddInt(page, "Volume", "", &g_radioVolume, 0, 100, 5, [] {
        radio::SetVolume(g_radioVolume.load() / 100.0f);
    }).fmt = "%d%%";
    menu::AddToggle(page, "Shuffle", "Songs in random order.", &g_radioShuffle,
                    [] { radio::SetShuffle(g_radioShuffle.load()); });
    int sound = menu::AddPage("Radio Sound");
    menu::AddSubmenu(page, "Sound", "", sound);
    menu::AddDivider(sound, "Meter");
    menu::AddAction(sound, "Level", "", {}).right = [] {
        float rms, peak;
        uint32_t clips;
        if (!apu::Meter(rms, peak, clips))
            return std::string("-");
        char b[64];
        snprintf(b, sizeof b, "%.1f dB  peak %+.1f dB", rms, peak);
        return std::string(b);
    };
    menu::AddAction(sound, "Clipping", "", {}).right = [] {
        float rms, peak;
        uint32_t clips;
        if (!apu::Meter(rms, peak, clips))
            return std::string("-");
        return clips ? std::to_string(clips) + " in 3 s" : std::string("none");
    };
    menu::AddDivider(sound, "Loudness");
    menu::AddToggle(sound, "Even Loudness", "", &g_radioNormalize, [] { radio::SetNormalize(g_radioNormalize.load()); });
    menu::AddInt(sound, "Loudness Level", "", &g_radioLevel, -24, -6, 1, [] { radio::SetLevel(float(g_radioLevel.load())); })
        .fmt = "%d LUFS";
    menu::AddDivider(sound, "Equalizer");
    // Built-in presets: the 10 bands (31 Hz .. 16 kHz). "Game Sound" = no EQ at all (also no AutoEQ preset).
    struct Look {
        const char* name;
        int8_t b[10];
    };
    static const Look kLooks[] = {
        {"Game Sound", {0, 0, 0, 0, 0, 0, 0, 0, 0, 0}},
        {"Bass Boost", {6, 5, 4, 2, 0, 0, 0, 0, 0, 0}},
        {"Less Bass", {-6, -5, -4, -2, 0, 0, 0, 0, 0, 0}},
        {"Treble Boost", {0, 0, 0, 0, 0, 0, 1, 3, 5, 6}},
        {"Loudness", {6, 4, 1, 0, -1, -1, 0, 2, 4, 5}},
        {"Vocal", {-2, -2, -1, 1, 3, 4, 4, 3, 1, 0}},
        {"Rock", {5, 4, 3, 1, -1, -1, 1, 3, 4, 5}},
        {"Pop", {-1, 0, 2, 4, 4, 2, 0, -1, -1, -1}},
        {"Electronic", {5, 4, 1, 0, -2, 1, 0, 1, 4, 5}},
        {"Hip-Hop", {5, 4, 2, 3, -1, -1, 1, -1, 2, 3}},
        {"Classical", {4, 3, 2, 1, -1, -1, 0, 2, 3, 4}},
        {"Small Speakers", {-4, -2, 0, 2, 2, 1, 0, 2, 3, 2}},
    };
    auto lookName = [] {
        for (const Look& l : kLooks) {
            bool same = true;
            for (int b = 0; b < 10 && same; b++)
                same = g_eqBand[b].load() == l.b[b];
            if (same)
                return std::string(l.b[0] || l.b[5] || l.b[9] || g_eqPreset.empty() ? l.name : "Flat");
        }
        return std::string("Custom");
    };
    int looks = menu::AddPage("Sound Presets");
    menu::AddSubmenu(sound, "Preset", "", looks).right = lookName;
    menu::SetAnytime(looks);
    menu::SetOnEnter(looks, [lookName](menu::Page& pg) {
        pg.items.clear();
        const std::string cur = lookName();
        for (const Look& l : kLooks) {
            menu::Item it;
            it.label = (cur == l.name ? "> " : "") + std::string(l.name);
            it.key = KeyFor("Sound Presets", l.name);
            it.action = [&l] {
                for (int b = 0; b < 10; b++)
                    g_eqBand[b] = l.b[b];
                if (std::string(l.name) == "Game Sound" && !g_eqPreset.empty()) {
                    std::string why;
                    SetEqPreset("", why);  // applies too
                } else {
                    ApplyEq();
                }
                menu::Refresh();
            };
            pg.items.push_back(std::move(it));
        }
    });
    int presets = menu::AddPage("EQ Preset");
    menu::AddSubmenu(sound, "AutoEQ Preset", "ParametricEQ.txt in skyline/eq", presets).right = [] {
        return g_eqPreset.empty() ? std::string("None") : g_eqPreset;
    };
    menu::SetAnytime(presets);
    menu::SetOnEnter(presets, [](menu::Page& pg) {
        pg.items.clear();
        auto add = [&](const std::string& name) {
            menu::Item it;
            it.label = (name == g_eqPreset ? "> " : "") + (name.empty() ? std::string("None") : name);
            it.key = KeyFor("EQ Preset", name.empty() ? "None" : name);
            it.action = [name] {
                std::string why;
                if (!SetEqPreset(name, why))
                    menu::Notify("EQ: " + why);
                menu::Refresh();
            };
            pg.items.push_back(std::move(it));
        };
        add("");
        auto files = eq::List();
        menu::Item div;
        div.kind = menu::Kind::Divider;
        div.label = files.empty() ? "No files in " + eq::Folder() : "Presets";
        pg.items.push_back(std::move(div));
        for (auto& f : files)
            add(f);
    });
    static const char* kBandNames[10] = {"31 Hz", "62 Hz", "125 Hz", "250 Hz", "500 Hz",
                                         "1 kHz", "2 kHz", "4 kHz", "8 kHz", "16 kHz"};
    for (int b = 0; b < 10; b++) {
        menu::AddInt(sound, kBandNames[b], "", &g_eqBand[b], -12, 12, 1, ApplyEq).fmt = "%+d dB";
        menu::Last(sound).key = std::string("EQ ") + kBandNames[b];
    }
    menu::AddToggle(sound, "All Stations", "", &g_eqAll, ApplyEq);
    menu::AddDivider(page, "In the Car");
    menu::AddToggle(page, "Skyline Station",
                    "Turn on in a car with the radio on",
                    &g_stationWant, [] { g_nextStation = 0; })
        .noSave = true;  // publishing during a load crashed the game (2026-12-14): never on at start
    menu::AddList(page, "Station Name", "", &g_stationLabel, {"Skyline Station", "Playlist"});
}

bool GamePausedProbe() {
    if (static std::string why; !addr::Need({&addr::pause_flag_a, &addr::pause_flag_b, &addr::pause_flag_c, &addr::pause_mode}, why)) {
        static bool said = false;
        if (!std::exchange(said, true))
            LOG_W("features: Skyline Radio keeps playing while the game is paused: %s", why.c_str());
        return false;
    }
    uint8_t a = 0, m = 0, c = 0;
    uint64_t p = 0;
    uint32_t mode = 0;
    if (!Rd(addr::pause_flag_a.at, a) || !Rd(addr::pause_flag_b.at, m) || !Rd(addr::pause_flag_c.at, c))
        return false;
    unsigned flags = (a ? 1u : 0u) | (m ? 2u : 0u) | (unsigned(c) << 2 & 0xFFu);
    if (Rd(addr::pause_mode.at, p) && p && Rd(p, mode) && mode == 2)
        flags |= 0x80;
    static unsigned last = 0;
    if (flags != last) {
        LOG_I("features: game pause flags 0x%02X -> 0x%02X (Skyline Radio %s)", last, flags, flags ? "paused" : "plays");
        last = flags;
    }
    return flags != 0;
}

}  // namespace features
