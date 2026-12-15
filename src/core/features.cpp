#include "core/gpu.h"
#include "core/features.h"

#include "core/core.h"
#include "core/camera.h"
#include "core/menu.h"
#include "core/natives.h"
#include "core/probe.h"
#include "core/radio.h"
#include "core/station.h"
#include "core/script.h"
#include "version.h"

#include <windows.h>

#include <imgui.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <string>
#include <string_view>
#include <vector>

namespace features {
namespace {

using json = nlohmann::json;

// ------------------------------------------------------------------ natives
// Slot conventions (checked in game, see CLAUDE.md): handles 2 slots, vectors 2 slots (x, y | z), bools/ints 1 slot,
// floats as f32 bits in a slot. Each native's slot count is checked against the database before it is called.
// Every native used here is called the same way by VISE on this build, and the handlers of the ones that index or
// dereference vehicle parts were read in the pristine image (2026-12-12). Not used, on purpose:
// VEHICLE::GET_CLOSEST_VEHICLE crashes in its per-vehicle filter (null component, title+0x4AAD563).
struct Nat {
    const char* name;
    const natives::Native* n = nullptr;
};
// player
Nat N_PLAYER_PED_ID{"PLAYER::PLAYER_PED_ID"};
Nat N_GET_FRAME_COUNT{"MISC::GET_FRAME_COUNT"};
Nat N_SET_ENTITY_INVINCIBLE{"ENTITY::SET_ENTITY_INVINCIBLE"};
Nat N_GET_ENTITY_MAX_HEALTH{"ENTITY::GET_ENTITY_MAX_HEALTH"};
Nat N_SET_ENTITY_HEALTH{"ENTITY::SET_ENTITY_HEALTH"};
Nat N_GET_PLAYER_WANTED_LEVEL{"PLAYER::GET_PLAYER_WANTED_LEVEL"};
Nat N_CLEAR_PLAYER_WANTED_LEVEL{"PLAYER::CLEAR_PLAYER_WANTED_LEVEL"};
Nat N_SET_PLAYER_WANTED_LEVEL{"PLAYER::SET_PLAYER_WANTED_LEVEL"};
Nat N_SET_POLICE_IGNORE_PLAYER{"PLAYER::SET_POLICE_IGNORE_PLAYER"};
Nat N_SET_EVERYONE_IGNORE_PLAYER{"PLAYER::SET_EVERYONE_IGNORE_PLAYER"};
Nat N_SET_ENTITY_VISIBLE{"ENTITY::SET_ENTITY_VISIBLE"};
Nat N_SET_PED_CAN_RAGDOLL{"PED::SET_PED_CAN_RAGDOLL"};
Nat N_SET_PED_CONFIG_FLAG{"PED::SET_PED_CONFIG_FLAG"};
Nat N_RESTORE_PED_STAMINA{"PED::_RESTORE_PED_STAMINA"};
Nat N_SET_STAMINA_DEPLETION{"PED::_SET_STAMINA_DEPLETION_MULTIPLIER"};
Nat N_SET_STAMINA_RECHARGE{"PED::_SET_STAMINA_RECHARGE_MULTIPLIER"};
// teleport
Nat N_IS_WAYPOINT_ACTIVE{"MAP::IS_WAYPOINT_ACTIVE"};
Nat N_GET_WAYPOINT_COORDS{"MAP::_GET_WAYPOINT_COORDS"};
Nat N_SET_COORDS_HEADING{"ENTITY::_SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET"};
Nat N_GET_ENTITY_HEADING{"ENTITY::GET_ENTITY_HEADING"};
Nat N_REQUEST_COLLISION_AT_COORD{"STREAMING::REQUEST_COLLISION_AT_COORD"};
Nat N_GET_GROUND_Z{"MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD"};
// vehicle
Nat N_DOES_ENTITY_EXIST{"ENTITY::DOES_ENTITY_EXIST"};
Nat N_GET_VEHICLE_PED_IS_USING{"PED::GET_VEHICLE_PED_IS_USING"};
Nat N_SET_VEHICLE_STRONG{"VEHICLE::SET_VEHICLE_STRONG"};
Nat N_SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED{"VEHICLE::SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED"};
Nat N_SET_VEHICLE_DEFORMATION_DISABLED{"VEHICLE::_SET_VEHICLE_DEFORMATION_DISABLED"};
Nat N_SHIELD_VEHICLE_PROOFS{"VEHICLE::_SHIELD_VEHICLE_PROOFS"};  // inverted: false shields
Nat N_SET_VEHICLE_TYRES_CAN_BURST{"VEHICLE::SET_VEHICLE_TYRES_CAN_BURST"};
Nat N_SET_VEHICLE_FIXED{"VEHICLE::SET_VEHICLE_FIXED"};
Nat N_SET_VEHICLE_TYRE_FIXED{"VEHICLE::SET_VEHICLE_TYRE_FIXED"};
Nat N_SET_VEHICLE_ENGINE_HEALTH{"VEHICLE::SET_VEHICLE_ENGINE_HEALTH"};
Nat N_SET_VEHICLE_BODY_HEALTH{"VEHICLE::SET_VEHICLE_BODY_HEALTH"};
Nat N_SET_VEHICLE_PETROL_TANK_HEALTH{"VEHICLE::SET_VEHICLE_PETROL_TANK_HEALTH"};
Nat N_SET_VEHICLE_DIRT_LEVEL{"VEHICLE::SET_VEHICLE_DIRT_LEVEL"};
Nat N_SET_VEHICLE_DOORS_LOCKED{"VEHICLE::SET_VEHICLE_DOORS_LOCKED"};
Nat N_SET_VEHICLE_NEEDS_KEYS{"VEHICLE::_SET_VEHICLE_NEEDS_KEYS"};
Nat N_SET_VEHICLE_NEVER_UNLOCKS{"VEHICLE::_SET_VEHICLE_NEVER_UNLOCKS"};
Nat N_GET_MOD_ITEM_IN_SLOT{"VEHICLE::_GET_CURRENT_MOD_ITEM_IN_SLOT_ON_VEHICLE"};
Nat N_REMOVE_MOD_ITEM{"VEHICLE::_REMOVE_MOD_ITEM_FROM_VEHICLE"};
Nat N_GET_ENTITY_SPEED{"ENTITY::GET_ENTITY_SPEED"};
Nat N_SET_VEHICLE_FORWARD_SPEED{"VEHICLE::SET_VEHICLE_FORWARD_SPEED"};
Nat N_MODIFY_VEHICLE_TOP_SPEED{"VEHICLE::MODIFY_VEHICLE_TOP_SPEED"};
Nat N_SET_VEHICLE_CHEAT_POWER_INCREASE{"VEHICLE::SET_VEHICLE_CHEAT_POWER_INCREASE"};
// world
Nat N_SET_CLOCK_TIME{"CLOCK::SET_CLOCK_TIME"};
Nat N_PAUSE_CLOCK{"CLOCK::PAUSE_CLOCK"};
Nat N_SET_CURR_WEATHER_STATE{"MISC::SET_CURR_WEATHER_STATE"};
// weapons
Nat N_SET_PED_INFINITE_AMMO_ALL{"WEAPON::_SET_PED_INFINITE_AMMO_ALL"};
Nat N_SET_PED_INFINITE_AMMO_CLIP{"WEAPON::_SET_PED_INFINITE_AMMO_CLIP"};
// vehicle spawner
Nat N_GET_PED_NEARBY_VEHICLES{"PED::GET_PED_NEARBY_VEHICLES"};
Nat N_GET_ENTITY_MODEL{"ENTITY::GET_ENTITY_MODEL"};
Nat N_GET_ENTITY_COORDS{"ENTITY::GET_ENTITY_COORDS"};
Nat N_IS_MODEL_VALID{"STREAMING::IS_MODEL_VALID"};
Nat N_IS_MODEL_A_VEHICLE{"STREAMING::IS_MODEL_A_VEHICLE"};
// Model type queries (null-checked model lookup, then the type byte; read 2026-12-12).
Nat N_IS_MODEL_A_BOAT{"VEHICLE::IS_THIS_MODEL_A_BOAT"};
Nat N_IS_MODEL_A_HELI{"VEHICLE::IS_THIS_MODEL_A_HELI"};
Nat N_IS_MODEL_A_PLANE{"VEHICLE::IS_THIS_MODEL_A_PLANE"};
Nat N_IS_MODEL_A_BICYCLE{"VEHICLE::IS_THIS_MODEL_A_BICYCLE"};
Nat N_REQUEST_MODEL{"STREAMING::REQUEST_MODEL"};
Nat N_HAS_MODEL_LOADED{"STREAMING::HAS_MODEL_LOADED"};
Nat N_SET_MODEL_AS_NO_LONGER_NEEDED{"STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED"};
Nat N_SET_ENTITY_AS_MISSION_ENTITY{"ENTITY::SET_ENTITY_AS_MISSION_ENTITY"};
Nat N_TASK_WARP_PED_INTO_VEHICLE{"TASK::TASK_WARP_PED_INTO_VEHICLE"};
Nat N_SET_VEHICLE_ENGINE_ON{"VEHICLE::SET_VEHICLE_ENGINE_ON"};
Nat N_DELETE_ENTITY_DEFERRED{"ENTITY::_DELETE_ENTITY_DEFERRED"};
Nat N_GET_ENTITY_POPULATION_TYPE{"ENTITY::GET_ENTITY_POPULATION_TYPE"};  // bits 18-21 of [e+0xE8], mapped
Nat N_IS_ENTITY_A_MISSION_ENTITY{"ENTITY::IS_ENTITY_A_MISSION_ENTITY"};  // ([e+0xE8] & 0x380000) == 0x180000
// Read offline (2026-12-12): camera getters only read the camera (rot: 1 int order -> v3 radians, checked live);
// gravity sets a flag on the physics block (null-checked); force HD sets a bit on the vehicle draw component and
// IS_VEHICLE_HIGH_DETAIL reads one (both null-checked). Not used: REQUEST_VEHICLE_HIGH_DETAIL_MODEL (writes through an
// unchecked component lookup) and SET_ENTITY_COLLISION (on vehicles it takes the same per-script lock as
// FREEZE_ENTITY_POSITION, which hung the game on the player).
// SET_ENTITY_COMPLETELY_DISABLE_COLLISION (2026-12-13) skips that lock: it goes straight to title+0x20833E0 (null-
// checked; on vehicles it writes component 0x32 only after title+0x4ED28B0 confirmed that same component).
// SET_ENTITY_ALPHA keeps the alpha value only for entity types 2 and 4: on vehicles only 0 (invisible) does anything.
Nat N_DISABLE_COLLISION{"ENTITY::SET_ENTITY_COMPLETELY_DISABLE_COLLISION"};  // h, toggle, keep physics
Nat N_CAM_COORD{"CAMERA::GET_FINAL_RENDERED_CAM_COORD"};
// Stored vehicle states (read offline 2026-12-13): one global list, count title+0xA4B9C2C, entry pointers
// title+0xA4B9C30. Entry: +0x00 flags (bit 32 = kept: only those can be released), +0x10 id (dword), +0x1C model
// (joaat), +0x20/+0x28 part hashes, +0x30/+0x38 paint records, +0x60 plate (8 chars).
// _ADD_VEHICLE_TO_STORED_VEHICLES (title+0x4ABDBB0): null-checked, appends a kept entry (flags 0x1FFFFFFFF) through
// title+0x594B040 and returns its id (0 = refused). _RELEASE_KEPT_VEHICLE_STATE (title+0x24EF5C0): removes the entry
// with that id only if it is kept. _EQUIP_VEHICLE_SETUP_FORCED (title+0x4AB6070): null-checked, applies the state with
// that id to the vehicle (title+0x57DFE60), reading the entry only; its third argument clears an in-use flag on a
// baked setup with that id (we pass -1, none).
Nat N_SET_OWNED_BY_PLAYER{"VEHICLE::SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER"};
// Relationship (read offline 2026-12-13): object [title+0xA94B7A8]: +0x17C value (int 0..100), +0x188 high bound,
// +0x18C low bound, +0x190 / +0x191 "no changes" bytes, +0x194 state (grade). _SET_RELATIONSHIP_VALUE(points, reason)
// (title+0x2851BD0) null-checks the object, does nothing while +0x190 or +0x191 is set, clamps to [low, high].
// _SET_RELATIONSHIP_STATE (title+0x2853590) has the same gates. _GET_RELATIONSHIP_VALUE returns float(+0x17C).
Nat N_GET_RELATIONSHIP{"PLAYER::_GET_RELATIONSHIP_VALUE"};
// ESP / silent aim (read offline 2026-12-13). GET_PED_NEARBY_PEDS (title+0x4BEAD50) allocates a new managed script
// array and writes its pointer to arg 1's first cell: {.., +0x10 count, .., +0x28 16-byte handles} (layout per
// Kerosene src/game.cpp, MIT). Copied at once, never kept. GET_SCREEN_COORD_FROM_WORLD_COORD(v3, float*, float*) -> bool.
// GET_PED_BONE_COORDS(ped, joaat(bone name), v3 offset) -> v3: bone ids are joaat("skel_head") etc. (checked live:
// GTA V's numeric ids return the entity position); it reads the skeleton component unchecked, see PedHasSkeleton.
// IS_PED_IN_COMBAT / _DEAD_OR_DYING / _A_PLAYER / _INCAPACITATED are null-checked. SHOOT_SINGLE_BULLET_BETWEEN_COORDS
// (v3 from, v3 to, damage, perfect, weapon, owner, audible, speed, invisible): weapon info looked up and checked.
Nat N_NEARBY_PEDS{"PED::GET_PED_NEARBY_PEDS"};
Nat N_WORLD_TO_SCREEN{"GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD"};
Nat N_BONE_COORDS{"PED::GET_PED_BONE_COORDS"};
Nat N_IN_COMBAT{"PED::IS_PED_IN_COMBAT"};
Nat N_DEAD_OR_DYING{"PED::IS_PED_DEAD_OR_DYING"};
Nat N_IS_PED_PLAYER{"PED::IS_PED_A_PLAYER"};
// _IS_INCAPACITATED(ped, false, false) (title+0x4F8BE40): the incapacitated task (0x13F) runs and the recovery one
// (0x12C) doesn't. IS_PED_INCAPACITATED reads a flag that was set on standing, fighting peds (owner, 2026-12-13).
Nat N_INCAPACITATED{"PED::_IS_INCAPACITATED"};
// _IN_DOWNED_MOTION_STATE (title+0x4BE8760, null-checked); _GET_PED_HEALTH_STATE (a byte per entity index,
// title+0x4E23950; values not mapped yet, logged on change). IS_PED_IN_WRITHE is NOT used: unchecked lookup.
Nat N_DOWNED_MOTION{"PED::_IN_DOWNED_MOTION_STATE"};
// Threat signals (all read offline 2026-12-13, pointers checked): relationship group (title+0x21454B0), armed
// (title+0x4AA7FF0), suspicion of the player (title+0x4516250, float), alerted (title+0x3EA0360).
Nat N_REL_GROUP{"PED::GET_PED_RELATIONSHIP_GROUP_HASH"};
Nat N_IS_ARMED{"WEAPON::IS_PED_ARMED"};
Nat N_SUSPICION{"PLAYER::_GET_SUSPICION_LEVEL_OF_PED"};
Nat N_ALERTED{"PED::_IS_PED_ALERTED"};
// The game's entity highlight (entity, on, colour): null-checked (title+0x3C25010 -> title+0xD0F1E0, priority 5).
// The colour is ONE global for every highlight (title+0x35D52D0 stores it at title+0x6B531E0).
// Entity mask (what Focus glows with; read offline 2026-12-15): both look the entity up null-checked, take the lock
// title+0x8528380 themselves; channel 0-5, strength clamped to 0..1.
Nat N_MASK_ADD{"GRAPHICS::_ADD_ENTITY_TO_ENTITY_MASK_WITH_INTENSITY"};
Nat N_MASK_REMOVE{"GRAPHICS::_REMOVE_ENTITY_FROM_ENTITY_MASK"};
// GTA V's SET_SEETHROUGH: starts / stops postfx 0x26B87DAC (title+0x3C236B0), no entity; game scripts use it.
Nat N_IS_ANIMAL{"ENTITY::GET_IS_ANIMAL"};
Nat N_IS_PREDATOR{"ENTITY::GET_IS_PREDATOR"};
Nat N_IS_DANGEROUS{"ENTITY::_GET_IS_DANGEROUS_ANIMAL"};
// Gym stats = ped attribute ranks (index 0 health, 1 stamina, 3 special ability = Focus; Kerosene asplayer.cpp, after
// VIper). Read offline: ped and index (< 37) checked, attribute null-checked, rank clamped to the attribute's max
// (title+0x18AF670). Live 2026-12-13: player 65/65/50; 999 reads back 100.
Nat N_GET_ATTR_RANK{"ATTRIBUTE::GET_ATTRIBUTE_RANK"};
Nat N_SET_ATTR_RANK{"ATTRIBUTE::SET_ATTRIBUTE_BASE_RANK"};
// The player's radio (read offline 2026-12-14): all three read the radio manager [title+0xAB5CDF8] unchecked, then the
// player's own emitter or the vehicle radio, null-checked (title+0x643DB0 / +0x643E10 / +0x4FD4560). Off/on send the
// game's category-8 radio message; the station hash is 0 while the radio is off.
Nat N_RADIO_STATION{"AUDIO::_GET_PLAYER_RADIO_STATION_HASH"};
// wardrobe (handlers read offline 2026-12-14; see the wardrobe section)
Nat N_APPLY_ITEM{"INVENTORY::_APPLY_INVENTORY_ITEM_TO_PED"};
Nat N_REMOVE_KIT{"PED::_REMOVE_OUTFIT_KIT_FROM_PED"};
// _GET_ENTITY_RADIO_IS_ON(entity, raw) (read offline 2026-12-14): entity and vehicle audio entity null-checked
// (title+0x350170, +0x1BE5130); raw = true returns the vehicle audio entity's radio-on byte +0x3D7. The station hash
// above keeps the last station after the radio is switched off (owner), so this decides "on".
Nat N_ENTITY_RADIO_ON{"AUDIO::_GET_ENTITY_RADIO_IS_ON"};
Nat N_PERSCHAR_OF_PED{"PERSCHAR::_GET_PERSCHAR_INDEX_FROM_PED_INDEX"};  // handlers + callees read offline,
Nat N_PERSCHAR_HASH{"PERSCHAR::_GET_PERSCHAR_INFO_HASH"};                // null-checked; live on Lucia: D058819F
Nat N_SET_VELOCITY{"ENTITY::SET_ENTITY_VELOCITY"};  // handler title+0x3C14F10 read: entity + component null-checked
Nat N_STAT_GET_INT{"STATS::STAT_ID_GET_INT"};  // handler + impl title+0xCA3540 read offline: unknown id -> false
Nat N_LOADING_SCREEN{"DLC::GET_IS_LOADING_SCREEN_ACTIVE"};  // handlers read offline: no arguments, plain getters
Nat N_FADED_IN{"CAMERA::IS_SCREEN_FADED_IN"};
Nat N_HEALTH_STATE{"PED::_GET_PED_HEALTH_STATE"};
Nat N_GET_ENTITY_HEALTH{"ENTITY::GET_ENTITY_HEALTH"};
// GET_ENTITY_TYPE: title+0x5DAB0D0 -> +0x10C8610, null-checked; 1 ped, 2 vehicle, 3 object (internal 3/2/4)
Nat N_ENTITY_TYPE{"ENTITY::GET_ENTITY_TYPE"};
Nat N_SHOOT_BULLET{"MISC::SHOOT_SINGLE_BULLET_BETWEEN_COORDS"};
// (amplitude) -> title+0x3CDDB90: the gameplay camera [title+0x99FECE8] (read unchecked: we check it) sets +0x30 of
// each of its active shakes (count +0x244, array +0x248, entries null-checked).
Nat N_CAM_SHAKE_AMPLITUDE{"CAMERA::SET_GAMEPLAY_CAM_SHAKE_AMPLITUDE"};
Nat N_SET_RELATIONSHIP{"PLAYER::_SET_RELATIONSHIP_VALUE"};
Nat N_SET_RELATIONSHIP_STATE{"PLAYER::_SET_RELATIONSHIP_STATE"};
// Criminal profile ("temperament"): per story character, keyed joaat("jason") / joaat("lucia"); the lookup
// (title+0x1B36C20) reads [title+0xA94B7A8] without a null check (we check it), the setters write a found entry only:
// +0x144 score (float), +0x148 condition (3 = Irredeemable).
Nat N_GET_TEMPERAMENT{"PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_VALUE"};
Nat N_SET_TEMPERAMENT{"PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_VALUE"};
Nat N_GET_TEMPERAMENT_LEVEL{"PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_LEVEL"};
Nat N_GET_TEMPERAMENT_COND{"PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_CONDITION"};
Nat N_SET_TEMPERAMENT_COND{"PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_CONDITION"};
Nat N_ADD_STORED_VEHICLE{"VEHICLE::_ADD_VEHICLE_TO_STORED_VEHICLES"};
Nat N_RELEASE_KEPT_STATE{"VEHICLE::_RELEASE_KEPT_VEHICLE_STATE"};
Nat N_EQUIP_SETUP_FORCED{"VEHICLE::_EQUIP_VEHICLE_SETUP_FORCED"};
// Fits one part (item hash). title+0x4ABE000: reads the mods component unchecked when the hash is a known part, so
// it is called only after VehHasMods. _IS_MOD_INSTALLED_ON_VEHICLE is null-checked (title+0x3817CB0).
Nat N_ADD_MOD_ITEM{"VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE"};
Nat N_IS_MOD_INSTALLED{"VEHICLE::_IS_MOD_INSTALLED_ON_VEHICLE"};
// Focus = the player's special ability, slot 0 (Kerosene, MIT: in game on 1.0.2.1 the bar stayed full through 45 s).
// Read offline 2026-12-13: (ped, slot[, float, bool, bool]); the ped lookups are null-checked (title+0x504FD40,
// title+0x1248370) and slot indexes the ped's ability table (+0x70) with a null check on the entry.
Nat N_ABILITY_ENABLED{"PLAYER::IS_SPECIAL_ABILITY_ENABLED"};
Nat N_ABILITY_CHARGE{"PLAYER::_CHANGE_PED_SPECIAL_ABILITY_METER"};
Nat N_ABILITY_METER{"PLAYER::_GET_PLAYER_SPECIAL_ABILITY_METER"};
// Weapons (read offline 2026-12-13, all ped lookups null-checked; layouts as Kerosene calls them, checked in game
// there): GET_SHAPE_TEST_RESULT writes the end point and normal with aligned 16-byte stores (title+0x1ABA1A0).
Nat N_IS_PED_SHOOTING{"PED::IS_PED_SHOOTING"};
Nat N_LOS_PROBE{"SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE"};  // v3 from, v3 to, flags, ignore, 7
Nat N_SHAPE_RESULT{"SHAPETEST::GET_SHAPE_TEST_RESULT"};  // id, int* hit, v3* end, v3* normal, handle* ent, bool
Nat N_ADD_EXPLOSION{"FIRE::ADD_EXPLOSION"};  // v3, type, scale, audible, invisible, shake
Nat N_GET_CURRENT_WEAPON{"WEAPON::GET_CURRENT_PED_WEAPON"};  // ped, Hash*, int, bool
Nat N_AMMO_TYPE{"WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON"};  // ped, weapon
Nat N_MAX_AMMO{"WEAPON::GET_MAX_AMMO"};  // ped, int*, weapon
Nat N_SET_AMMO_BY_TYPE{"WEAPON::SET_PED_AMMO_BY_TYPE"};  // ped, ammo type, amount, int
Nat N_IS_ENTITY_A_PED{"ENTITY::IS_ENTITY_A_PED"};
// Null-checked, acts only on helicopter-type vehicles (type byte +0xFA = 1, 5 or 6), read offline 2026-12-13.
Nat N_HELI_BLADES_FULL{"VEHICLE::SET_HELI_BLADES_FULL_SPEED"};
// The game's vehicle class: model info +0x3DA & 0x1F through the null-checked model lookup title+0xBF810 (read
// offline 2026-12-13). Numbers follow GTA V's order; mapping below from all 293 catalog models in game.
Nat N_VEH_CLASS_FROM_NAME{"VEHICLE::GET_VEHICLE_CLASS_FROM_NAME"};
Nat N_CAM_ROT{"CAMERA::GET_FINAL_RENDERED_CAM_ROT"};
Nat N_SET_HAS_GRAVITY{"ENTITY::SET_ENTITY_HAS_GRAVITY"};
Nat N_SET_FORCE_HD{"VEHICLE::SET_FORCE_HD_VEHICLE"};
Nat N_IS_VEH_HD{"VEHICLE::IS_VEHICLE_HIGH_DETAIL"};
Nat N_CREATE_VEHICLE_ASYNC{"VEHICLE::_CREATE_VEHICLE_FROM_SETUP_ASYNC"};  // 14 cells -> task
Nat N_DELETE_VEHICLE{"VEHICLE::DELETE_VEHICLE"};  // (Handle* aligned 16, zeroed): no script-owner gate
Nat N_SET_ENTITY_ALPHA{"ENTITY::SET_ENTITY_ALPHA"};      // (h, alpha 0..255, b skin): null-checked
Nat N_RESET_ENTITY_ALPHA{"ENTITY::RESET_ENTITY_ALPHA"};
Nat N_SET_ENTITY_HEADING{"ENTITY::SET_ENTITY_HEADING"};  // radians; |h| > 8*pi is ignored

Nat* kAll[] = {&N_PLAYER_PED_ID,
               &N_GET_FRAME_COUNT,
               &N_SET_ENTITY_INVINCIBLE,
               &N_GET_ENTITY_MAX_HEALTH,
               &N_SET_ENTITY_HEALTH,
               &N_GET_PLAYER_WANTED_LEVEL,
               &N_CLEAR_PLAYER_WANTED_LEVEL,
               &N_SET_PLAYER_WANTED_LEVEL,
               &N_SET_POLICE_IGNORE_PLAYER,
               &N_SET_EVERYONE_IGNORE_PLAYER,
               &N_SET_ENTITY_VISIBLE,
               &N_SET_PED_CAN_RAGDOLL,
               &N_SET_PED_CONFIG_FLAG,
               &N_RESTORE_PED_STAMINA,
               &N_SET_STAMINA_DEPLETION,
               &N_SET_STAMINA_RECHARGE,
               &N_IS_WAYPOINT_ACTIVE,
               &N_GET_WAYPOINT_COORDS,
               &N_SET_COORDS_HEADING,
               &N_GET_ENTITY_HEADING,
               &N_REQUEST_COLLISION_AT_COORD,
               &N_GET_GROUND_Z,
               &N_DOES_ENTITY_EXIST,
               &N_GET_VEHICLE_PED_IS_USING,
               &N_SET_VEHICLE_STRONG,
               &N_SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED,
               &N_SET_VEHICLE_DEFORMATION_DISABLED,
               &N_SHIELD_VEHICLE_PROOFS,
               &N_SET_VEHICLE_TYRES_CAN_BURST,
               &N_SET_VEHICLE_FIXED,
               &N_SET_VEHICLE_TYRE_FIXED,
               &N_SET_VEHICLE_ENGINE_HEALTH,
               &N_SET_VEHICLE_BODY_HEALTH,
               &N_SET_VEHICLE_PETROL_TANK_HEALTH,
               &N_SET_VEHICLE_DIRT_LEVEL,
               &N_SET_VEHICLE_DOORS_LOCKED,
               &N_SET_VEHICLE_NEEDS_KEYS,
               &N_SET_VEHICLE_NEVER_UNLOCKS,
               &N_GET_MOD_ITEM_IN_SLOT,
               &N_REMOVE_MOD_ITEM,
               &N_GET_ENTITY_SPEED,
               &N_SET_VEHICLE_FORWARD_SPEED,
               &N_MODIFY_VEHICLE_TOP_SPEED,
               &N_SET_VEHICLE_CHEAT_POWER_INCREASE,
               &N_SET_CLOCK_TIME,
               &N_PAUSE_CLOCK,
               &N_SET_CURR_WEATHER_STATE,
               &N_SET_PED_INFINITE_AMMO_ALL,
               &N_SET_PED_INFINITE_AMMO_CLIP,
               &N_GET_PED_NEARBY_VEHICLES,
               &N_GET_ENTITY_MODEL,
               &N_GET_ENTITY_COORDS,
               &N_IS_MODEL_VALID,
               &N_IS_MODEL_A_VEHICLE,
               &N_REQUEST_MODEL,
               &N_HAS_MODEL_LOADED,
               &N_SET_MODEL_AS_NO_LONGER_NEEDED,
               &N_SET_ENTITY_AS_MISSION_ENTITY,
               &N_TASK_WARP_PED_INTO_VEHICLE,
               &N_SET_VEHICLE_ENGINE_ON,
               &N_DELETE_ENTITY_DEFERRED,
               &N_DELETE_VEHICLE,
               &N_CREATE_VEHICLE_ASYNC,
               &N_CAM_COORD,
               &N_SET_OWNED_BY_PLAYER,
               &N_GET_RELATIONSHIP,
               &N_NEARBY_PEDS,
               &N_WORLD_TO_SCREEN,
               &N_BONE_COORDS,
               &N_IN_COMBAT,
               &N_DEAD_OR_DYING,
               &N_IS_PED_PLAYER,
               &N_INCAPACITATED,
               &N_DOWNED_MOTION,
               &N_REL_GROUP,
               &N_IS_ARMED,
               &N_SUSPICION,
               &N_ALERTED,
               &N_MASK_ADD,
               &N_MASK_REMOVE,
               &N_IS_ANIMAL,
               &N_IS_PREDATOR,
               &N_IS_DANGEROUS,
               &N_GET_ATTR_RANK,
               &N_SET_ATTR_RANK,
               &N_RADIO_STATION,
               &N_ENTITY_RADIO_ON,
               &N_LOADING_SCREEN,
               &N_PERSCHAR_OF_PED,
               &N_PERSCHAR_HASH,
               &N_STAT_GET_INT,
               &N_SET_VELOCITY,
               &N_FADED_IN,
               &N_APPLY_ITEM,
               &N_REMOVE_KIT,
               &N_HEALTH_STATE,
               &N_GET_ENTITY_HEALTH,
               &N_ENTITY_TYPE,
               &N_SHOOT_BULLET,
               &N_CAM_SHAKE_AMPLITUDE,
               &N_SET_RELATIONSHIP,
               &N_SET_RELATIONSHIP_STATE,
               &N_GET_TEMPERAMENT,
               &N_SET_TEMPERAMENT,
               &N_GET_TEMPERAMENT_LEVEL,
               &N_GET_TEMPERAMENT_COND,
               &N_SET_TEMPERAMENT_COND,
               &N_ADD_STORED_VEHICLE,
               &N_RELEASE_KEPT_STATE,
               &N_EQUIP_SETUP_FORCED,
               &N_ADD_MOD_ITEM,
               &N_IS_MOD_INSTALLED,
               &N_ABILITY_ENABLED,
               &N_ABILITY_CHARGE,
               &N_ABILITY_METER,
               &N_IS_PED_SHOOTING,
               &N_LOS_PROBE,
               &N_SHAPE_RESULT,
               &N_ADD_EXPLOSION,
               &N_GET_CURRENT_WEAPON,
               &N_AMMO_TYPE,
               &N_MAX_AMMO,
               &N_SET_AMMO_BY_TYPE,
               &N_IS_ENTITY_A_PED,
               &N_HELI_BLADES_FULL,
               &N_VEH_CLASS_FROM_NAME,
               &N_DISABLE_COLLISION,
               &N_CAM_ROT,
               &N_SET_HAS_GRAVITY,
               &N_SET_FORCE_HD,
               &N_IS_VEH_HD,
               &N_GET_ENTITY_POPULATION_TYPE,
               &N_IS_ENTITY_A_MISSION_ENTITY,
               &N_IS_MODEL_A_BOAT,
               &N_IS_MODEL_A_HELI,
               &N_IS_MODEL_A_PLANE,
               &N_IS_MODEL_A_BICYCLE,
               &N_SET_ENTITY_ALPHA,
               &N_RESET_ENTITY_ALPHA,
               &N_SET_ENTITY_HEADING};

struct Handle {
    uint64_t lo = 0, hi = 0;
    bool operator==(const Handle&) const = default;
    explicit operator bool() const { return lo || hi; }
};

struct Args {
    uint64_t s[32] = {};
    int n = 0;
    Args& h(Handle v) { return put(v.lo).put(v.hi); }
    Args& i(int64_t v) { return put(uint64_t(v)); }
    Args& b(bool v) { return put(v ? 1 : 0); }
    Args& f(float v) { return put(std::bit_cast<uint32_t>(v)); }
    Args& v3(float x, float y, float z) {
        return put(uint64_t(std::bit_cast<uint32_t>(x)) | uint64_t(std::bit_cast<uint32_t>(y)) << 32)
            .put(std::bit_cast<uint32_t>(z));
    }
    Args& p(const void* ptr) { return put(reinterpret_cast<uint64_t>(ptr)); }
    Args& put(uint64_t v) {
        if (n < 32)
            s[n++] = v;
        return *this;
    }
};

std::atomic<int> g_refused{0};

// Script thread only. r: 16 slots or null.
bool Call(const Nat& nat, const Args& a = {}, uint64_t* r = nullptr) {
    if (!nat.n)
        return false;
    if (nat.n->args >= 0 && nat.n->args != a.n) {
        if (g_refused.fetch_add(1) < 20)
            LOG_E("features: %s takes %d slots, the feature passed %d: not called", nat.name, nat.n->args, a.n);
        return false;
    }
    uint64_t tmp[16];
    return natives::Invoke(*nat.n, a.s, a.n, r ? r : tmp);
}

int CallInt(const Nat& nat, const Args& a = {}, int dflt = 0) {
    uint64_t r[16] = {};
    return Call(nat, a, r) ? int32_t(uint32_t(r[0])) : dflt;
}

float CallFloat(const Nat& nat, const Args& a = {}, float dflt = 0) {
    uint64_t r[16] = {};
    return Call(nat, a, r) ? std::bit_cast<float>(uint32_t(r[0])) : dflt;
}

Handle CallHandle(const Nat& nat, const Args& a = {}) {
    uint64_t r[16] = {};
    return Call(nat, a, r) ? Handle{r[0], r[1]} : Handle{};
}

bool Exists(Handle e) { return e && (CallInt(N_DOES_ENTITY_EXIST, Args().h(e)) & 0xFF) != 0; }

Handle PlayerPed() { return CallHandle(N_PLAYER_PED_ID); }

std::atomic<bool> g_inVehicle{false};  // every frame, for the overlay's input filter

// The vehicle the player is in (or entering), or a null handle.
Handle PlayerVehicle(Handle ped) {
    if (!ped)
        return {};
    Handle v = CallHandle(N_GET_VEHICLE_PED_IS_USING, Args().h(ped).b(false));
    return Exists(v) ? v : Handle{};
}

uint32_t Joaat(std::string_view s) {
    uint32_t h = 0;
    for (char c : s) {
        h += uint8_t(std::tolower(uint8_t(c)));
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

// Queue work for the script thread from a menu callback.
void Post(std::function<void()> fn) {
    if (!script::Post(std::move(fn)))
        menu::Notify("Game script thread not available");
}

// ------------------------------------------------------------------ ped toggles
// Toggles that set a state on the player ped: applied on change, and again every second while on (a new ped after
// death or a mission switch starts without it).
struct PedToggle {
    const char* id;
    std::atomic<bool> want{false};
    bool applied = false;
    int lastFrame = -100000;
    Handle ped;
    void (*apply)(Handle ped, bool on);
};

PedToggle g_god{"god_mode", {}, false, -100000, {},
                [](Handle p, bool on) { Call(N_SET_ENTITY_INVINCIBLE, Args().h(p).b(on)); }};
PedToggle g_policeIgnore{"police_ignore", {}, false, -100000, {},
                         [](Handle p, bool on) { Call(N_SET_POLICE_IGNORE_PLAYER, Args().h(p).b(on)); }};
PedToggle g_everyoneIgnore{"everyone_ignore", {}, false, -100000, {},
                           [](Handle p, bool on) { Call(N_SET_EVERYONE_IGNORE_PLAYER, Args().h(p).b(on)); }};
PedToggle g_noRagdoll{"no_ragdoll", {}, false, -100000, {},
                      [](Handle p, bool on) { Call(N_SET_PED_CAN_RAGDOLL, Args().h(p).b(!on)); }};
PedToggle g_invisible{"invisible", {}, false, -100000, {},
                      [](Handle p, bool on) { Call(N_SET_ENTITY_VISIBLE, Args().h(p).b(!on)); }};
// PCF_InfiniteStamina = 540 (VISE, binary-verified on 1.0.2.1; SET_PED_CONFIG_FLAG bounds-checks the index <= 0x45B).
PedToggle g_stamina{"infinite_stamina", {}, false, -100000, {}, [](Handle p, bool on) {
                        Call(N_SET_PED_CONFIG_FLAG, Args().h(p).i(540).b(on));
                        Call(N_SET_STAMINA_DEPLETION, Args().h(p).f(on ? 0.0f : 1.0f));
                        Call(N_SET_STAMINA_RECHARGE, Args().h(p).f(on ? 10.0f : 1.0f));
                    }};
PedToggle g_infAmmo{"infinite_ammo", {}, false, -100000, {},
                    [](Handle p, bool on) { Call(N_SET_PED_INFINITE_AMMO_ALL, Args().h(p).b(on)); }};
PedToggle g_noReload{"no_reload", {}, false, -100000, {},
                     [](Handle p, bool on) { Call(N_SET_PED_INFINITE_AMMO_CLIP, Args().h(p).b(on)); }};
PedToggle* kToggles[] = {&g_god,     &g_policeIgnore, &g_everyoneIgnore, &g_noRagdoll,
                         &g_invisible, &g_stamina,    &g_infAmmo,        &g_noReload};

std::atomic<bool> g_neverWanted{false};
std::atomic<bool> g_reqHeal{false}, g_reqTeleport{false};
std::atomic<int> g_wantedLevel{0};

// ------------------------------------------------------------------ vehicle effects
// An effect lives on the vehicle the player is in: applied when they get in (or change it), undone on that vehicle
// when they get out or turn it off.
struct VehEffect {
    const char* id;
    Handle on;          // vehicle it is applied to
    int level = 0;      // applied level, 0 = off
    int frame = -100000;
    int refresh;        // frames between re-applies while on, 0 = only on change
    void (*apply)(Handle veh, int level);  // level 0 undoes
};

void VehGodApply(Handle v, int level) {
    bool on = level != 0;
    Call(N_SET_ENTITY_INVINCIBLE, Args().h(v).b(on));
    Call(N_SET_VEHICLE_STRONG, Args().h(v).b(on));
    Call(N_SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED, Args().h(v).b(!on));
    Call(N_SET_VEHICLE_DEFORMATION_DISABLED, Args().h(v).b(on));
    Call(N_SHIELD_VEHICLE_PROOFS, Args().h(v).b(!on));
    Call(N_SET_VEHICLE_TYRES_CAN_BURST, Args().h(v).b(!on));
}

const float kSpeedMult[] = {1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 5.0f};
// MODIFY_VEHICLE_TOP_SPEED stores an absolute percentage change (clamped by the game to [-99, 100], 0 = stock) in
// the vehicle (title+0x3D52930). SET_VEHICLE_CHEAT_POWER_INCREASE writes float 0 of the script's power-modifier
// block, which the game ADDS to the other modifiers (title+0x515DA80, vaddps): 0 is stock, so pass mult - 1.
// (VISE resets with 1.0, which leaves +1.0 power on: the "Normal doesn't go back" bug.)
void VehSpeedApply(Handle v, int level) {
    float m = kSpeedMult[std::clamp(level, 0, int(std::size(kSpeedMult)) - 1)];
    Call(N_MODIFY_VEHICLE_TOP_SPEED, Args().h(v).f(std::clamp((m - 1.0f) * 100.0f, -99.0f, 100.0f)));
    Call(N_SET_VEHICLE_CHEAT_POWER_INCREASE, Args().h(v).f(m - 1.0f));
}

std::atomic<bool> g_vehGod{false};
std::atomic<int> g_vehSpeed{0};
VehEffect g_vehGodFx{"vehicle_god", {}, 0, -100000, 60, VehGodApply};
VehEffect g_vehSpeedFx{"vehicle_speed", {}, 0, -100000, 0, VehSpeedApply};

void SyncVeh(VehEffect& e, int want, Handle veh, int frame) {
    if (e.on && (!(e.on == veh) || want == 0)) {
        if (Exists(e.on))
            e.apply(e.on, 0);
        e.on = {};
        e.level = 0;
    }
    if (want && veh &&
        (!(e.on == veh) || e.level != want || (e.refresh > 0 && frame - e.frame >= e.refresh))) {
        e.apply(veh, want);
        e.on = veh;
        e.level = want;
        e.frame = frame;
    }
}

// Tracker items in the TRACKER mod slot (joaat names; tiers 2 and 4 binary-verified by VISE).
constexpr uint32_t kTrackerSlot = 0x8C570222;  // joaat("TRACKER")
constexpr uint32_t kTrackers[] = {0x8BC8BE8D /*BASIC_TRACKER*/, 0x3A402C7E, 0xBCD8A25F /*ADVANCED_TRACKER*/,
                                  0x2147F71C, 0x6CFDDD3E /*MILITARY_TRACKER*/};

// The removal is queued on the vehicle (title+0x3D1E200 appends the item to a pending list) and applied later, so
// the slot is read back a second later, up to 5 times, removing again each time (Kerosene's trackers.cpp, MIT, does the
// same and also passes the slot name "tracker", as the game's own scripts do; it reports this works in game).
// _REMOVE_MOD_ITEM_FROM_VEHICLE dereferences the vehicle's mod component without a null check: it is only called after
// the (null-checked) slot read found a known tracker, i.e. the component exists.
std::atomic<int> g_frame{-1};

struct TrackerJob {
    Handle veh;
    std::string label;
    uint32_t item = 0;
    int due = -1, tries = 0;
    bool loud = false, removing = false;
};
TrackerJob g_trackerJobs[4];

void TrackerRemoveCalls(Handle veh, uint32_t item) {
    Call(N_REMOVE_MOD_ITEM, Args().h(veh).i(item));
    Call(N_REMOVE_MOD_ITEM, Args().h(veh).i(kTrackerSlot));
}

// Queue a tracker check/removal on a vehicle `delay` frames from now. loud: notify "no tracker" too.
void QueueTrackerJob(Handle veh, const std::string& label, int delay, bool loud) {
    for (TrackerJob& j : g_trackerJobs)
        if (j.due >= 0 && j.veh == veh)
            return;  // already on it
    for (TrackerJob& j : g_trackerJobs)
        if (j.due < 0) {
            j = TrackerJob{veh, label, 0, g_frame.load() + delay, 0, loud, false};
            return;
        }
    LOG_W("features: tracker: too many checks at once, %s skipped", label.c_str());
}

void TrackerStep(int frame) {
    for (TrackerJob& j : g_trackerJobs) {
        if (j.due < 0 || frame < j.due)
            continue;
        if (!Exists(j.veh)) {
            j = TrackerJob{};
            continue;
        }
        uint32_t now = uint32_t(CallInt(N_GET_MOD_ITEM_IN_SLOT, Args().h(j.veh).i(kTrackerSlot), -1));
        bool tracker = std::find(std::begin(kTrackers), std::end(kTrackers), now) != std::end(kTrackers);
        if (!j.removing) {
            if (now == 0 || now == 0xFFFFFFFF) {
                if (j.loud)
                    menu::Notify("No tracker on " + j.label);
                LOG_I("features: tracker: %s has none", j.label.c_str());
                j = TrackerJob{};
                continue;
            }
            if (!tracker) {
                char b[128];
                snprintf(b, sizeof b, "Unknown item 0x%08X in the tracker slot of %s: left alone", now, j.label.c_str());
                menu::Notify(b);
                LOG_W("features: %s", b);
                j = TrackerJob{};
                continue;
            }
            j.item = now;
            j.removing = true;
            TrackerRemoveCalls(j.veh, now);
            LOG_I("features: tracker 0x%08X on %s: removal queued", now, j.label.c_str());
            j.due = frame + 60;
            continue;
        }
        if (!tracker) {
            LOG_I("features: tracker 0x%08X on %s: removed (slot now 0x%08X) after %d check(s)", j.item,
                  j.label.c_str(), now, j.tries + 1);
            menu::Notify("Tracker removed from " + j.label);
            j = TrackerJob{};
            continue;
        }
        if (++j.tries >= 5) {
            char b[128];
            snprintf(b, sizeof b, "Tracker still on %s after 5 tries (0x%08X)", j.label.c_str(), now);
            menu::Notify(b);
            LOG_W("features: %s", b);
            j = TrackerJob{};
            continue;
        }
        TrackerRemoveCalls(j.veh, now);
        j.due = frame + 60;
    }
}

void RemoveTracker() {
    Handle veh = PlayerVehicle(PlayerPed());
    if (!veh) {
        menu::Notify("Not in a vehicle");
        return;
    }
    QueueTrackerJob(veh, "this vehicle", 0, true);
}

void RepairVehicle() {
    Handle veh = PlayerVehicle(PlayerPed());
    if (!veh) {
        menu::Notify("Not in a vehicle");
        return;
    }
    Call(N_SET_VEHICLE_FIXED, Args().h(veh));
    for (int t = 0; t < 6; ++t)  // wheel table index 0..5 -> wheel bones (title data, checked)
        Call(N_SET_VEHICLE_TYRE_FIXED, Args().h(veh).i(t));
    Call(N_SET_VEHICLE_ENGINE_HEALTH, Args().h(veh).f(1.0f));  // normalized on this build
    Call(N_SET_VEHICLE_BODY_HEALTH, Args().h(veh).f(1.0f));
    Call(N_SET_VEHICLE_PETROL_TANK_HEALTH, Args().h(veh).f(1.0f));
    Call(N_SET_VEHICLE_DIRT_LEVEL, Args().h(veh).f(0.0f));
    menu::Notify("Vehicle repaired and cleaned");
}

void UnlockVehicle() {
    Handle veh = PlayerVehicle(PlayerPed());
    if (!veh) {
        menu::Notify("Not in a vehicle");
        return;
    }
    Call(N_SET_VEHICLE_DOORS_LOCKED, Args().h(veh).i(1));
    Call(N_SET_VEHICLE_NEEDS_KEYS, Args().h(veh).b(false));
    Call(N_SET_VEHICLE_NEVER_UNLOCKS, Args().h(veh).b(false));
    menu::Notify("Vehicle unlocked, no keys needed");
}

void SetVehicleSpeed(float add, bool stop) {
    Handle veh = PlayerVehicle(PlayerPed());
    if (!veh) {
        menu::Notify("Not in a vehicle");
        return;
    }
    float v = stop ? 0.0f : CallFloat(N_GET_ENTITY_SPEED, Args().h(veh)) + add;
    if (!std::isfinite(v))
        return;
    Call(N_SET_VEHICLE_FORWARD_SPEED, Args().h(veh).f(v).b(false));
}

// ------------------------------------------------------------------ world
std::atomic<int> g_hour{12};
std::atomic<bool> g_freezeTime{false};
bool g_clockPaused = false;  // script thread

// The game's weather types: count and array found through SET_CURR_WEATHER_STATE's own code, so nothing here is a
// hardcoded address. Every instruction on the way is compared with the shipped bytes first.
//   handler+0x1E  mov rax,[rsi] ... call A                       (handler from the native database)
//   A             push rsi/rdi/rbx; sub rsp,30h; ...; call B     (B: weather hash -> index)
//   B+0x28        mov edx,[rip+count] ...  B+0x38 mov r9,[rip+array]; entries 0x38 bytes, hash first
struct WeatherTable {
    bool tried = false, ok = false;
    std::string why;
    uintptr_t countAddr = 0, arrayAddr = 0;
} g_wt;
std::mutex g_wtLock;

bool Match(uintptr_t at, const char* pattern) {
    std::vector<int> p = probe::ParsePattern(pattern);
    std::vector<uint8_t> b(p.size());
    if (p.empty() || !probe::Read(at, b.data(), b.size()))
        return false;
    for (size_t i = 0; i < p.size(); ++i)
        if (p[i] >= 0 && b[i] != uint8_t(p[i]))
            return false;
    return true;
}

uintptr_t RelTarget(uintptr_t dispAt, uintptr_t next) {
    int32_t d = 0;
    return probe::Read(dispAt, &d, 4) ? uintptr_t(intptr_t(next) + d) : 0;
}

void ResolveWeatherTable() {
    std::lock_guard lk(g_wtLock);
    if (g_wt.tried)
        return;
    g_wt.tried = true;
    probe::Module t;
    if (!N_SET_CURR_WEATHER_STATE.n || !probe::Title(t)) {
        g_wt.why = "title or SET_CURR_WEATHER_STATE not found";
        return;
    }
    uintptr_t h = t.base + N_SET_CURR_WEATHER_STATE.n->rva;
    if (!Match(h + 0x1E, "48 8B 06 C5 FA 10 50 10 83 78 18 00 8B 08 8B 50 08 41 0F 95 C1 E8")) {
        g_wt.why = "SET_CURR_WEATHER_STATE handler bytes differ";
        return;
    }
    uintptr_t a = RelTarget(h + 0x34, h + 0x38);
    if (!a || !Match(a, "56 57 53 48 83 EC 30 C5 F8 29 74 24 20 44 89 CB C5 F8 28 F2 89 D6 E8")) {
        g_wt.why = "weather setter bytes differ";
        return;
    }
    uintptr_t b = RelTarget(a + 0x17, a + 0x1B);
    if (!b || !Match(b, "8B 05 ?? ?? ?? ?? 48 85 C0 74 1D 48 8B 15 ?? ?? ?? ?? 45 31 C0 42 39 0C C2 75 05 42 8B 4C C2 "
                        "04 49 FF C0 4C 39 C0 75 ED 8B 15 ?? ?? ?? ?? B8 FF FF FF FF 48 85 D2 74 1B 4C 8B 0D ?? ?? ?? "
                        "?? 45 31 C0 41 39 09 74 0D 49 FF C0 49 83 C1 38 4C 39 C2 75 EF C3")) {
        g_wt.why = "weather lookup bytes differ";
        return;
    }
    g_wt.countAddr = RelTarget(b + 0x2A, b + 0x2E);
    g_wt.arrayAddr = RelTarget(b + 0x3B, b + 0x3F);
    g_wt.ok = g_wt.countAddr && g_wt.arrayAddr;
    if (!g_wt.ok)
        g_wt.why = "weather table addresses unreadable";
    else
        LOG_I("features: weather table: count at %s, array pointer at %s", probe::Describe(g_wt.countAddr).c_str(),
              probe::Describe(g_wt.arrayAddr).c_str());
}

// Hashes of the weather types the game has loaded (any thread; reads only).
std::vector<uint32_t> WeatherHashes(std::string* why = nullptr) {
    ResolveWeatherTable();
    std::vector<uint32_t> out;
    if (!g_wt.ok) {
        if (why)
            *why = g_wt.why;
        return out;
    }
    uint32_t count = 0;
    uint64_t arr = 0;
    if (!probe::Read(g_wt.countAddr, &count, 4) || !probe::Read(g_wt.arrayAddr, &arr, 8) || !arr) {
        if (why)
            *why = "weather table not loaded yet";
        return out;
    }
    count = std::min<uint32_t>(count, 256);  // 168 on 1.0.2.1
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t hsh = 0;
        if (probe::Read(uintptr_t(arr) + i * 0x38, &hsh, 4) && hsh)
            out.push_back(hsh);
    }
    return out;
}

std::string WeatherLabel(uint32_t h) {
    static const char* kNames[] = {
        "EXTRASUNNY", "SUNNY",   "SUN",       "CLEAR",    "CLEARING", "CLOUDS",       "CLOUDY",   "PARTLY_CLOUDY",
        "OVERCAST",   "OVERCASTDARK", "RAIN", "DRIZZLE",  "SHOWER",   "SHOWERS",      "THUNDER",  "THUNDERSTORM",
        "STORM",      "TROPICAL_STORM", "HURRICANE", "FOG", "FOGGY",  "MIST",         "MISTY",    "HAZE",
        "HAZY",       "SMOG",    "HUMID",     "WIND",     "WINDY",    "HAIL",         "SNOW",     "SNOWLIGHT",
        "BLIZZARD",   "XMAS",    "HALLOWEEN", "NEUTRAL",  "HIGHPRESSURE", "LOWPRESSURE", "HEATWAVE", "SANDSTORM",
        "SPRINKLE",   "SUNNY_HAZY"};
    for (const char* n : kNames)
        if (Joaat(n) == h) {
            std::string s;
            bool up = true;
            for (const char* c = n; *c; ++c) {
                if (*c == '_') {
                    s += ' ';
                    up = true;
                } else {
                    s += up ? *c : char(std::tolower(uint8_t(*c)));
                    up = false;
                }
            }
            return s;
        }
    char b[32];
    snprintf(b, sizeof b, "Weather 0x%08X", h);
    return b;
}

void SetWeather(uint32_t h, std::string label) {
    Post([h, label] {
        // Re-check against the live table: an unknown hash would be stored as the requested weather anyway.
        std::vector<uint32_t> now = WeatherHashes();
        if (std::find(now.begin(), now.end(), h) == now.end()) {
            menu::Notify("That weather type is no longer loaded");
            return;
        }
        if (Call(N_SET_CURR_WEATHER_STATE, Args().i(h).i(h).f(0.0f).b(true))) {
            LOG_I("features: weather -> %s (0x%08X)", label.c_str(), h);
            menu::Notify("Weather: " + label);
        }
    });
}

// ------------------------------------------------------------------ teleport
std::atomic<uint64_t> g_frameTicks{0};
double g_lastFrameCheck = 0;

// Teleport to the waypoint: the vehicle you are in (or you) goes to the waypoint's own height and is held there (position
// set, speed 0, every frame) while the area streams in; once the ground probe gives the same height three frames running,
// it is put on the ground. Held at 800 m before 2026-12-15: the ground didn't load from up there (601 frames, nothing).
// Nothing is frozen: FREEZE_ENTITY_POSITION on the player ped leaves a script lock keyed to the script that happened
// to be running (VISE clears it by writing game memory), and a frozen seated ped moved out of its car froze the game
// on 2026-12-12 (21:35).
struct Teleport {
    int stage = 0;  // 0 idle, 1 searching
    float x = 0, y = 0, wz = 0, heading = 0;
    int frames = 0, hits = 0;
    float lastZ = 0;
    bool inVehicle = false, known = false;  // known: the waypoint has a height of its own
    Handle target;
    float Hold() const { return known ? wz + (inVehicle ? 1.5f : 1.0f) : 60.0f; }
} g_tp;

// GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD(Vector3, float* z, Vector3* normal): the helper stores z with vmovss (one
// float, read in the pristine image); the normal needs a 16-byte aligned buffer (VISE).
bool GroundAt(float x, float y, float probeZ, float& z) {
    alignas(16) float gz[4] = {}, nrm[4] = {};
    uint64_t r[16] = {};
    if (!Call(N_GET_GROUND_Z, Args().v3(x, y, probeZ).p(gz).p(nrm), r) || (r[0] & 0xFF) == 0)
        return false;
    if (!std::isfinite(gz[0]) || gz[0] < -150.0f || gz[0] > 3000.0f)
        return false;
    z = gz[0];
    return true;
}

void SetCoords(Handle e, float x, float y, float z, float heading) {
    Call(N_SET_COORDS_HEADING, Args().h(e).v3(x, y, z).f(heading).b(false).b(false).f(0.0f));
}

void TeleportStart(Handle ped) {
    if (!(CallInt(N_IS_WAYPOINT_ACTIVE) & 0xFF)) {
        menu::Notify("No waypoint set");
        return;
    }
    uint64_t r[16] = {};
    if (!Call(N_GET_WAYPOINT_COORDS, {}, r)) {
        menu::Notify("Waypoint position unavailable");
        return;
    }
    Teleport t;
    t.x = std::bit_cast<float>(uint32_t(r[0]));
    t.y = std::bit_cast<float>(uint32_t(r[0] >> 32));
    t.wz = std::bit_cast<float>(uint32_t(r[1]));
    if (!std::isfinite(t.x) || !std::isfinite(t.y) || std::fabs(t.x) > 20000 || std::fabs(t.y) > 20000) {
        menu::Notify("Waypoint position looks wrong; not teleporting");
        LOG_W("features: waypoint (%g, %g, %g) rejected", double(t.x), double(t.y), double(t.wz));
        return;
    }
    Handle veh = PlayerVehicle(ped);
    t.inVehicle = bool(veh);
    t.known = std::isfinite(t.wz) && t.wz != 0 && t.wz > -100.0f && t.wz < 1500.0f;
    t.target = veh ? veh : ped;
    t.heading = CallFloat(N_GET_ENTITY_HEADING, Args().h(t.target));
    t.stage = 1;
    g_tp = t;
    LOG_I("features: teleport %s to waypoint (%.1f, %.1f, %.1f)", t.inVehicle ? "vehicle" : "player", double(t.x),
          double(t.y), double(t.wz));
    SetCoords(t.target, t.x, t.y, g_tp.Hold(), t.heading);
    LOG_I("features: teleport: held at %.1f, waiting for ground", double(g_tp.Hold()));
}

void TeleportStep() {
    Teleport& t = g_tp;
    t.frames++;
    if (!Exists(t.target)) {
        LOG_W("features: teleport target gone; stopped");
        t.stage = 0;
        return;
    }
    Call(N_REQUEST_COLLISION_AT_COORD, Args().v3(t.x, t.y, t.known ? t.wz : 0.0f));
    float z = 0;
    // From just above the waypoint (not onto a roof or bridge over it); from the sky when that finds nothing for 2 s.
    const bool high = !t.known || t.frames > 60;
    if (t.frames >= 10 && ((t.known && GroundAt(t.x, t.y, t.wz + 4.0f, z)) || (high && GroundAt(t.x, t.y, 1000.0f, z)))) {
        t.hits = (t.hits > 0 && std::fabs(z - t.lastZ) < 1.0f) ? t.hits + 1 : 1;
        t.lastZ = z;
    }
    bool found = t.hits >= 3;
    const int most = t.known ? 180 : 600;
    if (!found && t.frames <= most) {
        SetCoords(t.target, t.x, t.y, t.Hold(), t.heading);
        Call(N_SET_VELOCITY, Args().h(t.target).v3(0, 0, 0));
        return;
    }
    if (found || t.frames > most) {
        float dest = found ? z + (t.inVehicle ? 1.2f : 1.0f) : t.Hold();
        SetCoords(t.target, t.x, t.y, dest, t.heading);
        Call(N_SET_VELOCITY, Args().h(t.target).v3(0, 0, 0));
        LOG_I("features: teleported to (%.1f, %.1f, %.1f) after %d frames%s", double(t.x), double(t.y), double(dest),
              t.frames, found ? "" : " (ground not found: waypoint height)");
        menu::Notify(found ? "Teleported to waypoint" : "Teleported (ground not found: used the waypoint height)");
        t.stage = 0;
    }
}

// ------------------------------------------------------------------ vehicle creation
// Vehicles are made with the game's own VEHICLE::_CREATE_VEHICLE_FROM_SETUP_ASYNC, called from the script our tick
// runs in, so the game registers the vehicle to that script: our DELETE_VEHICLE then passes its owner check
// (title+0x1D291E0). The raw create queue (title+0x4ABE250) made vehicles no script owned, so nothing could delete them
// (2026-12-12 23:00). Sequence and layouts from Kerosene (MIT, src/spawn.cpp, after ViceHook) and checked here:
//  - the call needs a token for the calling script program's vehicle create-task type (hash 0xB160382E3F59FF92):
//    program = frame walk from [ctx+0x48] (title+0x3DD2E0, the context's vtable fn 4, read here instead of called),
//    type ranges at program+0x144 (count) / +0x148 (24-byte entries), 136-byte records with the hash at +0x10;
//  - the native returns a task; it is held with the game's strong-handle pin (title+0x381A110) and polled through the
//    script heap ([TLS+0x1470]: slots +0x1610, stride +0x161C); status (q[2] >> 16) & 0xFF, 5 = done, q[4] error,
//    q[5..6] the vehicle handle; released (title+0x205D410) only once done: releasing a running task corrupted the
//    heap in ViceHook's tests, so one that never finishes stays pinned (leaked).
// The vehicle has no world spawn point: the game's own placements of a model are not touched.
constexpr uint64_t kVehicleTaskType = 0xB160382E3F59FF92ull;
using PinFn = void (*)(void* holder, void* task);
PinFn g_pin = nullptr, g_unpin = nullptr;
bool g_create = false;
std::string g_createWhy = "not located yet";

bool CheckTitleFn(uintptr_t at, const std::vector<uint8_t>& head, size_t shippedOnlyAt,
                  const std::vector<uint8_t>& shippedOnly, std::string& why) {
    std::vector<uint8_t> shipped(head.size()), live(head.size());
    if (!probe::PristineRead(at, shipped.data(), shipped.size()) || !probe::Read(at, live.data(), live.size())) {
        why = "can't read " + probe::Describe(at);
        return false;
    }
    if (shipped != head || live != head) {
        why = probe::Describe(at) + " does not start with the expected bytes";
        return false;
    }
    std::vector<uint8_t> more(shippedOnly.size());
    if (!probe::PristineRead(at + shippedOnlyAt, more.data(), more.size()) || more != shippedOnly) {
        why = probe::Describe(at) + " body differs from the expected bytes";
        return false;
    }
    return true;
}

bool ScriptSuits(uintptr_t ctx);

void LocateCreate() {
    probe::Module t;
    if (!probe::Title(t)) {
        g_createWhy = "no title image";
        return;
    }
    std::string why;
    // pin: push r15/r14/r12/rsi/rdi/rbx; sub rsp,0x38; mov rdi,rdx; mov eax,[rip+..] ... later
    // mov rbx,[rax+0x1478] (TLS current script); unpin: ...; cmp dword [rcx],0; mov rsi,rcx; je
    if (!CheckTitleFn(t.base + 0x381A110,
                      {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x89, 0xD7,
                       0x8B, 0x05},
                      0x40, {0x48, 0x8B, 0x98, 0x78, 0x14, 0x00, 0x00, 0x48, 0x85, 0xDB}, why) ||
        !CheckTitleFn(t.base + 0x205D410,
                      {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x83, 0x39, 0x00,
                       0x48, 0x89, 0xCE, 0x0F, 0x84},
                      0xA0, {0x48, 0x8B, 0x88, 0x70, 0x14, 0x00, 0x00}, why)) {
        g_createWhy = why;
        LOG_W("features: vehicle creation unavailable: %s", why.c_str());
        return;
    }
    if (!N_CREATE_VEHICLE_ASYNC.n) {
        g_createWhy = "_CREATE_VEHICLE_FROM_SETUP_ASYNC not in the native database";
        LOG_W("features: vehicle creation unavailable: %s", g_createWhy.c_str());
        return;
    }
    g_pin = reinterpret_cast<PinFn>(t.base + 0x381A110);
    g_unpin = reinterpret_cast<PinFn>(t.base + 0x205D410);
    g_create = true;
    g_createWhy.clear();
    script::SetPinFilter(ScriptSuits);
    LOG_I("features: vehicle creation through the async native (task pin title+0x381A110, release title+0x205D410)");
}

template <class T> bool Rd(uintptr_t a, T& v) { return a >= 0x10000 && probe::Read(a, &v, sizeof v); }
// Data writes only (never code): WriteProcessMemory on ourselves fails cleanly on a bad address instead of faulting.
template <class T> bool Wr(uintptr_t a, const T& v) {
    SIZE_T n = 0;
    return a >= 0x10000 && WriteProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(a), &v, sizeof v, &n) &&
           n == sizeof v;
}

uintptr_t ProgramOf(uintptr_t ctx) {
    uintptr_t frame = 0;
    if (!ctx || !Rd(ctx + 0x48, frame))
        return 0;
    for (int i = 0; i < 256; ++i, frame -= 0x38) {
        uint64_t mark = 0, prog = 0;
        if (!Rd(frame + 0x18, mark)) break;
        if (mark) {
            uint32_t count = 0;
            uint64_t table = 0;
            if (Rd(frame + 8, prog) && Rd(prog + 0x144, count) && count && count <= 64 && Rd(prog + 0x148, table) &&
                table)
                return prog;
            break;
        }
    }
    return 0;
}

uintptr_t ScriptProgram(std::string& why) {
    uintptr_t block = script::TitleTlsBlock(), ctx = 0;
    if (!block || !Rd(block + 0x1478, ctx) || !ctx) {
        why = "no running script context";
        return 0;
    }
    uintptr_t prog = ProgramOf(ctx);
    if (!prog)
        why = "no script program with task types";
    return prog;
}

uint32_t TaskToken(uintptr_t prog, uint64_t typeHash) {
    uint32_t count = 0;
    uint64_t table = 0;
    if (!Rd(prog + 0x144, count) || !Rd(prog + 0x148, table))
        return 0;
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        uint64_t e = table + i * 24ull, hdr = 0, recs = 0;
        uint32_t base = 0, end = 0;
        if (!Rd(e, hdr) || !Rd(hdr + 0x30, recs) || !Rd(e + 0x10, base) || !Rd(e + 0x14, end))
            continue;
        if (!recs || end <= base || end - base > 200000)
            continue;
        for (uint32_t t = base; t < end; ++t) {
            uint64_t h = 0;
            if (!Rd(recs + uint64_t(t - base) * 136 + 0x10, h))
                break;
            if (h == typeHash)
                return t;
        }
    }
    return 0;
}

// Pin filter: only scripts whose program has the vehicle create task type (cached per program; called on several
// interpreter threads at once, so the cache is only touched under a try-lock).
std::mutex g_progMutex;
std::unordered_map<uintptr_t, bool> g_progSuits;
bool ScriptSuits(uintptr_t ctx) {
    uintptr_t prog = ProgramOf(ctx);
    if (!prog)
        return false;
    std::unique_lock<std::mutex> lock(g_progMutex, std::try_to_lock);
    if (!lock.owns_lock())
        return false;
    auto it = g_progSuits.find(prog);
    if (it != g_progSuits.end())
        return it->second;
    bool ok = TaskToken(prog, kVehicleTaskType) != 0;
    if (g_progSuits.size() < 4096)
        g_progSuits[prog] = ok;
    if (ok)
        LOG_I("features: script program %s has the vehicle create task type", probe::Hex(prog).c_str());
    return ok;
}

// Task holders never move (the pin is handed their address).
struct CreateTask {
    uint64_t holder[4] = {};
    bool used = false, orphan = false;
    int frames = 0;
    std::string what;
};
CreateTask g_tasks[8];

int StartCreate(uint64_t model, float x, float y, float z, float heading, const std::string& what, std::string& why) {
    if (!g_create) {
        why = g_createWhy;
        return -1;
    }
    int slot = -1;
    for (int i = 0; i < 8; ++i)
        if (!g_tasks[i].used) {
            slot = i;
            break;
        }
    if (slot < 0) {
        why = "too many vehicles still being made";
        return -1;
    }
    uintptr_t prog = ScriptProgram(why);
    if (!prog)
        return -1;
    static uintptr_t cachedProg = 0;
    static uint32_t cachedToken = 0;
    uint32_t token = prog == cachedProg ? cachedToken : TaskToken(prog, kVehicleTaskType);
    if (!token) {
        why = "this script has no vehicle create task type";
        return -1;
    }
    cachedProg = prog;
    cachedToken = token;
    // Kerosene/ViceHook's block: model, 0, 0, region -1 (+0x1C), position (+0x20), heading radians (+0x30),
    // flags 0x10100 (+0x38), -1.0f at +0x54, cancel token 0, type token.
    uint64_t c[14] = {model, 0, 0, 0xFFFFFFFF00000000ull};
    float pos[4] = {x, y, z, 0};
    memcpy(&c[4], pos, 16);
    memcpy(&c[6], &heading, 4);
    c[7] = 0x10100;
    c[10] = 0xBF80000000000000ull;
    c[13] = token;
    Args a;
    for (uint64_t v : c)
        a.put(v);
    uint64_t r[4] = {};
    if (!Call(N_CREATE_VEHICLE_ASYNC, a, r)) {
        why = "the create native was refused";
        return -1;
    }
    uint64_t probeTask[8];
    if (!r[0] || !probe::Read(uintptr_t(r[0]), probeTask, sizeof probeTask)) {
        why = "the create native returned no task";
        return -1;
    }
    CreateTask& t = g_tasks[slot];
    t = CreateTask{};
    t.used = true;
    t.what = what;
    g_pin(t.holder, reinterpret_cast<void*>(r[0]));
    if (!uint32_t(t.holder[0])) {
        t.used = false;  // nothing held, nothing to release
        why = "could not hold the create task";
        return -1;
    }
    LOG_I("features: create %s: task token %u, held as 0x%08X", what.c_str(), token, uint32_t(t.holder[0]));
    return slot;
}

bool TaskObject(uint32_t handle, uint64_t q[8]) {
    uintptr_t block = script::TitleTlsBlock();
    uint64_t heap = 0, slots = 0, obj = 0;
    uint32_t stride = 0;
    if (!block || !Rd(block + 0x1470, heap) || !Rd(heap + 0x1610, slots) || !Rd(heap + 0x161C, stride) || !slots ||
        !stride)
        return false;
    if (!Rd(slots + uint64_t((handle >> 4) & 0xFFFFFF) * stride, obj))
        return false;
    obj &= 0x00FFFFFFFFFFFFFFull;
    return obj && probe::Read(uintptr_t(obj), q, 8 * 8);
}

// 0 still running, 1 done (out = the vehicle), -1 failed. A finished task is released; one that runs past the
// timeout is left held (leaked) and the slot stays taken.
int PollCreate(int slot, Handle& out, std::string& why, int timeoutFrames = 600) {
    CreateTask& t = g_tasks[slot];
    t.frames++;
    uint64_t q[8];
    if (TaskObject(uint32_t(t.holder[0]), q)) {
        uint32_t st = uint32_t((q[2] >> 16) & 0xFF);
        if (st >= 5) {
            g_unpin(t.holder, nullptr);
            t.used = false;
            if (st != 5 || q[4]) {
                why = "the game refused it (status " + std::to_string(st) + ")";
                return -1;
            }
            out = Handle{q[5], q[6]};
            if (!out) {
                why = "the task finished with no vehicle";
                return -1;
            }
            return 1;
        }
    }
    if (t.frames > timeoutFrames) {
        LOG_W("features: create %s still running after %d frames: left held", t.what.c_str(), t.frames);
        why = "not done in time";
        t.orphan = true;  // keeps the slot; OrphanStep keeps polling it
        return -1;
    }
    return 0;
}

// Tasks whose owner gave up (preview moved on, spawn cancelled, timeout): finish them and delete what they made.
bool DeleteVehicle(Handle v);
void OrphanStep() {
    for (int i = 0; i < 8; ++i) {
        CreateTask& t = g_tasks[i];
        if (!t.used || !t.orphan)
            continue;
        Handle v;
        std::string why;
        int r = PollCreate(i, v, why, 1 << 30);
        if (r == 1) {
            bool gone = DeleteVehicle(v);
            LOG_I("features: late %s deleted%s", t.what.c_str(), gone ? "" : " (?)");
        }
    }
}

struct VehDef {
    std::string model, name, cls;
    uint64_t hash = 0;
    bool special = false;
};
std::vector<VehDef> g_vehs;
std::vector<std::pair<std::string, std::string>> g_vehClasses;  // id, label
std::vector<std::atomic<int8_t>> g_vehState;                    // 0 unchecked, 1 in the game, -1 not in it
std::atomic<size_t> g_vehChecked{0};
std::vector<std::atomic<int16_t>> g_vehCls;  // index into g_vehClasses the game's model type puts it in, -1 = catalog

const std::string& VehClass(size_t i) {
    int c = i < g_vehCls.size() ? g_vehCls[i].load(std::memory_order_relaxed) : -1;
    return c >= 0 && c < int(g_vehClasses.size()) ? g_vehClasses[c].first : g_vehs[i].cls;
}

bool LoadVehicles(std::string& why) {
    std::wstring path = std::wstring(core::Host()->home) + L"db\\vehicles-1.0.2.1.json";
    std::string text;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz{};
        GetFileSizeEx(f, &sz);
        text.resize(size_t(sz.QuadPart));
        DWORD got = 0;
        if (!ReadFile(f, text.data(), DWORD(text.size()), &got, nullptr) || got != text.size())
            text.clear();
        CloseHandle(f);
    }
    if (text.empty()) {
        why = "no vehicle list at " + core::Narrow(path.c_str()) + " (run tools/deploy.sh)";
        return false;
    }
    try {
        json db = json::parse(text);
        for (auto& c : db.at("classes"))
            g_vehClasses.emplace_back(c.at("id").get<std::string>(), c.at("label").get<std::string>());
        for (auto& v : db.at("vehicles")) {
            VehDef d;
            d.model = v.at("model").get<std::string>();
            d.name = v.at("name").get<std::string>();
            d.cls = v.at("class").get<std::string>();
            d.hash = std::stoull(v.at("hash").get<std::string>(), nullptr, 16);
            d.special = v.value("special", false);
            g_vehs.push_back(std::move(d));
        }
    } catch (const std::exception& e) {
        why = std::string("vehicle list unreadable: ") + e.what();
        g_vehs.clear();
        g_vehClasses.clear();
        return false;
    }
    g_vehState = std::vector<std::atomic<int8_t>>(g_vehs.size());
    g_vehCls = std::vector<std::atomic<int16_t>>(g_vehs.size());
    for (auto& c : g_vehCls)
        c.store(-1);
    return true;
}

// Script thread: check a few catalog models per frame against the game's model registry.
void CheckVehicleModels() {
    size_t i = g_vehChecked.load(std::memory_order_relaxed);
    for (size_t n = 0; n < 16 && i < g_vehs.size(); ++n, ++i) {
        uint64_t h = g_vehs[i].hash;
        bool ok = (CallInt(N_IS_MODEL_VALID, Args().put(h)) & 0xFF) && (CallInt(N_IS_MODEL_A_VEHICLE, Args().put(h)) & 0xFF);
        g_vehState[i].store(ok ? 1 : -1, std::memory_order_relaxed);
    }
    if (i == g_vehs.size() && g_vehChecked.load() != i) {
        size_t ok = 0;
        for (auto& st : g_vehState)
            ok += st.load() == 1;
        LOG_I("features: vehicle list checked: %zu of %zu models are in the game", ok, g_vehs.size());
    }
    g_vehChecked.store(i, std::memory_order_relaxed);
}

// Script thread. PED::GET_PED_NEARBY_VEHICLES writes a pointer to a game array into slot 0 of the buffer. Layout seen
// in game (2026-12-12): +0x08 low dword = count, +0x10 = capacity, 16-byte handles from +0x28 (VISE reads the
// capacity as the count). The array is a reused game buffer: read it right away, with probe::Read only.
std::vector<Handle> NearbyVehicles(Handle ped, uint64_t* arrOut = nullptr, uint64_t* countOut = nullptr) {
    std::vector<Handle> out;
    alignas(16) uint64_t buf[8] = {};
    if (!ped || !Call(N_GET_PED_NEARBY_VEHICLES, Args().h(ped).p(buf)))
        return out;
    uint64_t arr = buf[0], hdr[6] = {};
    if (arrOut)
        *arrOut = arr;
    if (arr < 0x10000 || !probe::Read(uintptr_t(arr), hdr, sizeof hdr) || hdr[2] > 512)
        return out;
    uint64_t count = std::min<uint64_t>(uint32_t(hdr[1]), hdr[2]);
    if (countOut)
        *countOut = count;
    for (uint64_t i = 0; i < count; ++i) {
        uint64_t pair[2] = {};
        if (!probe::Read(uintptr_t(arr + 0x28 + i * 16), pair, sizeof pair))
            break;
        if (pair[0] || pair[1])
            out.push_back(Handle{pair[0], pair[1]});
    }
    return out;
}

bool EntityPos(Handle e, float& x, float& y, float& z) {
    uint64_t r[16] = {};
    if (!Call(N_GET_ENTITY_COORDS, Args().h(e).b(true), r))
        return false;
    x = std::bit_cast<float>(uint32_t(r[0]));
    y = std::bit_cast<float>(uint32_t(r[0] >> 32));
    z = std::bit_cast<float>(uint32_t(r[1]));
    return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
}

uint64_t EntityModel(Handle e) {
    uint64_t r[16] = {};
    return Call(N_GET_ENTITY_MODEL, Args().h(e), r) ? r[0] : 0;
}

// Queue one vehicle on the game's create queue (title+0x4ABE250). Returns the request id; status 5 = taken,
// status 1 with id 0xFFFFFFFF = queue busy (try next frame).
// VEHICLE::DELETE_VEHICLE: resolves the handle (null-checked), deletes through title+0x1D291E0 when the vehicle is
// locally owned, zeroes the handle. ENTITY::_DELETE_ENTITY_DEFERRED does nothing unless the calling script is in a
// list at [title+0xAAE3B18] (title+0x3C353D0), which ours is not (spawns and previews stayed, 2026-12-12 22:22).
std::string PopInfo(Handle e);

// The game removes the vehicle at the end of the frame (DOES_ENTITY_EXIST stays true until then), so the result is
// checked 10 frames later (DeleteCheckStep).
struct DeleteCheck {
    Handle veh;
    int due = -1;
};
DeleteCheck g_delChecks[16];

bool DeleteVehicle(Handle v) {
    if (!Exists(v))
        return true;
    Call(N_SET_ENTITY_AS_MISSION_ENTITY, Args().h(v).b(true).b(true));
    alignas(16) Handle copy = v;
    Call(N_DELETE_VEHICLE, Args().p(&copy));
    for (DeleteCheck& c : g_delChecks)
        if (c.due < 0) {
            c = DeleteCheck{v, g_frame.load() + 10};
            break;
        }
    return true;
}

void DeleteCheckStep(int frame) {
    for (DeleteCheck& c : g_delChecks)
        if (c.due >= 0 && frame >= c.due) {
            if (Exists(c.veh))
                LOG_W("features: vehicle 0x%016llX:0x%016llX still exists 10 frames after DELETE_VEHICLE",
                      (unsigned long long)c.veh.lo, (unsigned long long)c.veh.hi);
            c = DeleteCheck{};
        }
}

// ------------------------------------------------------------------ model cache
// Models the preview loads stay requested (the 10 most recent) so returning to a vehicle is instant; the game keeps
// a requested model in memory. All are released 60 s after the menu closes. (The game only streams models from its
// own archives, so there is nothing to keep on disk.)
std::vector<uint64_t> g_modelCache;
double g_menuClosedAt = 0;
constexpr size_t kModelCacheSize = 10;

bool ModelCached(uint64_t h) { return std::find(g_modelCache.begin(), g_modelCache.end(), h) != g_modelCache.end(); }

uint64_t SpawningModel();
void CacheModel(uint64_t h) {
    auto it = std::find(g_modelCache.begin(), g_modelCache.end(), h);
    if (it != g_modelCache.end())
        g_modelCache.erase(it);
    else
        Call(N_REQUEST_MODEL, Args().put(h));
    g_modelCache.push_back(h);
    while (g_modelCache.size() > kModelCacheSize) {
        uint64_t old = g_modelCache.front();
        g_modelCache.erase(g_modelCache.begin());
        if (old != SpawningModel())
            Call(N_SET_MODEL_AS_NO_LONGER_NEEDED, Args().put(old));
    }
}

// A model the spawner or preview is done with: kept if cached.
void ReleaseModel(uint64_t h) {
    if (!ModelCached(h))
        Call(N_SET_MODEL_AS_NO_LONGER_NEEDED, Args().put(h));
}

void ModelCacheStep(double now) {
    if (menu::Open()) {
        g_menuClosedAt = 0;
        return;
    }
    if (g_menuClosedAt == 0) {
        g_menuClosedAt = now;
        return;
    }
    if (now - g_menuClosedAt < 60 || g_modelCache.empty())
        return;
    uint64_t keep = SpawningModel();
    for (uint64_t h : g_modelCache)
        if (h != keep)
            Call(N_SET_MODEL_AS_NO_LONGER_NEEDED, Args().put(h));
    LOG_I("features: preview model cache released (%zu models)", g_modelCache.size());
    g_modelCache.clear();
}

std::atomic<int> g_reqSpawn{-1};

struct PendingDelete {
    Handle veh;
    int frames = 0;
} g_pendingDelete;

void DeletePendingStep() {
    PendingDelete& d = g_pendingDelete;
    if (!d.veh)
        return;
    if (!Exists(d.veh)) {
        d = PendingDelete{};
        return;
    }
    if (PlayerVehicle(PlayerPed()) == d.veh) {
        if (++d.frames > 600) {  // still in it after 10 s: the player kept it
            LOG_I("features: spawn: previous spawn kept (you are still in it)");
            d = PendingDelete{};
        }
        return;
    }
    bool gone = DeleteVehicle(d.veh);
    LOG_I("features: spawn: previous spawned vehicle deleted%s", gone ? "" : " (?)");
    d = PendingDelete{};
}
std::atomic<bool> g_spawnInside{true}, g_deletePrev{true}, g_spawnAir{true}, g_autoTracker{true};

// A helicopter or plane spawned in the air: engine on, blades at full speed / flying speed, applied again once the
// player is in the seat (the warp is a task that ends a few frames later; until then nobody flies it).
struct AirJob {
    Handle veh;
    int kind = 0, frames = 0;
} g_air;
constexpr float kPlaneSpeed = 60.0f;  // m/s

void AirApply(const AirJob& a) {
    Call(N_SET_VEHICLE_ENGINE_ON, Args().h(a.veh).b(true).b(true).b(false));
    if (a.kind == 1)
        Call(N_HELI_BLADES_FULL, Args().h(a.veh));
    else
        Call(N_SET_VEHICLE_FORWARD_SPEED, Args().h(a.veh).f(kPlaneSpeed).b(false));
}

Handle PlayerVehicle(Handle ped);
Handle PlayerPed();
void AirStep() {
    AirJob& a = g_air;
    if (!a.kind)
        return;
    if (!Exists(a.veh) || ++a.frames > 120) {
        if (a.frames > 120)
            LOG_W("features: air spawn: you were not in the seat after 120 frames");
        a = AirJob{};
        return;
    }
    if (PlayerVehicle(PlayerPed()) == a.veh) {
        AirApply(a);
        LOG_I("features: air spawn: in the seat after %d frames, %s", a.frames,
              a.kind == 1 ? "blades at full speed" : "flying speed set");
        a = AirJob{};
        return;
    }
    if (a.kind == 2)
        Call(N_SET_VEHICLE_FORWARD_SPEED, Args().h(a.veh).f(kPlaneSpeed).b(false));  // keep it gliding meanwhile
}
Handle g_lastSpawned;

struct Spawn {
    int stage = 0;  // 0 idle, 1 model loading, 2 waiting for the vehicle
    int idx = -1, frames = 0;
    float x = 0, y = 0, z = 0, heading = 0;
    int task = -1;  // g_tasks slot while the vehicle is being made
    Handle ped;
    int air = 0;  // 1 helicopter, 2 plane: made in the air, flying
    uint32_t state = 0;  // personal vehicle: stored state to put on it (parts, paint, plate)
} g_sp;

uint64_t SpawningModel() { return g_sp.stage != 0 && g_sp.idx >= 0 ? g_vehs[g_sp.idx].hash : 0; }

void SpawnAbort(const std::string& msg) {
    if (g_sp.task >= 0 && g_tasks[g_sp.task].used)
        g_tasks[g_sp.task].orphan = true;  // let it finish, then delete what it made
    if (g_sp.idx >= 0)
        ReleaseModel(g_vehs[g_sp.idx].hash);
    LOG_I("features: spawn: %s", msg.c_str());
    menu::Notify(msg);
    g_sp = Spawn{};
}

void SpawnStart(Handle ped, int idx, uint32_t state = 0) {
    if (g_sp.stage != 0) {
        menu::Notify("Already spawning a vehicle");
        return;
    }
    if (!g_create) {
        menu::Notify("Vehicle spawner unavailable: " + g_createWhy);
        return;
    }
    const VehDef& v = g_vehs[idx];
    if (!(CallInt(N_IS_MODEL_VALID, Args().put(v.hash)) & 0xFF) ||
        !(CallInt(N_IS_MODEL_A_VEHICLE, Args().put(v.hash)) & 0xFF)) {
        g_vehState[idx].store(-1);
        menu::Notify(v.name + " is not in this build");
        return;
    }
    Handle cur = PlayerVehicle(ped);
    Handle anchor = cur ? cur : ped;
    float ax, ay, az;
    float h = CallFloat(N_GET_ENTITY_HEADING, Args().h(anchor));  // radians on this build
    if (!EntityPos(anchor, ax, ay, az) || !std::isfinite(h)) {
        menu::Notify("Could not read your position");
        return;
    }
    float d = cur ? 9.0f : 6.0f, up = 1.0f;
    int air = 0;
    if (g_spawnAir.load() && g_spawnInside.load()) {  // nobody to fly it otherwise
        if (CallInt(N_IS_MODEL_A_HELI, Args().put(v.hash)) & 0xFF)
            air = 1, d = 25.0f, up = 60.0f;
        else if (CallInt(N_IS_MODEL_A_PLANE, Args().put(v.hash)) & 0xFF)
            air = 2, d = 60.0f, up = 150.0f;
    }
    g_sp = Spawn{1, idx, 0, ax - std::sin(h) * d, ay + std::cos(h) * d, az + up, h, -1, ped, air, state};
    Call(N_REQUEST_MODEL, Args().put(v.hash));
    Call(N_REQUEST_COLLISION_AT_COORD, Args().v3(g_sp.x, g_sp.y, g_sp.z));
    LOG_I("features: spawn %s (%s 0x%016llX) at (%.1f, %.1f, %.1f)", v.name.c_str(), v.model.c_str(),
          (unsigned long long)v.hash, double(g_sp.x), double(g_sp.y), double(g_sp.z));
    menu::Notify("Loading " + v.name + "...");
}

std::string PopInfo(Handle e) {
    char b[64];
    snprintf(b, sizeof b, "pop %d, mission %d", CallInt(N_GET_ENTITY_POPULATION_TYPE, Args().h(e), -1),
             CallInt(N_IS_ENTITY_A_MISSION_ENTITY, Args().h(e)) & 0xFF);
    return b;
}

// A new vehicle gets its default parts fitted during its first frames, which undoes a stored state put on at once
// (owner: previews showed no spoilers or paint; Kerosene waits 3 frames before its setups). The state goes on again
// at frames 3 and 20.
struct EquipJob {
    Handle veh;
    uint32_t state = 0;
    int frames = 0;
    const char* what = "";
    std::vector<uint32_t> parts;  // the stored entry's fitted parts, read at frame 3
    size_t next = 0;
    int doneAt = -1;
    int added = 0;
    double spent = 0, worst = 0;  // seconds in the calls, the slowest one
};

// The stored entry's parts (item hashes at +0x28, count at +0x24): what _EQUIP_VEHICLE_SETUP_FORCED does not put
// on (title+0x57DFE60 restores only damage, dirt, plate and health).
std::vector<uint32_t> StoredParts(uint32_t stateId) {
    std::vector<uint32_t> out;
    probe::Module t;
    uint32_t count = 0;
    uint64_t arr = 0;
    if (!probe::Title(t) || !Rd(t.base + 0xA4B9C2C, count) || !Rd(t.base + 0xA4B9C30, arr) || !arr || count > 512)
        return out;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t e = 0, items = 0;
        uint32_t id = 0, n = 0;
        if (!Rd(arr + i * 8ull, e) || !e || !Rd(e + 0x10, id) || id != stateId)
            continue;
        if (!Rd(e + 0x24, n) || !Rd(e + 0x28, items) || !items || n > 1024)
            break;
        out.resize(n);
        if (n && !probe::Read(uintptr_t(items), out.data(), n * 4ull))
            out.clear();
        break;
    }
    return out;
}

// Vehicle -> its mods component, the lookup title+0x4E68150 does (byte-checked in LocateVehMods).
bool g_vmCheck = false;
uint64_t (*g_vehEntityFn)(const void*) = nullptr;
uintptr_t g_vmMul = 0, g_vmTab = 0, g_vmPool = 0;

// The game draws the entity mask only while somebody asks for it: title+0x32A8860(on, bit) keeps the askers' bits at
// title+0x8528167 and the switch at +0x8528161. Focus is bit 1; 2, 4, 8, 0x10, 0x20 and 0x40 are used too, 0x80 by
// nobody (all 14 callers read 2026-12-15), so that one is ours.
bool (*g_maskPassFn)(bool on, uint8_t bit) = nullptr;
bool g_maskPass = false;
// What the mask natives call (entity, 6 channels, weight, with attached things, with parent, same type only, filter).
// The natives always pass weight 0; Focus gives the ped it shows through walls 0.5 (read live 2026-12-15 20:33).
void (*g_maskSetFn)(uint64_t ent, const float* channels, float weight, bool, bool, bool, void*) = nullptr;
// Focus rewrites everybody's values all the time (they fade with distance): against ours that flickers. A replace hook
// on the setter drops the game's writes to the peds we mark; our own come from one thread.
int32_t g_maskSlot = -1;
std::atomic<uint64_t> g_maskOwned[96];  // entities
std::atomic<uint32_t> g_maskThread{0}, g_maskOwnedCount{0};
std::atomic<uint64_t> g_maskDropped{0};

bool OnMaskSet(void*, const SkyPreCallRegs* r, uint64_t* ret) {
    uint32_t n = g_maskOwnedCount.load(std::memory_order_acquire);
    if (!n || GetCurrentThreadId() == g_maskThread.load(std::memory_order_relaxed))
        return false;
    for (uint32_t i = 0; i < n && i < 96; ++i)
        if (g_maskOwned[i].load(std::memory_order_relaxed) == r->rcx) {
            g_maskDropped.fetch_add(1, std::memory_order_relaxed);
            *ret = 0;
            return true;
        }
    return false;
}
void LocateMaskPass() {
    probe::Module t;
    if (!probe::Title(t))
        return;
    const std::vector<uint8_t> b = {0x84, 0xC9, 0x74, 0x0A, 0x08, 0x15, 0xFD, 0xF8, 0x27, 0x05, 0xB0, 0x01,
                                    0xEB, 0x0D, 0xF6, 0xD2, 0x20, 0x15, 0xF1, 0xF8, 0x27, 0x05, 0x74, 0x01,
                                    0xC3, 0x31, 0xC0, 0x88, 0x05, 0xE0, 0xF8, 0x27, 0x05, 0xC3};
    std::string why;
    if (!CheckTitleFn(t.base + 0x32A8860, b, 0, b, why)) {
        LOG_W("features: entity mask switch unavailable: %s", why.c_str());
        return;
    }
    g_maskPassFn = reinterpret_cast<bool (*)(bool, uint8_t)>(t.base + 0x32A8860);
    uint8_t bits = 0;
    g_maskPass = probe::Read(t.base + 0x8528167, &bits, 1) && (bits & 0x80);  // left on by a core before this one
    const std::vector<uint8_t> m = {
        0x41, 0x57, 0x41, 0x56, 0x56, 0x57, 0x55, 0x53, 0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF8, 0x29, 0x74,
        0x24, 0x20, 0x48, 0x85, 0xC9, 0x0F, 0x84, 0xE5, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xBC, 0x24, 0xA0,
        0x00, 0x00, 0x00, 0x40, 0x8A, 0xAC, 0x24, 0x98, 0x00, 0x00, 0x00, 0x44, 0x8A, 0xB4, 0x24, 0x90,
        0x00, 0x00, 0x00, 0x44, 0x89, 0xCB, 0xC5, 0xF8, 0x28, 0xF2, 0x48, 0x89, 0xD6, 0x48, 0x89, 0xCF};
    // A core before this one may have left the loader's jump at the entry: everything behind it must still match.
    std::vector<uint8_t> live(m.size()), shipped(m.size());
    bool hooked = probe::Read(t.base + 0x32A77F0, live.data(), live.size()) && live[0] == 0xE9 &&
                  probe::PristineRead(t.base + 0x32A77F0, shipped.data(), shipped.size()) && shipped == m &&
                  std::equal(live.begin() + 5, live.end(), m.begin() + 5);
    if (!hooked && !CheckTitleFn(t.base + 0x32A77F0, m, 0, m, why)) {
        LOG_W("features: entity mask values unavailable: %s", why.c_str());
        return;
    }
    const SkyHostApi* h = core::Host();
    if (SKY_HOST_HAS(h, HookReplace) && SKY_HOST_HAS(h, HookSetReplace)) {
        char err[256] = {};
        int32_t slot = h->HookReplace(t.base + 0x32A77F0, m.data(), 32, "entity mask setter", err, sizeof err);
        if (slot >= 0 && h->HookSetReplace(slot, OnMaskSet, nullptr))
            g_maskSlot = slot;
        else
            LOG_W("features: entity mask setter not hooked (chams will flicker in Focus): %s", err);
    }
    if (g_maskSlot >= 0)
        LOG_I("features: entity mask setter hooked (slot %d)", g_maskSlot);
    g_maskSetFn = reinterpret_cast<decltype(g_maskSetFn)>(t.base + 0x32A77F0);
}
// Script thread.
void MaskPass(bool on) {
    if (!g_maskPassFn || on == g_maskPass)
        return;
    g_maskPassFn(on, 0x80);
    g_maskPass = on;
    LOG_I("features: entity mask pass %s", on ? "on" : "off");
}

void LocateVehMods() {
    probe::Module t;
    if (!probe::Title(t))
        return;
    const std::vector<uint8_t> lookup = {
        0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x04, 0x00, 0x75, 0x3A, 0x81, 0xE1, 0xFF, 0xFF, 0x01,
        0x00, 0x0F, 0xAF, 0x0D, 0x79, 0x5E, 0xD5, 0x05, 0x48, 0x8B, 0x05, 0x7E, 0x5E, 0xD5, 0x05, 0x83, 0xC1, 0x1E, 0x0F,
        0xB7, 0x04, 0x48, 0x48, 0x3D, 0xFF, 0xFF, 0x00, 0x00, 0x74, 0x17, 0x48, 0x8B, 0x0D, 0x78, 0x5E, 0xD5, 0x05, 0x48,
        0x0F, 0xAF, 0x81, 0xE8, 0x01, 0x00, 0x00, 0x48, 0x03, 0x81, 0xE0, 0x01, 0x00, 0x00, 0xC3, 0x31, 0xC0, 0xC3};
    const std::vector<uint8_t> vehEnt = {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x76, 0x22, 0x70, 0xFF, 0x48, 0x85, 0xC0,
                                         0x74, 0x1E, 0x48, 0x89, 0xC6, 0x48, 0x8B, 0x00, 0xBA, 0xA9, 0xAA, 0x20, 0xF8};
    std::string why;
    if (!CheckTitleFn(t.base + 0x4E68150, lookup, 0, lookup, why) ||
        !CheckTitleFn(t.base + 0xD35050, vehEnt, 0, vehEnt, why)) {
        LOG_W("features: stored-vehicle parts unavailable: %s", why.c_str());
        return;
    }
    g_vehEntityFn = reinterpret_cast<uint64_t (*)(const void*)>(t.base + 0xD35050);
    g_vmMul = t.base + 0xABBDFE4;
    g_vmTab = t.base + 0xABBDFF0;
    g_vmPool = t.base + 0xABBE000;
    g_vmCheck = true;
}

bool VehHasMods(Handle veh) {
    if (!g_vmCheck)
        return false;
    alignas(16) Handle ref = veh;
    uint64_t ent = g_vehEntityFn(&ref), tab = 0, pool = 0, step = 0, base = 0, probeQ = 0;
    uint32_t h = 0, mul = 0;
    uint16_t slot = 0;
    if (!ent || !Rd(ent + 0x9C, h) || (h & 0x3E0000) != 0x40000 || !Rd(g_vmMul, mul) || !Rd(g_vmTab, tab) || !tab)
        return false;
    uint32_t idx = (h & 0x1FFFF) * mul + 0x1E;
    if (!Rd(tab + uint64_t(idx) * 2, slot) || slot == 0xFFFF || !Rd(g_vmPool, pool) || !pool ||
        !Rd(pool + 0x1E8, step) || !Rd(pool + 0x1E0, base))
        return false;
    uint64_t comp = slot * step + base;
    return comp && Rd(comp + 0x300, probeQ);  // the add reads +0x304 / +0x308
}
std::vector<EquipJob> g_equipJobs;

void QueueEquip(Handle veh, uint32_t state, const char* what) {
    if (state && g_equipJobs.size() < 8)
        g_equipJobs.push_back(EquipJob{veh, state, 0, what});
}

void EquipStep() {
    for (size_t i = 0; i < g_equipJobs.size();) {
        EquipJob& j = g_equipJobs[i];
        j.frames++;
        if (!Exists(j.veh)) {
            g_equipJobs.erase(g_equipJobs.begin() + long(i));
            continue;
        }
        if (j.frames == 3) {
            Call(N_EQUIP_SETUP_FORCED, Args().h(j.veh).i(j.state).i(-1).b(false));  // condition, plate
            j.parts = StoredParts(j.state);
            if (!VehHasMods(j.veh)) {
                LOG_W("features: %s: no mods component (or the check is unavailable): parts not fitted", j.what);
                j.parts.clear();
            }
        }
        // _IS_MOD_INSTALLED_ON_VEHICLE is NOT used: ~40 ms a call and true for every part of the list
        // (core-25, 21:40: 176 calls 7.1 s, nothing fitted); core-24's freeze was its 176 checks in one frame.
        // Every part is added, at most ~2 ms of calls a frame.
        if (j.frames >= 3 && j.next < j.parts.size()) {
            double start = core::Host()->Now();
            while (j.next < j.parts.size() && core::Host()->Now() - start < 0.002) {
                uint32_t it = j.parts[j.next++];
                double t0 = core::Host()->Now();
                Call(N_ADD_MOD_ITEM, Args().h(j.veh).i(int64_t(it)));
                j.added++;
                double dt = core::Host()->Now() - t0;
                j.spent += dt;
                j.worst = std::max(j.worst, dt);
            }
            if (j.next == j.parts.size()) {
                j.doneAt = j.frames;
                LOG_I("features: %s: stored state 0x%08X: %d of %zu parts added, %.1f ms in "
                      "calls, slowest %.2f ms, %d frames", j.what, j.state, j.added, j.parts.size(), j.spent * 1000,
                      j.worst * 1000, j.frames - 3);
            }
        }
        if (j.frames >= 20 && (j.doneAt >= 0 || j.parts.empty() || j.frames > 1200)) {
            g_equipJobs.erase(g_equipJobs.begin() + long(i));
            continue;
        }
        i++;
    }
}

void SpawnFound(Handle veh, bool releaseModel = true) {
    const VehDef& v = g_vehs[g_sp.idx];
    Handle ped = g_sp.ped;
    std::string before = PopInfo(veh);
    Call(N_SET_ENTITY_AS_MISSION_ENTITY, Args().h(veh).b(true).b(true));  // stays until we let it go
    LOG_I("features: spawn: new vehicle %s; after SET_ENTITY_AS_MISSION_ENTITY %s", before.c_str(), PopInfo(veh).c_str());
    Call(N_SET_VEHICLE_DOORS_LOCKED, Args().h(veh).i(1));
    Call(N_SET_VEHICLE_NEEDS_KEYS, Args().h(veh).b(false));
    Call(N_SET_VEHICLE_NEVER_UNLOCKS, Args().h(veh).b(false));
    if (g_spawnInside.load()) {
        Call(N_TASK_WARP_PED_INTO_VEHICLE, Args().h(ped).h(veh).i(-1));
        Call(N_SET_VEHICLE_ENGINE_ON, Args().h(veh).b(true).b(true).b(false));
    }
    if (g_sp.state) {
        bool ok = CallInt(N_EQUIP_SETUP_FORCED, Args().h(veh).i(g_sp.state).i(-1).b(false)) & 0xFF;
        LOG_I("features: personal vehicle: state 0x%08X put on the copy: %s", g_sp.state, ok ? "ok" : "refused");
        if (!ok)
            menu::Notify("The game did not put the saved parts on the copy");
        QueueEquip(veh, g_sp.state, "personal vehicle");
    }
    if (g_sp.air) {
        g_air = AirJob{veh, g_sp.air, 0};
        AirApply(g_air);
    }
    if (g_autoTracker.load())
        QueueTrackerJob(veh, v.name, 30, false);  // its parts are fitted during the first frames
    // The warp is a task that completes a few frames later, so the previous spawn is deleted once the player is
    // out of it (DeletePendingStep), never while they still sit in it.
    if (g_deletePrev.load() && g_lastSpawned && !(g_lastSpawned == veh))
        g_pendingDelete = {g_lastSpawned, 0};
    g_lastSpawned = veh;
    LOG_I("features: spawn: %s found after %d frames", v.name.c_str(), g_sp.frames);
    if (releaseModel)
        ReleaseModel(v.hash);
    menu::Notify("Spawned " + v.name);
    g_sp = Spawn{};
}

void SpawnStep() {
    Spawn& s = g_sp;
    s.frames++;
    const VehDef& v = g_vehs[s.idx];
    if (!(PlayerPed() == s.ped)) {
        SpawnAbort("Spawn cancelled (player changed)");
        return;
    }
    if (s.stage == 1) {
        if (s.frames > 900) {
            SpawnAbort(v.name + " did not load in time");
            return;
        }
        if (!(CallInt(N_HAS_MODEL_LOADED, Args().put(v.hash)) & 0xFF)) {
            if (s.frames % 30 == 0)
                Call(N_REQUEST_MODEL, Args().put(v.hash));
            return;
        }
        std::string why;
        int task = StartCreate(v.hash, s.x, s.y, s.z, s.heading, v.name, why);
        if (task < 0) {
            SpawnAbort(v.name + ": " + why);
            return;
        }
        s.task = task;
        s.stage = 2;
        s.frames = 0;
        return;
    }
    if (s.stage == 2) {
        Handle found;
        std::string why;
        int r = PollCreate(s.task, found, why);
        if (r == 1) {
            s.task = -1;
            SpawnFound(found);
        } else if (r < 0) {
            s.task = -1;
            SpawnAbort(v.name + ": " + why);
        }
    }
}

// ------------------------------------------------------------------ preview
// Resting on a vehicle in the spawner shows a slowly turning copy floating to the right of the view (moved with the
// camera every frame; collision and gravity off, invincible, locked, forced to high detail). It is a real vehicle made
// like a spawn (owned by our script, so it can be deleted), created high above the spot so it never appears inside
// anything: moving on deletes it. Selecting a vehicle deletes the preview and spawns normally. Vehicles can't be made
// see-through (SET_ENTITY_ALPHA, above).
// The hovered vehicle's model and its neighbours' are requested as soon as the hover lands (model cache above).
std::atomic<int> g_previewWant{-1};  // menu hover (render thread)
std::atomic<int> g_previewPrev{-1}, g_previewNext{-1};  // the hovered item's neighbours on the page
std::atomic<uint32_t> g_previewState{0};  // personal vehicle hovered: its stored state goes on the preview
std::atomic<bool> g_previewOn{true};
constexpr double kPreviewDelay = 0.15;  // s on an item before its preview is made (fast scrolling makes none)

struct Preview {
    int stage = 0;  // 0 idle, 1 model loading, 2 waiting for the vehicle, 3 showing
    int idx = -1, frames = 0;
    bool cancel = false, hdLogged = false;
    float heading = 0, dist = 9;
    int task = -1;
    Handle ped, veh;
    int wantIdx = -1, failedIdx = -1;
    uint32_t state = 0, wantState = 0;
    double wantSince = 0;
} g_pv;

float PreviewDistance(int idx) {
    std::string c = VehClass(size_t(idx));
    if (c == "helicopters" || c == "planes")
        return 20;
    if (c == "boats" || c == "buses" || c == "commercial" || c == "military")
        return 13;
    if (c == "motorcycles" || c == "bicycles")
        return 6.5f;
    return 9;
}

// Point d metres from the camera, `side` radians right of the view (radians: x pitch, z yaw; GTA forward for yaw h is
// (-sin h, cos h), so right is a smaller yaw).
constexpr float kPreviewSide = 0.22f;
bool CameraPoint(float d, float& x, float& y, float& z, float side = kPreviewSide) {
    uint64_t c[16] = {}, r[16] = {};
    if (!Call(N_CAM_COORD, Args(), c) || !Call(N_CAM_ROT, Args().i(2), r))
        return false;
    float cx = std::bit_cast<float>(uint32_t(c[0])), cy = std::bit_cast<float>(uint32_t(c[0] >> 32)),
          cz = std::bit_cast<float>(uint32_t(c[1]));
    float pitch = std::bit_cast<float>(uint32_t(r[0])), yaw = std::bit_cast<float>(uint32_t(r[1]));
    if (!std::isfinite(cx + cy + cz + pitch + yaw))
        return false;
    pitch = std::clamp(pitch, -0.35f, 0.35f);  // keep it near eye level, out of the ground and the sky
    yaw -= side;
    x = cx - std::sin(yaw) * std::cos(pitch) * d;
    y = cy + std::cos(yaw) * std::cos(pitch) * d;
    z = cz + std::sin(pitch) * d - 0.6f;
    return true;
}

void PreviewEnd(const char* why) {
    if (g_pv.task >= 0 && g_tasks[g_pv.task].used)
        g_tasks[g_pv.task].orphan = true;  // still being made: delete it when it shows up
    if (g_pv.stage == 3 && Exists(g_pv.veh)) {
        if (PlayerVehicle(PlayerPed()) == g_pv.veh) {  // got in somehow: leave it as a normal car
            Call(N_SET_ENTITY_INVINCIBLE, Args().h(g_pv.veh).b(false));
            Call(N_SET_VEHICLE_DOORS_LOCKED, Args().h(g_pv.veh).i(1));
            Call(N_SET_HAS_GRAVITY, Args().h(g_pv.veh).b(true));
            Call(N_DISABLE_COLLISION, Args().h(g_pv.veh).b(true).b(false));
            Call(N_SET_FORCE_HD, Args().h(g_pv.veh).b(false));
        } else {
            DeleteVehicle(g_pv.veh);
        }
    }
    if (why)
        LOG_I("features: preview: %s", why);
    int failed = g_pv.failedIdx, want = g_pv.wantIdx;
    uint32_t wantState = g_pv.wantState;
    double since = g_pv.wantSince;
    g_pv = Preview{};
    g_pv.failedIdx = failed;
    g_pv.wantIdx = want;
    g_pv.wantState = wantState;
    g_pv.wantSince = since;
}

void PreviewPlace(Preview& p) {
    float x, y, z;
    if (CameraPoint(p.dist, x, y, z))
        Call(N_SET_COORDS_HEADING, Args().h(p.veh).v3(x, y, z).f(p.heading).b(false).b(false).f(0.0f));
}

void PreviewStep(Handle ped, int frame) {
    double now = core::Host()->Now();
    int want = g_previewOn.load(std::memory_order_relaxed) && g_create && g_sp.stage == 0 && menu::Open()
                   ? g_previewWant.load(std::memory_order_relaxed)
                   : -1;
    if (want < -1 || want >= int(g_vehs.size()))
        want = -1;
    uint32_t wantState = want >= 0 ? g_previewState.load(std::memory_order_relaxed) : 0;
    if (want != g_pv.wantIdx || wantState != g_pv.wantState) {
        g_pv.wantIdx = want;
        g_pv.wantState = wantState;
        g_pv.wantSince = now;
        g_pv.failedIdx = -1;  // a car that failed previews again after you move away and back
        if (want >= 0) {  // load it and its neighbours now, so the preview (and a spawn) need not wait
            for (int n : {g_previewPrev.load(), g_previewNext.load()})
                if (n >= 0 && n < int(g_vehs.size()) && n != want && g_vehState[n].load() >= 0)
                    CacheModel(g_vehs[n].hash);
            if (g_vehState[want].load() >= 0)
                CacheModel(g_vehs[want].hash);
        }
    }
    Preview& p = g_pv;
    if (p.stage != 0 && !(p.ped == ped)) {
        PreviewEnd("player changed");
        return;
    }
    if (p.stage == 0) {
        if (want < 0 || want == p.failedIdx || now - p.wantSince < kPreviewDelay || g_vehState[want].load() < 0)
            return;
        p.stage = 1;
        p.idx = want;
        p.state = wantState;
        p.frames = 0;
        p.dist = PreviewDistance(want);
        p.heading = 0;
        p.ped = ped;
        CacheModel(g_vehs[want].hash);
        // fall through: the model is often loaded already
    }
    const VehDef& v = g_vehs[p.idx];
    p.frames++;
    if (want != p.idx || wantState != p.state)
        p.cancel = true;
    if (p.stage == 1) {
        if (p.cancel) {
            PreviewEnd(nullptr);
            return;
        }
        if (p.frames > 900) {
            p.failedIdx = p.idx;
            PreviewEnd("model did not load in time");
            return;
        }
        if (!(CallInt(N_HAS_MODEL_LOADED, Args().put(v.hash)) & 0xFF)) {
            if (p.frames % 30 == 0)
                Call(N_REQUEST_MODEL, Args().put(v.hash));
            return;
        }
        float x, y, z;
        if (!CameraPoint(p.dist, x, y, z))
            return;
        std::string why;
        int task = StartCreate(v.hash, x, y, z + 40.0f, p.heading, "preview " + v.name, why);
        if (task < 0) {
            p.failedIdx = p.idx;
            PreviewEnd(("could not make " + v.name + ": " + why).c_str());
            return;
        }
        p.task = task;
        p.stage = 2;
        p.frames = 0;
        return;
    }
    if (p.stage == 2) {
        Handle found;
        std::string why;
        int r = PollCreate(p.task, found, why);
        if (r == 0)
            return;
        p.task = -1;
        if (r < 0) {
            p.failedIdx = p.idx;
            p.stage = 0;
            PreviewEnd(why.c_str());
            return;
        }
        p.veh = found;
        p.stage = 3;
        p.frames = 0;
        Call(N_SET_ENTITY_AS_MISSION_ENTITY, Args().h(found).b(true).b(true));
        if (p.cancel) {
            PreviewEnd(nullptr);
            return;
        }
        Call(N_DISABLE_COLLISION, Args().h(found).b(false).b(false));
        Call(N_SET_HAS_GRAVITY, Args().h(found).b(false));
        Call(N_SET_FORCE_HD, Args().h(found).b(true));
        if (p.state && !(CallInt(N_EQUIP_SETUP_FORCED, Args().h(found).i(p.state).i(-1).b(false)) & 0xFF))
            LOG_W("features: preview: stored state 0x%08X refused", p.state);
        QueueEquip(found, p.state, "preview");
        Call(N_SET_ENTITY_INVINCIBLE, Args().h(found).b(true));
        Call(N_SET_VEHICLE_DOORS_LOCKED, Args().h(found).i(2));
        PreviewPlace(p);
        LOG_I("features: preview: %s", v.name.c_str());
        return;
    }
    // stage 3: showing
    if (p.cancel || !Exists(p.veh)) {
        PreviewEnd(nullptr);
        return;
    }
    p.heading = std::remainder(p.heading + 0.012f, 6.2831853f);
    PreviewPlace(p);
    if (!p.hdLogged && p.frames == 90) {
        p.hdLogged = true;
        LOG_I("features: preview %s high detail after 90 frames: %d", v.name.c_str(),
              CallInt(N_IS_VEH_HD, Args().h(p.veh)) & 0xFF);
    }
}

// ------------------------------------------------------------------ personal vehicles
// The game's stored vehicle states, read straight from its list (no game allocation) on the script thread and
// shown by the menu from a snapshot.
struct PvEntry {
    uint32_t id = 0, model = 0;
    uint64_t flags = 0;
    int parts = 0, veh = -1;  // veh: index in g_vehs, -1 = not in our list
    std::string plate;
    bool kept() const { return (flags >> 32) & 1; }
    std::string Name() const {
        std::string n = veh >= 0 ? g_vehs[veh].name : "Unknown model";
        if (!plate.empty())
            n += "  [" + plate + "]";
        return n;
    }
};
std::mutex g_pvMutex;
std::vector<PvEntry> g_pvList;  // guarded by g_pvMutex
std::atomic<uint32_t> g_pvSel{0};
std::atomic<int> g_pvReq{0};  // 1 register current, 2 spawn copy of g_pvSel, 3 scrap g_pvSel
std::unordered_map<uint32_t, int> g_vehByJoaat;

std::vector<PvEntry> ReadStoredStates() {
    std::vector<PvEntry> out;
    probe::Module t;
    if (!probe::Title(t))
        return out;
    uint32_t count = 0;
    uint64_t arr = 0;
    if (!Rd(t.base + 0xA4B9C2C, count) || !Rd(t.base + 0xA4B9C30, arr) || count > 512 || !arr)
        return out;
    for (uint32_t i = 0; i < count; ++i) {
        uint64_t e = 0;
        uint8_t b[0x68];
        if (!Rd(arr + i * 8ull, e) || !probe::Read(uintptr_t(e), b, sizeof b))
            continue;
        PvEntry p;
        memcpy(&p.flags, b, 8);
        memcpy(&p.id, b + 0x10, 4);
        memcpy(&p.model, b + 0x1C, 4);
        uint32_t parts = 0;  // +0x20 capacity, +0x24 count, +0x28 the part hashes (title+0x32E85E0 copies them)
        memcpy(&parts, b + 0x24, 4);
        p.parts = int(std::min<uint32_t>(parts, 100000));
        for (int k = 0; k < 8; ++k) {
            char c = char(b[0x60 + k]);
            if (c >= 0x20 && c < 0x7F)
                p.plate += c;
        }
        while (!p.plate.empty() && p.plate.back() == ' ')
            p.plate.pop_back();
        auto it = g_vehByJoaat.find(p.model);
        p.veh = it != g_vehByJoaat.end() ? it->second : -1;
        out.push_back(std::move(p));
    }
    return out;
}

void PvRefresh() {
    if (g_vehByJoaat.empty())
        for (size_t i = 0; i < g_vehs.size(); ++i)
            g_vehByJoaat[Joaat(g_vehs[i].model)] = int(i);
    auto l = ReadStoredStates();
    static size_t logged = size_t(-1);
    if (l.size() != logged) {  // the list as the game has it, once per change in size
        logged = l.size();
        for (const PvEntry& e : l)
            LOG_I("features: stored vehicle 0x%08X flags 0x%llX model 0x%08X %s, %d parts", e.id,
                  (unsigned long long)e.flags, e.model, e.Name().c_str(), e.parts);
    }
    std::lock_guard<std::mutex> lock(g_pvMutex);
    g_pvList = std::move(l);
}

PvEntry* PvFind(std::vector<PvEntry>& l, uint32_t id) {
    for (PvEntry& e : l)
        if (e.id == id)
            return &e;
    return nullptr;
}

void PvRegister(Handle ped) {
    Handle veh = PlayerVehicle(ped);
    if (!veh) {
        menu::Notify("Get in the vehicle you want to register");
        return;
    }
    Call(N_SET_OWNED_BY_PLAYER, Args().h(veh).b(true));
    uint32_t id = uint32_t(CallInt(N_ADD_STORED_VEHICLE, Args().h(veh)));
    auto l = ReadStoredStates();
    PvEntry* e = id ? PvFind(l, id) : nullptr;
    LOG_I("features: personal vehicle: register -> id 0x%08X, %s (list %zu)", id,
          e ? (e->kept() ? "in the list, kept" : "in the list, NOT kept") : "not in the list", l.size());
    if (!id)
        menu::Notify("The game refused to store this vehicle");
    else if (!e)
        menu::Notify("Stored, but it is not in the vehicle list (see the log)");
    else
        menu::Notify("Registered " + e->Name());
    std::lock_guard<std::mutex> lock(g_pvMutex);
    g_pvList = std::move(l);
}

void PvSpawn(Handle ped, uint32_t id) {
    auto l = ReadStoredStates();
    PvEntry* e = PvFind(l, id);
    if (!e) {
        menu::Notify("That vehicle is no longer in the list");
        return;
    }
    if (e->veh < 0) {
        char b[96];
        snprintf(b, sizeof b, "Unknown model 0x%08X: can't make a copy", e->model);
        menu::Notify(b);
        return;
    }
    LOG_I("features: personal vehicle: copy of state 0x%08X (%s)", id, e->Name().c_str());
    SpawnStart(ped, e->veh, id);
}

void PvScrap(uint32_t id) {
    auto l = ReadStoredStates();
    PvEntry* e = PvFind(l, id);
    if (!e) {
        menu::Notify("That vehicle is no longer in the list");
        return;
    }
    if (!e->kept()) {
        menu::Notify("Only vehicles registered here can be scrapped (the game keeps the others)");
        return;
    }
    std::string name = e->Name();
    Call(N_RELEASE_KEPT_STATE, Args().i(id));
    auto after = ReadStoredStates();
    bool gone = !PvFind(after, id);
    LOG_I("features: personal vehicle: scrap state 0x%08X (%s): %s", id, name.c_str(), gone ? "removed" : "still there");
    menu::Notify(gone ? "Scrapped " + name : "The game did not remove " + name);
    std::lock_guard<std::mutex> lock(g_pvMutex);
    g_pvList = std::move(after);
}

void PvStep(Handle ped, int frame) {
    switch (g_pvReq.exchange(0)) {
    case 1:
        PvRegister(ped);
        break;
    case 2:
        PvSpawn(ped, g_pvSel.load());
        break;
    case 3:
        PvScrap(g_pvSel.load());
        break;
    default:
        if (menu::Open() && frame % 30 == 0)
            PvRefresh();
    }
}

void FillPvPage(menu::Page& p, int actionsPage) {
    p.items.clear();
    // No "Register" item: _ADD_VEHICLE_TO_STORED_VEHICLES works (19:03, Paragon -> kept entry 0x94EC5098) but this
    // list is not the garage, so it does not make the car the player's. PvRegister stays for when ownership is found.
    std::vector<PvEntry> l;
    {
        std::lock_guard<std::mutex> lock(g_pvMutex);
        l = g_pvList;
    }
    for (const PvEntry& e : l) {
        menu::Item it;
        it.kind = menu::Kind::Submenu;
        it.page = actionsPage;
        it.label = e.Name() + (e.kept() ? "  (registered)" : "");
        char b[160];
        snprintf(b, sizeof b, "%d parts", e.parts);
        it.desc = b;
        uint32_t id = e.id;
        int veh = e.veh;
        it.action = [id] { g_pvSel = id; };
        if (veh >= 0)
            it.onHover = [id, veh](bool on) {
                if (on) {
                    g_previewPrev = -1;
                    g_previewNext = -1;
                    g_previewState = id;
                    g_previewWant = veh;
                } else {
                    int e2 = veh;
                    g_previewWant.compare_exchange_strong(e2, -1);
                }
            };
        p.items.push_back(std::move(it));
    }
    if (l.empty()) {
        menu::Item it;
        it.label = "No stored vehicles";
        it.desc = "";
        it.action = [] {};
        p.items.push_back(std::move(it));
    }
}

void FillPvActions(menu::Page& p) {
    p.items.clear();
    uint32_t id = g_pvSel.load();
    PvEntry e;
    {
        std::lock_guard<std::mutex> lock(g_pvMutex);
        for (const PvEntry& x : g_pvList)
            if (x.id == id)
                e = x;
    }
    p.title = e.id ? e.Name() : "Stored Vehicle";
    menu::Item spawn;
    spawn.label = "Spawn Copy";
    spawn.desc = "";
    spawn.action = [] { g_pvReq = 2; };
    p.items.push_back(std::move(spawn));
    menu::Item scrap;
    scrap.label = e.kept() ? "Scrap" : "Scrap (not available)";
    scrap.desc = e.kept() ? "" : "";
    scrap.action = [] { g_pvReq = 3; };
    p.items.push_back(std::move(scrap));
}

// ------------------------------------------------------------------ ESP and silent aim
uint32_t CurrentWeapon(Handle ped);
struct V3 { float x = 0, y = 0, z = 0; };
bool CallV3(const Nat& nat, const Args& a, V3& v) {
    uint64_t r[16] = {};
    if (!Call(nat, a, r))
        return false;
    v = V3{std::bit_cast<float>(uint32_t(r[0])), std::bit_cast<float>(uint32_t(r[0] >> 32)),
           std::bit_cast<float>(uint32_t(r[1]))};
    return std::isfinite(v.x + v.y + v.z);
}
float Dist(const V3& a, const V3& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }

// GET_PED_BONE_COORDS goes entity -> title+0x4FA1050 (component slot 0x14 through the entity tables) -> [comp+8]
// without checks. The same lookup, done here with reads, must succeed before it is called.
bool g_skelCheck = false;
uint64_t (*g_pedEntityFn)(const void*) = nullptr;
uintptr_t g_entMul = 0, g_entTab = 0, g_entPool = 0;

void LocateEsp() {
    probe::Module t;
    if (!probe::Title(t))
        return;
    const std::vector<uint8_t> lookup = {
        0x89, 0xC8, 0x25, 0x00, 0x00, 0x3E, 0x00, 0x3D, 0x00, 0x00, 0x06, 0x00, 0x75, 0x3A, 0x81, 0xE1, 0xFF, 0xFF, 0x01,
        0x00, 0x0F, 0xAF, 0x0D, 0x61, 0xDE, 0xC1, 0x05, 0x48, 0x8B, 0x05, 0x66, 0xDE, 0xC1, 0x05, 0x83, 0xC1, 0x14, 0x0F,
        0xB7, 0x04, 0x48, 0x48, 0x3D, 0xFF, 0xFF, 0x00, 0x00, 0x74, 0x17, 0x48, 0x8B, 0x0D, 0x60, 0xDE, 0xC1, 0x05, 0x48,
        0x0F, 0xAF, 0x81, 0x48, 0x01, 0x00, 0x00, 0x48, 0x03, 0x81, 0x40, 0x01, 0x00, 0x00, 0xC3, 0x31, 0xC0, 0xC3};
    const std::vector<uint8_t> pedEnt = {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x86, 0x8F, 0x1C, 0xFB, 0x48, 0x85};
    std::string why;
    if (!CheckTitleFn(t.base + 0x4FA1050, lookup, 0, lookup, why) ||
        !CheckTitleFn(t.base + 0x526E340, pedEnt, 0, pedEnt, why)) {
        LOG_W("features: ESP bones unavailable: %s (entity positions only)", why.c_str());
        return;
    }
    g_pedEntityFn = reinterpret_cast<uint64_t (*)(const void*)>(t.base + 0x526E340);
    g_entMul = t.base + 0xABBEECC;  // the globals the lookup reads (rip targets in the bytes above)
    g_entTab = t.base + 0xABBEED8;
    g_entPool = t.base + 0xABBEEE8;
    g_skelCheck = true;
}

bool PedHasSkeleton(Handle ped) {
    if (!g_skelCheck)
        return false;
    alignas(16) Handle ref = ped;
    uint64_t ent = g_pedEntityFn(&ref), tab = 0, pool = 0, step = 0, base = 0, obj = 0, vt = 0;
    uint32_t h = 0, mul = 0;
    uint16_t slot = 0;
    if (!ent || !Rd(ent + 0x9C, h) || (h & 0x3E0000) != 0x60000 || !Rd(g_entMul, mul) || !Rd(g_entTab, tab) || !tab)
        return false;
    uint32_t idx = (h & 0x1FFFF) * mul + 0x14;
    if (!Rd(tab + uint64_t(idx) * 2, slot) || slot == 0xFFFF || !Rd(g_entPool, pool) || !pool ||
        !Rd(pool + 0x148, step) || !Rd(pool + 0x140, base))
        return false;
    uint64_t comp = slot * step + base;
    return Rd(comp + 8, obj) && (obj & ~0xFull) && Rd(obj & ~0xFull, vt) && vt;
}

bool BonePos(Handle ped, uint32_t bone, V3& v) {
    if (!PedHasSkeleton(ped))
        return false;
    return CallV3(N_BONE_COORDS, Args().h(ped).i(int32_t(bone)).v3(0, 0, 0), v) && (v.x || v.y || v.z);
}

bool ToScreen(const V3& w, float& sx, float& sy) {
    alignas(16) float x[4] = {}, y[4] = {};
    if (!(CallInt(N_WORLD_TO_SCREEN, Args().v3(w.x, w.y, w.z).p(x).p(y)) & 0xFF))
        return false;
    sx = x[0];
    sy = y[0];
    return std::isfinite(sx + sy) && sx >= -0.2f && sx <= 1.2f && sy >= -0.2f && sy <= 1.2f;
}

std::atomic<bool> g_esp{false}, g_espHostileOnly{false}, g_espDistance{true}, g_espWeak{false};
std::atomic<bool> g_espAnimals{false};  // dangerous animals, apart from the peds
std::atomic<bool> g_firstPerson{false}, g_firstPersonVeh{false};
std::atomic<int> g_fov[camera::kFovViews] = {0, 0, 0, 0};
std::atomic<bool> g_reqGymMax{false}, g_keepGymMax{false};
// Skyline Radio (radio.cpp plays; here: menu values and the game side)
std::atomic<bool> g_radioOn{false}, g_radioShuffle{false};
std::atomic<int> g_radioVolume{60};
double g_nextRadio = 0;
bool g_stationTuned = false;             // script thread
std::string g_nameWhy;                    // script thread: last reason the name isn't swapped
std::atomic<bool> g_stationName{true};   // our name on the wheel (off = the game's answer, for comparing)
std::atomic<bool> g_stationWant{false};  // "Skyline Station" in the wheel
double g_nextStation = 0;                // script thread: next publish/restore attempt
std::atomic<bool> g_screenOk{false};  // no loading screen + faded in (crosshair; render thread reads)
double g_worldReadySince = -1;           // script thread: since when no loading screen and the screen faded in
std::string g_stationWhy;
bool g_labelSet = false;                 // script thread: our label is in the current block
std::string g_textWhy;                   // last text hook failure (logged once)
uint64_t g_lastLookups = ~0ull;

bool RadioManagerOk() {
    probe::Module t;
    uint64_t m = 0;
    return probe::Title(t) && Rd(t.base + 0xAB5CDF8, m) && m;
}

// One rule (owner 2026-12-14, the modes + car-radio muting fought the wheel): with Skyline Station in the wheel the
// music plays exactly while the car radio is tuned to it; without it Skyline Radio is a plain player from the menu.
// Nothing here turns the game's radio off or changes its volume.
void RadioStep(Handle ped) {
    double now = core::Host()->Now();
    if (now < g_nextRadio)
        return;
    g_nextRadio = now + 0.25;
    // The game's station init faults while a save is loading (crashes.log 2026-12-14 20:32/20:33: title+0x242EE00 from
    // Publish, reading uncommitted memory): the station is published only after 15 s with no loading screen and the
    // screen faded in. Unknown state (natives missing) = not ready.
    bool ready = N_LOADING_SCREEN.n && N_FADED_IN.n && !(CallInt(N_LOADING_SCREEN, Args()) & 0xFF) &&
                 (CallInt(N_FADED_IN, Args()) & 0xFF);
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
        }
        bool pub = station::Published();
        if (pub && !g_labelSet)
            station::SetLabel("Skyline Radio");
        g_labelSet = pub;
        if (pub) {
            std::string nwhy;
            bool ok = station::SwapName(g_stationName.load(), nwhy);
            if (!ok && nwhy != g_nameWhy)
                LOG_I("features: radio: station name not yet: %s", nwhy.c_str());
            g_nameWhy = ok ? "" : nwhy;
        }
        uint64_t lookups = 0, served = 0;
        station::TextStats(lookups, served);
        if (lookups != g_lastLookups) {  // does the wheel ask the text lookup for our key? (VISE: unverified)
            LOG_I("features: radio: station name lookups %llu, answered %llu", (unsigned long long)lookups,
                  (unsigned long long)served);
            g_lastLookups = lookups;
        }
    }
    uint32_t key = station::Key();
    if (!key) {  // plain player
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
        LOG_I("features: radio: %s Skyline Station", tuned ? "tuned to" : "off");
        if (tuned && !radio::Playing())
            radio::Play();
    }
    radio::SetPaused(!tuned);
    g_radioOn = radio::Playing();
}

std::string Missing(std::initializer_list<const Nat*> ns);

std::string WUtf8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(std::max(n, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// Folder browser (render thread): "" = the drive list, else a folder ending in a backslash. Under Wine, drive Z: is
// the Linux root (Z:/home/<user>/Music).
std::wstring g_browse;

void BuildFolderPage(menu::Page& pg) {
    pg.items.clear();
    auto add = [&](menu::Kind kind, std::string label, std::string desc, std::function<void()> fn) {
        menu::Item it;
        it.kind = kind, it.label = std::move(label), it.desc = std::move(desc), it.action = std::move(fn);
        pg.items.push_back(std::move(it));
    };
    auto go = [](std::wstring dir) {
        return [dir] {
            g_browse = dir;
            menu::Refresh();
        };
    };
    if (g_browse.empty()) {
        add(menu::Kind::Divider, "Drives", "", {});
        pg.title = "Music Folder";
        wchar_t drives[512] = {};
        DWORD n = GetLogicalDriveStringsW(511, drives);
        for (const wchar_t* d = drives; n && n < 512 && *d; d += wcslen(d) + 1) {
            std::wstring dw(d);
            add(menu::Kind::Action, WUtf8(dw), dw == L"Z:\\" ? "Linux files" : "", go(dw));
        }
        pg.selected = 1;
        return;
    }
    add(menu::Kind::Divider, WUtf8(g_browse), "", {});
    pg.title = "Music Folder";
    add(menu::Kind::Action, "Use This Folder", "", [] {
        radio::SetFolder(g_browse);
    });
    add(menu::Kind::Action, "Rescan", "", [] { radio::Rescan(); });
    add(menu::Kind::Action, "Back to Default", "", [] {
        radio::SetFolder(radio::DefaultFolder());
    });
    std::wstring up = g_browse.substr(0, g_browse.size() - 1);  // without the trailing backslash
    size_t cut = up.find_last_of(L'\\');
    add(menu::Kind::Action, ".. (Up)", "", go(cut == std::wstring::npos || up.size() <= 2 ? L"" : up.substr(0, cut + 1)));
    std::vector<std::wstring> dirs;
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator(g_browse, std::filesystem::directory_options::skip_permission_denied, ec);
         !ec && it != std::filesystem::directory_iterator() && dirs.size() < 1000; it.increment(ec)) {
        std::wstring name = it->path().filename().wstring();
        if (!name.empty() && name[0] != L'.' && it->is_directory(ec))
            dirs.push_back(name);
    }
    std::sort(dirs.begin(), dirs.end(), [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    if (!dirs.empty())
        add(menu::Kind::Divider, "Folders", "", {});
    for (const std::wstring& d : dirs)
        add(menu::Kind::Action, WUtf8(d), "", go(g_browse + d + L"\\"));
    pg.selected = 1;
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
    menu::SetOnEnter(tracks, [](menu::Page& pg) {
        pg.items.clear();
        auto names = radio::Tracks();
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
    menu::SetOnEnter(lists, [](menu::Page& pg) {
        pg.items.clear();
        std::string cur = radio::Playlist();
        auto add = [&](const std::string& name, const std::string& label, int count) {
            menu::Item it;
            it.label = (name == cur ? "> " : "") + label + "  (" + std::to_string(count) + ")";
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
    menu::AddDivider(page, "In the Car");
    menu::AddToggle(page, "Skyline Station",
                    "Replaces WKTT. Turn on while in a car with the radio on",
                    &g_stationWant, [] { g_nextStation = 0; })
        .noSave = true;  // publishing during a load crashed the game (2026-12-14): never on at start
}
double g_nextGymCheck = 0;
constexpr int kGymStats[] = {0, 1, 3};  // health, stamina, Focus
const char* const kGymNames[] = {"health", "stamina", "focus"};

// Sets health, stamina and Focus to rank 100 where they are lower; logs what changed.
// ------------------------------------------------------------------ fitness levels (the phone's Fitness app)
// The levels live in the story's script save data, record type ScriptCharacterPhysique (Save Garage, GPL-3, NotHGM:
// engine/levels.py and docs/physique-notes.md, facts only; the game loads its levels from this copy). Found live
// 2026-12-14 in the script object heap ([title+0xABCE178] base, size [title+0xABCE1B0], VISE): one record per
// character, Jason's and Lucia's 0x80 apart, 4-byte fields as the save schema "LSCH" lists them:
//   +00 character key (Jason 072B3FF4, Lucia D058819F: their PERSCHAR hashes) +04 body value (4 x strength + weight)
//   +10 calorie balance (float) +14/+18/+1C strength level/points/sessions +20/+24/+28 cardio +2C/+30 focus
// Levels count from 0 (the app shows level + 1). Tops (Save Garage): Lucia strength 4, Jason 3, cardio and focus 3.
// The pair is used only when exactly one is found and each record's levels equal the game's own stats
// (STAT_ID_GET_INT currentlevel muscle/cardio/focus char<name>).
constexpr uint32_t kFitJason = 0x072B3FF4u, kFitLucia = 0xD058819Fu;
constexpr uint32_t kFitBody = 0x04, kFitStr = 0x14, kFitCardio = 0x20, kFitFocus = 0x2C;

struct FitLevels {
    uint32_t body = 0, str = 0, strPts = 0, strSess = 0, cardio = 0, cardioPts = 0, cardioSess = 0, focus = 0,
             focusPts = 0;
};

bool FitRead(uintptr_t a, uint32_t key, FitLevels& f) {
    uint32_t v[15];
    if (!probe::Read(a, v, sizeof v) || v[0] != key || v[2] || v[3] || !v[13])
        return false;
    float cal;
    std::memcpy(&cal, &v[4], 4);
    f = {v[1], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12]};
    return f.body <= 19 && f.str <= 4 && f.cardio <= 3 && f.focus <= 3 && f.strSess <= 3 && f.cardioSess <= 3 &&
           f.strPts < 100000 && f.cardioPts < 100000 && f.focusPts < 100000 && std::isfinite(cal) &&
           std::fabs(cal) <= 10000;
}

int FitStat(const char* base, const char* perm, const char* who) {
    alignas(16) uint32_t id[4] = {Joaat(base), Joaat(perm), Joaat(std::string("char") + who), 0};
    alignas(16) int64_t out = -1;
    if (!N_STAT_GET_INT.n || !(CallInt(N_STAT_GET_INT, Args().p(id).p(&out)) & 0xFF))
        return -1;
    return int(int32_t(out));
}

// Script thread. addr[0] Jason, addr[1] Lucia.
bool FitFind(uintptr_t addr[2], std::string& why) {
    probe::Module t;
    uint64_t heap = 0, size = 0;
    if (!probe::Title(t) || !Rd(t.base + 0xABCE178, heap) || !Rd(t.base + 0xABCE1B0, size) || !heap || !size ||
        size > (64ull << 20)) {
        why = "the script heap isn't where 1.0.2.1 keeps it";
        return false;
    }
    std::vector<uint8_t> buf(size);
    for (uint64_t o = 0; o < size; o += 1 << 20)
        if (!probe::Read(heap + o, buf.data() + o, std::min<uint64_t>(1 << 20, size - o))) {
            why = "the script heap can't be read";
            return false;
        }
    int pairs = 0;
    for (uint64_t o = 0; o + 0x80 + 0x3C <= size; o += 4) {
        uint32_t k;
        std::memcpy(&k, &buf[o], 4);
        if (k != kFitJason)
            continue;
        for (int64_t d : {0x80ll, -0x80ll}) {
            int64_t lo = int64_t(o) + d;
            if (lo < 0 || uint64_t(lo) + 0x3C > size)
                continue;
            FitLevels j, l;
            if (FitRead(heap + o, kFitJason, j) && FitRead(heap + lo, kFitLucia, l)) {
                if (++pairs == 1)
                    addr[0] = heap + o, addr[1] = heap + lo;
            }
        }
    }
    if (pairs != 1) {
        why = pairs ? "more than one set of records found" : "the records weren't found";
        return false;
    }
    // each record's levels must be the game's own stats
    const char* who[2] = {"jason", "lucia"};
    uint32_t keys[2] = {kFitJason, kFitLucia};
    for (int i = 0; i < 2; i++) {
        FitLevels f;
        FitRead(addr[i], keys[i], f);
        int s = FitStat("currentlevel", "muscle", who[i]), c = FitStat("currentlevel", "cardio", who[i]),
            fo = FitStat("currentlevel", "focus", who[i]);
        if (s != int(f.str) || c != int(f.cardio) || fo != int(f.focus)) {
            why = "the records don't match the game's stats";
            LOG_W("features: fitness: %s record %u/%u/%u, stats %d/%d/%d", who[i], f.str, f.cardio, f.focus, s, c, fo);
            return false;
        }
    }
    return true;
}

// Set one character's levels (-1 = keep) as a level-up leaves them: points and sessions 0, the body value
// 4 x strength + weight (weight 0 beside the top strength, as the game's saves hold it).
bool FitSet(uintptr_t a, uint32_t key, int str, int cardio, int focus, std::string& why) {
    FitLevels f;
    if (!FitRead(a, key, f)) {
        why = "the record changed";
        return false;
    }
    int top = key == kFitLucia ? 4 : 3;
    bool ok = true;
    if (str >= 0 && uint32_t(str) != f.str) {
        str = std::clamp(str, 0, top);
        uint32_t weight = str == top ? 0 : f.body % 4;
        ok &= Wr(a + kFitStr, uint32_t(str)) && Wr(a + kFitStr + 4, 0u) && Wr(a + kFitStr + 8, 0u) &&
              Wr(a + kFitBody, uint32_t(4 * str) + weight);
    }
    if (cardio >= 0 && uint32_t(cardio) != f.cardio)
        ok &= Wr(a + kFitCardio, uint32_t(std::clamp(cardio, 0, 3))) && Wr(a + kFitCardio + 4, 0u) &&
              Wr(a + kFitCardio + 8, 0u);
    if (focus >= 0 && uint32_t(focus) != f.focus)
        ok &= Wr(a + kFitFocus, uint32_t(std::clamp(focus, 0, 3))) && Wr(a + kFitFocus + 4, 0u);
    if (!ok)
        why = "a write failed";
    return ok;
}

std::atomic<int> g_fitStr{0}, g_fitCardio{0}, g_fitFocus{0};  // menu: levels as the app shows them (1-based)
std::atomic<int> g_fitWho{-1};                                   // 0 Jason, 1 Lucia, -1 unknown

int FitWho() {
    Handle ped = PlayerPed();
    uint32_t ch = 0;
    if (ped && N_PERSCHAR_OF_PED.n && N_PERSCHAR_HASH.n)
        if (Handle pc = CallHandle(N_PERSCHAR_OF_PED, Args().h(ped)))
            ch = uint32_t(CallInt(N_PERSCHAR_HASH, Args().h(pc)));
    return ch == kFitJason ? 0 : ch == kFitLucia ? 1 : -1;
}

// Script thread: read the current character's levels into the menu values.
void FitRefresh() {
    uintptr_t a[2];
    std::string why;
    int w = FitWho();
    g_fitWho = w;
    static bool logged = false;
    bool found = w >= 0 && FitFind(a, why);
    if (!logged) {  // once per core start: whether the records are found (read only)
        logged = true;
        FitLevels j, l;
        if (found && FitRead(a[0], kFitJason, j) && FitRead(a[1], kFitLucia, l))
            LOG_I("features: fitness: records at %p / %p, Jason %u/%u/%u, Lucia %u/%u/%u (0-based), you are %s",
                  reinterpret_cast<void*>(a[0]), reinterpret_cast<void*>(a[1]), j.str, j.cardio, j.focus, l.str,
                  l.cardio, l.focus, w ? "Lucia" : "Jason");
        else
            LOG_W("features: fitness: UNAVAILABLE: %s", w < 0 ? "can't tell who you are" : why.c_str());
    }
    if (!found)
        return;
    FitLevels f;
    if (FitRead(a[w], w ? kFitLucia : kFitJason, f)) {
        g_fitStr = int(f.str) + 1, g_fitCardio = int(f.cardio) + 1, g_fitFocus = int(f.focus) + 1;
    }
}

// Script thread: str/cardio/focus 1-based as the app shows them, 0 = keep; max = every level to its top.
void FitApply(int str, int cardio, int focus, bool max) {
    uintptr_t a[2];
    std::string why;
    int w = FitWho();
    if (w < 0)
        return menu::Notify("Fitness: can't tell whether you are Jason or Lucia");
    if (!FitFind(a, why)) {
        LOG_W("features: fitness: UNAVAILABLE: %s", why.c_str());
        return menu::Notify("Fitness: " + why);
    }
    uint32_t key = w ? kFitLucia : kFitJason;
    FitLevels before, after;
    FitRead(a[w], key, before);
    int top = w ? 4 : 3;
    if (max)
        str = top + 1, cardio = 4, focus = 4;
    if (!FitSet(a[w], key, str - 1, cardio - 1, focus - 1, why))
        return menu::Notify("Fitness: " + why);
    FitRead(a[w], key, after);
    LOG_I("features: fitness: %s strength %u->%u cardio %u->%u focus %u->%u body %u->%u", w ? "Lucia" : "Jason",
          before.str, after.str, before.cardio, after.cardio, before.focus, after.focus, before.body, after.body);
    g_fitStr = int(after.str) + 1, g_fitCardio = int(after.cardio) + 1, g_fitFocus = int(after.focus) + 1;
    menu::Notify("Fitness: strength " + std::to_string(after.str + 1) + ", cardio " +
                 std::to_string(after.cardio + 1) + ", focus " + std::to_string(after.focus + 1));
}

void GymMax(Handle ped, bool always) {
    std::string what;
    for (int i = 0; i < 3; i++) {
        int before = int(CallInt(N_GET_ATTR_RANK, Args().h(ped).i(kGymStats[i])));
        if (before >= 100 && !always)
            continue;
        Call(N_SET_ATTR_RANK, Args().h(ped).i(kGymStats[i]).i(100));
        int after = int(CallInt(N_GET_ATTR_RANK, Args().h(ped).i(kGymStats[i])));
        if (after != before)
            what += std::string(what.empty() ? "" : ", ") + kGymNames[i] + " " + std::to_string(before) + " -> " +
                    std::to_string(after);
    }
    if (!what.empty())
        LOG_I("features: gym stats: %s", what.c_str());
}
std::vector<Handle> g_highlighted;  // script thread
std::atomic<int> g_espStyle{0};  // 0 skeleton, 1 box, 2 both
std::atomic<int> g_espRange{150};
std::atomic<bool> g_silentAim{false}, g_saHostileOnly{false}, g_saIgnoreDowned{true}, g_saWalls{true}, g_saShowFov{true};
std::atomic<int> g_saDamage{100};
// The bones silent aim may use (index = kAimTargetNames), tried in kAimOrder (the menu's order): the first one
// that can be seen wins; behind cover (Through Walls) the first ticked one.
std::atomic<bool> g_saBones[8] = {true, true, true, true, true, true, true, true};
constexpr int kAimOrder[] = {0, 1, 5, 6, 2, 3, 4, 7};  // head, heart, chest, pelvis, knees, elbows, hands, feet
std::atomic<float> g_saFov{0.2f};
std::atomic<float> g_aspect{16.0f / 9.0f};
// Focus weak spots (owner): deadly = head and heart, downing = knees, elbows, hands. Heart has no bone: 30% of the
// way from skel_spine3 to skel_l_clavicle. Pairs: the side nearer the camera. Knee = the calf bone's origin, elbow =
// the forearm's (checked live 2026-12-13: all resolve; "skel_neck_1" does not).
const char* const kAimTargetNames[] = {"Head", "Heart", "Knees", "Elbows", "Hands", "Chest", "Pelvis", "Feet"};

// Focus's heart spot (owner's screenshot 2026-12-13: left chest, about armpit height): from skel_spine3 a fifth of
// the shoulder width toward the left upper arm, a little toward the neck.
V3 HeartFrom(const V3& sp, const V3& neck, const V3& lua, const V3& rua) {
    return V3{sp.x + (lua.x - rua.x) * 0.22f + (neck.x - sp.x) * 0.1f,
              sp.y + (lua.y - rua.y) * 0.22f + (neck.y - sp.y) * 0.1f,
              sp.z + (lua.z - rua.z) * 0.22f + (neck.z - sp.z) * 0.1f};
}
// The points of one aim target: 1, or 2 for pairs (the side nearer the camera first).
int AimPoints(Handle ped, int which, const V3& cam, V3 out[2]) {
    auto bone = [&](const char* n, V3& v) { return BonePos(ped, Joaat(n), v); };
    auto pair = [&](const char* l, const char* r) {
        V3 a, b;
        bool ha = bone(l, a), hb = bone(r, b);
        if (ha && hb) {
            bool aFirst = Dist(a, cam) <= Dist(b, cam);
            out[0] = aFirst ? a : b;
            out[1] = aFirst ? b : a;
            return 2;
        }
        if (ha || hb)
            out[0] = ha ? a : b;
        return ha || hb ? 1 : 0;
    };
    switch (which) {
    case 1: {
        V3 sp, nk, lu, ru;
        if (!bone("skel_spine3", sp) || !bone("skel_neck1", nk) || !bone("skel_l_upperarm", lu) ||
            !bone("skel_r_upperarm", ru))
            return 0;
        out[0] = HeartFrom(sp, nk, lu, ru);
        return 1;
    }
    case 7: return pair("skel_l_foot", "skel_r_foot");
    case 2: return pair("skel_l_calf", "skel_r_calf");
    case 3: return pair("skel_l_forearm", "skel_r_forearm");
    case 4: return pair("skel_l_hand", "skel_r_hand");
    case 5: return bone("skel_spine3", out[0]) ? 1 : 0;
    case 6: return bone("skel_pelvis", out[0]) ? 1 : 0;
    default: return bone("skel_head", out[0]) ? 1 : 0;
    }
}

struct Tracked {
    Handle h;
    bool hostile = false, downed = false, threat = false, alerted = false, suspicious = false;
    int animal = -1;  // not asked yet, 0 a person, 1 a harmless animal, 2 a dangerous one
    uint32_t group = 0;
    int healthState = -1, motion = -1, incap = -1;  // last logged
    double lastHostile = -100;
    // per frame
    bool onScreen = false;
    float hx = 0, hy = 0, fx = 0, fy = 0, dist = 0;
};
std::vector<Tracked> g_tracked;  // script thread
double g_nextScan = 0;
size_t g_scanCursor = 0;

// Skeleton points (screen 0..1): the bones in kEspBones, then the heart and the two shoe points.
constexpr int kEspBoneCount = 22, kHeart = 22, kLShoe = 23, kRShoe = 24, kEspPoints = 25;
const char* const kEspBones[kEspBoneCount] = {
    "skel_head",       "skel_neck1",      "skel_spine3",     "skel_spine2",    "skel_spine1",    "skel_pelvis",
    "skel_l_clavicle", "skel_l_upperarm", "skel_l_forearm",  "skel_l_hand",    "skel_r_clavicle", "skel_r_upperarm",
    "skel_r_forearm",  "skel_r_hand",     "skel_l_thigh",    "skel_l_calf",    "skel_l_foot",    "skel_r_thigh",
    "skel_r_calf",     "skel_r_foot",     "skel_l_toe0",     "skel_r_toe0"};
constexpr int kEspLinks[][2] = {{0, 1},  {1, 2},   {2, 3},   {3, 4},   {4, 5},   {2, 6},   {6, 7},   {7, 8},
                                {8, 9},  {2, 10},  {10, 11}, {11, 12}, {12, 13}, {5, 14},  {14, 15}, {15, 16},
                                {16, 20}, {5, 17}, {17, 18}, {18, 19}, {19, 21}};
// Focus's spots: red = deadly (heart), yellow = downing (elbows, hands, knees, feet)
constexpr int kDeadlySpots[] = {kHeart};
constexpr int kDowningSpots[] = {8, 12, 9, 13, 15, 18, kLShoe, kRShoe};

struct EspBox {
    float hx, hy, fx, fy, dist;
    bool hostile, threat, downed, alerted, suspicious, animal;
    bool skel = false;
    uint32_t ok = 0;  // which points are on screen
    float ppm = 0;    // screen heights per metre at the ped (from its own bones)
    float px[kEspPoints], py[kEspPoints];
    V3 top, feet, w[kEspPoints];  // world: placed again with the shown frame's camera
    uint32_t have = 0;            // which points are known
    Handle who{};
};
V3 g_espCam{};  // guarded: where the camera was (only to find the camera frames' origin)
std::mutex g_espMutex;
std::vector<EspBox> g_espBoxes;  // guarded
double g_espStamp = 0;
// The same for the last frames, by camera frame: the picture on screen is a few frames old, and people move.
struct EspFrame {
    uint64_t seq = 0;
    V3 cam{};
    std::vector<EspBox> boxes;
};
std::shared_ptr<const EspFrame> g_espFrames[8];  // guarded
size_t g_espFrameAt = 0;

void NearbyOf(Handle who, std::vector<Handle>& out, size_t max) {
    alignas(16) uint64_t buf[8] = {};
    if (!Call(N_NEARBY_PEDS, Args().h(who).p(buf).i(-1)))
        return;
    uint64_t arr = buf[0], count = 0;
    if (!Rd(arr + 0x10, count) || count > 512)
        return;
    for (uint64_t i = 0; i < count && out.size() < max; ++i) {
        uint64_t e[2] = {};
        if (!probe::Read(uintptr_t(arr + 0x28 + i * 16), e, sizeof e))
            break;
        Handle h{e[0], e[1]};
        if (h && std::find(out.begin(), out.end(), h) == out.end())
            out.push_back(h);
    }
}

// Relationship groups (layout from VISE docs/re-deep/ped-spawning-population, checked live 21:50: 64 groups, every
// entry's +0x10 equals its hash): sorted array at [title+0x92DAFF0] of {u32 hash, pad, group*}, count u16 at
// title+0x92DAFF8; group +0x14 u8 relations[300] indexed by the other group's +0x146 index. 4 = dislike, 5 = hate
// (22 groups toward PLAYER at 21:50; CIV 0).
struct RelCache {
    double at = -100;
    uint32_t player = 0;
    std::vector<std::pair<uint32_t, uint8_t>> stance;  // group -> its stance toward the player's group
} g_rel;

void RelRefresh(uint32_t playerGroup, double now) {
    g_rel.at = now;
    g_rel.player = playerGroup;
    g_rel.stance.clear();
    probe::Module t;
    uint64_t arr = 0;
    uint16_t count = 0;
    if (!probe::Title(t) || !Rd(t.base + 0x92DAFF0, arr) || !arr || !Rd(t.base + 0x92DAFF8, count) || count > 400)
        return;
    std::vector<uint64_t> raw(count * 2ull);
    if (!count || !probe::Read(uintptr_t(arr), raw.data(), raw.size() * 8))
        return;
    uint16_t pidx = 0xFFFF;
    for (uint16_t i = 0; i < count; i++)
        if (uint32_t(raw[i * 2]) == playerGroup) {
            uint32_t name = 0;
            if (Rd(raw[i * 2 + 1] + 0x10, name) && name == playerGroup)
                Rd(raw[i * 2 + 1] + 0x146, pidx);
        }
    if (pidx >= 300)
        return;
    for (uint16_t i = 0; i < count; i++) {
        uint32_t h = uint32_t(raw[i * 2]), name = 0;
        uint8_t st = 0;
        if (raw[i * 2 + 1] && Rd(raw[i * 2 + 1] + 0x10, name) && name == h && Rd(raw[i * 2 + 1] + 0x14 + pidx, st))
            g_rel.stance.emplace_back(h, st);
    }
}

int StanceToPlayer(uint32_t group) {
    for (auto& [h, st] : g_rel.stance)
        if (h == group)
            return st;
    return -1;
}

bool PedAlive(Handle h) {
    return (CallInt(N_DOES_ENTITY_EXIST, Args().h(h)) & 0xFF) && (CallInt(N_IS_ENTITY_A_PED, Args().h(h)) & 0xFF) &&
           !(CallInt(N_DEAD_OR_DYING, Args().h(h).b(true)) & 0xFF);
}

constexpr int kStyleChams = 4;
constexpr int kByHealth = 1;
std::atomic<int> g_chamBy{0};  // 0 who they are, 1 health, 2 in sight or behind cover

// code: who or how healthy, read back by chams.hlsl as the share of channel 3 in channels 1 + 3: 0 other, 0.08 threat,
// 0.16 fighting the player, 0.24 downed, 0.32..1 health from none to full; below 0 = not marked. The larger of the two is
// always full, so the mask's value itself says what is in sight: parts behind something hold 1 - weight of it (measured
// 2026-12-15, tools/re/weighttest.py), and nothing at weight 0.
constexpr float kCodeOther = 0, kCodeThreat = 0.08f, kCodeHostile = 0.16f, kCodeDowned = 0.24f, kCodeHealth = 0.32f;
std::atomic<float> g_glowWeight{0.5f};
uint64_t GlowMark(Handle h, float code) {
    alignas(16) Handle ref = h;
    uint64_t ent = Exists(h) ? g_pedEntityFn(&ref) : 0;
    if (!ent)
        return 0;
    g_maskThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    // Channels 0 and 2 are what the game gives everybody; 1 and 3 are 0 there: ours.
    alignas(16) const float ch[6] = {0xBF / 255.0f, code < 0 ? 0.0f : (1 - code) / std::max(code, 1 - code), 0x59 / 255.0f, code < 0 ? 0.0f : code / std::max(code, 1 - code), 0, 0};
    g_maskSetFn(ent, ch, code >= 0 ? g_glowWeight.load(std::memory_order_relaxed) : 0.0f, true, false, true, nullptr);  // not whoever they hang on
    g_maskThread.store(0, std::memory_order_relaxed);
    return ent;
}

void GlowClear() {
    g_maskOwnedCount.store(0, std::memory_order_release);
    for (const Handle& h : g_highlighted)
        GlowMark(h, -1);
    g_highlighted.clear();
    MaskPass(false);
    gpu::WantMask(false);
}

// The game's entity mask (what Focus glows with) for the peds the ESP shows (threats only with Threats Only): the mask
// pass and the through-wall weight. gpu.cpp copies it, the overlay colours it; Focus's own effect is not used (it tints
// the whole picture and its glow is faint and trails, owner 2026-12-15).
void GlowUpdate() {
    const bool people = g_esp.load(), animals = g_espAnimals.load();
    if ((!people && !animals) || g_espStyle.load() != kStyleChams || !g_maskSetFn || !g_maskPassFn || !g_pedEntityFn) {
        if (g_maskPass || !g_highlighted.empty())
            GlowClear();
        return;
    }
    MaskPass(true);
    bool threatsOnly = g_espHostileOnly.load();
    std::vector<Handle> want;
    std::vector<uint64_t> owned;
    for (const Tracked& p : g_tracked)
        if (p.animal > 0 ? animals : people && (!threatsOnly || p.hostile || p.threat)) {
            float code = p.downed ? kCodeDowned : p.hostile ? kCodeHostile : p.threat || p.animal > 0 ? kCodeThreat : kCodeOther;
            if (!p.downed && g_chamBy.load(std::memory_order_relaxed) == kByHealth) {
                int most = CallInt(N_GET_ENTITY_MAX_HEALTH, Args().h(p.h).b(false));
                float left = most > 0 ? float(CallInt(N_GET_ENTITY_HEALTH, Args().h(p.h))) / float(most) : 1.0f;
                code = kCodeHealth + (1 - kCodeHealth) * std::clamp(left, 0.0f, 1.0f);
            }
            want.push_back(p.h), owned.push_back(GlowMark(p.h, code));
        }
    owned.erase(std::remove(owned.begin(), owned.end(), 0ull), owned.end());
    if (owned.size() > 96)
        owned.resize(96);
    for (size_t i = 0; i < owned.size(); ++i)
        g_maskOwned[i].store(owned[i], std::memory_order_relaxed);
    g_maskOwnedCount.store(uint32_t(owned.size()), std::memory_order_release);
    for (const Handle& h : g_highlighted)
        if (std::find(want.begin(), want.end(), h) == want.end())
            GlowMark(h, -1);
    gpu::WantMask(true);
    g_highlighted = std::move(want);
}

// Jason or Lucia, whoever is being played: no ESP, no chams, no silent aim.
bool IsProtagonist(Handle ped) {
    if (!N_PERSCHAR_OF_PED.n || !N_PERSCHAR_HASH.n)
        return false;
    Handle pc = CallHandle(N_PERSCHAR_OF_PED, Args().h(ped));
    uint32_t id = pc ? uint32_t(CallInt(N_PERSCHAR_HASH, Args().h(pc))) : 0;
    return id == 0x072B3FF4u || id == 0xD058819Fu;
}

// 4 times a second: who is around (the player's nearby list, spread through a few of the found peds' own lists),
// who is fighting the player (held 4 s: IS_PED_IN_COMBAT flickers, Kerosene's observation) and who is down.
void EspScan(Handle me, const V3& at, double now) {
    float range = float(g_espRange.load(std::memory_order_relaxed));
    std::vector<Handle> found;
    NearbyOf(me, found, 96);
    for (int k = 0; k < 3 && !g_tracked.empty(); ++k)
        NearbyOf(g_tracked[g_scanCursor++ % g_tracked.size()].h, found, 96);
    for (const Tracked& t : g_tracked)
        if (std::find(found.begin(), found.end(), t.h) == found.end())
            found.push_back(t.h);
    uint32_t myGroup = uint32_t(CallInt(N_REL_GROUP, Args().h(me)));
    if (myGroup && (myGroup != g_rel.player || now - g_rel.at > 2.0))
        RelRefresh(myGroup, now);
    std::vector<Tracked> next;
    static std::vector<Tracked> harmless, harmlessWas;  // asked already: not again every scan
    harmlessWas.swap(harmless);
    harmless.clear();
    for (const Handle& h : found) {
        if (h == me || !PedAlive(h) || (CallInt(N_IS_PED_PLAYER, Args().h(h)) & 0xFF) || IsProtagonist(h))
            continue;
        V3 p;
        if (!CallV3(N_GET_ENTITY_COORDS, Args().h(h).b(true), p) || Dist(p, at) > range)
            continue;
        Tracked t;
        for (const Tracked& o : g_tracked)
            if (o.h == h)
                t = o;
        if (t.animal < 0)
            for (const Tracked& o : harmlessWas)
                if (o.h == h)
                    t = o;
        t.h = h;
        // GET_RELATIONSHIP_BETWEEN_PEDS read 0 for every ped in a fight (20:54): combat is the only signal
        if (CallInt(N_IN_COMBAT, Args().h(h).h(me)) & 0xFF)
            t.lastHostile = now;
        t.hostile = now - t.lastHostile < 4.0;
        // Animals: only dangerous ones, or any that attacks you (owner); birds, cats and so on are left out, for
        // Silent Aim too.
        if (t.animal < 0) {
            t.animal = 0;
            if (CallInt(N_IS_ANIMAL, Args().h(h)) & 0xFF) {
                bool pred = CallInt(N_IS_PREDATOR, Args().h(h)) & 0xFF, dang = CallInt(N_IS_DANGEROUS, Args().h(h)) & 0xFF;
                t.animal = pred || dang ? 2 : 1;
                static std::vector<uint32_t> seen;
                uint32_t g = uint32_t(CallInt(N_REL_GROUP, Args().h(h)));
                uint32_t k = g * 4 + pred * 2 + dang;
                if (seen.size() < 64 && std::find(seen.begin(), seen.end(), k) == seen.end()) {
                    seen.push_back(k);
                    LOG_I("features: animal, group 0x%08X, %.0f m: predator %d, dangerous %d", g, double(Dist(p, at)),
                          int(pred), int(dang));
                }
            }
        }
        if (t.animal == 1 && !t.hostile) {
            t.dist = Dist(p, at);
            harmless.push_back(t);
            continue;
        }
        // Threat: fighting you, carrying a gun or explosives, alerted, or suspicious of you (owner: stealth at drug
        // spots should show the guards, not passers-by).
        t.group = uint32_t(CallInt(N_REL_GROUP, Args().h(h)));
        int stance = StanceToPlayer(t.group);  // 4 dislike, 5 hate: gangs, dealers
        bool armed = CallInt(N_IS_ARMED, Args().h(h).i(6)) & 0xFF;  // 2 explosives | 4 guns
        // in combat with anyone (an empty target: title+0x208DB90 -> title+0x50A0E20 with no target)
        bool fighting = CallInt(N_IN_COMBAT, Args().h(h).h({})) & 0xFF;
        t.alerted = CallInt(N_ALERTED, Args().h(h)) & 0xFF;
        float susp = CallFloat(N_SUSPICION, Args().h(h));
        t.suspicious = std::isfinite(susp) && susp > 0.01f;
        t.threat = t.hostile || fighting || stance >= 4 || armed || t.alerted || t.suspicious;
        {
            static std::vector<uint32_t> seen;  // which relationship groups are around, once each
            if (seen.size() < 64 && std::find(seen.begin(), seen.end(), t.group) == seen.end()) {
                seen.push_back(t.group);
                LOG_I("features: relationship group 0x%08X, stance to you %d (ped %.0f m: armed %d, alerted %d, "
                      "suspicion %.2f, fighting %d)", t.group, stance, double(Dist(p, at)), int(armed), int(t.alerted),
                      double(susp), int(t.hostile));
            }
        }
        int incap = CallInt(N_INCAPACITATED, Args().h(h).b(false).b(false)) & 0xFF;
        int motion = CallInt(N_DOWNED_MOTION, Args().h(h)) & 0xFF;
        int hs = CallInt(N_HEALTH_STATE, Args().h(h)) & 0xFF;
        // Downed = won't get up again: _GET_PED_HEALTH_STATE (byte per entity, title+0x7C331D8) 3 or 4. Measured
        // 2026-12-14 (head height above the feet as ground truth, ~65 peds): every ped that stayed down 12 s+
        // reached 3/4 (health 1-36); every ped that got up again only had 0/1, one of them WITH downed motion and
        // the incapacitated task (stumble), so those two signals are not used.
        t.downed = hs == 3 || hs == 4;
        if (t.dist < 40 && (hs != t.healthState || motion != t.motion || incap != t.incap)) {
            static int budget = 0;
            static double budgetAt = 0;
            if (now - budgetAt > 60)
                budgetAt = now, budget = 0;
            if (budget++ < 30 && t.healthState >= 0)  // which signal moves when a ped goes down (owner's report)
                LOG_I("features: ped %.0f m%s: health state %d -> %d, downed motion %d -> %d, incapacitated %d -> %d",
                      double(t.dist), t.hostile ? " (hostile)" : "", t.healthState, hs, t.motion, motion, t.incap, incap);
            t.healthState = hs, t.motion = motion, t.incap = incap;
        }
        t.dist = Dist(p, at);
        next.push_back(t);
    }
    std::sort(next.begin(), next.end(), [](const Tracked& a, const Tracked& b) { return a.dist < b.dist; });
    if (next.size() > 40)
        next.resize(40);
    g_tracked = std::move(next);
    GlowUpdate();
}

void EspStep(Handle me) {
    bool esp = g_esp.load(std::memory_order_relaxed) || g_espAnimals.load(std::memory_order_relaxed), aim = g_silentAim.load(std::memory_order_relaxed);
    if (!esp && !aim) {
        if (g_maskPass || !g_highlighted.empty())
            GlowClear();
        if (!g_tracked.empty()) {
            g_tracked.clear();
            std::lock_guard<std::mutex> lock(g_espMutex);
            g_espBoxes.clear();
        }
        return;
    }
    double now = core::Host()->Now();
    V3 at;
    if (!CallV3(N_GET_ENTITY_COORDS, Args().h(me).b(true), at))
        return;
    if (now >= g_nextScan) {
        g_nextScan = now + 0.25;
        EspScan(me, at, now);
    }
    uint32_t head = Joaat("skel_head");
    static uint32_t boneHash[kEspBoneCount] = {};
    if (!boneHash[0])
        for (int i = 0; i < kEspBoneCount; i++)
            boneHash[i] = Joaat(kEspBones[i]);
    int st = g_espStyle.load();
    bool wantSkel = esp && (st == 0 || st == 2 || g_espWeak.load());
    int skelCount = 0;
    std::vector<EspBox> boxes;
    for (Tracked& t : g_tracked) {
        t.onScreen = false;
        V3 c, hd;
        if (!(CallInt(N_DOES_ENTITY_EXIST, Args().h(t.h)) & 0xFF) || !CallV3(N_GET_ENTITY_COORDS, Args().h(t.h).b(true), c))
            continue;
        if (!BonePos(t.h, head, hd))
            hd = V3{c.x, c.y, c.z + 0.65f};
        V3 top{hd.x, hd.y, hd.z + 0.18f}, feet{c.x, c.y, std::min(c.z - 0.95f, hd.z - 0.4f)};
        t.dist = Dist(c, at);
        float tx, ty;
        if (!ToScreen(hd, t.hx, t.hy) || !ToScreen(top, tx, ty) || !ToScreen(feet, t.fx, t.fy))
            continue;
        t.onScreen = true;
        EspBox b{tx, ty, t.fx, t.fy, t.dist, t.hostile, t.threat, t.downed, t.alerted, t.suspicious, t.animal > 0};
        b.top = top, b.feet = feet, b.who = t.h;
        // Skeleton and weak spots for the nearest 16 on screen within 120 m (22 bone calls each)
        if (wantSkel && !b.animal && skelCount < 16 && t.dist < 120 && PedHasSkeleton(t.h)) {
            skelCount++;
            V3 w[kEspPoints];
            uint32_t have = 0;
            for (int i = 0; i < kEspBoneCount; i++)
                if (CallV3(N_BONE_COORDS, Args().h(t.h).i(int32_t(boneHash[i])).v3(0, 0, 0), w[i]) &&
                    (w[i].x || w[i].y || w[i].z))
                    have |= 1u << i;
            auto has = [&](int i) { return (have >> i) & 1; };
            if (has(2) && has(1) && has(7) && has(11))
                w[kHeart] = HeartFrom(w[2], w[1], w[7], w[11]), have |= 1u << kHeart;
            auto mid = [&](int a, int c, int o) {
                if (has(a) && has(c))
                    w[o] = V3{(w[a].x + w[c].x) * 0.5f, (w[a].y + w[c].y) * 0.5f, (w[a].z + w[c].z) * 0.5f},
                    have |= 1u << o;
                else if (has(a))
                    w[o] = w[a], have |= 1u << o;
            };
            mid(16, 20, kLShoe);
            mid(19, 21, kRShoe);
            for (int i = 0; i < kEspPoints; i++)
                if (has(i) && ToScreen(w[i], b.px[i], b.py[i]))
                    b.ok |= 1u << i;
            std::copy(std::begin(w), std::end(w), std::begin(b.w));
            b.have = have;
            b.skel = b.ok != 0;
            // a bone seen side-on shows its full length: the largest screen / world ratio is the scale
            const float aspect = g_aspect.load(std::memory_order_relaxed);
            for (auto& l : kEspLinks)
                if (((b.ok >> l[0]) & 1) && ((b.ok >> l[1]) & 1))
                    if (float m = Dist(w[l[0]], w[l[1]]); m > 0.08f)
                        b.ppm = std::max(b.ppm, std::hypot((b.px[l[0]] - b.px[l[1]]) * aspect, b.py[l[0]] - b.py[l[1]]) / m);
        }
        boxes.push_back(b);
    }
    V3 cam{};
    CallV3(N_CAM_COORD, Args(), cam);
    std::lock_guard<std::mutex> lock(g_espMutex);
    g_espCam = cam;
    g_espFrames[g_espFrameAt++ % 8] = std::make_shared<const EspFrame>(EspFrame{gpu::g_frameSeq.load(), cam, boxes});
    g_espBoxes = std::move(boxes);
    g_espStamp = now;
}

// Real-bullet silent aim. title+0xE0A0A0 (weapon, fire params, 0, 0) fires a weapon; 18 callers, one is
// SHOOT_SINGLE_BULLET_BETWEEN_COORDS (title+0x3EB3A90), which builds the params: +0x00 start, +0x10 end (vec4),
// +0x50 the shooter's entity (title+0x526E340 of the owner). A pre-call hook (unique 61-byte signature, shipped =
// live bytes, 12-byte relocatable prologue) moves the end of the player's own shots onto the target, so only the
// gun's own bullet does damage. The handler runs on whatever thread fires: plain memory only, no natives.
constexpr char kFireSig[] =
    "41 56 56 57 53 48 81 EC 38 02 00 00 4C 8D 74 24 20 4C 89 C7 49 89 D0 44 89 CE 48 89 CB 4C 89 F2 E8 ?? ?? ?? ?? "
    "48 89 D9 4C 89 F2 49 89 F8 41 89 F1 E8 ?? ?? ?? ?? 49 8B 8E B8 00 00 00";
constexpr uint32_t kFirePrologue = 12;  // push r14/rsi/rdi/rbx; sub rsp,0x238
int32_t g_fireSlot = -1;
std::string g_fireWhy = "not installed";
std::atomic<uint64_t> g_playerEnt{0};    // the player's entity (script thread, each frame)
std::atomic<bool> g_aimLive{false};      // a target is chosen right now
std::atomic<float> g_aimX{0}, g_aimY{0}, g_aimZ{0};
std::atomic<bool> g_aimBlocked{false};  // something between the camera and the target: the start moves too
std::atomic<float> g_aimSX{0}, g_aimSY{0}, g_aimSZ{0};
std::atomic<int> g_fireSeen{0}, g_fireMoved{0}, g_fireLogged{0};
std::atomic<bool> g_realBullet{true};
std::atomic<bool> g_noSpread{false}, g_noRecoil{false};

// Which callers pass the player as +0x50 (diagnostics): the return address sits right after the saved registers
// (the loader's stub pushes rcx..rax onto the caller's frame, so regs + 0x38 = the call's return address).
struct FireCaller { std::atomic<uint64_t> ret{0}; std::atomic<int> count{0}; };
FireCaller g_fireCallers[16];

std::atomic<uint32_t> g_ownShotThread{0};  // set while the script thread fires our own extra bullet
void OnFire(void*, const SkyPreCallRegs* r) {
    if (g_ownShotThread.load(std::memory_order_relaxed) == GetCurrentThreadId())
        return;  // our own SHOOT_SINGLE_BULLET: its coordinates are already right
    uint64_t params = r->rdx, owner = 0, me = g_playerEnt.load(std::memory_order_relaxed);
    if (!me || !params || !Rd(params + 0x50, owner) || owner != me)
        return;
    g_fireSeen.fetch_add(1, std::memory_order_relaxed);
    uint64_t ret = 0;
    Rd(reinterpret_cast<uintptr_t>(r) + 0x38, ret);
    for (FireCaller& c : g_fireCallers) {
        uint64_t cur = c.ret.load();
        if (cur == ret) {
            c.count.fetch_add(1);
            break;
        }
        if (cur == 0 && c.ret.compare_exchange_strong(cur, ret)) {
            c.count.fetch_add(1);
            uint8_t dump[0x80] = {};
            probe::Read(uintptr_t(params), dump, sizeof dump);
            LOG_I("features: fire caller %s (weapon %p): params %s", probe::Describe(uintptr_t(ret)).c_str(),
                  reinterpret_cast<void*>(r->rcx), probe::HexBytes(dump, sizeof dump).c_str());
            break;
        }
    }
    // title+0xE0A370 (the fire setup) takes the start from [params+0x70] if set (else the matrix at +0x68, else the
    // weapon) and the end point from [params+0x78] if set (else from the weapon). The player's shots leave +0x00 /
    // +0x10 zero (seen 20:36); the end pointer is replaced by one to this thread's copy of the target point.
    uint64_t p68 = 0, p70 = 0, p78 = 0;
    Rd(params + 0x68, p68), Rd(params + 0x70, p70), Rd(params + 0x78, p78);
    bool live = g_aimLive.load(std::memory_order_relaxed) && g_silentAim.load(std::memory_order_relaxed) &&
                g_realBullet.load(std::memory_order_relaxed);
    bool moved = false;
    // SHOOT_SINGLE_BULLET's "perfect accuracy" argument is bit 0x2 of the flags dword at +0xD8 (title+0x3EB3E50);
    // the fire setup copies +0xC0..+0x10C as is. Set for the player's shots: no spread.
    uint32_t flags = 0, flagsBefore = 0;
    bool haveFlags = Rd(params + 0xD8, flags);
    flagsBefore = flags;
    if (haveFlags && (g_noSpread.load(std::memory_order_relaxed) || live) && !(flags & 2))
        Wr(params + 0xD8, flags | 2u);
    if (live) {
        // no thread_local (its exit hooks would point into an unloaded core): a slot per thread id, in the core
        alignas(16) static float ends[64][4];
        float* end = ends[(GetCurrentThreadId() >> 2) % 64];
        float w = 0;
        if (p78)
            Rd(p78 + 12, w);
        end[0] = g_aimX.load(), end[1] = g_aimY.load(), end[2] = g_aimZ.load(), end[3] = w;
        if (std::isfinite(end[0] + end[1] + end[2])) {
            uint64_t ptr = reinterpret_cast<uint64_t>(&end[0]);
            moved = Wr(params + 0x78, ptr);
            if (moved)
                g_fireMoved.fetch_add(1, std::memory_order_relaxed);
            // Through Walls with cover in the way: the bullet starts right in front of the target instead
            if (moved && p70 && g_aimBlocked.load(std::memory_order_relaxed) && g_saWalls.load(std::memory_order_relaxed)) {
                alignas(16) static float starts[64][4];
                float* st = starts[(GetCurrentThreadId() >> 2) % 64];
                float sw = 0;
                Rd(p70 + 12, sw);
                st[0] = g_aimSX.load(), st[1] = g_aimSY.load(), st[2] = g_aimSZ.load(), st[3] = sw;
                if (std::isfinite(st[0] + st[1] + st[2]))
                    Wr(params + 0x70, reinterpret_cast<uint64_t>(st));
            }
        }
    }
    if (g_fireLogged.fetch_add(1, std::memory_order_relaxed) < 6) {  // the first calls of a session, for checking
        float m[4] = {}, st[4] = {}, en[4] = {};
        if (p68)
            probe::Read(uintptr_t(p68 + 0x30), m, sizeof m);
        if (p70)
            probe::Read(uintptr_t(p70), st, sizeof st);
        if (p78)
            probe::Read(uintptr_t(p78), en, sizeof en);
        LOG_I("features: player shot: +68 %p (pos %.1f %.1f %.1f) +70 %p (%.1f %.1f %.1f) +78 %p (%.1f %.1f %.1f) "
              "flags 0x%X%s",
              reinterpret_cast<void*>(p68), double(m[0]), double(m[1]), double(m[2]), reinterpret_cast<void*>(p70),
              double(st[0]), double(st[1]), double(st[2]), reinterpret_cast<void*>(p78), double(en[0]),
              double(en[1]), double(en[2]), flagsBefore,
              moved ? " -> end now the target" : live ? " (target, NOT moved)" : "");
    }
}

void InstallFireHook() {
    const SkyHostApi* h = core::Host();
    if (!SKY_HOST_HAS(h, HookPreCall) || !SKY_HOST_HAS(h, HookSetHandler)) {
        g_fireWhy = "the loader has no hook support";
        return;
    }
    std::string sig = kFireSig;
    json scan = probe::Scan("title", sig, true, 4);
    bool rehook = false;
    if (scan.value("count", 0) == 0) {  // after a core reload the entry is our jmp
        scan = probe::Scan("title", "?? ?? ?? ?? ?? " + sig.substr(15), true, 4);
        rehook = true;
    }
    if (scan.value("count", 0) != 1) {
        g_fireWhy = "fire function signature matched " + std::to_string(scan.value("count", 0)) + " times";
        LOG_W("features: real-bullet aim unavailable: %s", g_fireWhy.c_str());
        return;
    }
    uintptr_t target = std::stoull(scan["matches"][0]["abs"].get<std::string>(), nullptr, 16);
    std::vector<int> pat = probe::ParsePattern(sig);
    std::vector<uint8_t> shipped(pat.size()), live(pat.size());
    if (!probe::PristineRead(target, shipped.data(), shipped.size()) || !probe::Read(target, live.data(), live.size())) {
        g_fireWhy = "can't read the fire function";
        LOG_W("features: real-bullet aim unavailable: %s", g_fireWhy.c_str());
        return;
    }
    for (size_t i = 0; i < pat.size(); i++)
        if (pat[i] >= 0 && shipped[i] != uint8_t(pat[i])) {
            g_fireWhy = "shipped bytes differ from the signature";
            LOG_W("features: real-bullet aim unavailable: %s", g_fireWhy.c_str());
            return;
        }
    if ((!rehook && memcmp(live.data(), shipped.data(), live.size()) != 0) || (rehook && live[0] != 0xE9)) {
        g_fireWhy = "the fire function's entry is patched by someone else";
        LOG_W("features: real-bullet aim unavailable: %s", g_fireWhy.c_str());
        return;
    }
    if (!rehook) {
        json xr = probe::XrefsTo(target + 1, kFirePrologue - 1, 4);
        if (xr.value("count", 0) != 0) {
            g_fireWhy = "code branches into the fire function's prologue";
            LOG_W("features: real-bullet aim unavailable: %s", g_fireWhy.c_str());
            return;
        }
    }
    char err[512] = {};
    int32_t slot = h->HookPreCall(target, shipped.data(), kFirePrologue, "weapon fire", err, sizeof err);
    if (slot < 0 || !h->HookSetHandler(slot, OnFire, nullptr)) {
        g_fireWhy = std::string("hook refused: ") + err;
        LOG_W("features: real-bullet aim unavailable: %s", g_fireWhy.c_str());
        return;
    }
    g_fireSlot = slot;
    g_fireWhy.clear();
    LOG_I("features: weapon fire hooked at %s (slot %d%s)", probe::Describe(target).c_str(), slot,
          rehook ? ", re-attached" : "");
}

// Silent aim: picks the target nearest the crosshair every frame. With the fire hook the player's own bullet is sent
// there (OnFire); without it, one more bullet is fired by the game for the player from just before the target.
double g_nextSilent = 0;

// No recoil: while the player fires (and 0.4 s after), the gameplay camera's shakes get amplitude 0.
double g_lastShotAt = -10;
void RecoilStep(Handle me) {
    if (!g_noRecoil.load(std::memory_order_relaxed))
        return;
    double now = core::Host()->Now();
    if (CallInt(N_IS_PED_SHOOTING, Args().h(me)) & 0xFF)
        g_lastShotAt = now;
    if (now - g_lastShotAt > 0.4)
        return;
    probe::Module t;
    uint64_t cam = 0;
    if (probe::Title(t) && Rd(t.base + 0x99FECE8, cam) && cam)
        Call(N_CAM_SHAKE_AMPLITUDE, Args().f(0.0f));
}

void SilentAimStep(Handle me) {
    if (g_skelCheck) {
        alignas(16) Handle ref = me;
        g_playerEnt.store(g_pedEntityFn(&ref), std::memory_order_relaxed);
    }
    if (!g_silentAim.load(std::memory_order_relaxed)) {
        g_aimLive.store(false, std::memory_order_relaxed);
        return;
    }
    double now = core::Host()->Now();
    float aspect = g_aspect.load(std::memory_order_relaxed), fov = g_saFov.load(std::memory_order_relaxed);
    bool hostileOnly = g_saHostileOnly.load(), skipDowned = g_saIgnoreDowned.load();
    // Candidates inside the circle: someone fighting you before threats before anyone else; among equals, nearest
    // the crosshair, distance counted too (20:54: it picked peds 80-110 m away over close enemies). The last target
    // gets a bonus so a burst stays on one ped instead of flicking between two.
    static Handle lastTarget{};
    struct Cand {
        const Tracked* t;
        float score;
    };
    Cand cands[48];
    int nc = 0;
    for (const Tracked& t : g_tracked) {
        if (nc == 48 || !t.onScreen || (hostileOnly && !t.hostile && !t.threat) || (skipDowned && t.downed))
            continue;
        float d = std::hypot((t.hx - 0.5f) * aspect, t.hy - 0.5f);
        if (d > fov)
            continue;
        float score = d + t.dist * 0.002f + (t.hostile ? 0.0f : t.threat ? 5.0f : 10.0f) -
                      (t.h == lastTarget ? 0.06f : 0.0f);
        cands[nc++] = {&t, score};
    }
    std::sort(cands, cands + nc, [](const Cand& a, const Cand& b) { return a.score < b.score; });
    const Tracked* best = nullptr;
    V3 bone, cam;
    int b = 0, order[8], n = 0;
    for (int k : kAimOrder)
        if (g_saBones[k].load(std::memory_order_relaxed))
            order[n++] = k;
    if (n == 0)
        order[n++] = 0;  // nothing ticked: the head
    uint64_t c[16] = {};
    bool have = nc > 0 && Call(N_CAM_COORD, Args(), c);
    bool blocked = false;
    if (have) {
        cam = V3{std::bit_cast<float>(uint32_t(c[0])), std::bit_cast<float>(uint32_t(c[0] >> 32)),
                 std::bit_cast<float>(uint32_t(c[1]))};
        // Nothing else between the camera and the point? (hitting the target itself counts as clear)
        auto clear = [&](const V3& pt, const Handle& target) {
            int id = CallInt(N_LOS_PROBE, Args().v3(cam.x, cam.y, cam.z).v3(pt.x, pt.y, pt.z).i(-1).h(me).i(7));
            alignas(16) uint64_t hit[2] = {}, end[2] = {}, normal[2] = {}, e[2] = {};
            uint32_t st = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(id).p(hit).p(end).p(normal).p(e).b(false)));
            return !(st == 2 && (hit[0] & 0xFF) && !(Handle{e[0], e[1]} == target));
        };
        // The best few candidates in turn: the first with a visible ticked bone wins (bones in menu order). If no
        // one can be seen: the best candidate's first bone through cover (Through Walls), else no target.
        double t0 = core::Host()->Now();
        int probes = 0;
        bool found = false;
        for (int ci = 0; ci < std::min(nc, 4) && !found && probes < 24; ci++) {
            const Tracked* t = cands[ci].t;
            for (int i = 0; i < n && !found && probes < 24; i++) {
                V3 pts[2];
                int m = AimPoints(t->h, order[i], cam, pts);
                for (int j = 0; j < m && !found && probes < 24; j++) {
                    probes++;
                    if (clear(pts[j], t->h))
                        bone = pts[j], b = order[i], best = t, found = true;
                }
            }
        }
        static double nextCost = 0;
        double ms = (core::Host()->Now() - t0) * 1000.0;
        if (core::Host()->Now() >= nextCost && probes > 1) {
            nextCost = core::Host()->Now() + 30.0;
            LOG_I("features: silent aim: %d candidates, %d sight checks, %.2f ms, %s", nc, probes, ms,
                  found ? kAimTargetNames[b] : "none visible");
        }
        if (!found && g_saWalls.load()) {
            for (int i = 0; i < n && !found; i++) {
                V3 pts[2];
                if (AimPoints(cands[0].t->h, order[i], cam, pts))
                    bone = pts[0], b = order[i], best = cands[0].t, blocked = found = true;
            }
        }
        have = found;
    }
    lastTarget = have ? best->h : Handle{};
    V3 wallStart{};
    bool haveWallStart = false;
    static float lastCoverDist = -1;  // TEMP through-walls sample
    if (have && blocked) {
        // Where the cover ends on the target's side: a probe from the bone back toward the camera that ignores the
        // target; the bullet starts 8 cm past that hit, toward the bone (a fixed 0.8 m before the bone was still in
        // the cover for peds crouched against it: owner 2026-12-14 "through walls doesnt really work").
        int id = CallInt(N_LOS_PROBE, Args().v3(bone.x, bone.y, bone.z).v3(cam.x, cam.y, cam.z).i(-1).h(best->h).i(7));
        alignas(16) uint64_t hit[2] = {}, end[2] = {}, normal[2] = {}, e[2] = {};
        uint32_t st = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(id).p(hit).p(end).p(normal).p(e).b(false)));
        V3 hp{std::bit_cast<float>(uint32_t(end[0])), std::bit_cast<float>(uint32_t(end[0] >> 32)),
              std::bit_cast<float>(uint32_t(end[1]))};
        float l = Dist(bone, cam);
        if (st == 2 && (hit[0] & 0xFF) && std::isfinite(hp.x + hp.y + hp.z) && l > 0.1f && Dist(hp, bone) < l) {
            V3 dir{(bone.x - cam.x) / l, (bone.y - cam.y) / l, (bone.z - cam.z) / l};
            float back = std::max(Dist(hp, bone) - 0.08f, 0.05f);  // distance before the bone
            wallStart = V3{bone.x - dir.x * back, bone.y - dir.y * back, bone.z - dir.z * back};
            haveWallStart = true;
        }
        lastCoverDist = haveWallStart ? Dist(hp, bone) : -1;
        // The reverse probe goes through cars the target crouches behind (17:29: every remaining miss was a vehicle
        // 0.2-2.1 m before the bone). So walk the bullet's own path: anything but the target in the way moves the
        // start 8 cm past that hit, up to 3 times.
        if (l > 0.1f) {
            V3 dir{(bone.x - cam.x) / l, (bone.y - cam.y) / l, (bone.z - cam.z) / l};
            V3 from = haveWallStart ? wallStart : V3{bone.x - dir.x * 0.3f, bone.y - dir.y * 0.3f, bone.z - dir.z * 0.3f};
            for (int step = 0; step < 3; step++) {
                int pid = CallInt(N_LOS_PROBE, Args().v3(from.x, from.y, from.z).v3(bone.x, bone.y, bone.z).i(-1).h(me).i(7));
                alignas(16) uint64_t ph[2] = {}, pe[2] = {}, pn[2] = {}, pent[2] = {};
                uint32_t pst = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(pid).p(ph).p(pe).p(pn).p(pent).b(false)));
                if (!(pst == 2 && (ph[0] & 0xFF)) || Handle{pent[0], pent[1]} == best->h)
                    break;  // clear up to the target
                V3 at{std::bit_cast<float>(uint32_t(pe[0])), std::bit_cast<float>(uint32_t(pe[0] >> 32)),
                      std::bit_cast<float>(uint32_t(pe[1]))};
                float before = Dist(at, bone) - 0.08f;
                if (!std::isfinite(before) || before < 0.06f)
                    break;  // the cover touches the bone: leave it
                from = V3{bone.x - dir.x * before, bone.y - dir.y * before, bone.z - dir.z * before};
            }
            wallStart = from, haveWallStart = true;
        }
        static double nextWallLog = 0;
        if (now >= nextWallLog) {
            nextWallLog = now + 10.0;
            LOG_I("features: silent aim: cover probe %s, cover ends %.2f m before the %s",
                  haveWallStart ? "hit" : "missed", haveWallStart ? double(Dist(hp, bone)) : -1.0, kAimTargetNames[b]);
        }
    }
    if (have) {  // the end point: 1 m past the bone along the camera's line to it; the wall start 0.8 m before
        float l = Dist(bone, cam);
        float k = l > 0.1f ? 1.0f / l : 0.0f;
        g_aimX.store(bone.x + (bone.x - cam.x) * k), g_aimY.store(bone.y + (bone.y - cam.y) * k),
            g_aimZ.store(bone.z + (bone.z - cam.z) * k);
        if (haveWallStart)
            g_aimSX.store(wallStart.x), g_aimSY.store(wallStart.y), g_aimSZ.store(wallStart.z);
        else
            g_aimSX.store(bone.x - (bone.x - cam.x) * k * 0.8f), g_aimSY.store(bone.y - (bone.y - cam.y) * k * 0.8f),
                g_aimSZ.store(bone.z - (bone.z - cam.z) * k * 0.8f);
    }
    g_aimBlocked.store(have && blocked, std::memory_order_relaxed);
    g_aimLive.store(have, std::memory_order_relaxed);

    static Handle wallTarget{};
    static int wallHealth = 0, wallShots = 0, wallBone = 0, wallPath[4] = {};  // path: none, target, other ped/car, world
    static std::string wallOther;
    static float wallCover = -1, wallDist = 0;
    static double wallCheckAt = 0, nextWallCheck = 0;
    if (wallCheckAt > 0 && now >= wallCheckAt) {
        int hNow = Exists(wallTarget) ? int(CallInt(N_GET_ENTITY_HEALTH, Args().h(wallTarget))) : -1;
        LOG_I("features: silent aim: behind-cover target health %d -> %d (%.0f m, %s, cover ends %.2f m before it, "
              "%d extra bullets; their paths hit: target %d, other entity %d, world %d, nothing %d)", wallHealth, hNow,
              double(wallDist), kAimTargetNames[wallBone], double(wallCover), wallShots, wallPath[1], wallPath[2],
              wallPath[3], wallPath[0]);
        if (!wallOther.empty())
            LOG_I("features: silent aim: the other entities:%s", wallOther.c_str());
        wallCheckAt = 0;
    }
    if (now < g_nextSilent || !(CallInt(N_IS_PED_SHOOTING, Args().h(me)) & 0xFF))
        return;
    g_nextSilent = now + 0.05;
    static double nextCallers = 0;
    if (now >= nextCallers) {  // which fire callers move while the player shoots
        nextCallers = now + 3.0;
        std::string t;
        for (FireCaller& c : g_fireCallers)
            if (uint64_t ret = c.ret.load())
                t += " " + probe::Describe(uintptr_t(ret)) + "=" + std::to_string(c.count.load());
        LOG_I("features: fire callers with the player:%s", t.c_str());
    }
    if (!have) {
        static double nextWhy = 0;
        if (now >= nextWhy) {  // why nothing was hit, at most every 2 s while firing
            nextWhy = now + 2.0;
            int on = 0, hostile = 0, downed = 0;
            for (const Tracked& t : g_tracked)
                on += t.onScreen, hostile += t.onScreen && t.hostile, downed += t.onScreen && t.downed;
            LOG_I("features: silent aim: shot, no target: %zu peds near, %d on screen (%d hostile, %d downed), "
                  "hostile only %d, fov %.2f", g_tracked.size(), on, hostile, downed, int(hostileOnly), double(fov));
        }
        return;
    }
    // Did shots behind cover do anything? The target's health when shot and 0.6 s later, at most every 4 s.
    if (blocked && wallCheckAt == 0 && now >= nextWallCheck) {
        wallTarget = best->h;
        wallHealth = int(CallInt(N_GET_ENTITY_HEALTH, Args().h(wallTarget)));
        wallShots = 0, wallBone = b, wallCover = lastCoverDist, wallDist = best->dist;
        std::fill(std::begin(wallPath), std::end(wallPath), 0);
        wallOther.clear();
        wallCheckAt = now + 0.6, nextWallCheck = now + 4.0;
    }
    static double nextShotLog = 0;
    bool hookMode = g_fireSlot >= 0 && g_realBullet.load();
    if (now >= nextShotLog) {
        nextShotLog = now + 5.0;
        LOG_I("features: silent aim: shot at a %sped %.1f m away (%s%s), %s (player shots seen %d, moved %d)",
              best->hostile ? "hostile " : "", double(best->dist), kAimTargetNames[b], blocked ? ", behind cover" : "",
              hookMode ? "real bullet" : "extra bullet", g_fireSeen.load(), g_fireMoved.load());
    }
    if (hookMode && blocked && true) {
        // Behind cover the gun's own bullet did no damage even with its start moved (17:12: health 150 -> 150):
        // an extra bullet from just past the cover, at most every 0.15 s.
        static double nextExtra = 0;
        uint32_t weapon = CurrentWeapon(me);
        float len = Dist(bone, cam);
        if (now >= nextExtra && weapon && weapon != 0x5595784F && len > 0.5f) {
            nextExtra = now + 0.15;
            V3 dir{(bone.x - cam.x) / len, (bone.y - cam.y) / len, (bone.z - cam.z) / len};
            V3 from = haveWallStart ? wallStart : V3{bone.x - dir.x * 0.3f, bone.y - dir.y * 0.3f, bone.z - dir.z * 0.3f};
            V3 to{bone.x + dir.x * 0.4f, bone.y + dir.y * 0.4f, bone.z + dir.z * 0.4f};
            if (wallCheckAt > 0 && best->h == wallTarget) {
                wallShots++;
                int id = CallInt(N_LOS_PROBE, Args().v3(from.x, from.y, from.z).v3(to.x, to.y, to.z).i(-1).h(me).i(7));
                alignas(16) uint64_t hit[2] = {}, hp[2] = {}, nm[2] = {}, e[2] = {};
                uint32_t st = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(id).p(hit).p(hp).p(nm).p(e).b(false)));
                Handle he{e[0], e[1]};
                int kind = !(st == 2 && (hit[0] & 0xFF)) ? 0 : he == best->h ? 1 : he ? 2 : 3;
                wallPath[kind]++;
                if (kind == 2 && wallOther.size() < 300) {
                    V3 at{std::bit_cast<float>(uint32_t(hp[0])), std::bit_cast<float>(uint32_t(hp[0] >> 32)),
                          std::bit_cast<float>(uint32_t(hp[1]))};
                    char buf[160];
                    snprintf(buf, sizeof buf, " [type %d, model 0x%08X, hit %.2f m from the start, %.2f m before the bone]",
                             int(CallInt(N_ENTITY_TYPE, Args().h(he))), uint32_t(EntityModel(he)), double(Dist(at, from)),
                             double(Dist(at, bone)));
                    wallOther += buf;
                }
            }
            g_ownShotThread.store(GetCurrentThreadId());
            Call(N_SHOOT_BULLET, Args().v3(from.x, from.y, from.z).v3(to.x, to.y, to.z).i(g_saDamage.load()).b(true)
                                     .i(int32_t(weapon)).h(me).b(true).f(-1.0f).b(true));
            g_ownShotThread.store(0);
        }
    }
    if (hookMode)
        return;  // OnFire moves the gun's own bullet
    uint32_t weapon = CurrentWeapon(me);
    if (!weapon || weapon == 0x5595784F /*unarmed*/)
        return;
    float len = Dist(bone, cam);
    if (!(len > 0.5f))
        return;
    V3 dir{(bone.x - cam.x) / len, (bone.y - cam.y) / len, (bone.z - cam.z) / len};
    V3 from{bone.x - dir.x * 0.6f, bone.y - dir.y * 0.6f, bone.z - dir.z * 0.6f};
    V3 to{bone.x + dir.x * 0.4f, bone.y + dir.y * 0.4f, bone.z + dir.z * 0.4f};
    Call(N_SHOOT_BULLET, Args().v3(from.x, from.y, from.z).v3(to.x, to.y, to.z).i(g_saDamage.load()).b(true)
                             .i(int32_t(weapon)).h(me).b(true).f(-1.0f).b(true));
}

// ------------------------------------------------------------------ game paused (for Skyline Radio)
// MISC::_GET_PAUSE_STATE_FLAGS (handler title+0x3E86BE0 -> title+0x3EB0870, read 2026-12-14) is four plain globals:
// bit 0 byte [title+0x7446278] != 0, bit 1 byte [title+0xABBE2E0], bits 2+ byte [title+0xABBE2E1] << 2, bit 7 when
// u32 [[title+0xA02D000]] == 2. 0 in normal play (checked live 22:3x). Read directly here, so it works on the radio
// thread even if scripts stop while the pause menu is open. Which bit the pause menu / map set: logged on change.
uintptr_t g_pauseBase = 0;
bool GamePausedProbe() {
    uintptr_t b = g_pauseBase;
    if (!b)
        return false;
    uint8_t a = 0, m = 0, c = 0;
    uint64_t p = 0;
    uint32_t mode = 0;
    if (!Rd(b + 0x7446278, a) || !Rd(b + 0xABBE2E0, m) || !Rd(b + 0xABBE2E1, c))
        return false;
    unsigned flags = (a ? 1u : 0u) | (m ? 2u : 0u) | (unsigned(c) << 2 & 0xFFu);
    if (Rd(b + 0xA02D000, p) && p && Rd(p, mode) && mode == 2)
        flags |= 0x80;
    static unsigned last = 0;
    if (flags != last) {
        LOG_I("features: game pause flags 0x%02X -> 0x%02X (Skyline Radio %s)", last, flags, flags ? "paused" : "plays");
        last = flags;
    }
    return flags != 0;
}

// ------------------------------------------------------------------ crosshair
// Drawn at the screen centre by the overlay (render thread). Hidden while a loading screen shows or the screen isn't
// faded in (RadioStep reads both every 0.25 s on the script thread).
std::atomic<bool> g_cross{false}, g_crossFpOnly{false};
std::atomic<int> g_crossStyle{0}, g_crossSize{8}, g_crossGap{3}, g_crossThick{2}, g_crossColour{0}, g_crossAlpha{90};
const std::vector<std::string> kCrossStyles = {"Cross", "Dot", "Cross + Dot", "Circle", "Circle + Dot", "T"};
const std::vector<std::string> kChamColours = {"Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "Pink", "White", "Grey"};
constexpr float kChamRgb[10][3] = {{1, .13f, .13f}, {1, .55f, .1f}, {1, .88f, .15f}, {.2f, 1, .35f}, {.15f, .9f, 1},
                                  {.2f, .45f, 1},  {.65f, .35f, 1}, {1, .35f, .75f}, {.92f, .94f, 1}, {.5f, .5f, .56f}};
std::atomic<int> g_chamFill{45}, g_chamGlow{60}, g_chamGlowSize{14}, g_chamEdge{2}, g_chamEdgeAlpha{100}, g_chamSpots{45};
std::atomic<int> g_chamHostile{0}, g_chamThreat{1}, g_chamOther{8}, g_chamDowned{9}, g_chamSeen{3}, g_chamHidden{0};

const std::vector<std::string> kCrossColours = {"White", "Green", "Red", "Cyan", "Yellow", "Magenta", "Black"};

void DrawCrosshair(ImDrawList* dl, float w, float h) {
    bool on = g_cross.load(std::memory_order_relaxed), screen = g_screenOk.load(std::memory_order_relaxed);
    bool fpOnly = g_crossFpOnly.load(std::memory_order_relaxed), fp = camera::InFirstPerson();
    int why = !on ? 0 : !screen ? 1 : fpOnly && !fp ? 2 : 3;
    static int lastWhy = -1;
    if (why != lastWhy) {  // owner 2026-12-14: "it's hiding itself": log every change and its reason
        static const char* text[] = {"off", "hidden (loading screen or fade)", "hidden (not first person)", "shown"};
        LOG_I("features: crosshair %s", text[why]);
        lastWhy = why;
    }
    if (why != 3)
        return;
    static const ImU32 rgb[] = {IM_COL32(255, 255, 255, 0), IM_COL32(60, 255, 90, 0), IM_COL32(255, 50, 50, 0),
                                IM_COL32(40, 230, 255, 0), IM_COL32(255, 230, 40, 0), IM_COL32(255, 60, 230, 0),
                                IM_COL32(0, 0, 0, 0)};
    float k = h / 1080.0f;  // sizes are pixels at 1080p
    int ci = std::clamp(g_crossColour.load(std::memory_order_relaxed), 0, int(std::size(rgb)) - 1);
    ImU32 a = ImU32(std::clamp(g_crossAlpha.load(std::memory_order_relaxed), 10, 100) * 255 / 100);
    ImU32 col = (rgb[ci] & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
    ImU32 sh = IM_COL32(0, 0, 0, a * 3 / 5);
    if (ci == 6)
        sh = IM_COL32(255, 255, 255, a * 2 / 5);
    float len = g_crossSize.load(std::memory_order_relaxed) * k, gap = g_crossGap.load(std::memory_order_relaxed) * k;
    float t = std::max(1.0f, g_crossThick.load(std::memory_order_relaxed) * k);
    ImVec2 c(std::floor(w * 0.5f) + 0.5f, std::floor(h * 0.5f) + 0.5f);
    int st = g_crossStyle.load(std::memory_order_relaxed);
    auto line = [&](float x0, float y0, float x1, float y1) {
        dl->AddLine({c.x + x0, c.y + y0}, {c.x + x1, c.y + y1}, sh, t + 2.0f);
        dl->AddLine({c.x + x0, c.y + y0}, {c.x + x1, c.y + y1}, col, t);
    };
    auto dot = [&] {
        float r = std::max(1.0f, t);
        dl->AddCircleFilled(c, r + 1.0f, sh, 16);
        dl->AddCircleFilled(c, r, col, 16);
    };
    if (st == 0 || st == 2 || st == 5) {
        if (st != 5)
            line(0, -gap, 0, -gap - len);
        line(0, gap, 0, gap + len);
        line(-gap, 0, -gap - len, 0);
        line(gap, 0, gap + len, 0);
    }
    if (st == 3 || st == 4) {
        float r = std::max(2.0f, len);
        dl->AddCircle(c, r, sh, 40, t + 2.0f);
        dl->AddCircle(c, r, col, 40, t);
    }
    if (st == 1 || st == 2 || st == 4)
        dot();
}

std::atomic<int> g_viewDelay{0};  // test: camera frames back from the one gpu.cpp names
std::atomic<uint32_t> g_presentThread{0};
std::atomic<int> g_presentLead{1};  // how many frames the newest camera was ahead at the last Present

struct Projection {
    camera::View v;
    float o[3], t, aspect;
    bool operator()(const V3& p, float& sx, float& sy, float* depth = nullptr) const {
        float d[3] = {p.x - o[0] - v.m[12], p.y - o[1] - v.m[13], p.z - o[2] - v.m[14]};
        auto dot = [&](int r) { return d[0] * v.m[r] + d[1] * v.m[r + 1] + d[2] * v.m[r + 2]; };
        float z = dot(4);
        if (!(z > 0.1f))
            return false;
        sx = 0.5f + dot(0) / (z * t * aspect) * 0.5f, sy = 0.5f - dot(8) / (z * t) * 0.5f;
        if (depth)
            *depth = z;
        return true;
    }
};

bool SetView(uint64_t seq, const V3& at, float aspect, Projection& p) {
    if (!camera::ViewAt(seq, p.v))
        return false;
    const float n[3] = {at.x, at.y, at.z};
    for (int i = 0; i < 3; ++i)
        p.o[i] = std::round((n[i] - p.v.m[12 + i]) / 32.0f) * 32.0f;
    p.t = std::tan(p.v.fov * 0.00872664626f), p.aspect = aspect;
    return true;
}

// The camera of the frame being shown. `at` is any world position of the camera within the last moments.
bool ShownView(const V3& at, float aspect, Projection& p) {
    static uint64_t last = 0;  // without a mask: counted up the same way, one or two behind the newest
    uint64_t now = gpu::g_frameSeq.load(std::memory_order_acquire);
    if (now < 8)
        return false;
    uint64_t seq = gpu::MaskAge() < 4 ? gpu::MaskSeq() : std::clamp(last + 1, now - 2, now - 1);
    last = seq;
    g_presentLead.store(int(now - seq), std::memory_order_relaxed);
    g_presentThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    return SetView(seq - uint64_t(g_viewDelay.load(std::memory_order_relaxed)), at, aspect, p);
}


std::vector<ChamSpot> g_spots[3];  // render thread; see features.h

// Render thread: boxes from the last script frame.
void DrawEspBoxes(ImDrawList* dl, float w, float h, double now) {
    if (h > 0)
        g_aspect.store(w / h, std::memory_order_relaxed);
    for (auto& s : g_spots)
        s.clear();
    const bool people = g_esp.load(std::memory_order_relaxed), animals = g_espAnimals.load(std::memory_order_relaxed);
    const bool esp = people || animals;
    if (g_silentAim.load(std::memory_order_relaxed) && g_saShowFov.load(std::memory_order_relaxed))
        dl->AddCircle(ImVec2(w * 0.5f, h * 0.5f), g_saFov.load() * h, IM_COL32(255, 255, 255, 70), 64, 1.5f);
    if (!esp)
        return;
    std::vector<EspBox> boxes;
    std::shared_ptr<const EspFrame> past[8];
    V3 cam{};
    {
        std::lock_guard<std::mutex> lock(g_espMutex);
        if (now - g_espStamp > 0.3)
            return;
        boxes = g_espBoxes;
        cam = g_espCam;
        std::copy(std::begin(g_espFrames), std::end(g_espFrames), std::begin(past));
    }
    auto at = [&](uint64_t seq) {  // the people of that camera frame, or of the nearest one
        const EspFrame* best = nullptr;
        for (auto& f : past)
            if (f && (!best || std::llabs((long long)(f->seq - seq)) < std::llabs((long long)(best->seq - seq))))
                best = f.get();
        return best;
    };
    Projection view, beside[2];  // beside: one frame older / newer
    const bool placed = h > 0 && ShownView(cam, w / h, view);
    const bool older = placed && SetView(view.v.seq - 1, cam, w / h, beside[0]);
    const bool newer = placed && SetView(view.v.seq + 1, cam, w / h, beside[1]);
    const EspFrame* side[2] = {older ? at(view.v.seq - 1) : nullptr, newer ? at(view.v.seq + 1) : nullptr};
    if (placed)
        if (const EspFrame* f = at(view.v.seq))
            boxes = f->boxes;
    if (placed)
        for (EspBox& b : boxes) {
            float tx, ty, gx, gy, z;
            if (!view(b.top, tx, ty, &z) || !view(b.feet, gx, gy))
                continue;
            b.hx = tx, b.hy = ty, b.fx = gx, b.fy = gy, b.ok = 0;
            b.ppm = 0.5f / (z * view.t);
            for (int i = 0; i < kEspPoints; ++i)
                if (((b.have >> i) & 1) && view(b.w[i], b.px[i], b.py[i]))
                    b.ok |= 1u << i;
        }
    const bool bodies = g_espStyle.load() == kStyleChams && gpu::MaskAge() < 4;  // spots go on the bodies (chams.hlsl)
    bool threatsOnly = g_espHostileOnly.load(), showDist = g_espDistance.load(), weak = g_espWeak.load();
    int style = g_espStyle.load();
    const ImU32 shadow = IM_COL32(0, 0, 0, 150);
    for (const EspBox& b : boxes) {
        if (b.animal ? !animals : !people || (threatsOnly && !b.hostile && !b.threat))
            continue;
        float y0 = b.hy * h, y1 = b.fy * h;
        if (y1 < y0)
            std::swap(y0, y1);
        float bh = std::max(y1 - y0, 6.0f), bw = bh * 0.42f, cx = b.hx * w;
        float x0 = cx - bw * 0.5f, x1 = cx + bw * 0.5f, k = std::max(bw * 0.28f, 4.0f);
        // red: fighting you; green: a dangerous animal; orange: armed / alerted / suspicious; grey: downed; white:
        // everyone else
        ImU32 col = b.downed    ? IM_COL32(150, 150, 160, 220)
                    : b.hostile ? IM_COL32(255, 70, 70, 235)
                    : b.animal  ? IM_COL32(80, 220, 160, 235)
                    : b.threat  ? IM_COL32(255, 160, 50, 235)
                                : IM_COL32(235, 235, 240, 190);
        auto P = [&](int i) { return ImVec2(b.px[i] * w, b.py[i] * h); };
        auto on = [&](int i) { return (b.ok >> i) & 1; };
        bool skel = b.skel && (style == 0 || style == 2);
        if ((b.animal && style != kStyleChams) || style == 1 || style == 2 || (style == 0 && !b.skel)) {
            auto corners = [&](ImU32 c, float t) {
                dl->AddLine({x0, y0}, {x0 + k, y0}, c, t), dl->AddLine({x0, y0}, {x0, y0 + k}, c, t);
                dl->AddLine({x1, y0}, {x1 - k, y0}, c, t), dl->AddLine({x1, y0}, {x1, y0 + k}, c, t);
                dl->AddLine({x0, y1}, {x0 + k, y1}, c, t), dl->AddLine({x0, y1}, {x0, y1 - k}, c, t);
                dl->AddLine({x1, y1}, {x1 - k, y1}, c, t), dl->AddLine({x1, y1}, {x1, y1 - k}, c, t);
            };
            corners(shadow, 3.0f);
            corners(col, 1.5f);
        }
        if (skel) {
            float th = std::clamp(bh * 0.006f, 1.2f, 2.2f);
            for (auto& l : kEspLinks)
                if (on(l[0]) && on(l[1]))
                    dl->AddLine(P(l[0]), P(l[1]), shadow, th + 1.6f);
            for (auto& l : kEspLinks)
                if (on(l[0]) && on(l[1]))
                    dl->AddLine(P(l[0]), P(l[1]), col, th);
            if (on(0)) {  // the head: a ring around the head bone, sized to the body
                float hr = std::clamp(bh * 0.055f, 3.0f, 26.0f);
                ImVec2 c = P(0);
                c.y -= hr * 0.55f;
                dl->AddCircle(c, hr, shadow, 20, th + 1.6f);
                dl->AddCircle(c, hr, col, 20, th);
            }
        }
        if (weak && b.skel && !b.downed && bodies) {
            auto spot = [&](int i, float metres, float red) {
                if (!on(i))
                    return;
                const ChamSpot s{b.px[i] * w, b.py[i] * h, std::max(metres * b.ppm * h, 5.0f), red};
                g_spots[1].push_back(s);
                for (int k = 0; k < 2; ++k) {
                    ChamSpot o = s;
                    float x, y;
                    if (side[k])
                        for (const EspBox& other : side[k]->boxes)
                            if (other.who == b.who) {
                                if (((other.have >> i) & 1) && beside[k](other.w[i], x, y))
                                    o.x = x * w, o.y = y * h;
                                break;
                            }
                    g_spots[k * 2].push_back(o);
                }
            };
            for (int i : kDowningSpots)
                spot(i, 0.10f, 0);
            for (int i : kDeadlySpots)
                spot(i, 0.14f, 1);
        } else if (weak && b.skel && !b.downed) {  // Focus's weak spots, glowing
            float r = std::clamp(bh * 0.026f, 2.5f, 9.0f);
            auto ball = [&](int i, ImU32 core, ImU32 glow) {
                if (!on(i))
                    return;
                ImVec2 c = P(i);
                dl->AddCircleFilled(c, r * 2.0f, glow, 20);
                dl->AddCircleFilled(c, r * 1.35f, glow, 20);
                dl->AddCircleFilled(c, r, core, 20);
            };
            for (int i : kDowningSpots)
                ball(i, IM_COL32(255, 225, 40, 235), IM_COL32(255, 210, 30, 45));
            for (int i : kDeadlySpots)
                ball(i, IM_COL32(255, 25, 25, 245), IM_COL32(255, 20, 20, 60));
        }
        if (b.alerted || b.suspicious) {  // "!" over the head: red alerted, yellow suspicious
            const char* bang = "!";
            float sz = std::clamp(bh * 0.12f, 14.0f, 34.0f);
            ImFont* f = ImGui::GetFont();
            ImVec2 ts = f->CalcTextSizeA(sz, FLT_MAX, 0, bang);
            ImVec2 at{cx - ts.x * 0.5f, y0 - ts.y - 4};
            ImU32 c = b.alerted ? IM_COL32(255, 60, 60, 255) : IM_COL32(255, 220, 60, 255);
            dl->AddText(f, sz, {at.x + 1.5f, at.y + 1.5f}, shadow, bang);
            dl->AddText(f, sz, at, c, bang);
        }
        if (showDist) {
            char t[16];
            snprintf(t, sizeof t, "%.0f m", double(b.dist));
            ImVec2 ts = ImGui::CalcTextSize(t);
            dl->AddText({cx - ts.x * 0.5f + 1, y1 + 4 + 1}, shadow, t);
            dl->AddText({cx - ts.x * 0.5f, y1 + 4}, col, t);
        }
    }
}

// ------------------------------------------------------------------ money
// Method and addresses from Kerosene src/wallet.cpp (MIT, ACDevkit; it credits KillianG/gta6-mod-sdk and VISE for the
// inventory walk and worldsmith for the payment route), for this build. Our own code; every function is byte-checked
// (shipped and live) before use, else the feature is unavailable. Cash lives on "currency_cash" inventory items in
// three containers (wallet, bank, stash). The wallet is filled through the game's own payment call (it makes the
// item if there is none; the game caps pocket cash at $20,000). The bank has no such call: its first cash item's
// int64 quantity is written after every item passed its checks, then read back through the game's bank getter.
constexpr uint32_t kCashItem = 0x7C407083;  // joaat("currency_cash")
constexpr uint32_t kBankBucket = 0x545AA73A;
constexpr uint32_t kPayReason = 0xBC9403C8;
constexpr int64_t kWalletCap = 20000, kBankCap = 999999999;
using BalanceFn = int64_t (*)();
using ReadyFn = uint32_t (*)(uint32_t id, uint64_t storage);
using CurrencyDefFn = void* (*)(uint32_t hash);
using ForEachFn = void (*)(uint64_t owner, void* def, void* callback);
using ItemLookupFn = uint64_t (*)(uint64_t items, uint16_t count, uint32_t type, uint32_t variant);
using HudFn = void (*)(int64_t total, int64_t cash, int64_t stash, int64_t bank);
using EntityFn = uint64_t (*)(uint32_t handle);
using PedEntityFn = uint64_t (*)(const void* ref16);
using InvCashFn = int64_t (*)(uint64_t inventory);
using PayFn = void (*)(uint64_t query, uint32_t* tx, uint32_t item, int64_t amount, uint32_t reason, const uint8_t* flags);
struct {
    BalanceFn bank, stash, cash, total;
    ReadyFn ready;
    CurrencyDefFn currencyDef;
    ForEachFn forEach;
    ItemLookupFn lookup;
    HudFn hud;
    EntityFn entity;
    PedEntityFn pedEntity;
    InvCashFn invCash;
    PayFn pay;
    uintptr_t copy16, noop, noTx, playerInfo;
} g_m{};
bool g_money = false;
std::string g_moneyWhy = "not located yet";

void LocateMoney() {
    probe::Module t;
    if (!probe::Title(t)) {
        g_moneyWhy = "no title image";
        return;
    }
    struct Fn { uint32_t rva; std::vector<uint8_t> head; };
    const Fn fns[] = {
        {0x00B7CA60, {0x48, 0x83, 0xEC, 0x48, 0x48, 0x8D, 0x44, 0x24, 0x40, 0x4C, 0x8D, 0x5C}},  // HUD "wallet updated"
        {0x00B7C910, {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0x1D, 0xA5, 0xFD, 0x09, 0x48}},  // bank
        {0x00B7C990, {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0x9D, 0xA4, 0xFD, 0x09, 0x48}},  // stash
        {0x00B7C9E0, {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0x4D, 0xA4, 0xFD, 0x09, 0x48}},  // cash
        {0x00B7CA30, {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x05, 0xFD, 0xA3, 0xFD, 0x09, 0x48}},  // total
        {0x00129270, {0x48, 0x89, 0xD0, 0x48, 0x85, 0xD2, 0x74, 0x0A, 0x89, 0xCA, 0x48, 0x89}},  // inventory ready
        {0x03338D40, {0x56, 0x48, 0x8B, 0x05, 0x58, 0xE8, 0x87, 0x07, 0x48, 0x85, 0xC0, 0x74}},  // currency definition
        {0x02EB7360, {0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xF8, 0x00, 0x00, 0x00}},  // for each container
        {0x02EB6CA0, {0x56, 0x57, 0x66, 0x85, 0xD2, 0x74, 0x6D, 0x0F, 0xB7, 0xD2, 0xC1, 0xE2}},  // item lookup
        {0x008D04C0, {0x48, 0x85, 0xC9, 0x74, 0x08, 0xC5, 0xF8, 0x10, 0x02, 0xC5, 0xF8, 0x11}},  // callback copy
        {0x00004380, {0xC3, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC}},  // callback destroy
        {0x050AB0D0, {0x48, 0x83, 0xEC, 0x28, 0xE8, 0x17, 0x00, 0x00, 0x00, 0x48, 0x85, 0xC0}},  // entity from handle
        {0x0526E340, {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8, 0x86, 0x8F, 0x1C, 0xFB, 0x48, 0x85}},  // entity from ped ref
        {0x00B7CA10, {0x48, 0x85, 0xC9, 0x74, 0x10, 0xBA, 0x83, 0x70, 0x40, 0x7C, 0x41, 0xB8}},  // inventory cash
        {0x011FC930, {0x4D, 0x85, 0xC9, 0x0F, 0x8F, 0xA7, 0x7E, 0xCC, 0x01, 0x8B, 0x05, 0x41}},  // payment
    };
    for (const Fn& f : fns) {
        std::string why;
        if (!CheckTitleFn(t.base + f.rva, f.head, 0, f.head, why)) {
            g_moneyWhy = why;
            LOG_W("features: money unavailable: %s", why.c_str());
            return;
        }
    }
    auto at = [&](uint32_t rva) { return t.base + rva; };
    g_m.hud = reinterpret_cast<HudFn>(at(0x00B7CA60));
    g_m.bank = reinterpret_cast<BalanceFn>(at(0x00B7C910));
    g_m.stash = reinterpret_cast<BalanceFn>(at(0x00B7C990));
    g_m.cash = reinterpret_cast<BalanceFn>(at(0x00B7C9E0));
    g_m.total = reinterpret_cast<BalanceFn>(at(0x00B7CA30));
    g_m.ready = reinterpret_cast<ReadyFn>(at(0x00129270));
    g_m.currencyDef = reinterpret_cast<CurrencyDefFn>(at(0x03338D40));
    g_m.forEach = reinterpret_cast<ForEachFn>(at(0x02EB7360));
    g_m.lookup = reinterpret_cast<ItemLookupFn>(at(0x02EB6CA0));
    g_m.copy16 = at(0x008D04C0);
    g_m.noop = at(0x00004380);
    g_m.entity = reinterpret_cast<EntityFn>(at(0x050AB0D0));
    g_m.pedEntity = reinterpret_cast<PedEntityFn>(at(0x0526E340));
    g_m.invCash = reinterpret_cast<InvCashFn>(at(0x00B7CA10));
    g_m.pay = reinterpret_cast<PayFn>(at(0x011FC930));
    g_m.noTx = at(0x0AB3CD80);       // uint32: the game's "no transaction" id
    g_m.playerInfo = at(0x0AB56E38);  // local player's physical entity; +0x9C its handle
    g_money = true;
    g_moneyWhy.clear();
    LOG_I("features: money functions checked (15)");
}

void MoneyHud() {
    g_m.hud(g_m.total(), g_m.cash(), g_m.stash(), g_m.bank());
}

// Wallet: pay the player's own inventory through the game's transaction call; it books on its own time.
struct WalletJob { bool on = false; int64_t before = 0; int frames = 0; } g_wallet;

void FillWallet(Handle ped) {
    if (!g_money || g_wallet.on)
        return;
    alignas(16) Handle ref = ped;
    uint64_t ent = g_m.pedEntity(&ref);
    uint32_t handle = 0;
    if (!ent || !Rd(ent + 0x9C, handle) || !handle) {
        menu::Notify("No player character right now");
        return;
    }
    uint64_t inv = g_m.entity(handle), query = 0, storage = 0;
    uint32_t id = 0, none = 0;
    if (!inv || !Rd(inv + 0x0C, id) || !Rd(inv + 0x10, storage) || !Rd(inv + 0x198, query) || !query ||
        !Rd(g_m.noTx, none)) {
        menu::Notify("Your wallet isn't ready yet");
        return;
    }
    int64_t before = g_m.invCash(inv);
    if (before < 0 || before > 2000000000LL) {
        LOG_W("features: wallet reads %lld: not touched", (long long)before);
        return;
    }
    if (before >= kWalletCap) {
        menu::Notify("Your wallet is already full ($20,000 is the game's limit)");
        return;
    }
    if (!g_m.ready(id, storage)) {
        menu::Notify("Your wallet isn't ready yet");
        return;
    }
    uint32_t tx = none;
    const uint8_t flags = 0;
    g_m.pay(query, &tx, kCashItem, kWalletCap - before, kPayReason, &flags);
    LOG_I("features: wallet: paid %lld (had %lld), transaction %s", (long long)(kWalletCap - before), (long long)before,
          tx != none ? "made" : "refused");
    if (tx == none) {
        menu::Notify("The game didn't take the payment");
        return;
    }
    g_wallet = WalletJob{true, before, 0};
}

void WalletStep(Handle ped) {
    if (!g_wallet.on || ++g_wallet.frames % 6)
        return;
    alignas(16) Handle ref = ped;
    uint64_t ent = g_m.pedEntity(&ref);
    uint32_t handle = 0;
    uint64_t inv = ent && Rd(ent + 0x9C, handle) && handle ? g_m.entity(handle) : 0;
    int64_t now = inv ? g_m.invCash(inv) : -1;
    if (now > g_wallet.before) {
        g_wallet.on = false;
        MoneyHud();
        LOG_I("features: wallet %lld -> %lld after %d frames", (long long)g_wallet.before, (long long)now, g_wallet.frames);
        menu::Notify("Wallet: $" + std::to_string(now));
    } else if (g_wallet.frames > 120) {
        g_wallet.on = false;
        LOG_W("features: wallet payment made but cash stayed %lld", (long long)now);
        menu::Notify("The game took the payment, but the cash didn't go up");
    }
}

// Bank: find the cash items in the player's bank container with the game's own walk.
struct CashScan {
    ItemLookupFn lookup;
    uint32_t count;
    uint64_t items[8];
};
// The game's in-place callback object: payload at the start, then invoke / copy / destroy at +0x50/+0x58/+0x60.
struct alignas(16) GameCallback {
    void* payload[10];
    void* invoke;
    void* copy;
    void* destroy;
};
static_assert(offsetof(GameCallback, invoke) == 0x50 && offsetof(GameCallback, destroy) == 0x60);

uint32_t CollectCash(void* payload, uint64_t element, uint32_t variant) {
    CashScan* scan = *static_cast<CashScan**>(payload);
    uint64_t list = 0;
    uint16_t count = 0;
    if (!Rd(element + 0x08, list) || !Rd(element + 0x10, count))
        return 1;
    uint64_t item = scan->lookup(list, count, kCashItem, variant);
    if (item && scan->count < 8)
        scan->items[scan->count++] = item;
    return 1;  // keep going
}

// Set (absolute) or add to the bank. Returns a message for the menu.
std::string BankChange(bool absolute, int64_t v) {
    if (!g_money)
        return "Money is unavailable: " + g_moneyWhy;
    uint64_t info = 0;
    uint32_t handle = 0;
    if (!Rd(g_m.playerInfo, info) || !info || !Rd(info + 0x9C, handle) || !handle)
        return "No player character right now";
    uint64_t ped = g_m.entity(handle), storage = 0;
    uint32_t id = 0;
    if (!ped || !Rd(ped + 0x0C, id) || !Rd(ped + 0x10, storage) || !g_m.ready(id, storage))
        return "Your bank isn't ready yet";
    void* def = g_m.currencyDef(kBankBucket);
    if (!def)
        return "The game doesn't know the bank container";
    CashScan scan{g_m.lookup, 0, {}};
    GameCallback cb{};
    cb.payload[0] = &scan;
    cb.invoke = reinterpret_cast<void*>(&CollectCash);
    cb.copy = reinterpret_cast<void*>(g_m.copy16);
    cb.destroy = reinterpret_cast<void*>(g_m.noop);
    g_m.forEach(ped, def, &cb);
    if (!scan.count)
        return "No bank account item yet (the game makes it with your first deposit)";
    int64_t q[8] = {}, sum = 0;
    for (uint32_t k = 0; k < scan.count; ++k) {
        uint64_t idef = 0;
        uint32_t type = 0;
        if (!Rd(scan.items[k] + 0x38, idef) || !idef || !Rd(idef + 0x08, type) || type != kCashItem ||
            !Rd(scan.items[k] + 0x18, q[k]) || q[k] < 0 || q[k] > 1000000000000LL) {
            LOG_W("features: bank: item %u failed its checks (type %08X): nothing written", k, type);
            return "A bank item didn't look right: nothing changed";
        }
        sum += q[k];
    }
    int64_t now = g_m.bank();
    int64_t target = std::min(absolute ? v : now + v, kBankCap);
    if (target < 1)
        return "The bank has to keep at least $1";
    int64_t nq[8];
    std::copy(q, q + 8, nq);
    int64_t delta = target - now;
    if (delta >= 0) {
        nq[0] += delta;
    } else {  // take from the last stacks first, each keeps at least 1
        int64_t cut = -delta;
        for (int k = int(scan.count) - 1; k >= 0 && cut > 0; --k) {
            int64_t take = std::min(nq[k] - 1, cut);
            if (take > 0) {
                nq[k] -= take;
                cut -= take;
            }
        }
        if (cut > 0)
            return "Can't lower the bank that far";
    }
    for (uint32_t k = 0; k < scan.count; ++k)
        if (nq[k] != q[k] && !Wr(scan.items[k] + 0x18, nq[k])) {
            LOG_E("features: bank: write to item %u failed", k);
            return "The write failed";
        }
    int64_t after = g_m.bank();
    LOG_I("features: bank %s %lld: %u item(s), sum %lld, game %lld -> %lld (target %lld)", absolute ? "set" : "add",
          (long long)v, scan.count, (long long)sum, (long long)now, (long long)after, (long long)target);
    if (after != target)
        return "The bank reads $" + std::to_string(after) + ", not $" + std::to_string(target);
    // The HUD's "money changed" message, with the four getters, as the game posts it (title+0xB7C840 and
    // title+0x3325990). Kerosene saw the screen show about double after a bank change: the values are logged.
    int64_t tot = g_m.total(), cash = g_m.cash(), stash = g_m.stash();
    MoneyHud();
    LOG_I("features: bank: HUD message posted (total %lld, cash %lld, stash %lld, bank %lld)", (long long)tot,
          (long long)cash, (long long)stash, (long long)after);
    return "Bank: $" + std::to_string(after);
}


// ------------------------------------------------------------------ relationship and criminal profile
std::atomic<int> g_relValue{50};
std::atomic<bool> g_relLock{false};
int g_relLocked = -1;
double g_relNextLock = 0;

uintptr_t StoryObject() {
    probe::Module t;
    uint64_t obj = 0;
    return probe::Title(t) && Rd(t.base + 0xA94B7A8, obj) && obj >= 0x10000 ? uintptr_t(obj) : 0;
}

int RelGrade(int v) { return v < 21 ? 0 : v < 61 ? 1 : v < 86 ? 2 : 3; }

// Kerosene src/relationship.cpp (MIT; method from oakboat/gta6master, MIT): widen the story range and clear the
// "no changes" byte, set, put both back at once (the value stays), then the matching grade.
bool RelSet(int v, bool quiet) {
    v = std::clamp(v, 0, 100);
    uintptr_t o = StoryObject();
    int hi = 0, lo = 0;
    uint8_t b190 = 0, b191 = 0;
    if (!o || !Rd(o + 0x188, hi) || !Rd(o + 0x18C, lo) || !Rd(o + 0x190, b190) || !Rd(o + 0x191, b191) || lo < 0 ||
        hi > 100 || lo > hi || b191 > 1) {
        if (!quiet)
            menu::Notify("The relationship can't be changed right now");
        return false;
    }
    if (b190) {
        if (!quiet)
            menu::Notify("The story has the relationship switched off right now");
        return false;
    }
    bool widened = Wr(o + 0x188, std::max(hi, v)) && Wr(o + 0x18C, std::min(lo, v)) && Wr(o + 0x191, uint8_t(0));
    if (widened) {
        Call(N_SET_RELATIONSHIP, Args().i(v).i(0));
        Call(N_SET_RELATIONSHIP_STATE, Args().i(RelGrade(v)));
    }
    Wr(o + 0x188, hi);
    Wr(o + 0x18C, lo);
    Wr(o + 0x191, b191);
    float now = CallFloat(N_GET_RELATIONSHIP, {}, -1);
    int state = 0;
    Rd(o + 0x194, state);
    bool ok = widened && std::fabs(now - float(v)) < 0.5f;
    if (!quiet || !ok)
        LOG_I("features: relationship %d (story range %d..%d) -> reads %.0f, grade %d%s", v, lo, hi, double(now), state,
              ok ? "" : " (didn't take)");
    if (!quiet)
        menu::Notify(ok ? "Relationship set to " + std::to_string(v)
                        : "The relationship didn't change (reads " + std::to_string(int(now)) + ")");
    return ok;
}

void RelStep(double now) {
    if (!g_relLock.load(std::memory_order_relaxed)) {
        g_relLocked = -1;
        return;
    }
    if (now < g_relNextLock)
        return;
    g_relNextLock = now + 2.0;
    float v = CallFloat(N_GET_RELATIONSHIP, {}, -1);
    if (g_relLocked < 0) {
        g_relLocked = int(std::lround(v));
        LOG_I("features: relationship locked on %d", g_relLocked);
    } else if (std::fabs(v - float(g_relLocked)) >= 0.5f) {
        LOG_I("features: relationship moved to %.0f while locked: back to %d", double(v), g_relLocked);
        RelSet(g_relLocked, true);
    }
}

// Criminal profile, per story character (Kerosene src/criminal.cpp, MIT: natives from its contributors' research,
// scores per profile from oakboat/gta6master). Profiles by score: Professional > -11, Hardened > -41,
// Violent > -71, Psycho below; Irredeemable is condition 3 shown over it.
const uint32_t kStoryKey[2] = {0x257E5BAC, 0x2FE5AF54};  // joaat("jason"), joaat("lucia")
const char* const kStoryName[2] = {"Jason", "Lucia"};
const char* const kProfileName[5] = {"Professional", "Hardened", "Violent", "Psycho", "Irredeemable"};
const float kProfileScore[4] = {0.0f, -26.0f, -56.0f, -85.0f};
std::atomic<int> g_profilePick[2] = {0, 0};  // Jason, Lucia
std::atomic<bool> g_profileLock{false};
int g_profileLocked[2] = {-1, -1};
double g_profileNextLock = 0;

int ProfileOf(int who) {
    uint32_t key = kStoryKey[who];
    if (CallInt(N_GET_TEMPERAMENT_COND, Args().i(key)) == 3)
        return 4;
    float score = CallFloat(N_GET_TEMPERAMENT, Args().i(key));
    return score > -11 ? 0 : score > -41 ? 1 : score > -71 ? 2 : 3;
}

bool ProfileSet(int who, int pick, bool quiet) {
    if (!StoryObject()) {  // the game's lookup reads it without a check
        if (!quiet)
            menu::Notify("The criminal profile isn't available right now");
        return false;
    }
    uint32_t key = kStoryKey[who];
    int before = ProfileOf(who);
    if (pick == 4) {
        Call(N_SET_TEMPERAMENT_COND, Args().i(key).i(3));
    } else {
        Call(N_SET_TEMPERAMENT, Args().i(key).f(kProfileScore[pick]));
        if (CallInt(N_GET_TEMPERAMENT_COND, Args().i(key)) == 3)
            Call(N_SET_TEMPERAMENT_COND, Args().i(key).i(0));
    }
    int after = ProfileOf(who);
    int level = CallInt(N_GET_TEMPERAMENT_LEVEL, Args().i(key));
    LOG_I("features: criminal profile %s: %s -> %s (level %d, score %.1f)", kStoryName[who], kProfileName[before],
          kProfileName[after], level, double(CallFloat(N_GET_TEMPERAMENT, Args().i(key))));
    if (!quiet)
        menu::Notify(after == pick ? std::string(kStoryName[who]) + ": " + kProfileName[pick]
                                   : std::string("The profile didn't change (") + kProfileName[after] + ")");
    return after == pick;
}

void ProfileStep(double now) {
    if (!g_profileLock.load(std::memory_order_relaxed)) {
        g_profileLocked[0] = g_profileLocked[1] = -1;
        return;
    }
    if (now < g_profileNextLock || !StoryObject())
        return;
    g_profileNextLock = now + 1.0;
    for (int who = 0; who < 2; ++who) {
        int cur = ProfileOf(who);
        if (g_profileLocked[who] < 0)
            g_profileLocked[who] = cur;
        else if (cur != g_profileLocked[who]) {
            LOG_I("features: %s's profile moved to %s while locked", kStoryName[who], kProfileName[cur]);
            ProfileSet(who, g_profileLocked[who], true);
        }
    }
}

// ------------------------------------------------------------------ focus
std::atomic<bool> g_infFocus{false};
bool g_focusLogged = false;

void FocusStep(Handle ped, int frame) {
    if (!g_infFocus.load(std::memory_order_relaxed) || frame % 10 != 0)
        return;
    if (!(CallInt(N_ABILITY_ENABLED, Args().h(ped).i(0)) & 0xFF))
        return;  // no Focus on this character (story lock): left alone
    float was = CallFloat(N_ABILITY_METER, Args().h(ped).i(0));
    float first = was;
    for (int i = 0; i < 12; ++i) {  // each charge is capped by the game: charge until it stops rising
        Call(N_ABILITY_CHARGE, Args().h(ped).i(0).f(100.0f).b(true).b(false));
        float now = CallFloat(N_ABILITY_METER, Args().h(ped).i(0));
        if (!(now > was + 0.01f))
            break;
        was = now;
    }
    if (!g_focusLogged) {
        g_focusLogged = true;
        LOG_I("features: focus meter %.2f -> %.2f", double(first), double(was));
    }
}

// ------------------------------------------------------------------ weapons
std::atomic<bool> g_explosiveRounds{false}, g_oneHit{false};
std::atomic<int> g_explosionType{0};
std::atomic<float> g_explosionSize{1.0f};
double g_nextShot = 0;

uint32_t CurrentWeapon(Handle ped) {
    alignas(16) uint64_t out[2] = {};
    if (!Call(N_GET_CURRENT_WEAPON, Args().h(ped).p(out).i(0).b(false)))
        return 0;
    return uint32_t(out[0]);
}

// Where the crosshair is: a line probe along the camera's view, ignoring the player.
bool AimHit(Handle ped, float& x, float& y, float& z, Handle& ent) {
    uint64_t c[16] = {}, r[16] = {};
    if (!Call(N_CAM_COORD, Args(), c) || !Call(N_CAM_ROT, Args().i(2), r))
        return false;
    float cx = std::bit_cast<float>(uint32_t(c[0])), cy = std::bit_cast<float>(uint32_t(c[0] >> 32)),
          cz = std::bit_cast<float>(uint32_t(c[1]));
    float pitch = std::bit_cast<float>(uint32_t(r[0])), yaw = std::bit_cast<float>(uint32_t(r[1]));
    if (!std::isfinite(cx + cy + cz + pitch + yaw))
        return false;
    float dx = -std::sin(yaw) * std::cos(pitch), dy = std::cos(yaw) * std::cos(pitch), dz = std::sin(pitch);
    int id = CallInt(N_LOS_PROBE, Args().v3(cx, cy, cz).v3(cx + dx * 1000, cy + dy * 1000, cz + dz * 1000).i(-1).h(ped).i(7));
    alignas(16) uint64_t hit[2] = {}, end[2] = {}, normal[2] = {}, e[2] = {};
    uint32_t st = uint32_t(CallInt(N_SHAPE_RESULT, Args().i(id).p(hit).p(end).p(normal).p(e).b(false)));
    if (st != 2 || !(hit[0] & 0xFF))
        return false;
    x = std::bit_cast<float>(uint32_t(end[0]));
    y = std::bit_cast<float>(uint32_t(end[0] >> 32));
    z = std::bit_cast<float>(uint32_t(end[1]));
    ent = Handle{e[0], e[1]};
    return std::isfinite(x + y + z);
}

void ShotStep(Handle ped) {
    bool expl = g_explosiveRounds.load(std::memory_order_relaxed), one = g_oneHit.load(std::memory_order_relaxed);
    if (!expl && !one)
        return;
    double now = core::Host()->Now();
    if (now < g_nextShot || !(CallInt(N_IS_PED_SHOOTING, Args().h(ped)) & 0xFF))
        return;
    g_nextShot = now + 0.08;
    float x, y, z;
    Handle e;
    if (!AimHit(ped, x, y, z, e))
        return;
    if (one && e && !(e == ped) && (CallInt(N_IS_ENTITY_A_PED, Args().h(e)) & 0xFF))
        Call(N_SET_ENTITY_HEALTH, Args().h(e).i(0).h(ped).b(false).b(false));
    if (expl) {
        float px, py, pz, size = std::clamp(g_explosionSize.load(), 0.1f, 10.0f);
        if (!EntityPos(ped, px, py, pz))
            return;
        float d2 = (x - px) * (x - px) + (y - py) * (y - py) + (z - pz) * (z - pz);
        if (d2 < 9.0f * std::max(1.0f, size))
            return;  // never right next to you (a shot into a wall at arm's length)
        Call(N_ADD_EXPLOSION, Args().v3(x, y, z).i(g_explosionType.load()).f(size).b(true).b(false).f(1.0f));
    }
}

// ------------------------------------------------------------------ per frame
// ------------------------------------------------------------------ wardrobe (costumes)
// Pieces go on the live ped through the game's own MetaPed loader, the path Kerosene (MIT, ACDevkit) metaped.cpp
// documents (credit there to nvianin, GitHub issue #1); every routine byte-checked here (2026-12-14, 32 bytes each,
// unique in the pristine image, see kWr):
//   BuildItemKey(u8 key[12], item, gender, pack) -> key; key[0..3] == item when the body has that piece; key[10] = 0x0F
//   (every LOD). IsResident(key) -> bool. Request(out, key, 0, aligned float pos[4], Delegate*, Delegate*) with empty
//   delegates (out == key: taken). Then INVENTORY::_APPLY_INVENTORY_ITEM_TO_PED(ped, key 0-7, key 8-11, true): handler
//   read offline (title+0x3EB8F90): key checked (title+0x369730), ped resolved and null-checked, equip result checked.
//   Taking off: RemoveMetaPedItem title+0x19E50C0(ecs, item, 0) (Kerosene removeItem). PED::_REMOVE_OUTFIT_KIT_FROM_PED
//   is not used: it left pieces on (2026-12-14). Keys for pieces the builder doesn't know are written by hand (WrKey).
// Worn pieces: MetaPed object = title+0xFE83B0(ecs [ped+0x9C]); components: count +0x160, blocks of 3 at +0x168,
// entry (i%3)*0x28, entry+0 definition (+0x50 item, +0x54 category = joaat of its name), entry+8 a record holding the
// record (it does NOT hold the piece's key on this build, read live). Outfits: see Costumes().
// Not saved: the game dresses the character again from the wardrobe on interiors, cutscenes and respawns.
using WrKeyFn = uint8_t*(__fastcall*)(uint8_t*, uint32_t, uint32_t, uint32_t);
using WrResidentFn = uint8_t(__fastcall*)(const uint8_t*);
struct WrDelegate {
    const void* ctx;
    uint64_t invoke, copy, destroy;
};
using WrRequestFn = void*(__fastcall*)(uint8_t*, const uint8_t*, uint32_t, const float*, const WrDelegate*,
                                       const WrDelegate*);
using WrResolveFn = uintptr_t(__fastcall*)(const void*);
using WrMetaFn = uintptr_t(__fastcall*)(uint32_t);
struct WrFn {
    const char* name;
    uint32_t rva;
    const char* bytes;
};
const WrFn kWr[] = {
    {"ped resolver", 0x526E340,
     "56 48 83 EC 20 E8 86 8F 1C FB 48 85 C0 74 1E 48 89 C6 48 8B 00 BA 59 16 82 94 48 89 F1 FF 50 08"},
    {"item key", 0x1A67930,
     "56 57 55 53 48 83 EC 28 44 89 C0 44 89 C5 89 11 44 89 49 04 66 C7 41 09 00 03 48 89 CE C6 41 0B"},
    {"piece resident", 0x19E4DD0,
     "56 57 48 83 EC 28 48 89 CE 48 8D 7C 24 20 48 89 F9 48 89 F2 E8 87 23 16 FF 8A 56 0A 48 89 F9 E8"},
    {"piece request", 0x7A0E80,
     "56 57 48 83 EC 78 4C 89 C8 4C 8B 8C 24 B8 00 00 00 48 89 CF 48 8B 8C 24 B0 00 00 00 48 89 D6 48"},
    {"metaped object", 0xFE83B0, "89 C8 25 00 00 3E 00 3D 00 00 06 00"},
    // RemoveMetaPedItem(u32 ecs handle, u32 item, u32 0): Kerosene's removeItem (its first 16 bytes match; 32 unique)
    {"piece removal", 0x19E50C0,
     "56 57 55 53 48 83 EC 28 44 89 C3 89 D6 89 CD E8 DC 32 60 FF 48 85 C0 74 23 89 E9 48 89 C7 E8 6D"},
};
using WrRemoveItemFn = void(__fastcall*)(uint32_t, uint32_t, uint32_t);
constexpr uint32_t kPackBase = 0x44E21C90, kPackLaced = 0x1E2F0834;

struct WrPiece {
    uint32_t item, pack;
};
struct Costume {
    const char* who;  // "Jason" / "Lucia": the body the pieces are made for
    const char* name;
    std::vector<WrPiece> pieces;
};
// The game's own outfits (its outfit slots and one of its looks), pieces and states from Save Garage's research (GPL-3,
// NotHGM, engine/outfitdata.py OUTFITS; facts only). Pieces for Jason's body and Lucia's are different items. Rows
// marked tested there were worn on a PS5 from a save; the rest are the game's data, not tested.
const std::vector<Costume>& Costumes() {
    static const std::vector<Costume> c = {
        {"Jason", "Mascot", {{0xB6F2DA7A, kPackBase}, {0xECD49679, kPackBase}, {0x6DF7E091, kPackBase},
                             {0x37D14207, kPackLaced}, {0x918A3C27, kPackBase}}},
        {"Jason", "Costume Party", {{0x72909E34, kPackBase}, {0xFC317D49, kPackBase}, {0xBDFB6B05, kPackBase},
                                    {0xB01FDA7C, kPackBase}, {0xBB95C020, kPackBase}, {0x8175868D, 0x9A169951},
                                    {0xE8B80B13, kPackBase}}},
        {"Jason", "Dirt Bike", {{0x62C270C5, kPackBase}, {0x9845448E, kPackBase}, {0x8C81E84D, kPackBase},
                                {0x7A223A03, kPackBase}, {0xEC51037D, 0x7374B376}, {0x53A416EA, 0x30F6AE8B},
                                {0x49CB59BE, kPackBase}, {0x870B4320, kPackBase}}},
        {"Jason", "Football", {{0xC392ADD1, kPackBase}, {0x844E9513, kPackBase}, {0x8B7B1911, kPackBase},
                               {0x37936B80, kPackBase}, {0x0308EDF7, kPackBase}, {0xB5AB595B, kPackLaced}}},
        {"Jason", "Jumpsuit", {{0xFE635241, kPackBase}, {0x1AD5FDEA, kPackBase}, {0x44DEC54B, kPackBase},
                               {0xF9EA65E1, kPackBase}}},
        {"Jason", "Officer XXX", {{0x7714CE5E, kPackBase}, {0xE49462F2, kPackLaced}, {0xC8D69F59, kPackBase},
                                  {0xD2933533, kPackBase}}},
        {"Jason", "Soldier", {{0x6B6E1203, 0x89D84801}, {0x404D9E19, 0x1465A09B}, {0x89174C8C, kPackBase},
                              {0x82C4094B, kPackBase}, {0x975DF912, 0xCF0F312F}, {0x54C397B0, 0xFA6FCBE5},
                              {0xA66D06E4, kPackLaced}, {0x960AC1F8, kPackBase}}},
        {"Jason", "SWAT", {{0x5599FB5B, kPackBase}, {0xF6343F87, kPackBase}, {0x7824CA27, kPackBase},
                           {0x4EFA7DCE, kPackBase}, {0xFFFC9516, 0x3B218482}, {0xC3CFB786, 0xEB7FF01D}}},
        {"Jason", "Police", {{0xC8D69F59, kPackBase}, {0x03B49E0F, 0xF4FA40F6}, {0xCF058940, kPackLaced},
                             {0xE928138C, kPackBase}, {0x24323A74, kPackBase}, {0x7714CE5E, kPackBase}}},
        {"Jason", "Diver", {{0xD28A15AB, kPackBase}, {0x8459F6C8, kPackBase}, {0xAD72FB7E, kPackBase},
                            {0x04FE4273, kPackBase}, {0xF8B8A182, kPackBase}, {0x3CA5F7B6, kPackBase},
                            {0x0211D64C, kPackBase}}},
        {"Lucia", "Bunny Pyjamas (Overnight Charges)", {{0x6539DB49, kPackBase}, {0x4F4A1246, kPackBase},
                                                        {0xEB09BC87, kPackBase}, {0x12510F45, kPackBase},
                                                        {0x0DB60FAF, kPackBase}}},
        {"Lucia", "Colossus", {{0x8175868D, 0x9A169951}, {0xBDFB6B05, kPackBase}, {0xBB95C020, kPackBase},
                               {0xB01FDA7C, kPackBase}, {0x72909E34, kPackBase}, {0x5FBC5B9F, kPackBase},
                               {0xE91B96F1, kPackBase}}},
        {"Lucia", "Dirt Bike", {{0xDBDE4A3F, 0x9C783318}, {0x83CAB552, kPackBase}, {0x1B3F8F56, kPackBase},
                                {0x57083A58, kPackBase}, {0x18B2F3A2, 0x64FD3727}, {0xD047460F, kPackBase},
                                {0x7E7B7381, kPackBase}, {0xEA8316AE, kPackBase}}},
        {"Lucia", "Lingerie", {{0x3EFA68A5, kPackBase}, {0x270B4A67, kPackBase}}},
        {"Lucia", "Stripper", {{0x5FBC5B9F, kPackBase}, {0xF00D49E6, kPackBase}, {0x5981B546, kPackBase},
                               {0xFE941CCF, kPackBase}, {0x11A1BDCF, kPackBase}, {0x8F0F8625, kPackBase}}},
        {"Lucia", "Jumpsuit", {{0x4F4A1246, kPackBase}, {0x245E8B26, kPackBase}, {0x06ACD848, kPackBase},
                               {0xF402DE5F, kPackBase}, {0xDB6FFE03, kPackBase}}},
        {"Lucia", "Coming Home", {{0xF0DED209, 0x8B3A54BC}, {0xE99AEAD9, kPackBase}, {0x024729FC, kPackBase},
                                  {0xE6C064F9, kPackBase}, {0xDEF65190, kPackBase}}},
        {"Lucia", "Police", {{0x72E81543, kPackBase}, {0xA1F3E038, kPackBase}, {0x24FA27F3, kPackBase},
                             {0xBC6FEC64, kPackBase}, {0x013863AC, kPackBase}, {0xBC3515B9, kPackBase},
                             {0xCCFFCEEF, kPackBase}}},
        {"Lucia", "Diver", {{0x74C5E395, kPackBase}, {0x115B0A2F, kPackBase}, {0x1F0413A1, kPackBase},
                            {0xF7016E22, kPackBase}, {0x6A1347BD, kPackBase}, {0xF6D46238, kPackBase}}},
    };
    return c;
}

// Clothing taken off before a costume goes on (the game adds a piece next to what is there). Body, hair, underwear,
// jewellery and bags stay. Category names after the game's settings category table (Kerosene's list); with their
// alt / proxy layers.
const char* const kWrClothes[] = {"shirts",   "tshirts", "tanktops", "sweatshirts", "hoodies", "jackets", "coats",
                                  "vests",    "gilets",  "dress",    "costume",     "cycling", "pants",   "shorts",
                                  "skirts",   "shoes",   "boots",    "socks",       "gloves",  "hats",    "helmets",
                                  "masks",    "shades",  "goggles",  "headphones",  "bandanas", "armortorso",
                                  "armorarm", "armorleg"};
bool WrIsClothes(uint32_t cat) {
    static std::vector<uint32_t> v;
    if (v.empty())
        for (const char* n : kWrClothes)
            for (const char* pre : {"", "alt", "proxy"})
                v.push_back(Joaat(std::string(pre) + n));
    return std::find(v.begin(), v.end(), cat) != v.end();
}

int g_wrChecked = 0;  // script thread: 0 not yet, 1 ok, -1 failed
std::string g_wrWhy;
uintptr_t g_wrBase = 0;

bool WrCheck(std::string& why) {
    if (!g_wrChecked) {
        probe::Module t;
        if (!probe::Title(t)) {
            why = "title image not found";
            return false;
        }
        g_wrBase = t.base;
        g_wrChecked = 1;
        for (const WrFn& f : kWr) {
            std::vector<int> pat = probe::ParsePattern(f.bytes);
            std::vector<uint8_t> live(pat.size());
            bool ok = probe::Read(g_wrBase + f.rva, live.data(), live.size());
            for (size_t i = 0; ok && i < pat.size(); i++)
                ok = pat[i] < 0 || live[i] == uint8_t(pat[i]);
            if (!ok) {
                g_wrWhy = std::string("the game's ") + f.name + " is not where 1.0.2.1 has it";
                g_wrChecked = -1;
                break;
            }
        }
        if (g_wrChecked > 0 && !N_APPLY_ITEM.n) {
            g_wrWhy = "clothing natives missing";
            g_wrChecked = -1;
        }
        if (g_wrChecked < 0)
            LOG_W("features: wardrobe UNAVAILABLE: %s", g_wrWhy.c_str());
    }
    why = g_wrWhy;
    return g_wrChecked > 0;
}

uintptr_t WrPedObject(Handle ped) {
    alignas(16) uint64_t ref[2] = {ped.lo, ped.hi};
    return ped ? reinterpret_cast<WrResolveFn>(g_wrBase + kWr[0].rva)(ref) : 0;
}

// The gender value the game builds this body's keys with (Kerosene: model info +0x264 neither 0 nor 0xF6A70676).
bool WrGender(uintptr_t pedObj, uint32_t& gender) {
    uint64_t mi = 0;
    uint32_t h = 0;
    if (!Rd(pedObj + 0x20, mi) || !Rd(mi + 0x264, h))
        return false;
    gender = h != 0 && h != 0xF6A70676u ? 1u : 0u;
    return true;
}

struct WrWorn {
    uint32_t item = 0, cat = 0;
    uint8_t key[12] = {};
    bool hasKey = false;
};

bool WrReadWorn(uintptr_t pedObj, std::vector<WrWorn>& out) {
    out.clear();
    uint32_t ecs = 0;
    if (!Rd(pedObj + 0x9C, ecs))
        return false;
    uintptr_t meta = reinterpret_cast<WrMetaFn>(g_wrBase + kWr[4].rva)(ecs);
    uint32_t count = 0;
    if (!meta || !Rd(meta + 0x160, count) || count > 512)
        return false;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t block = 0, def = 0, rec = 0;
        if (!Rd(meta + 0x168 + uint64_t(i / 3) * 8, block) || !Rd(block + (i % 3) * 0x28, def) ||
            !Rd(block + (i % 3) * 0x28 + 8, rec))
            return false;
        WrWorn w;
        if (!Rd(def + 0x50, w.item) || !Rd(def + 0x54, w.cat))
            return false;
        uint8_t buf[0x20 + 12];
        if (w.item && rec && probe::Read(rec, buf, sizeof buf))
            for (uint32_t o = 0; o <= 0x20; o += 4) {
                uint32_t it = 0;
                std::memcpy(&it, buf + o, 4);
                if (it == w.item && buf[o + 11] == 0xFF) {
                    std::memcpy(w.key, buf + o, 12);
                    w.hasKey = true;
                    break;
                }
            }
        out.push_back(w);
    }
    return true;
}

// A piece's 12-byte key for this body. The game's key builder knows catalog items only (Kerosene wardrobe.cpp
// extraKey); for the rest the key is written the way the builder writes one (checked against its output live: item at
// +0, state at +4, then (gender << 4) | 1, 0x04, LOD mask, 0xFF). key[10] = 0x0F: every LOD. Whether the piece exists for this body is
// decided by loading it (an unknown key never becomes resident).
std::array<uint8_t, 16> WrKey(uint32_t item, uint32_t pack, uint32_t gender, bool* built = nullptr) {
    alignas(16) std::array<uint8_t, 16> k{};
    reinterpret_cast<WrKeyFn>(g_wrBase + kWr[1].rva)(k.data(), item, gender, pack);
    uint32_t got = 0;
    std::memcpy(&got, k.data(), 4);
    if (built)
        *built = got == item;
    if (got != item) {
        k = {};
        std::memcpy(k.data(), &item, 4);
        std::memcpy(k.data() + 4, &pack, 4);
        k[8] = uint8_t((gender << 4) | 1);
        k[9] = 0x04;  // as the builder writes it (live 2026-12-14: 450F5112 901CE244 01040FFF for Lucia's socks)
        k[11] = 0xFF;
    }
    k[10] = 0x0F;
    return k;
}

// One job at a time: load every piece, and only when all loaded take off what it replaces and put it on.
struct WrJob {
    int stage = 0;  // 0 idle, 1 start, 2 loading, 3 taking off, 4 putting on
    std::string label;
    std::vector<WrPiece> pieces;
    std::vector<std::array<uint8_t, 16>> keys;
    std::vector<char> loaded;
    bool restore = false;  // putting the saved clothes back: what loads goes on
    bool loadOnly = false; // check: load the pieces, log, change nothing
    double t0 = 0, nextAsk = 0;
    int waitFrames = 0;
};
WrJob g_wr;
std::mutex g_wrMu;  // the menu queues, the script thread runs
// The clothes before the first outfit, as item ids (the worn components' records do not hold their keys, read live
// 2026-12-14). Put back with keys built again: each piece's default state (laces, hood).
std::vector<WrPiece> g_wrSaved;  // script thread
std::vector<uint32_t> g_wrAdded;  // script thread: items our outfits put on
uint32_t g_wrSavedFor = 0;        // the ped's gender value + 1 the snapshot belongs to

bool WrStart(WrJob j) {
    std::lock_guard lk(g_wrMu);
    if (g_wr.stage != 0)
        return false;
    j.stage = 1;
    g_wr = std::move(j);
    return true;
}

void WrRemove(uintptr_t obj, uint32_t item) {
    uint32_t ecs = 0;
    if (item && Rd(obj + 0x9C, ecs) && ecs)
        reinterpret_cast<WrRemoveItemFn>(g_wrBase + kWr[5].rva)(ecs, item, 0);
}

void WardrobeStep(Handle ped) {
    std::string why;
    if (g_wrChecked == 0 && WrCheck(why)) {  // once, so the log says early whether the wardrobe can work
        // the hand-written key against the builder's for a catalog item (Lucia's socks; computing only)
        bool built = false;
        auto a = WrKey(0x12510F45, kPackBase, 0, &built);
        auto b = a;
        b = {};
        uint32_t it = 0x12510F45, pk = kPackBase;
        std::memcpy(b.data(), &it, 4);
        std::memcpy(b.data() + 4, &pk, 4);
        b[8] = 0x01, b[9] = 0x04, b[10] = 0x0F, b[11] = 0xFF;
        auto hex = [](const std::array<uint8_t, 16>& k) {
            char t[40];
            snprintf(t, sizeof t, "%02X%02X%02X%02X %02X%02X%02X%02X %02X%02X%02X%02X", k[0], k[1], k[2], k[3], k[4],
                     k[5], k[6], k[7], k[8], k[9], k[10], k[11]);
            return std::string(t);
        };
        LOG_I("features: wardrobe: %zu game routines checked, ready (key check: builder %s %s, hand-written %s %s)",
              std::size(kWr), built ? "built" : "did not build", hex(a).c_str(), hex(b).c_str(),
              a == b ? "matches" : "DIFFERS");
    }
    std::lock_guard lk(g_wrMu);
    if (g_wr.stage == 0 || !ped)
        return;
    auto fail = [&](const std::string& msg) {
        LOG_W("features: wardrobe: %s: %s", g_wr.label.c_str(), msg.c_str());
        menu::Notify(g_wr.label + ": " + msg);
        g_wr.stage = 0;
    };
    if (!WrCheck(why))
        return fail(why);
    uintptr_t obj = WrPedObject(ped);
    uint32_t gender = 0;
    if (!obj || !WrGender(obj, gender))
        return fail("your character can't be read");
    double now = core::Host()->Now();
    if (g_wr.stage == 1) {
        int builtCount = 0;
        g_wr.keys.clear();
        for (const WrPiece& p : g_wr.pieces) {
            bool built = false;
            g_wr.keys.push_back(WrKey(p.item, p.pack, gender, &built));
            builtCount += built;
        }
        if (g_wr.keys.empty())
            return fail("nothing to put on");
        LOG_I("features: wardrobe: %s: loading %zu pieces (%d keys from the game's builder, gender %u)",
              g_wr.label.c_str(), g_wr.keys.size(), builtCount, gender);
        g_wr.loaded.assign(g_wr.keys.size(), 0);
        g_wr.t0 = now;
        g_wr.nextAsk = 0;
        g_wr.stage = 2;
        return;
    }
    if (g_wr.stage == 2) {
        bool all = true;
        for (size_t i = 0; i < g_wr.keys.size(); i++)
            if (!g_wr.loaded[i]) {
                if (reinterpret_cast<WrResidentFn>(g_wrBase + kWr[2].rva)(g_wr.keys[i].data()))
                    g_wr.loaded[i] = 1;
                else
                    all = false;
            }
        if (!all && now - g_wr.t0 < 10.0) {
            if (now >= g_wr.nextAsk) {
                g_wr.nextAsk = now + 1.0;
                for (size_t i = 0; i < g_wr.keys.size(); i++)
                    if (!g_wr.loaded[i]) {
                        alignas(16) uint8_t out[16] = {};
                        alignas(16) float pos[4] = {};
                        alignas(16) WrDelegate none[2] = {};
                        reinterpret_cast<WrRequestFn>(g_wrBase + kWr[3].rva)(out, g_wr.keys[i].data(), 0, pos,
                                                                              &none[0], &none[1]);
                    }
            }
            return;
        }
        int missing = 0;
        std::string ids;
        for (size_t i = 0; i < g_wr.keys.size(); i++)
            if (!g_wr.loaded[i]) {
                missing++;
                char t[12];
                snprintf(t, sizeof t, " %08X", g_wr.pieces[i].item);
                ids += t;
            }
        LOG_I("features: wardrobe: %s: %zu of %zu loaded in %.1f s%s%s", g_wr.label.c_str(),
              g_wr.keys.size() - missing, g_wr.keys.size(), now - g_wr.t0, missing ? ", not:" : "", ids.c_str());
        if (g_wr.loadOnly) {
            g_wr.stage = 0;
            return;
        }
        if (missing && !g_wr.restore)  // whole or nothing: nothing has changed yet
            return fail(std::to_string(missing) + " of " + std::to_string(g_wr.keys.size()) +
                        " pieces didn't load for this body, nothing changed");
        g_wr.stage = 3;
        return;
    }
    if (g_wr.stage == 3) {
        // Take off: what an earlier outfit of ours put on, and (an outfit) every clothing piece.
        std::vector<WrWorn> worn;
        if (!WrReadWorn(obj, worn))
            return fail("what you wear can't be read");
        bool ourOn = false;
        for (const WrWorn& w : worn)
            ourOn |= std::find(g_wrAdded.begin(), g_wrAdded.end(), w.item) != g_wrAdded.end();
        if (!g_wr.restore && (!ourOn || g_wrSaved.empty() || g_wrSavedFor != gender + 1)) {
            // you are in your own clothes: they are what "Put My Clothes Back" puts back
            g_wrSaved.clear();
            std::string ids;
            for (const WrWorn& w : worn)
                if (WrIsClothes(w.cat) && w.item &&
                    std::none_of(g_wrSaved.begin(), g_wrSaved.end(), [&](auto& p) { return p.item == w.item; })) {
                    g_wrSaved.push_back({w.item, kPackBase});
                    char t[12];
                    snprintf(t, sizeof t, " %08X", w.item);
                    ids += t;
                }
            g_wrSavedFor = gender + 1;
            g_wrAdded.clear();
            LOG_I("features: wardrobe: your clothes saved (%zu):%s", g_wrSaved.size(), ids.c_str());
        }
        std::vector<uint32_t> off = g_wrAdded;
        for (const WrWorn& w : worn)
            if (WrIsClothes(w.cat) && w.item)
                off.push_back(w.item);
        std::sort(off.begin(), off.end());
        off.erase(std::unique(off.begin(), off.end()), off.end());
        for (uint32_t it : off)
            WrRemove(obj, it);
        g_wrAdded.clear();
        LOG_I("features: wardrobe: %s: %zu pieces taken off", g_wr.label.c_str(), off.size());
        g_wr.waitFrames = 3;  // the game applies removals over the next frames (Kerosene waits 3)
        g_wr.stage = 4;
        return;
    }
    if (g_wr.stage == 4 && --g_wr.waitFrames > 0)
        return;
    int on = 0, refused = 0;
    std::vector<uint32_t> items;
    for (size_t i = 0; i < g_wr.keys.size(); i++) {
        if (!g_wr.loaded[i])
            continue;
        uint64_t lo = 0;
        uint32_t hi = 0;
        std::memcpy(&lo, g_wr.keys[i].data(), 8);
        std::memcpy(&hi, g_wr.keys[i].data() + 8, 4);
        if (CallInt(N_APPLY_ITEM, Args().h(ped).put(lo).put(hi).b(true)) & 0xFF) {
            on++;
            items.push_back(g_wr.pieces[i].item);
            if (!g_wr.restore)
                g_wrAdded.push_back(g_wr.pieces[i].item);
        } else {
            refused++;
        }
    }
    // read back: which pieces are in the look now
    std::vector<WrWorn> worn;
    int inLook = 0;
    if (WrReadWorn(obj, worn))
        for (uint32_t it : items)
            inLook += std::any_of(worn.begin(), worn.end(), [&](const WrWorn& w) { return w.item == it; });
    LOG_I("features: wardrobe: %s: %d put on, %d refused, %d in the look now (%.1f s)", g_wr.label.c_str(), on,
          refused, inLook, now - g_wr.t0);
    menu::Notify(g_wr.label + (on ? ": on" : ": nothing went on") +
                 (refused ? " (" + std::to_string(refused) + " pieces refused)" : ""));
    g_wr.stage = 0;
}

void BuildWardrobeMenu(int page) {
    std::string na = Missing({&N_APPLY_ITEM});
    const char* cur = "";
    for (const Costume& c : Costumes()) {
        if (std::strcmp(cur, c.who) != 0) {
            cur = c.who;
            menu::AddDivider(page, std::string(c.who) + "'s Outfits");
        }
        std::string name = c.name, who = c.who;
        std::vector<WrPiece> pieces = c.pieces;
        menu::AddAction(page, name,
                        "Only for " + who + std::string() + na,
                        [name, who, pieces] {
                            Post([name, who, pieces] {
                                // Who you are: the game's persistent character of your ped (Jason 072B3FF4, Lucia
                                // D058819F). The +0x264 body value is not it (owner as Jason was refused, 2026-12-14).
                                Handle ped = PlayerPed();
                                uint32_t ch = 0;
                                if (ped && N_PERSCHAR_OF_PED.n && N_PERSCHAR_HASH.n)
                                    if (Handle pc = CallHandle(N_PERSCHAR_OF_PED, Args().h(ped)))
                                        ch = uint32_t(CallInt(N_PERSCHAR_HASH, Args().h(pc)));
                                uint32_t gender = 0, raw = 0;
                                uint64_t mi = 0;
                                std::string why;
                                uintptr_t obj = WrCheck(why) ? WrPedObject(ped) : 0;
                                if (obj)
                                    WrGender(obj, gender), Rd(obj + 0x20, mi), Rd(mi + 0x264, raw);
                                LOG_I("features: wardrobe: %s (%s's): you are %08X, body value %08X (gender %u)",
                                      name.c_str(), who.c_str(), ch, raw, gender);
                                const char* me = ch == 0x072B3FF4u ? "Jason" : ch == 0xD058819Fu ? "Lucia" : nullptr;
                                if (!me)
                                    return menu::Notify(name + ": can't tell whether you are Jason or Lucia");
                                if (who != me)
                                    return menu::Notify(name + " is " + who + "'s outfit (you are " + me + ")");
                                WrJob j;
                                j.label = name;
                                j.pieces = pieces;
                                if (!WrStart(j))
                                    menu::Notify("Still changing, wait a moment");
                            });
                        });
    }
    menu::AddDivider(page, "Back to Normal");
    menu::AddAction(page, "Put My Clothes Back", std::string() + na,
                    [] {
                        Post([] {
                            WrJob j;
                            j.label = "Your clothes";
                            j.pieces = g_wrSaved;
                            j.restore = true;
                            if (j.pieces.empty())
                                return menu::Notify("No clothes saved (no outfit put on since the last reload)");
                            if (!WrStart(j))
                                menu::Notify("Still changing, wait a moment");
                        });
                    });
}

void OnFrame(int frame) {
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
    bool changed = wantGod != g_vehGodFx.level || wantSpeed != g_vehSpeedFx.level;
    if ((wantGod || wantSpeed || g_vehGodFx.on || g_vehSpeedFx.on) && (changed || frame % 15 == 0)) {
        Handle veh = PlayerVehicle(ped);
        SyncVeh(g_vehGodFx, wantGod, veh, frame);
        SyncVeh(g_vehSpeedFx, wantSpeed, veh, frame);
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
    TrackerStep(frame);
    AirStep();
    EquipStep();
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
    camera::Tick(inVehicle, core::Host()->Now());
    if (N_GET_ATTR_RANK.n && N_SET_ATTR_RANK.n) {
        double now = core::Host()->Now();
        if (g_reqGymMax.exchange(false))
            GymMax(ped, true);
        else if (g_keepGymMax.load() && now >= g_nextGymCheck) {
            g_nextGymCheck = now + 5.0;
            GymMax(ped, false);
        }
    }
    WalletStep(ped);
    RelStep(core::Host()->Now());
    ProfileStep(core::Host()->Now());
    ShotStep(ped);
    ModelCacheStep(core::Host()->Now());

    if (g_reqHeal.exchange(false)) {
        int max = CallInt(N_GET_ENTITY_MAX_HEALTH, Args().h(ped).b(false));
        if (max > 0 && Call(N_SET_ENTITY_HEALTH, Args().h(ped).i(max).h({}).b(false).b(false)))
            menu::Notify("Health restored");
    }
    if (g_reqTeleport.exchange(false) && g_tp.stage == 0)
        TeleportStart(ped);
    else if (g_tp.stage == 1)
        TeleportStep();
}

// Every running script tick; the work runs once per game frame.
void Tick() {
    g_frameTicks.fetch_add(1, std::memory_order_relaxed);
    double now = core::Host()->Now();
    if (now - g_lastFrameCheck < 0.002)
        return;
    g_lastFrameCheck = now;
    int frame = CallInt(N_GET_FRAME_COUNT, {}, -1);
    int prev = g_frame.load(std::memory_order_relaxed);
    if (frame == prev || frame < 0 || !g_frame.compare_exchange_strong(prev, frame))
        return;
    OnFrame(frame);
}

// ------------------------------------------------------------------ menu
std::string Missing(std::initializer_list<const Nat*> ns) {
    std::string m;
    for (const Nat* n : ns)
        if (!n->n)
            m += (m.empty() ? "" : ", ") + std::string(n->name);
    return m.empty() ? "" : " Unavailable: missing " + m + ".";
}

// One page per class (and Special); filled when opened, so models the game turned out not to have are left out.
void FillVehiclePage(menu::Page& p, const std::string& cls, bool special) {
    p.items.clear();
    std::vector<int> ids;
    for (size_t i = 0; i < g_vehs.size(); ++i) {
        const VehDef& v = g_vehs[i];
        if (special ? !v.special : VehClass(i) != cls)
            continue;
        int8_t st = g_vehState[i].load(std::memory_order_relaxed);
        if (st < 0)
            continue;
        std::string label;
        for (auto& [id, l] : g_vehClasses)
            if (id == v.cls)
                label = l;
        menu::Item it;
        it.label = v.name;
        it.desc = special ? label : std::string("");
        int idx = int(i);
        it.action = [idx] { g_reqSpawn = idx; };
        p.items.push_back(std::move(it));
        ids.push_back(idx);
    }
    if (p.items.empty()) {
        menu::Item it;
        it.label = "Nothing here";
        it.desc = "";
        it.action = [] {};
        p.items.push_back(std::move(it));
    }
    for (size_t k = 0; k < ids.size(); ++k) {
        int idx = ids[k], prev = k ? ids[k - 1] : -1, next = k + 1 < ids.size() ? ids[k + 1] : -1;
        p.items[k].onHover = [idx, prev, next](bool on) {
            if (on) {
                g_previewPrev = prev;
                g_previewNext = next;
                g_previewState = 0;
                g_previewWant = idx;
            } else {
                int e = idx;
                g_previewWant.compare_exchange_strong(e, -1);
            }
        };
    }
}

void BuildSpawnerMenu(int page) {
    if (g_vehs.empty()) {
        menu::AddAction(page, "Unavailable", "The vehicle list did not load.", [] {});
        return;
    }
    int opts = menu::AddPage("Spawn Options", "Spawn Vehicle");
    menu::AddSubmenu(page, "Spawn Options", "", opts);
    menu::AddDivider(page, "Classes");
    for (auto& [id, label] : g_vehClasses) {
        size_t n = std::count_if(g_vehs.begin(), g_vehs.end(), [&](const VehDef& v) { return v.cls == id; });
        if (!n)
            continue;
        int cp = menu::AddPage(label);
        std::string cls = id;
        menu::AddSubmenu(page, label, "", cp).right = [cls] {  // as the page lists them: the game's own class
            int c = 0;
            for (size_t i = 0; i < g_vehs.size(); ++i)
                c += g_vehState[i].load(std::memory_order_relaxed) >= 0 && VehClass(i) == cls;
            return std::to_string(c);
        };
        menu::SetOnEnter(cp, [cls](menu::Page& p) { FillVehiclePage(p, cls, false); });
    }
    menu::AddToggle(opts, "Preview", "", &g_previewOn);
    menu::AddToggle(opts, "Spawn Inside", "", &g_spawnInside);
    menu::AddToggle(opts, "Aircraft In The Air", "", &g_spawnAir);
    menu::AddToggle(opts, "Remove Trackers", "", &g_autoTracker);
    menu::AddToggle(opts, "Delete Previous", "", &g_deletePrev).key =
        "Spawn Vehicle/Delete Previous Spawn";
}

std::atomic<int> g_bankMode{0};  // 0 add, 1 set to

void BuildBankMenu(int page) {
    std::string na = g_money ? "" : " Unavailable: " + g_moneyWhy + ".";
    auto apply = [](int64_t v) {
        bool set = g_bankMode.load() == 1;
        Post([set, v] { menu::Notify(BankChange(set, v)); });
    };
    menu::AddList(page, "Do", std::string() + na, &g_bankMode, {"Add", "Set To"}).noSave = true;
    menu::AddInput(page, "Custom Amount", std::string() + na, kBankCap, "$", [apply](long long v) { apply(v); });
    menu::AddDivider(page, "Amounts");
    const std::pair<const char*, int64_t> presets[] = {{"$10,000", 10000},           {"$100,000", 100000},
                                                       {"$1,000,000", 1000000},     {"$10,000,000", 10000000},
                                                       {"$100,000,000", 100000000}, {"$999,999,999 (Max)", kBankCap}};
    for (auto [label, v] : presets)
        menu::AddAction(page, label, na, [apply, v] { apply(v); });
}

std::atomic<int> g_menuSize{1}, g_menuColour{0};
void ApplyMenuLook() {
    constexpr float sizes[] = {0.85f, 1.0f, 1.2f};
    menu::SetScale(sizes[std::clamp(g_menuSize.load(), 0, 2)]);
    menu::SetColour(g_menuColour.load());
}

std::string OnOff(const std::atomic<bool>& f) { return f.load(std::memory_order_relaxed) ? "On" : "Off"; }

// The pages. Reorganised 2026-12-15 (owner: cluttered). Items keep the ids they had before (Page::key, Item::key), so
// menu.ini and hotkeys.ini from older builds still apply, and an older core can read the files too.
void BuildMenu() {
    // Not tabs, never shown: the switches behind Player > Ignored By and View > First Person, for their hotkeys and
    // saved values. Must come before the tabs: a hotkey fires the first item with its id.
    int hiddenPlayer = menu::AddPage("Player", "Self");
    menu::AddToggle(hiddenPlayer, "Police Ignore You", "", &g_policeIgnore.want);
    menu::AddToggle(hiddenPlayer, "Everyone Ignores You", "", &g_everyoneIgnore.want);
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
    std::string fireNa = g_fireSlot >= 0 ? "" : " Unavailable: " + g_fireWhy + ".";

    // ---- Player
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
        menu::AddDivider(fit, "Bars");
        menu::AddAction(fit, "Max Gym Stats", std::string() +
                        Missing({&N_GET_ATTR_RANK, &N_SET_ATTR_RANK}), [] { g_reqGymMax = true; }).key = "Self/Max Gym Stats";
        menu::AddToggle(fit, "Keep Maxed", "", &g_keepGymMax).key = "Self/Keep Maxed";
        menu::SetOnEnter(fit, [](menu::Page&) { Post([] { FitRefresh(); }); });
        std::string fna = Missing({&N_STAT_GET_INT, &N_PERSCHAR_OF_PED, &N_PERSCHAR_HASH});
        menu::AddDivider(fit, "Phone App");
        auto lvl = [&](const char* label, std::atomic<int>* v, int hi, int which) {
            menu::AddInt(fit, label, "Level in the phone's Fitness app" + fna, v, 1, hi, 1,
                         [v, which] {
                             int x = v->load();
                             Post([x, which] {
                                 FitApply(which == 0 ? x : 0, which == 1 ? x : 0, which == 2 ? x : 0, false);
                             });
                         })
                .noSave = true;
        };
        lvl("Strength", &g_fitStr, 5, 0);
        lvl("Cardio", &g_fitCardio, 4, 1);
        lvl("Focus", &g_fitFocus, 4, 2);
        menu::AddAction(fit, "Max All", std::string() + fna,
                        [] { Post([] { FitApply(0, 0, 0, true); }); });
    }

    // ---- Vehicle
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
    menu::AddDivider(vehicle, "This Vehicle");
    menu::AddToggle(vehicle, "God Mode", std::string() +
                    Missing({&N_GET_VEHICLE_PED_IS_USING, &N_SET_VEHICLE_STRONG}), &g_vehGod);
    menu::AddAction(vehicle, "Repair", std::string() + Missing({&N_SET_VEHICLE_FIXED}), [] { Post(RepairVehicle); });
    menu::AddAction(vehicle, "Unlock", std::string() +
                    Missing({&N_SET_VEHICLE_DOORS_LOCKED, &N_SET_VEHICLE_NEEDS_KEYS}), [] { Post(UnlockVehicle); })
        .key = "Vehicle/Unlock / No Keys";
    menu::AddAction(vehicle, "Remove Tracker", std::string() +
                    Missing({&N_GET_MOD_ITEM_IN_SLOT, &N_REMOVE_MOD_ITEM}), [] { Post(RemoveTracker); });
    menu::AddDivider(vehicle, "Driving");
    menu::AddList(vehicle, "Speed", std::string() +
                  Missing({&N_MODIFY_VEHICLE_TOP_SPEED, &N_SET_VEHICLE_CHEAT_POWER_INCREASE}),
                  &g_vehSpeed, {"Normal", "1.5x", "2x", "3x", "4x", "5x"}).key = "Vehicle/Speed Multiplier";
    menu::AddAction(vehicle, "Boost", std::string() + Missing({&N_GET_ENTITY_SPEED, &N_SET_VEHICLE_FORWARD_SPEED}),
                    [] { Post([] { SetVehicleSpeed(25.0f, false); }); });
    menu::AddAction(vehicle, "Stop", std::string() + Missing({&N_SET_VEHICLE_FORWARD_SPEED}),
                    [] { Post([] { SetVehicleSpeed(0, true); }); });

    // ---- Combat
    int aim = menu::AddPage("Silent Aim"), bones = menu::AddPage("Body Parts", "Bones");
    int boom = menu::AddPage("Explosive Rounds", "Weapons");
    std::string hitNa = Missing({&N_IS_PED_SHOOTING, &N_LOS_PROBE, &N_SHAPE_RESULT});
    menu::AddDivider(combat, "Aiming");
    menu::AddSubmenu(combat, "Silent Aim", std::string() +
                     Missing({&N_NEARBY_PEDS, &N_WORLD_TO_SCREEN, &N_SHOOT_BULLET, &N_IS_PED_SHOOTING}), aim).right =
        [] { return OnOff(g_silentAim); };
    menu::AddToggle(combat, "No Spread", std::string() + fireNa, &g_noSpread);
    menu::AddToggle(combat, "No Recoil", std::string() +
                    Missing({&N_CAM_SHAKE_AMPLITUDE, &N_IS_PED_SHOOTING}), &g_noRecoil);
    menu::AddDivider(combat, "Ammo");
    menu::AddToggle(combat, "Infinite Ammo", std::string() + Missing({&N_SET_PED_INFINITE_AMMO_ALL}), &g_infAmmo.want);
    menu::AddToggle(combat, "No Reload", std::string() + Missing({&N_SET_PED_INFINITE_AMMO_CLIP}),
                    &g_noReload.want);
    menu::AddDivider(combat, "Damage");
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

    // ---- View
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
    menu::AddList(esp, "Style", "", &g_espStyle, {"Skeleton", "Box", "Both", "Off", "Chams"}, [] { menu::Refresh(); });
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
        menu::AddList(cham, "Fighting You", "", &g_chamHostile, kChamColours);
        menu::AddList(cham, "Threats", "", &g_chamThreat, kChamColours);
        menu::AddList(cham, "Everyone Else", "", &g_chamOther, kChamColours);
        menu::AddList(cham, "In Sight", "", &g_chamSeen, kChamColours);
        menu::AddList(cham, "Behind Cover", "", &g_chamHidden, kChamColours);
        menu::AddList(cham, "Downed", "", &g_chamDowned, kChamColours);
        menu::SetOnEnter(cham, [](menu::Page& p) {  // only the colours in use
            const int by = g_chamBy.load();
            menu::ShowOnly(p, [by](const menu::Item& i) {
                if (i.ivalue == &g_chamHostile || i.ivalue == &g_chamThreat || i.ivalue == &g_chamOther)
                    return by == 0;
                if (i.ivalue == &g_chamSeen || i.ivalue == &g_chamHidden)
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
    menu::AddList(cross, "Colour", "", &g_crossColour, kCrossColours);
    menu::AddInt(cross, "Size", "", &g_crossSize, 2, 40);
    menu::AddInt(cross, "Gap", "", &g_crossGap, 0, 20);
    menu::AddInt(cross, "Thickness", "", &g_crossThick, 1, 6);
    menu::AddInt(cross, "Opacity", "", &g_crossAlpha, 10, 100, 10).fmt = "%d%%";
    // No Thermal Vision item: the game's see-through effect only made the picture grainy (owner, 2026-12-15).

    // ---- World
    int weather = menu::AddPage("Weather");
    menu::AddDivider(world, "Travel");
    menu::AddAction(world, "Teleport to Waypoint", std::string() +
                    Missing({&N_IS_WAYPOINT_ACTIVE, &N_GET_WAYPOINT_COORDS, &N_SET_COORDS_HEADING, &N_GET_GROUND_Z}),
                    [] { g_reqTeleport = true; }).key = "Self/Teleport to Waypoint";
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

    // ---- Story
    std::string moneyNa = g_money ? "" : " Unavailable: " + g_moneyWhy + ".";
    int bank = menu::AddPage("Bank Balance");
    menu::AddDivider(story, "Money");
    menu::AddAction(story, "Fill Wallet", "Max $20,000" + moneyNa, [] { Post([] { FillWallet(PlayerPed()); }); });
    menu::AddSubmenu(story, "Bank Balance", std::string() + moneyNa, bank);
    BuildBankMenu(bank);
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

    // ---- Radio
    BuildRadioMenu(radioPage);

    // ---- Settings
    menu::AddDivider(settings, "Menu");
    int keys = menu::AddHotkeysPage();
    menu::AddSubmenu(settings, "Hotkeys", "", keys).right = [] {
        return std::to_string(menu::HotkeyCount());
    };
    menu::AddList(settings, "Menu Size", "", &g_menuSize, {"Small", "Normal", "Large"}, ApplyMenuLook);
    menu::AddList(settings, "Colour", "", &g_menuColour, menu::kColours, ApplyMenuLook);
    menu::AddDivider(settings, "Performance");
    menu::AddAction(settings, "GPU Snapshot", "", [] { menu::Notify("Taking a snapshot"), gpu::RequestSnapshot(); });
    menu::AddAction(settings, "Turn All Jobs On", "", [] {
        try {
            gpu::SetOff({});
            menu::Notify("Everything is drawn again");
        } catch (const std::exception& e) {
            menu::Notify(e.what());
        }
    });
    menu::AddDivider(settings, "About");
    menu::AddAction(settings, "Skyline " SKYLINE_VERSION, "", [] {});
}

}  // namespace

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
    LocateMaskPass();
    InstallFireHook();
    BuildMenu();
    menu::LoadValues(std::wstring(core::Host()->home) + L"settings\\menu.ini");
    station::SetNameOn(g_stationName.load());
    if (probe::Module t; probe::Title(t)) {
        g_pauseBase = t.base;
        radio::SetGamePausedProbe(&GamePausedProbe);
    }
    {  // a core reload keeps Skyline Station if it is in the wheel (the toggle is never saved, so it would start off
       // and the step would take the station out)
        std::string why;
        if (station::Check(why) && station::Published())
            g_stationWant = true;
    }
    menu::LoadHotkeys(std::wstring(core::Host()->home) + L"settings\\hotkeys.ini");
    ApplyMenuLook();
    radio::SetVolume(g_radioVolume.load() / 100.0f);
    radio::SetShuffle(g_radioShuffle.load());
    camera::SetFirstPerson(g_firstPerson.load());
    camera::SetFirstPersonInVehicles(g_firstPersonVeh.load());
    {  // one-time: the single "First Person FOV" (2026-12-14) becomes First Person On Foot
        std::wstring ini = std::wstring(core::Host()->home) + L"settings\\menu.ini";
        if (FILE* f = _wfopen(ini.c_str(), L"rb")) {
            char line[256];
            while (fgets(line, sizeof line, f))
                if (std::strncmp(line, "Visuals/First Person FOV=", 25) == 0 && g_fov[camera::kFpFoot].load() == 0)
                    g_fov[camera::kFpFoot] = std::clamp(atoi(line + 25), 0, 120);
            fclose(f);
        }
    }
    for (int v = 0; v < camera::kFovViews; v++)
        camera::SetFov(camera::FovView(v), g_fov[v].load());
    if (script::Available()) {
        script::SetTick(Tick);
        LOG_I("features: %d/%zu natives resolved, ticking on the script thread", found, std::size(kAll));
    } else {
        LOG_W("features: script thread unavailable, menu items will do nothing");
    }
}

void Shutdown() {
    if (g_fireSlot >= 0)  // the stub stays (loader-owned); our handler goes before the core is unmapped
        core::Host()->HookSetHandler(g_fireSlot, nullptr, nullptr);
    // Undo what is applied (a reloaded core starts with everything off), then stop ticking.
    std::string err;
    bool any = g_clockPaused || g_vehGodFx.on || g_vehSpeedFx.on || g_tp.stage == 1 || g_pv.stage != 0 ||
               !g_highlighted.empty() || g_maskPass;
    for (PedToggle* t : kToggles)
        any |= t->applied;
    if (any && script::Available()) {
        bool ok = script::Run(
            [] {
                Handle ped = PlayerPed();
                for (PedToggle* t : kToggles)
                    if (t->applied && ped) {
                        t->apply(ped, false);
                        t->applied = false;
                    }
                for (VehEffect* e : {&g_vehGodFx, &g_vehSpeedFx})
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
    if (g_maskSlot >= 0)
        core::Host()->HookSetReplace(g_maskSlot, nullptr, nullptr);  // waits until the handler isn't running
    g_maskSlot = -1;
    script::SetPinFilter(nullptr);
    script::SetTick(nullptr);
}

// Research: nearby people with their entity and the parts of their render container (entity +0x28: list at +0x18,
// count +0x1C, array +0x20, part type +0x10; read live 2026-12-13). Only reads.
json NearbyPedsTool() {
    if (!core::g.mcpNativeCalls)
        throw std::runtime_error("native calls are off: set NativeCalls=1 in [MCP] of settings\\skyline.ini");
    if (!g_pedEntityFn)
        throw std::runtime_error("the entity lookup is not available on this build");
    json list = json::array();
    std::string err;
    bool ok = script::Run(
        [&] {
            Handle me = PlayerPed();
            std::vector<Handle> hs;
            NearbyOf(me, hs, 96);
            V3 mine{}, c{};
            CallV3(N_GET_ENTITY_COORDS, Args().h(me).b(true), mine);
            for (Handle h : hs) {
                alignas(16) uint64_t raw[2] = {h.lo, h.hi};
                uint64_t ent = 0, box = 0, arr = 0;
                uint32_t n = 0;
                if (!(CallInt(N_DOES_ENTITY_EXIST, Args().h(h)) & 0xFF) || !(ent = g_pedEntityFn(raw)) ||
                    !CallV3(N_GET_ENTITY_COORDS, Args().h(h).b(true), c))
                    continue;
                json parts = json::object();
                if (Rd(ent + 0x28, box) && Rd(box + 0x1C, n) && Rd(box + 0x20, arr) && n < 64)
                    for (uint32_t i = 0; i < n; ++i) {
                        uint64_t p = 0;
                        uint32_t type = 0;
                        if (Rd(arr + i * 8ull, p) && Rd(p + 0x10, type))
                            parts[std::to_string(type)] = probe::Hex(p);
                    }
                list.push_back({{"entity", probe::Hex(ent)}, {"distance", Dist(mine, c)}, {"parts", parts}});
            }
        },
        3000, err);
    if (!ok)
        throw std::runtime_error(err);
    return {{"peds", list}};
}

// Research: the entity mask of nearby people. channel < 0 reads only, 0-5 marks them, 6 takes the mark off.
const std::vector<ChamSpot>& ChamSpots(int set) { return g_spots[set]; }

ChamLook GetChamLook() {
    ChamLook l;
    l.fill = float(g_chamFill.load()) / 100, l.glow = float(g_chamGlow.load()) / 100, l.glowSize = float(g_chamGlowSize.load());
    l.edge = float(g_chamEdge.load()), l.edgeAlpha = float(g_chamEdgeAlpha.load()) / 100;
    l.spots = float(g_chamSpots.load()) / 100;
    const std::pair<float*, int> colours[] = {{l.hostile, g_chamHostile.load()}, {l.threat, g_chamThreat.load()},
                                              {l.other, g_chamOther.load()},     {l.downed, g_chamDowned.load()},
                                              {l.seen, g_chamSeen.load()},       {l.hidden, g_chamHidden.load()}};
    for (auto& [to, c] : colours)
        std::memcpy(to, kChamRgb[std::clamp(c, 0, 9)], 12);
    l.bySight = g_chamBy.load() == 2;
    return l;
}

json ViewDebug() {
    json cams = json::array(), peds = json::array();
    uint64_t now = gpu::g_frameSeq.load();
    for (uint64_t k = 0; k < 40 && k < now; ++k)
        if (camera::View v; camera::ViewAt(now - k, v))
            cams.push_back({{"seq", v.seq}, {"m", std::vector<float>(v.m, v.m + 16)}, {"fov", v.fov}});
    std::lock_guard<std::mutex> lock(g_espMutex);
    for (const EspBox& b : g_espBoxes)
        peds.push_back({{"top", {b.top.x, b.top.y, b.top.z}}, {"feet", {b.feet.x, b.feet.y, b.feet.z}}, {"m", b.dist}, {"hostile", b.hostile}, {"threat", b.threat}});
    return {{"cams", cams}, {"peds", peds}, {"cam", {g_espCam.x, g_espCam.y, g_espCam.z}}, {"delay", g_viewDelay.load()},
            {"lead", g_presentLead.load()}, {"thread", g_presentThread.load()}, {"dropped", g_maskDropped.load()}, {"spots", g_spots[1].size()}};
}

json PedMaskTool(int channel, float strength, float distance) {
    if (channel == 9) {  // test: the through-wall weight of our marks
        g_glowWeight = std::clamp(strength, 0.0f, 1.0f);
        return {{"weight", g_glowWeight.load()}};
    }
    if (channel == 10) {  // test: camera frames between the mask and its recording
        g_viewDelay = std::clamp(int(strength), 0, 8);
        return {{"delay", g_viewDelay.load()}};
    }
    if (!core::g.mcpNativeCalls)
        throw std::runtime_error("native calls are off: set NativeCalls=1 in [MCP] of settings\\skyline.ini");
    if (!g_pedEntityFn)
        throw std::runtime_error("the entity lookup is not available on this build");
    json list = json::array();
    std::string err;
    bool ok = script::Run(
        [&] {
            if (channel == 7 || channel == 8)
                MaskPass(channel == 7);
            Handle me = PlayerPed();
            std::vector<Handle> hs;
            NearbyOf(me, hs, 96);
            V3 mine{}, c{};
            CallV3(N_GET_ENTITY_COORDS, Args().h(me).b(true), mine);
            for (Handle h : hs) {
                alignas(16) uint64_t raw[2] = {h.lo, h.hi};
                uint64_t ent = 0, box = 0, arr = 0;
                uint32_t n = 0;
                if (!Exists(h) || !(ent = g_pedEntityFn(raw)) || !CallV3(N_GET_ENTITY_COORDS, Args().h(h).b(true), c) ||
                    Dist(mine, c) > distance)
                    continue;
                auto mask = [&]() -> json {
                    if (Rd(ent + 0x28, box) && Rd(box + 0x1C, n) && Rd(box + 0x20, arr) && n < 64)
                        for (uint32_t i = 0; i < n; ++i) {
                            uint64_t p = 0;
                            uint32_t type = 0, a = 0, b = 0, w = 0;
                            if (Rd(arr + i * 8ull, p) && Rd(p + 0x10, type) && type == 9 && Rd(p + 0x30, a) &&
                                Rd(p + 0x20, b) && Rd(p + 0x24, w)) {
                                char t[40];
                                snprintf(t, sizeof t, "%08X %04X w%02X", a, b & 0xFFFF, (w >> 16) & 0xFF);
                                return t;
                            }
                        }
                    return nullptr;
                };
                json before = mask();
                if (channel >= 0 && channel < 6)
                    Call(N_MASK_ADD, Args().h(h).i(channel).f(strength));
                else if (channel == 6)
                    Call(N_MASK_REMOVE, Args().h(h));
                list.push_back({{"m", int(Dist(mine, c))}, {"before", before}, {"after", mask()}});
            }
        },
        3000, err);
    if (!ok)
        throw std::runtime_error(err);
    return {{"pass", g_maskPass}, {"peds", list}};
}

json NearbyVehiclesTool() {
    if (!core::g.mcpNativeCalls)
        throw std::runtime_error("native calls are off: set NativeCalls=1 in [MCP] of settings\\skyline.ini");
    json out;
    std::string err;
    bool ok = script::Run(
        [&] {
            Handle ped = PlayerPed();
            uint64_t arr = 0, count = 0;
            std::vector<Handle> hs = NearbyVehicles(ped, &arr, &count);
            out["array"] = probe::Hex(arr);
            out["count"] = count;
            uint64_t raw[40] = {};
            json rj = json::array();
            if (arr >= 0x10000 && probe::Read(uintptr_t(arr), raw, sizeof raw))
                for (uint64_t q : raw)
                    rj.push_back(probe::Hex(q));
            out["raw_qwords"] = rj;
            json list = json::array();
            float px = 0, py = 0, pz = 0;
            EntityPos(ped, px, py, pz);
            for (Handle h : hs) {
                float x = 0, y = 0, z = 0;
                EntityPos(h, x, y, z);
                char buf[64];
                snprintf(buf, sizeof buf, "h:0x%016llX:0x%016llX", (unsigned long long)h.lo, (unsigned long long)h.hi);
                list.push_back({{"handle", buf},
                                {"model", probe::Hex(EntityModel(h))},
                                {"population_type", CallInt(N_GET_ENTITY_POPULATION_TYPE, Args().h(h), -1)},
                                {"mission_entity", bool(CallInt(N_IS_ENTITY_A_MISSION_ENTITY, Args().h(h)) & 0xFF)},
                                {"is_last_spawned", h == g_lastSpawned},
                                {"distance", std::sqrt((x - px) * (x - px) + (y - py) * (y - py) + (z - pz) * (z - pz))}});
            }
            out["vehicles"] = list;
        },
        3000, err);
    if (!ok)
        out["error"] = err;
    return out;
}

json DeleteVehicleTool(const json& a) {
    if (!core::g.mcpNativeCalls)
        throw std::runtime_error("native calls are off: set NativeCalls=1 in [MCP] of settings\\skyline.ini");
    std::string hs = a.value("handle", "");
    unsigned long long lo = 0, hi = 0;
    if (sscanf(hs.c_str(), "h:0x%llX:0x%llX", &lo, &hi) != 2 || !lo)
        throw std::runtime_error("handle must look like h:0x...:0x... (from vehicles_nearby)");
    json out;
    std::string err;
    bool ok = script::Run(
        [&] {
            Handle v{lo, hi};
            Handle ped = PlayerPed();
            if (!Exists(v)) {
                out["result"] = "no such vehicle";
                return;
            }
            if (PlayerVehicle(ped) == v) {
                out["result"] = "refused: the player is in this vehicle";
                return;
            }
            float px, py, pz, x, y, z;
            if (!EntityPos(ped, px, py, pz) || !EntityPos(v, x, y, z) ||
                (x - px) * (x - px) + (y - py) * (y - py) > 100.0f * 100.0f) {
                out["result"] = "refused: not within 100 m of the player";
                return;
            }
            out["model"] = probe::Hex(EntityModel(v));
            DeleteVehicle(v);
            out["delete_requested"] = true;
            out["note"] = "the game removes it at the end of the frame; check vehicles_nearby (a warning is logged if "
                          "it still exists 10 frames later)";
            LOG_I("features: MCP delete_vehicle %s", hs.c_str());
        },
        3000, err);
    if (!ok)
        out["error"] = err;
    return out;
}

void DrawOverlay(ImDrawList* dl, float w, float h, double now) {
    DrawEspBoxes(dl, w, h, now);
    DrawCrosshair(dl, w, h);
}
bool WantsOverlay() {
    return g_esp.load(std::memory_order_relaxed) || g_espAnimals.load(std::memory_order_relaxed) ||
           (g_silentAim.load(std::memory_order_relaxed) && g_saShowFov.load(std::memory_order_relaxed));
}

json Status() {
    json t = json::object();
    for (PedToggle* x : kToggles)
        t[x->id] = {{"want", x->want.load()}, {"applied", x->applied}};
    t["never_wanted"] = g_neverWanted.load();
    for (VehEffect* e : {&g_vehGodFx, &g_vehSpeedFx})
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
