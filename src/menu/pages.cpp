#include "menu/pages.h"

#include "core/core.h"
#include "core/save.h"
#include "features/speedo.h"
#include "features/aim.h"
#include "features/chams.h"
#include "features/esp.h"
#include "features/fitness.h"
#include "features/customize.h"
#include "features/garage.h"
#include "features/money.h"
#include "features/movement.h"
#include "features/teleport.h"
#include "features/player.h"
#include "features/skyline_radio.h"
#include "features/spawner.h"
#include "features/story.h"
#include "features/vehicle.h"
#include "features/vehicle_create.h"
#include "features/vehicle_list.h"
#include "features/view.h"
#include "features/wardrobe.h"
#include "features/weapons.h"
#include "features/world.h"
#include "game/calls.h"
#include "game/camera.h"
#include "game/native_list.h"
#include "game/peds.h"
#include "game/title.h"
#include "menu/menu.h"
#include "lua/scripting.h"
#include "gpu/vk.h"
#include "version.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <initializer_list>
#include <mutex>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace features {

std::string Missing(std::initializer_list<const Nat*> ns) {
    std::string m;
    for (const Nat* n : ns)
        if (!n->n)
            m += (m.empty() ? "" : ", ") + std::string(n->name);
    return m.empty() ? "" : " Unavailable: missing " + m + ".";
}

static std::atomic<int> g_menuSize{1}, g_menuColour{0}, g_menuSide{0}, g_menuX{75}, g_menuY{96};

void ApplyMenuLook() {
    constexpr float sizes[] = {0.85f, 1.0f, 1.2f};
    menu::SetScale(sizes[std::clamp(g_menuSize.load(), 0, 2)]);
    // the old Left / Right and speedometer corners (hidden, saved values) become X / Y once (2026-12-21)
    if (g_menuSide.exchange(0) == 1)
        g_menuX = -75;
    if (const int p = g_speedoPos.exchange(0)) {
        if (p == 2)
            g_speedoX = 50;
        else if (p == 3)
            g_speedoY = 50;
    }
    menu::SetPosition(float(g_menuX.load()), float(g_menuY.load()));
    menu::SetColour(g_menuColour.load());
}

static std::atomic<int> g_placeRemove{0};

static std::string OnOff(const std::atomic<bool>& f) { return f.load(std::memory_order_relaxed) ? "On" : "Off"; }

static void BuildPlayerTab(int player) {
    menu::AddDivider(player, "Survival");
    menu::AddToggle(player, "God Mode", std::string() + Missing({&N_SET_ENTITY_INVINCIBLE}), &g_god.want);
    menu::AddToggle(player, "Infinite Stamina", std::string() +
                    Missing({&N_SET_PED_CONFIG_FLAG, &N_SET_STAMINA_DEPLETION, &N_RESTORE_PED_STAMINA}),
                    &g_stamina.want);
    menu::AddToggle(player, "Infinite Focus", std::string() +
                    Missing({&N_ABILITY_ENABLED, &N_ABILITY_CHARGE, &N_ABILITY_METER}), &g_infFocus);
    menu::AddToggle(player, "No Ragdoll", std::string() + Missing({&N_SET_PED_CAN_RAGDOLL}),
                    &g_noRagdoll.want);
    menu::AddToggle(player, "Invisible", std::string() + Missing({&N_SET_ENTITY_VISIBLE}), &g_invisible.want);
    menu::AddAction(player, "Heal", std::string() + Missing({&N_GET_ENTITY_MAX_HEALTH, &N_SET_ENTITY_HEALTH}),
                    [] { g_reqHeal = true; });
    menu::AddAction(player, "Fill Armour", "Needs a vest" + Missing({&N_ARMOUR_MAX, &N_ARMOUR_SET}),
                    [] { g_reqArmour = true; });
    const std::string pushNa = Missing({&N_APPLY_FORCE, &N_ENTITY_SPEED_VECTOR, &N_SET_VELOCITY});
    int move = menu::AddPage("Movement", "Self");  // items keep their old "Self/..." ids
    menu::AddSubmenu(player, "Movement", "", move).right = [] {
        int on = g_noclip.load() + g_superJump.load() + (g_runSpeed.load() > 1.0f) + (g_swimSpeed.load() > 1.0f);
        return on ? std::to_string(on) + " on" : std::string();
    };
    menu::AddToggle(move, "Noclip", "WASD / left stick, Space / Ctrl, Shift fast" +
                    Missing({&N_SET_COORDS_HEADING, &N_DISABLE_COLLISION, &N_SET_HAS_GRAVITY, &N_CAM_ROT}), &g_noclip)
        .noSave = true;
    menu::AddFloat(move, "Noclip Speed", "m/s", &g_noclipSpeed, 2, 100, 2, "%.0f");
    menu::AddToggle(move, "Super Jump", pushNa + Missing({&N_JUMPING, &N_IN_AIR}), &g_superJump);
    menu::AddFloat(move, "Jump Height", "m", &g_jumpHeight, 2, 60, 1, "%.0f");
    menu::AddFloat(move, "Run Speed", pushNa, &g_runSpeed, 1, 5, 0.25f, "%.2fx");
    menu::AddFloat(move, "Swim Speed", pushNa, &g_swimSpeed, 1, 5, 0.25f, "%.2fx");
    menu::AddDivider(player, "Police");
    menu::AddToggle(player, "Never Wanted", std::string() +
                    Missing({&N_GET_PLAYER_WANTED_LEVEL, &N_SET_PLAYER_WANTED_LEVEL}), &g_neverWanted);
    menu::AddInt(player, "Wanted Level", "Press Enter to apply" + Missing({&N_SET_PLAYER_WANTED_LEVEL}),
                 &g_wantedLevel, 0, 5, 1, [] {
                     int lvl = g_wantedLevel.load();
                     Post([lvl] {
                         Handle ped = PlayerPed();
                         if (ped && Call(N_SET_PLAYER_WANTED_LEVEL, Args().h(ped).i(lvl)))
                             menu::Notify(lvl ? "Wanted level " + std::to_string(lvl) : "Wanted level cleared");
                     });
                 });
    menu::Last(player).noSave = menu::Last(player).enterApplies = true;
    {
        menu::Item& it = menu::AddList(player, "Ignored By", std::string() +
                                       Missing({&N_SET_POLICE_IGNORE_PLAYER, &N_SET_EVERYONE_IGNORE_PLAYER}),
                                       nullptr, {"Nobody", "Police", "Everyone"});
        it.noSave = true;  // the hidden switches are saved
        it.vget = [] { return g_everyoneIgnore.want.load() ? 2 : g_policeIgnore.want.load() ? 1 : 0; };
        it.vset = [](int v) { g_policeIgnore.want = v == 1, g_everyoneIgnore.want = v == 2; };
    }
    menu::AddDivider(player, "Character");
    int wardrobe = menu::AddPage("Wardrobe");
    menu::AddSubmenu(player, "Wardrobe", "", wardrobe);
    BuildWardrobeMenu(wardrobe);
    int fit = menu::AddPage("Fitness");
    menu::AddSubmenu(player, "Fitness", "", fit);
    {
        menu::AddDivider(fit, "Stats");
        const std::string need = Missing({&N_GET_ATTR_RANK, &N_SET_ATTR_RANK, &N_STAT_SET_INT, &N_PERSCHAR_OF_PED, &N_PERSCHAR_HASH});
        const char* const names[kGymBars] = {"Health", "Stamina", "Melee Stamina", "Focus"};
        for (int i = 0; i < kGymBars; i++) {
            menu::Item& it = menu::AddInt(fit, names[i], need, &g_gymBar[i], 0, 100, 5, [i] {
                int v = g_gymBar[i].load();
                Post([i, v] { GymSet(i, v); });
            });
            it.key = std::string("Fitness/Stat ") + names[i], it.noSave = true, it.wrap = false;
        }
        menu::AddAction(fit, "Max Stats", need, [] { Post([] { GymSet(-1, 100); }); }).key = "Self/Max Gym Stats";
        menu::AddToggle(fit, "Lock Stats", need, &g_gymLock).noSave = true;
        menu::SetOnEnter(fit, [](menu::Page&) { Post([] { FitRefresh(); }); });
        std::string fna = Missing({&N_STAT_GET_INT, &N_STAT_SET_INT, &N_PERSCHAR_OF_PED, &N_PERSCHAR_HASH});
        menu::AddDivider(fit, "Levels");
        auto lvl = [&](const char* label, std::atomic<int>* v, int hi, int which) {
            menu::Item& it = menu::AddInt(fit, label, (which ? "" : "Reload your save to see the muscle") + fna, v, 1, hi, 1,
                         [v, which] {
                             int x = v->load();
                             Post([x, which] {
                                 FitApply(which == 0 ? x : 0, which == 1 ? x : 0, which == 2 ? x : 0, false);
                             });
                         });
            it.noSave = true, it.enterApplies = true;
        };
        lvl("Strength", &g_fitStr, 5, 0);
        lvl("Cardio", &g_fitCardio, 4, 1);
        lvl("Focus", &g_fitFocus, 4, 2);
        menu::AddAction(fit, "Max Levels", "Reload your save to see the muscle" + fna,
                        [] { Post([] { FitApply(0, 0, 0, true); }); }).key = "Fitness/Max All";
    }
}

static void BuildVehicleTab(int vehicle) {
    menu::AddDivider(vehicle, "Get a Vehicle");
    int spawner = menu::AddPage("Spawn Vehicle");
    menu::AddSubmenu(vehicle, "Spawn Vehicle", g_create ? "" :
                     "Unavailable: " + g_createWhy + ".", spawner).right = [] { return std::to_string(g_vehs.size()); };
    BuildSpawnerMenu(spawner);
    // Not the player's garage: on 2026-12-13 the list held 7 vehicles while the owner owns 3, and no field of the
    // entries separates owned from not owned. Ownership is kept elsewhere (probably script save data).
    int pv = menu::AddPage("Stored Vehicles"), pvActions = menu::AddPage("Stored Vehicle", "Stored Vehicle");
    menu::AddSubmenu(vehicle, "Stored Vehicles", std::string() +
                     Missing({&N_ADD_STORED_VEHICLE, &N_RELEASE_KEPT_STATE, &N_EQUIP_SETUP_FORCED}), pv).right = [] {
        std::lock_guard<std::mutex> lock(g_pvMutex);
        return std::to_string(g_pvList.size());
    };
    menu::SetOnEnter(pv, [pvActions](menu::Page& p) { FillPvPage(p, pvActions); });
    menu::SetOnEnter(pvActions, FillPvActions);
    BuildMyCarsMenu(vehicle);
    menu::AddDivider(vehicle, "This Vehicle");
    BuildCustomizeMenu(vehicle);
    menu::AddAction(vehicle, "Repair", std::string() + Missing({&N_SET_VEHICLE_FIXED}), [] { Post(RepairVehicle); });
    menu::AddAction(vehicle, "Refuel", std::string() + Missing({&N_FUEL, &N_SET_FUEL}), [] { Post(Refuel); });
    menu::AddAction(vehicle, "Flip Upright", std::string() + Missing({&N_SET_ENTITY_ROTATION, &N_VEHICLE_ON_GROUND}),
                    [] { Post(FlipVehicle); });
    menu::AddAction(vehicle, "Unlock", std::string() +
                    Missing({&N_SET_VEHICLE_DOORS_LOCKED, &N_SET_VEHICLE_NEEDS_KEYS}), [] { Post(UnlockVehicle); })
        .key = "Vehicle/Unlock / No Keys";
    menu::AddAction(vehicle, "Remove Tracker", std::string() +
                    Missing({&N_GET_MOD_ITEM_IN_SLOT, &N_REMOVE_MOD_ITEM}), [] { Post(RemoveTracker); });

    // Settings pages keep the items' old "Vehicle/..." ids (saved values, hotkeys).
    menu::AddDivider(vehicle, "Settings");
    int prot = menu::AddPage("Protection", "Vehicle"), drive = menu::AddPage("Performance", "Vehicle");
    int fly = menu::AddPage("Vehicle Fly", "Vehicle"), speedo = menu::AddPage("Speedometer", "Vehicle");
    menu::AddSubmenu(vehicle, "Protection", "", prot).right = [] {
        int on = g_vehGod.load() + g_tyres.load() + g_stayOnBike.want.load() + g_infFuel.load() + g_infNitro.load();
        return on ? std::to_string(on) + " on" : std::string();
    };
    menu::AddSubmenu(vehicle, "Performance", "", drive).right = [] {
        int on = (g_vehSpeed.load() != 0) + g_drift.load() + g_hornBoost.load();
        return on ? std::to_string(on) + " on" : std::string();
    };
    menu::AddSubmenu(vehicle, "Vehicle Fly", "", fly).right = [] { return OnOff(g_vehFly); };
    menu::AddSubmenu(vehicle, "Speedometer", "", speedo).right = [] { return OnOff(g_speedo); };

    menu::AddToggle(prot, "God Mode", std::string() +
                    Missing({&N_GET_VEHICLE_PED_IS_USING, &N_SET_VEHICLE_STRONG}), &g_vehGod);
    menu::AddToggle(prot, "Bulletproof Tyres", std::string() + Missing({&N_SET_VEHICLE_TYRES_CAN_BURST}), &g_tyres);
    menu::AddToggle(prot, "Stay On Bike", std::string() + Missing({&N_CAN_KNOCK_OFF}), &g_stayOnBike.want);
    menu::AddToggle(prot, "Infinite Fuel", std::string() + Missing({&N_SET_FUEL}), &g_infFuel);
    menu::AddToggle(prot, "Infinite Nitro", std::string() + Missing({&N_HAS_NITRO, &N_SET_NITRO, &N_SET_NITRO_CAPACITY}), &g_infNitro);

    menu::AddList(drive, "Speed", std::string() +
                  Missing({&N_MODIFY_VEHICLE_TOP_SPEED, &N_SET_VEHICLE_CHEAT_POWER_INCREASE}),
                  &g_vehSpeed, {"Normal", "1.5x", "2x", "3x", "4x", "5x"}).key = "Vehicle/Speed Multiplier";
    menu::AddDivider(drive, "Drift");
    menu::AddToggle(drive, "Drift Mode", std::string() + Missing({&N_FORWARD_VECTOR, &N_ENTITY_SPEED_VECTOR, &N_APPLY_FORCE, &N_ROTATION_VELOCITY}),
                    &g_drift);
    menu::AddInt(drive, "Rear Grip", "", &g_driftGrip, 0, 100, 5).fmt = "%d%%";
    menu::Last(drive).key = "Vehicle/Drift Rear Grip";
    menu::AddInt(drive, "Drift Power", "", &g_driftPower, 0, 100, 10).fmt = "%d%%";
    menu::Last(drive).key = "Vehicle/Drift Power";
    menu::AddDivider(drive, "Horn Boost");
    menu::AddToggle(drive, "Horn Boost", std::string() + Missing({&N_PRESSING_HORN, &N_SET_VEHICLE_FORWARD_SPEED}),
                    &g_hornBoost);
    menu::AddFloat(drive, "Push", "m/s each second", &g_hornPower, 5, 100, 5, "%.0f");
    menu::Last(drive).key = "Vehicle/Horn Boost Push";
    menu::AddFloat(drive, "Top Speed", "m/s", &g_hornTop, 10, 200, 10, "%.0f");
    menu::Last(drive).key = "Vehicle/Horn Boost Top Speed";

    menu::AddToggle(fly, "Vehicle Fly", "WASD / left stick, Space / Ctrl" +
                    Missing({&N_SET_VELOCITY, &N_SET_HAS_GRAVITY, &N_SET_ENTITY_ROTATION}), &g_vehFly).noSave = true;
    menu::AddFloat(fly, "Fly Speed", "m/s", &g_flySpeed, 10, 200, 5, "%.0f");

    menu::AddToggle(speedo, "Speedometer", std::string() + Missing({&N_GET_ENTITY_SPEED}), &g_speedo);
    menu::AddList(speedo, "Style", "", &g_speedoStyle, SpeedoStyleNames(), SpeedoStylePicked).key =
        "Vehicle/Speedometer Style";
    int scripts = menu::AddPage("Lua Styles", "Scripts");
    lua::BuildMenu(scripts);
    menu::AddSubmenu(speedo, "Lua Styles", "Styles from the scripts folder", scripts);
    menu::AddList(speedo, "Units", "", &g_speedoUnits, {"mph", "km/h"}).key = "Vehicle/Speed Units";
    menu::AddInt(speedo, "Size", "", &g_speedoSize, 50, 200, 10).fmt = "%d%%";
    menu::Last(speedo).key = "Vehicle/Speedometer Size";
    menu::AddInt(speedo, "Position X", "- = from the right", &g_speedoX, -4000, 4000, 5).fmt = "%d px";
    menu::Last(speedo).key = "Vehicle/Speedometer X px";
    menu::AddInt(speedo, "Position Y", "- = from the bottom", &g_speedoY, -4000, 4000, 5).fmt = "%d px";
    menu::Last(speedo).key = "Vehicle/Speedometer Y px";
    // "Display" (owner 2026-12-22): the extra gauges and the strength of glow and shadows; their colours are with the others.
    menu::AddDivider(speedo, "Display");
    menu::AddToggle(speedo, "Turbo", "", &g_speedoTurbo).key = "Vehicle/Speedometer Turbo";
    menu::AddToggle(speedo, "Nitro", "With a tank", &g_speedoNitro).key = "Vehicle/Speedometer Nitro";
    menu::AddToggle(speedo, "Fuel", "", &g_speedoFuel).key = "Vehicle/Speedometer Fuel";
    menu::AddInt(speedo, "Glow", "0 = off", &g_speedoGlow, 0, 100, 10).fmt = "%d%%";
    menu::Last(speedo).key = "Vehicle/Speedometer Glow";
    menu::AddInt(speedo, "Shadows", "0 = off", &g_speedoShadow, 0, 100, 10).fmt = "%d%%";
    menu::Last(speedo).key = "Vehicle/Speedometer Shadow";
    menu::AddDivider(speedo, "Look");
    menu::AddList(speedo, "Colours", "", &g_speedoColours, kSpeedoColourSources, [] {
        if (g_speedoColours.load() == 2)
            SeedSpeedoColours();
        menu::Refresh();
    }).key = "Vehicle/Speedometer Colours";
    menu::AddColour(speedo, "Main", "Scale, rim", &g_speedoMain).key = "Vehicle/Speedometer Main Colour";
    menu::AddColour(speedo, "Second", "Needle, highlights", &g_speedoSecond).key = "Vehicle/Speedometer Second Colour";
    menu::AddColour(speedo, "Revs Colour", "Lit revs", &g_speedoRevs).key = "Vehicle/Speedometer Revs Colour";
    menu::AddColour(speedo, "Redline", "", &g_speedoRed).key = "Vehicle/Speedometer Redline Colour";
    menu::AddColour(speedo, "Numbers", "", &g_speedoText).key = "Vehicle/Speedometer Numbers Colour";
    menu::AddColour(speedo, "Nitro Colour", "", &g_speedoNos).key = "Vehicle/Speedometer Nitro Colour";
    menu::AddColour(speedo, "Fuel Colour", "", &g_speedoFuelC).key = "Vehicle/Speedometer Fuel Colour";
    menu::AddColour(speedo, "Boost Colour", "Boost bar, lit turbo ticks", &g_speedoBoost).key = "Vehicle/Speedometer Boost Colour";
    menu::AddColour(speedo, "Face", "Dial background", &g_speedoFace).key = "Vehicle/Speedometer Face Colour";
    menu::AddColour(speedo, "Glow Colour", "", &g_speedoGlowC).key = "Vehicle/Speedometer Glow Colour";
    menu::AddColour(speedo, "Shadow Colour", "", &g_speedoShadowC).key = "Vehicle/Speedometer Shadow Colour";
    menu::SetOnEnter(speedo, [](menu::Page& p) {  // styles from scripts come and go; the pickers only for Custom
        for (menu::Item& it : p.items)
            if (it.label == "Style")
                it.options = SpeedoStyleNames();
        const bool custom = g_speedoColours.load() == 2;
        menu::ShowOnly(p, [custom](const menu::Item& i) { return custom || !i.colour; });
    });
}

static void BuildCombatTab(int combat) {
    std::string fireNa = g_fireSlot >= 0 ? "" : " Unavailable: " + g_fireWhy + ".";
    int aim = menu::AddPage("Silent Aim"), bones = menu::AddPage("Body Parts", "Bones");
    int boom = menu::AddPage("Explosive Rounds", "Weapons");
    std::string hitNa = Missing({&N_IS_PED_SHOOTING, &N_LOS_PROBE, &N_SHAPE_RESULT});
    menu::AddDivider(combat, "Weapons");
    {
        int spawn = menu::AddPage("Spawn Weapon");
        const std::string giveNa = (g_create ? std::string() : " Unavailable: " + g_createWhy + ".") +
                                   Missing({&N_GIVE_WEAPON, &N_CARRYING_WEAPON, &N_SET_CURRENT_WEAPON});
        menu::AddSubmenu(combat, "Spawn Weapon", giveNa, spawn);
        for (const WeaponClass& c : g_weaponClasses) {
            std::vector<size_t> in;
            for (size_t i = 0; i < g_weapons.size(); ++i)
                if (g_weapons[i].cls == c.id)
                    in.push_back(i);
            if (in.empty())
                continue;
            int page = menu::AddPage(c.label, "Spawn Weapon/" + c.label);
            menu::AddSubmenu(spawn, c.label, "", page).right = [n = in.size()] { return std::to_string(n); };
            for (size_t i : in)
                menu::AddAction(page, g_weapons[i].name, "", [i] { g_reqWeapon = int(i); });
        }
        menu::AddAction(combat, "Fill Ammo", "Weapon in hand" + Missing({&N_AMMO_TYPE, &N_MAX_AMMO, &N_SET_AMMO_BY_TYPE}),
                        [] { g_reqAmmo = true; });
    }
    menu::AddToggle(combat, "Infinite Ammo", std::string() + Missing({&N_SET_PED_INFINITE_AMMO_ALL}), &g_infAmmo.want);
    menu::AddToggle(combat, "No Reload", std::string() + Missing({&N_SET_PED_INFINITE_AMMO_CLIP}),
                    &g_noReload.want);
    menu::AddDivider(combat, "Aiming");
    menu::AddSubmenu(combat, "Silent Aim", std::string() +
                     Missing({&N_NEARBY_PEDS, &N_WORLD_TO_SCREEN, &N_SHOOT_BULLET, &N_IS_PED_SHOOTING}), aim).right =
        [] { return OnOff(g_silentAim); };
    int tb = menu::AddPage("Trigger Bot", "Weapons"), rapid = menu::AddPage("Rapid Fire", "Weapons");
    menu::AddSubmenu(combat, "Trigger Bot", "", tb).right = [] { return OnOff(g_triggerBot); };
    menu::AddToggle(tb, "Trigger Bot", std::string() + Missing({&N_FREE_AIMING, &N_DISCHARGE, &N_LOS_PROBE}),
                    &g_triggerBot);
    menu::AddToggle(tb, "Threats Only", "Armed or hostile people", &g_tbThreatsOnly).key = "Weapons/Trigger Bot Threats Only";
    menu::AddToggle(combat, "No Spread", std::string() + fireNa, &g_noSpread);
    menu::AddToggle(combat, "No Recoil", std::string() +
                    Missing({&N_CAM_SHAKE_AMPLITUDE, &N_IS_PED_SHOOTING}), &g_noRecoil);
    menu::AddDivider(combat, "Damage");
    menu::AddSubmenu(combat, "Rapid Fire", "", rapid).right = [] { return OnOff(g_rapidFire); };
    menu::AddToggle(rapid, "Rapid Fire", std::string() + Missing({&N_SHOOT_BULLET, &N_IS_PED_SHOOTING, &N_RELOADING}),
                    &g_rapidFire);
    menu::AddInt(rapid, "Fire Rate", "Extra shots a second", &g_fireRate, 5, 60, 5);
    menu::AddToggle(combat, "One-Hit Kills", std::string() + hitNa + Missing({&N_IS_ENTITY_A_PED}), &g_oneHit);
    menu::AddSubmenu(combat, "Explosive Rounds", "", boom).right = [] { return OnOff(g_explosiveRounds); };
    menu::AddToggle(boom, "Explosive Rounds", std::string() + hitNa + Missing({&N_ADD_EXPLOSION}),
                    &g_explosiveRounds);
    menu::AddInt(boom, "Type", "", &g_explosionType, 0, 80).key =
        "Weapons/Explosion Type";
    menu::AddFloat(boom, "Size", "", &g_explosionSize, 0.1f, 10.0f, 0.1f, "%.1fx").key = "Weapons/Explosion Size";

    menu::AddToggle(aim, "Silent Aim", std::string() + fireNa, &g_silentAim);
    menu::AddToggle(aim, "Through Walls", "", &g_saWalls);
    menu::AddDivider(aim, "Targets");
    menu::AddToggle(aim, "Threats Only", "Armed or hostile people", &g_saHostileOnly);
    menu::AddToggle(aim, "Ignore Downed", "", &g_saIgnoreDowned);
    menu::AddSubmenu(aim, "Body Parts", "", bones).right = [] {
        int n = 0;
        for (int k : kAimOrder)
            n += g_saBones[k].load(std::memory_order_relaxed);
        return std::to_string(n) + " of " + std::to_string(std::size(kAimOrder));
    };
    menu::AddDivider(aim, "Circle");
    menu::AddToggle(aim, "Show Circle", "", &g_saShowFov);
    menu::AddFloat(aim, "Size", "", &g_saFov, 0.02f, 0.5f, 0.02f, "%.2f").key = "Silent Aim/Field Of View";
    for (int k : kAimOrder)
        menu::AddToggle(bones, kAimTargetNames[k], "", &g_saBones[k]);
}

static void BuildViewTab(int view) {
    int fovPage = menu::AddPage("Field of View"), esp = menu::AddPage("Ped ESP");
    int cross = menu::AddPage("Crosshair", "Crosshair Style");
    menu::AddDivider(view, "Camera");
    {
        menu::Item& it = menu::AddList(view, "First Person", "", nullptr, {"Off", "On Foot", "Always"});
        it.noSave = true;  // the hidden switches are saved
        it.vget = [] { return !g_firstPerson.load() ? 0 : g_firstPersonVeh.load() ? 2 : 1; };
        it.vset = [](int v) {
            g_firstPerson = v != 0;
            if (v)
                g_firstPersonVeh = v == 2;
        };
        it.action = [] {
            camera::SetFirstPerson(g_firstPerson.load());
            camera::SetFirstPersonInVehicles(g_firstPersonVeh.load());
        };
    }
    menu::AddSubmenu(view, "Field of View", "", fovPage);
    for (int v = 0; v < camera::kFovViews; v++) {
        const char* ids[camera::kFovViews] = {"First Person On Foot", "First Person In Vehicles", "Third Person On Foot",
                                              "Third Person In Vehicles"};
        if (v == camera::kFpFoot || v == camera::kTpFoot)
            menu::AddDivider(fovPage, v == camera::kFpFoot ? "First Person" : "Third Person");
        menu::AddInt(fovPage, v == camera::kFpFoot || v == camera::kTpFoot ? "On Foot" : "In Vehicles",
                     "0 = default", &g_fov[v], 0, 120, 5,
                     [v] { camera::SetFov(camera::FovView(v), g_fov[v].load()); })
            .key = std::string("Field of View/") + ids[v];
    }
    menu::AddDivider(view, "On Screen");
    menu::AddSubmenu(view, "Ped ESP", "", esp).right = [] {
        return std::string(g_esp.load() || g_espAnimals.load() ? "On" : "Off");
    };
    menu::AddToggle(esp, "Ped ESP", "Red = fighting you, orange = threat, grey = downed" +
                    Missing({&N_NEARBY_PEDS, &N_WORLD_TO_SCREEN, &N_IN_COMBAT}), &g_esp);
    menu::AddToggle(esp, "Dangerous Animals", std::string() +
                    Missing({&N_IS_ANIMAL, &N_IS_PREDATOR, &N_IS_DANGEROUS}), &g_espAnimals);
    menu::AddToggle(esp, "Threats Only", "Armed or hostile people", &g_espHostileOnly);
    menu::AddInt(esp, "Range", "", &g_espRange, 25, 400, 25).fmt = "%d m";
    menu::AddDivider(esp, "Look");
    menu::AddList(esp, "Style", "", &g_espStyle,
                  {"Skeleton", "Box", "Both", "Off", "Chams"},
                  [] { menu::Refresh(); });
    {
        int cham = menu::AddPage("Chams");
        menu::AddInt(cham, "Glow", "", &g_chamGlow, 0, 100, 5).fmt = "%d%%";
        menu::AddInt(cham, "Glow Size", "", &g_chamGlowSize, 2, 40, 2);
        menu::AddInt(cham, "Fill", "", &g_chamFill, 0, 100, 5).fmt = "%d%%";
        menu::AddInt(cham, "Outline", "", &g_chamEdgeAlpha, 0, 100, 5).fmt = "%d%%";
        menu::AddInt(cham, "Outline Thickness", "", &g_chamEdge, 1, 8);
        menu::AddInt(cham, "Weak Spots", "", &g_chamSpots, 5, 100, 5).fmt = "%d%%";
        menu::AddDivider(cham, "Colours");
        menu::AddList(cham, "Colour By", "", &g_chamBy, {"Type", "Health", "Visibility"}, [] { menu::Refresh(); });
        for (auto [label, c] : {std::pair{"Fighting You", &g_chamHostile}, {"Threats", &g_chamThreat}, {"Everyone Else", &g_chamOther},
                                {"In Sight", &g_chamSeen}, {"Behind Cover", &g_chamHidden}, {"Downed", &g_chamDowned}})
            menu::AddColour(cham, label, "", c).legacy = kChamLegacy;
        menu::SetOnEnter(cham, [](menu::Page& p) {  // only the colours in use
            const int by = g_chamBy.load();
            menu::ShowOnly(p, [by](const menu::Item& i) {
                if (i.colour == &g_chamHostile || i.colour == &g_chamThreat || i.colour == &g_chamOther)
                    return by == 0;
                if (i.colour == &g_chamSeen || i.colour == &g_chamHidden)
                    return by == 2;
                return true;
            });
        });
        // Listed under Style only while the style is Chams.
        menu::SetOnEnter(esp, [cham](menu::Page& p) {
            auto it = std::find_if(p.items.begin(), p.items.end(), [](const menu::Item& i) { return i.label == "Chams"; });
            bool want = g_espStyle.load() == kStyleChams;
            if (want == (it != p.items.end()))
                return;
            if (!want) {
                p.items.erase(it);
                return;
            }
            menu::Item i;
            i.kind = menu::Kind::Submenu, i.label = "Chams", i.page = cham;
            auto at = std::find_if(p.items.begin(), p.items.end(), [](const menu::Item& i) { return i.label == "Style"; });
            p.items.insert(at == p.items.end() ? at : at + 1, std::move(i));
        });
    }
    menu::AddToggle(esp, "Weak Spots", "Red = kill, yellow = knock down", &g_espWeak);
    menu::AddToggle(esp, "Show Distance", "", &g_espDistance);
    menu::AddSubmenu(view, "Crosshair", "", cross).right = [] { return OnOff(g_cross); };
    menu::AddToggle(cross, "Crosshair", std::string() +
                    Missing({&N_LOADING_SCREEN, &N_FADED_IN}), &g_cross).key = "Visuals/Crosshair";
    menu::AddToggle(cross, "First Person Only", "", &g_crossFpOnly);
    menu::AddDivider(cross, "Look");
    menu::AddList(cross, "Shape", "", &g_crossStyle, kCrossStyles);
    menu::AddColour(cross, "Colour", "", &g_crossColour).legacy = kCrossLegacy;
    menu::AddInt(cross, "Size", "", &g_crossSize, 2, 40);
    menu::AddInt(cross, "Gap", "", &g_crossGap, 0, 20);
    menu::AddInt(cross, "Thickness", "", &g_crossThick, 1, 6);
    menu::AddInt(cross, "Opacity", "", &g_crossAlpha, 10, 100, 10).fmt = "%d%%";
    // No Thermal Vision item: the game's see-through effect only made the picture grainy (owner, 2026-12-15).
}

static void BuildWorldTab(int world) {
    int weather = menu::AddPage("Weather");
    menu::AddDivider(world, "Travel");
    menu::AddAction(world, "Teleport to Waypoint", std::string() +
                    Missing({&N_IS_WAYPOINT_ACTIVE, &N_GET_WAYPOINT_COORDS, &N_SET_COORDS_HEADING, &N_GET_GROUND_Z}),
                    [] { g_reqTeleport = true; }).key = "Self/Teleport to Waypoint";
    int places = menu::AddPage("Saved Places");
    menu::AddSubmenu(world, "Saved Places", "", places).right = [] {
        std::lock_guard lock(g_placesMutex);
        return std::to_string(g_places.size());
    };
    menu::AddAction(world, "Back to Last Spot", "Before the last teleport", [] { g_reqBack = true; });
    menu::SetAnytime(places);
    menu::SetOnEnter(places, [](menu::Page& p) {
        p.items.clear();
        auto add = [&p](menu::Item it) {
            it.order = int(p.items.size());
            p.items.push_back(std::move(it));
        };
        menu::Item save;
        save.label = "Save This Place";
        save.action = [] { g_reqSavePlace = true; };
        save.key = "Saved Places/Save This Place";
        add(std::move(save));
        std::vector<std::string> names;
        {
            std::lock_guard lock(g_placesMutex);
            for (const Place& pl : g_places)
                names.push_back(pl.name);
        }
        if (names.empty())
            return;
        menu::Item div;
        div.kind = menu::Kind::Divider;
        div.label = "Go To";
        add(std::move(div));
        for (size_t i = 0; i < names.size(); ++i) {
            menu::Item it;
            it.label = names[i];
            it.action = [i] { g_reqPlace = int(i); };
            it.noSave = true;
            add(std::move(it));
        }
        menu::Item rm;
        rm.kind = menu::Kind::List;
        rm.label = "Remove";
        rm.desc = "Press Enter to remove";
        rm.options = names;
        rm.ivalue = &g_placeRemove;
        rm.enterApplies = rm.noSave = true;
        g_placeRemove = std::clamp(g_placeRemove.load(), 0, int(names.size()) - 1);
        rm.action = [] {
            RemovePlace(size_t(g_placeRemove.load()));
            menu::Refresh();
        };
        add(std::move(rm));
    });
    menu::AddDivider(world, "Population");
    menu::AddFloat(world, "Pedestrians", "", &g_pedDensity, 0, 100, 10, "%.0f%%");
    menu::AddFloat(world, "Traffic", "", &g_trafficDensity, 0, 100, 10, "%.0f%%");
    menu::AddDivider(world, "Time and Weather");
    {
        menu::Item& it = menu::AddInt(world, "Time of Day", std::string() +
                                      Missing({&N_SET_CLOCK_TIME}), &g_hour, 0, 23, 1, [] {
            int h = g_hour.load();
            Post([h] { Call(N_SET_CLOCK_TIME, Args().i(h).i(0).i(0).b(true)); });
        });
        it.noSave = true;
        it.wrap = true;
        it.fmt = "%02d:00";
    }
    menu::AddToggle(world, "Freeze Time", std::string() + Missing({&N_PAUSE_CLOCK}), &g_freezeTime);
    menu::AddSubmenu(world, "Weather", "", weather);
    menu::SetAnytime(weather);
    menu::SetOnEnter(weather, [](menu::Page& p) {
        p.items.clear();
        std::string why;
        std::vector<uint32_t> hs = WeatherHashes(&why);
        if (hs.empty()) {
            menu::Item it;
            it.label = "Unavailable";
            it.desc = why.empty() ? std::string("No weather types loaded.") : why;
            it.action = [] {};
            p.items.push_back(std::move(it));
            return;
        }
        // Named types first; the rest have no name in the game data (entries hold only the hash).
        std::stable_partition(hs.begin(), hs.end(), [](uint32_t h) { return WeatherLabel(h).rfind("Weather 0x", 0); });
        for (uint32_t h : hs) {
            menu::Item it;
            it.label = WeatherLabel(h);
            std::string label = it.label;
            it.action = [h, label] { SetWeather(h, label); };
            p.items.push_back(std::move(it));
        }
    });
}

static void BuildStoryTab(int story) {
    std::string moneyNa = g_money ? "" : " Unavailable: " + g_moneyWhy + ".";
    menu::AddDivider(story, "Money");
    menu::AddAction(story, "Fill Wallet", "Max $20,000" + moneyNa, [] { Post([] { FillWallet(PlayerPed()); }); });
    int bankPage = menu::AddPage("Bank");
    menu::AddSubmenu(story, "Bank", "", bankPage);
    BuildBankMenu(bankPage);
    menu::SetOnEnter(story, [](menu::Page&) {  // render thread: a plain memory read, no native
        uintptr_t o = StoryObject();
        int v = -1;
        if (o && Rd(o + 0x17C, v) && v >= 0 && v <= 100 && !g_relLock.load())
            g_relValue = v;
        Post([] {
            if (StoryObject())  // the profile lookup reads it without a check
                for (int who = 0; who < 2; ++who)
                    g_profilePick[who] = ProfileOf(who);
        });
    });
    std::string relNa = Missing({&N_GET_RELATIONSHIP, &N_SET_RELATIONSHIP, &N_SET_RELATIONSHIP_STATE});
    std::string profNa = Missing({&N_GET_TEMPERAMENT, &N_SET_TEMPERAMENT, &N_GET_TEMPERAMENT_COND,
                                  &N_SET_TEMPERAMENT_COND});
    menu::AddDivider(story, "Jason and Lucia");
    {
        menu::Item& it = menu::AddInt(story, "Relationship", "Press Enter to apply" + relNa, &g_relValue, 0, 100, 5,
                                      [] { Post([] { RelSet(g_relValue.load(), false); }); });
        it.noSave = it.enterApplies = true;
    }
    menu::AddToggle(story, "Lock Relationship", "", &g_relLock).noSave = true;
    menu::AddDivider(story, "Criminal Profile");
    for (int who = 0; who < 2; ++who) {
        menu::Item& it = menu::AddList(story, kStoryName[who], "Press Enter to apply" + profNa, &g_profilePick[who],
                                       {std::begin(kProfileName), std::end(kProfileName)}, [who] {
            Post([who] {
                int pick = std::clamp(g_profilePick[who].load(), 0, 4);
                if (ProfileSet(who, pick, false) && g_profileLock.load())
                    g_profileLocked[who] = pick;
            });
        });
        it.noSave = it.enterApplies = true;
    }
    menu::AddToggle(story, "Lock Profiles", "", &g_profileLock).noSave = true;
}

static void BuildSettingsTab(int settings) {
    // Ids stay "Settings/..." (saved values, hotkeys) now that they sit on their own pages.
    int look = menu::AddPage("Appearance", "Settings"), controls = menu::AddPage("Controls", "Settings");
    menu::AddSubmenu(settings, "Appearance", "", look).right = [] {
        return menu::kColours[size_t(std::clamp(g_menuColour.load(), 0, int(menu::kColours.size()) - 1))];
    };
    menu::AddSubmenu(settings, "Controls", "", controls).right = [] {
        return menu::HotkeyName(menu::kHotkeyKey | uint32_t(menu::OpenKey()));
    };

    menu::AddDivider(look, "Colour");
    menu::AddList(look, "Colour", "", &g_menuColour, menu::kColours, [] {
        ApplyMenuLook();
        menu::Refresh();
    });
    menu::AddColour(look, "Accent", "", &menu::CustomColour(0), ApplyMenuLook).key = "Settings/Custom Accent";
    menu::AddColour(look, "Second Accent", "", &menu::CustomColour(1), ApplyMenuLook).key = "Settings/Custom Second Accent";
    menu::AddColour(look, "Background", "", &menu::CustomColour(2), ApplyMenuLook).key = "Settings/Custom Background";
    {  // themes/<name>.ini; the pick is kept by name in settings/theme.ini (files come and go)
        const auto ini = core::Home() / "settings" / "theme.ini";
        std::string picked;
        if (std::ifstream f(ini); f && std::getline(f, picked) && picked.rfind("Theme=", 0) == 0)
            menu::SetTheme(picked.substr(6));
        menu::Item it;
        it.kind = menu::Kind::List, it.label = "Theme", it.noSave = true, it.wrap = true;
        it.options = menu::ThemeNames();
        auto names = std::make_shared<std::vector<std::string>>(it.options);
        it.vget = [names] {
            const std::string cur = menu::ThemeName();
            auto at = std::find(names->begin(), names->end(), cur);
            return at == names->end() ? 0 : int(at - names->begin());
        };
        it.vset = [names, ini](int i) {
            if (i < 0 || i >= int(names->size()))
                return;
            menu::SetTheme((*names)[size_t(i)]);
            core::SaveText(ini, "Theme=" + (*names)[size_t(i)] + "\n");
        };
        menu::Add(look, std::move(it));
        menu::AddAction(look, "Reload Theme", "", [] { menu::SetTheme(menu::ThemeName()); });
        menu::SetOnEnter(look, [names](menu::Page& p) {  // new theme files show up; the pickers only for Custom
            *names = menu::ThemeNames();
            for (menu::Item& i : p.items)
                if (i.label == "Theme")
                    i.options = *names;
            const bool custom = g_menuColour.load() == menu::kCustomColour;
            menu::ShowOnly(p, [custom](const menu::Item& i) { return custom || i.kind != menu::Kind::Colour; });
        });
    }
    menu::AddDivider(look, "Layout");
    menu::AddList(look, "Menu Size", "", &g_menuSize, {"Small", "Normal", "Large"}, ApplyMenuLook);
    menu::AddInt(look, "Menu X", "- = from the right", &g_menuX, -4000, 4000, 5, ApplyMenuLook).fmt = "%d px";
    menu::Last(look).key = "Settings/Menu X px";
    menu::AddInt(look, "Menu Y", "- = from the bottom", &g_menuY, -4000, 4000, 5, ApplyMenuLook).fmt = "%d px";
    menu::Last(look).key = "Settings/Menu Y px";

    menu::AddDivider(controls, "Opening the Menu");
    {
        menu::Item& key = menu::AddAction(controls, "Open Key", "", [] { menu::BindOpen(false); });
        key.right = [] { return menu::HotkeyName(menu::kHotkeyKey | uint32_t(menu::OpenKey())); };
        key.noHotkey = true;
    }
    {
        menu::Item& pad = menu::AddAction(controls, "Open on Controller", "", [] { menu::BindOpen(true); });
        pad.right = [] { return menu::HotkeyName(menu::kHotkeyPad | menu::OpenPad()); };
        pad.noHotkey = true;
    }
    menu::AddDivider(controls, "Hotkeys");
    int keys = menu::AddHotkeysPage();
    menu::AddSubmenu(controls, "All Hotkeys", "", keys).right = [] {
        return std::to_string(menu::HotkeyCount());
    };

    menu::AddDivider(settings, "About");
    menu::AddAction(settings, "Skyline " SKYLINE_VERSION, "", [] {});
}

// The pages. Reorganised 2026-12-15 (owner: cluttered). Items keep the ids they had before (Page::key, Item::key), so
// menu.ini and hotkeys.ini from older builds still apply, and an older core can read the files too.
void BuildMenu() {
    // Not tabs, never shown: the switches behind Player > Ignored By and View > First Person, for their hotkeys and
    // saved values. Must come before the tabs: a hotkey fires the first item with its id.
    int hiddenPlayer = menu::AddPage("Player", "Self");
    menu::AddToggle(hiddenPlayer, "Police Ignore You", "", &g_policeIgnore.want);
    menu::AddToggle(hiddenPlayer, "Everyone Ignores You", "", &g_everyoneIgnore.want);
    int hiddenLook = menu::AddPage("Appearance", "Settings");  // older menu.ini: Left / Right, speedometer corner
    menu::AddList(hiddenLook, "Menu Position", "", &g_menuSide, {"Left", "Right"});
    menu::AddList(hiddenLook, "Position", "", &g_speedoPos, kSpeedoPositions).key = "Vehicle/Speedometer Position";
    int hidden = menu::AddPage("View", "Visuals");
    menu::AddToggle(hidden, "First Person", "", &g_firstPerson,
                    [] { camera::SetFirstPerson(g_firstPerson.load()); });
    menu::AddToggle(hidden, "First Person In Vehicles", "", &g_firstPersonVeh,
                    [] { camera::SetFirstPersonInVehicles(g_firstPersonVeh.load()); });

    int player = menu::AddTab("Player", menu::Icon::Player, "Self");
    int vehicle = menu::AddTab("Vehicle", menu::Icon::Vehicle);
    int combat = menu::AddTab("Combat", menu::Icon::Combat, "Weapons");
    int view = menu::AddTab("View", menu::Icon::View, "Visuals");
    int world = menu::AddTab("World", menu::Icon::World);
    int story = menu::AddTab("Story", menu::Icon::Story);
    int radioPage = menu::AddTab("Radio", menu::Icon::Radio);
    int settings = menu::AddTab("Settings", menu::Icon::Settings);

    BuildPlayerTab(player);
    BuildVehicleTab(vehicle);
    BuildCombatTab(combat);
    BuildViewTab(view);
    BuildWorldTab(world);
    BuildStoryTab(story);
    BuildRadioMenu(radioPage);
    BuildSettingsTab(settings);
}

}  // namespace features
