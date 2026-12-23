// Starts and stops the features and runs them once per game frame.
#include "core/core.h"
#include "features/aim.h"
#include "features/chams.h"
#include "features/esp.h"
#include "features/features.h"
#include "features/fitness.h"
#include "features/garage.h"
#include "features/money.h"
#include "features/movement.h"
#include "features/player.h"
#include "features/preview.h"
#include "features/skyline_radio.h"
#include "features/spawner.h"
#include "features/story.h"
#include "features/teleport.h"
#include "features/vehicle.h"
#include "features/vehicle_create.h"
#include "features/vehicle_list.h"
#include "features/customize.h"
#include "features/vehicle_parts.h"
#include "features/speedo.h"
#include "lua/scripting.h"
#include "features/view.h"
#include "features/wardrobe.h"
#include "features/weapons.h"
#include "features/world.h"
#include "game/calls.h"
#include "game/camera.h"
#include "game/native_list.h"
#include "game/natives.h"
#include "game/peds.h"
#include "game/mem.h"
#include "game/script.h"
#include "menu/menu.h"
#include "menu/pages.h"
#include "radio/apu.h"
#include "radio/radio.h"
#include "radio/station.h"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace features {

using json = nlohmann::json;

static std::atomic<uint64_t> g_frameTicks{0};
static double g_lastFrameCheck = 0;

static void OnFrame(int frame) {
    Handle ped = PlayerPed();
    if (!ped)
        return;
    for (PedToggle* t : kToggles) {
        bool want = t->want.load(std::memory_order_relaxed);
        bool stale = want && (frame - t->lastFrame >= 60 || !(t->ped == ped));
        if (want != t->applied || stale) {
            t->apply(ped, want);
            t->applied = want;
            t->lastFrame = frame;
            t->ped = ped;
        }
    }
    if (g_stamina.applied && frame % 30 == 0)
        Call(N_RESTORE_PED_STAMINA, Args().h(ped).f(1.0f));
    if (g_neverWanted.load(std::memory_order_relaxed) && frame % 10 == 0 &&
        CallInt(N_GET_PLAYER_WANTED_LEVEL, Args().h(ped)) > 0)
        Call(N_SET_PLAYER_WANTED_LEVEL, Args().h(ped).i(0));  // owner: CLEAR_ leaves the heat, level 0 clears it

    // Vehicle effects: check the vehicle every 15 frames (and at once when an effect changes).
    int wantGod = g_vehGod.load(std::memory_order_relaxed) ? 1 : 0;
    int wantSpeed = g_vehSpeed.load(std::memory_order_relaxed);
    const int wants[] = {wantGod, wantSpeed, g_infFuel.load(std::memory_order_relaxed), g_infNitro.load(std::memory_order_relaxed),
                         g_tyres.load(std::memory_order_relaxed), g_drift.load(std::memory_order_relaxed)};
    static_assert(std::size(wants) == std::size(g_vehFx));
    bool changed = false, active = false;
    for (size_t i = 0; i < std::size(g_vehFx); ++i)
        changed |= wants[i] != g_vehFx[i]->level, active |= wants[i] || g_vehFx[i]->on;
    if (active && (changed || frame % 15 == 0)) {
        Handle veh = PlayerVehicle(ped);
        for (size_t i = 0; i < std::size(g_vehFx); ++i)
            SyncVeh(*g_vehFx[i], wants[i], veh, frame);
    }

    bool freeze = g_freezeTime.load(std::memory_order_relaxed);
    if (freeze != g_clockPaused && Call(N_PAUSE_CLOCK, Args().b(freeze)))
        g_clockPaused = freeze;

    if (g_vehChecked.load(std::memory_order_relaxed) < g_vehs.size())
        CheckVehicleModels();
    if (int idx = g_reqSpawn.exchange(-1); idx >= 0 && idx < int(g_vehs.size())) {
        if (g_pv.stage != 0) {
            g_pv.cancel = true;  // let the preview go first; the request waits
            int none = -1;
            g_reqSpawn.compare_exchange_strong(none, idx);
        } else {
            SpawnStart(ped, idx);
        }
    } else if (g_sp.stage != 0) {
        SpawnStep();
    }
    PreviewStep(ped, frame);
    TrackerStep();
    FlipStep();
    SpeedoStep(ped);
    AirStep();
    EquipStep();
    CustomizeStep(ped);
    DeletePendingStep();
    OrphanStep();
    DeleteCheckStep(frame);
    FocusStep(ped, frame);
    PvStep(ped, frame);
    EspStep(ped);
    SilentAimStep(ped);
    RecoilStep(ped);
    RadioStep(ped);
    WardrobeStep(ped);
    if (static bool fitOnce = false; !fitOnce) {
        fitOnce = true;
        FitRefresh();
    }
    const bool inVehicle = bool(PlayerVehicle(ped));
    g_inVehicle.store(inVehicle, std::memory_order_relaxed);
    camera::Tick(inVehicle, core::Now());
    if (N_GET_ATTR_RANK.n && N_SET_ATTR_RANK.n)
        GymStep(ped);
    WalletStep(ped);
    BankStep();
    lua::Tick();
    RelStep(core::Now());
    ProfileStep(core::Now());
    ShotStep(ped);
    WeaponGiveStep(ped);
    FireStep(ped);
    ModelCacheStep(core::Now());

    if (g_reqHeal.exchange(false)) {
        int max = CallInt(N_GET_ENTITY_MAX_HEALTH, Args().h(ped).b(false));
        if (max > 0 && Call(N_SET_ENTITY_HEALTH, Args().h(ped).i(max).h({}).b(false).b(false)))
            menu::Notify("Health restored");
    }
    MovementStep(ped, frame);
    if (g_reqArmour.exchange(false))
        FillArmour(ped);
    if (g_reqSavePlace.exchange(false))
        SavePlaceHere(ped);
    if (int i = g_reqPlace.exchange(-1); i >= 0 && g_tp.stage == 0) {
        Place p;
        {
            std::lock_guard lock(g_placesMutex);
            if (size_t(i) < g_places.size())
                p = g_places[size_t(i)];
        }
        if (!p.name.empty())
            TeleportTo(ped, p.x, p.y, p.z, true, p.name);
    }
    if (g_reqBack.exchange(false) && g_tp.stage == 0) {
        Place b;
        bool have;
        {
            std::lock_guard lock(g_placesMutex);
            b = g_back;
            have = g_haveBack;
        }
        if (have)
            TeleportTo(ped, b.x, b.y, b.z, true, "where you were");
        else
            menu::Notify("No teleport yet");
    }
    if (g_reqTeleport.exchange(false) && g_tp.stage == 0)
        TeleportStart(ped);
    else if (g_tp.stage == 1)
        TeleportStep();
}

// Every running script tick; the work runs once per game frame.
static void Tick() {
    g_frameTicks.fetch_add(1, std::memory_order_relaxed);
    double now = core::Now();
    if (now - g_lastFrameCheck < 0.002)
        return;
    g_lastFrameCheck = now;
    int frame = CallInt(N_GET_FRAME_COUNT, {}, -1);
    int prev = g_frame.load(std::memory_order_relaxed);
    if (frame == prev || frame < 0 || !g_frame.compare_exchange_strong(prev, frame))
        return;
    static double last = now;
    g_playTime += std::min(now - last, 0.25);
    last = now;
    OnFrame(frame);
}

bool InVehicle() { return g_inVehicle.load(std::memory_order_relaxed); }

void Init() {
    int found = 0;
    for (Nat* n : kAll) {
        n->n = natives::Find(n->name);
        found += n->n != nullptr;
        if (!n->n)
            LOG_W("features: native %s not found; features using it are off", n->name);
    }
    std::string why;
    if (LoadVehicles(why))
        LOG_I("features: vehicle list: %zu vehicles in %zu classes", g_vehs.size(), g_vehClasses.size());
    else
        LOG_W("features: %s", why.c_str());
    LocateCreate();
    LocateMoney();
    LocateEsp();
    LocateVehMods();
    LoadCustomize();
    LocateSpeedo();
    LocateMaskPass();
    InstallFireHook();
    LoadPlaces();
    if (std::string wwhy; !LoadWeapons(wwhy))
        LOG_W("features: weapon list: %s", wwhy.c_str());
    else
        LOG_I("features: weapon list: %zu weapons", g_weapons.size());
    BuildMenu();
    menu::LoadValues(core::Home() / "settings" / "menu.ini");
    radio::SetGamePausedProbe(&GamePausedProbe);
    {  // a core reload keeps Skyline Station if it is in the wheel (the toggle is never saved, so it would start off
       // and the step would take the station out)
        std::string why;
        if (station::Check(why) && station::Published())
            g_stationWant = true;
    }
    menu::LoadHotkeys(core::Home() / "settings" / "hotkeys.ini");
    ApplyMenuLook();
    radio::SetVolume(g_radioVolume.load() / 100.0f);
    radio::SetShuffle(g_radioShuffle.load());
    radio::SetNormalize(g_radioNormalize.load());
    radio::SetLevel(float(g_radioLevel.load()));
    LoadEqPreset();
    camera::SetFirstPerson(g_firstPerson.load());
    camera::SetFirstPersonInVehicles(g_firstPersonVeh.load());
    {  // one-time: the single "First Person FOV" (2026-12-14) becomes First Person On Foot
        const std::filesystem::path ini = core::Home() / "settings" / "menu.ini";
        if (FILE* f = fopen(ini.c_str(), "rb")) {
            char line[256];
            while (fgets(line, sizeof line, f))
                if (std::strncmp(line, "Visuals/First Person FOV=", 25) == 0 && g_fov[camera::kFpFoot].load() == 0)
                    g_fov[camera::kFpFoot] = std::clamp(atoi(line + 25), 0, 120);
            fclose(f);
        }
    }
    for (int v = 0; v < camera::kFovViews; v++)
        camera::SetFov(camera::FovView(v), g_fov[v].load());
    script::SetFrame(Tick);
    LOG_I("features: %d/%zu natives resolved", found, std::size(kAll));
}

void Shutdown() {
    core::Unhook(g_fireSlot);  // the jump stays (the loader's); our handler goes before the core is unmapped
#if SKYLINE_DEV
    // A core reload: undo what is applied (the new core starts with everything off), then stop ticking.
    std::string err;
    bool any = MovementActive() || g_clockPaused || g_vehGodFx.on || g_vehSpeedFx.on || g_nitroFx.on || g_tp.stage == 1 || g_pv.stage != 0 ||
               !g_highlighted.empty() || g_maskPass;
    for (PedToggle* t : kToggles)
        any |= t->applied;
    if (any) {
        bool ok = script::Run(
            [] {
                MovementShutdown();
                Handle ped = PlayerPed();
                for (PedToggle* t : kToggles)
                    if (t->applied && ped) {
                        t->apply(ped, false);
                        t->applied = false;
                    }
                for (VehEffect* e : g_vehFx)
                    if (e->on) {
                        if (Exists(e->on))
                            e->apply(e->on, 0);
                        e->on = {};
                    }
                if (g_clockPaused && Call(N_PAUSE_CLOCK, Args().b(false)))
                    g_clockPaused = false;
                g_tp.stage = 0;
                if (g_pv.stage != 0)
                    PreviewEnd("core unloading");
                GlowClear();
            },
            1000, err);
        if (!ok)
            LOG_W("features: could not turn effects off before unloading: %s", err.c_str());
    }
    MoneyRecorderStop();
#endif
    core::Unhook(g_maskSlot);
    // Lua states are closed on the script thread (a script may be inside a native); else once ticks have stopped
    script::SetFrame(nullptr);
    script::SetPinFilter(nullptr);
#if SKYLINE_DEV
    if (script::Run([] { lua::Shutdown(); }, 1000, err))
        return;
#endif
    lua::Shutdown();  // the title is closing: PengVIn has stopped the ticks, waiting for one only uses up its time to close
}

void DrawOverlay(ImDrawList* dl, float w, float h, double now) {
    DrawEspBoxes(dl, w, h, now);
    DrawCrosshair(dl, w, h);
    DrawSpeedo(dl, w, h);
    lua::Draw(dl, w, h);
}

bool WantsOverlay() {
#if SKYLINE_DEV
    if (static const bool fake = getenv("SKYLINE_SPEEDO"); fake)  // offline speedometer pictures (DrawSpeedo)
        return true;
#endif
    return lua::WantsOverlay() || g_esp.load(std::memory_order_relaxed) || g_espAnimals.load(std::memory_order_relaxed) || g_speedo.load(std::memory_order_relaxed) ||
           (g_silentAim.load(std::memory_order_relaxed) && g_saShowFov.load(std::memory_order_relaxed));
}

json Status() {
    json t = json::object();
    for (PedToggle* x : kToggles)
        t[x->id] = {{"want", x->want.load()}, {"applied", x->applied}};
    t["never_wanted"] = g_neverWanted.load();
    for (VehEffect* e : g_vehFx)
        t[e->id] = {{"level", e->level}, {"on_vehicle", bool(e->on)}};
    t["clock_paused"] = g_clockPaused;
    json missing = json::array();
    for (Nat* n : kAll)
        if (!n->n)
            missing.push_back(n->name);
    std::string why;
    std::vector<uint32_t> w = WeatherHashes(&why);
    json wj = json::array();
    for (uint32_t h : w)
        wj.push_back(WeatherLabel(h));
    return {{"frame", g_frame.load()},
            {"ticks", g_frameTicks.load()},
            {"toggles", t},
            {"teleport_stage", g_tp.stage},
            {"refused_calls", g_refused.load()},
            {"weather_types", wj},
            {"vehicle_spawner", g_create ? json("ready") : json(g_createWhy)},
            {"vehicles_checked", g_vehChecked.load()},
            {"spawn_stage", g_sp.stage},
            {"preview_stage", g_pv.stage},
            {"preview_want", g_previewWant.load()},
            {"weather_why", why},
            {"missing_natives", missing}};
}

}  // namespace features
