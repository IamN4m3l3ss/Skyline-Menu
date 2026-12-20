#pragma once
// Explosive rounds, one-hit kills, the weapon in hand.
#include "game/calls.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace features {

inline std::atomic<bool> g_explosiveRounds{false}, g_oneHit{false};
inline std::atomic<int> g_explosionType{0};
inline std::atomic<float> g_explosionSize{1.0f};

uint32_t CurrentWeapon(Handle ped);
void ShotStep(Handle ped);

// Weapon spawner: db/weapons.json (VISE's catalog, MIT), given through the game's inventory (StartGive).
struct WeaponInfo {
    uint32_t hash = 0;
    std::string name, cls;
};
struct WeaponClass {
    std::string id, label;
};
inline std::vector<WeaponInfo> g_weapons;
inline std::vector<WeaponClass> g_weaponClasses;
bool LoadWeapons(std::string& why);
inline std::atomic<int> g_reqWeapon{-1};  // index into g_weapons
inline std::atomic<bool> g_reqAmmo{false};
void WeaponGiveStep(Handle ped);
void FillAmmo(Handle ped, uint32_t weapon);
// Resting on a weapon in the spawner shows it turning in front of the camera: a real weapon object made by the game's
// own async create (owned by our script), moved every frame, deleted when the hover moves on or the menu closes.
inline std::atomic<int> g_weaponHover{-1};
void WeaponPreviewStep(Handle ped);
void WeaponPreviewEnd(const char* why);
bool WeaponPreviewActive();

// Rapid fire: extra bullets of the weapon in hand while the trigger is held and the gun really fires.
// Trigger bot: fires the weapon in hand (the game's own use-weapon task) while you aim at someone.
inline std::atomic<bool> g_rapidFire{false}, g_triggerBot{false}, g_tbThreatsOnly{false};
inline std::atomic<int> g_fireRate{20};  // extra shots a second
void FireStep(Handle ped);

}  // namespace features
