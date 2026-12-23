#pragma once
// The natives Skyline uses, one line each. Filled in from the database by features::Init.
#include "game/natives.h"

namespace features {

// Slot conventions (checked in game): handles 2 slots, vectors 2 slots (x, y | z), bools/ints 1 slot,
// floats as f32 bits in a slot. Each native's slot count is checked against the database before it is called.
// Every native used here is called the same way by VISE on this build, and the handlers of the ones that index or
// dereference vehicle parts were read in the pristine image (2026-12-12). Not used, on purpose:
// VEHICLE::GET_CLOSEST_VEHICLE crashes in its per-vehicle filter (null component, title+0x4AAD563).
struct Nat {
    const char* name;
    const natives::Native* n = nullptr;
};

// player
inline Nat N_PLAYER_PED_ID{"PLAYER::PLAYER_PED_ID"};
inline Nat N_GET_FRAME_COUNT{"MISC::GET_FRAME_COUNT"};
inline Nat N_SET_ENTITY_INVINCIBLE{"ENTITY::SET_ENTITY_INVINCIBLE"};
inline Nat N_GET_ENTITY_MAX_HEALTH{"ENTITY::GET_ENTITY_MAX_HEALTH"};
inline Nat N_SET_ENTITY_HEALTH{"ENTITY::SET_ENTITY_HEALTH"};
inline Nat N_GET_PLAYER_WANTED_LEVEL{"PLAYER::GET_PLAYER_WANTED_LEVEL"};
inline Nat N_CLEAR_PLAYER_WANTED_LEVEL{"PLAYER::CLEAR_PLAYER_WANTED_LEVEL"};
inline Nat N_SET_PLAYER_WANTED_LEVEL{"PLAYER::SET_PLAYER_WANTED_LEVEL"};
inline Nat N_SET_POLICE_IGNORE_PLAYER{"PLAYER::SET_POLICE_IGNORE_PLAYER"};
inline Nat N_SET_EVERYONE_IGNORE_PLAYER{"PLAYER::SET_EVERYONE_IGNORE_PLAYER"};
inline Nat N_SET_ENTITY_VISIBLE{"ENTITY::SET_ENTITY_VISIBLE"};
inline Nat N_SET_PED_CAN_RAGDOLL{"PED::SET_PED_CAN_RAGDOLL"};
inline Nat N_SET_PED_CONFIG_FLAG{"PED::SET_PED_CONFIG_FLAG"};
inline Nat N_RESTORE_PED_STAMINA{"PED::_RESTORE_PED_STAMINA"};
inline Nat N_SET_STAMINA_DEPLETION{"PED::_SET_STAMINA_DEPLETION_MULTIPLIER"};
inline Nat N_SET_STAMINA_RECHARGE{"PED::_SET_STAMINA_RECHARGE_MULTIPLIER"};

// teleport
inline Nat N_IS_WAYPOINT_ACTIVE{"MAP::IS_WAYPOINT_ACTIVE"};
inline Nat N_GET_WAYPOINT_COORDS{"MAP::_GET_WAYPOINT_COORDS"};
inline Nat N_SET_COORDS_HEADING{"ENTITY::_SET_ENTITY_COORDS_AND_HEADING_NO_OFFSET"};
inline Nat N_GET_ENTITY_HEADING{"ENTITY::GET_ENTITY_HEADING"};
inline Nat N_REQUEST_COLLISION_AT_COORD{"STREAMING::REQUEST_COLLISION_AT_COORD"};
inline Nat N_GET_GROUND_Z{"MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD"};

// vehicle
inline Nat N_DOES_ENTITY_EXIST{"ENTITY::DOES_ENTITY_EXIST"};
inline Nat N_GET_VEHICLE_PED_IS_USING{"PED::GET_VEHICLE_PED_IS_USING"};
inline Nat N_SET_VEHICLE_STRONG{"VEHICLE::SET_VEHICLE_STRONG"};
inline Nat N_SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED{"VEHICLE::SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED"};
inline Nat N_SET_VEHICLE_DEFORMATION_DISABLED{"VEHICLE::_SET_VEHICLE_DEFORMATION_DISABLED"};
inline Nat N_SHIELD_VEHICLE_PROOFS{"VEHICLE::_SHIELD_VEHICLE_PROOFS"};  // inverted: false shields
inline Nat N_SET_VEHICLE_TYRES_CAN_BURST{"VEHICLE::SET_VEHICLE_TYRES_CAN_BURST"};
inline Nat N_SET_VEHICLE_FIXED{"VEHICLE::SET_VEHICLE_FIXED"};
// Flip upright (read offline 2026-12-17, all null-checked): rotation = v3 radians (pitch, roll, yaw), order, bool; on ground =
// vehicle, bool, int, bool (0, 0, 0 = the plain snap) and refuses anything that isn't a vehicle; last vehicle may be empty.
inline Nat N_SET_ENTITY_ROTATION{"ENTITY::SET_ENTITY_ROTATION"};
inline Nat N_VEHICLE_ON_GROUND{"VEHICLE::SET_VEHICLE_ON_GROUND_PROPERLY"};
inline Nat N_ENTITY_UPRIGHT{"ENTITY::GET_ENTITY_UPRIGHT_VALUE"};  // 1 = upright, -1 = on the roof
inline Nat N_LAST_VEHICLE{"PLAYER::GET_PLAYERS_LAST_VEHICLE"};
inline Nat N_SET_VEHICLE_TYRE_FIXED{"VEHICLE::SET_VEHICLE_TYRE_FIXED"};
inline Nat N_SET_VEHICLE_ENGINE_HEALTH{"VEHICLE::SET_VEHICLE_ENGINE_HEALTH"};
inline Nat N_SET_VEHICLE_BODY_HEALTH{"VEHICLE::SET_VEHICLE_BODY_HEALTH"};
inline Nat N_SET_VEHICLE_PETROL_TANK_HEALTH{"VEHICLE::SET_VEHICLE_PETROL_TANK_HEALTH"};
inline Nat N_SET_VEHICLE_DIRT_LEVEL{"VEHICLE::SET_VEHICLE_DIRT_LEVEL"};
// Fuel and nitro (read offline 2026-12-17, null-checked): plain floats in the vehicle's engine part; levels are 0..1 of the
// capacity. _SET_MIN_PETROL_LEVEL_FRACTION doesn't check that part: not used.
inline Nat N_FUEL{"VEHICLE::_GET_VEHICLE_PETROL_CAPACITY_AND_LEVEL"};
inline Nat N_VEH_RPM{"VEHICLE::GET_VEHICLE_ENVEFF_SCALE"};
// Both read offline 2026-12-19: no arguments; the cinematic one asks a static camera object (title+0x4E76200, never null)
inline Nat N_CINEMATIC_CAM{"CAMERA::IS_CINEMATIC_CAM_RENDERING"};
// Read offline 2026-12-19: (handle, relative) -> vector; no entity / no physics = zero; relative = along the entity's own axes (y forward)
inline Nat N_ENTITY_SPEED_VECTOR{"ENTITY::GET_ENTITY_SPEED_VECTOR"};
inline Nat N_CUTSCENE_PLAYING{"ANIMSCENE::_IS_CUTSCENE_PLAYING"};  // misnamed: engine RPM, -1 without engine (speedo.cpp)
inline Nat N_SET_FUEL{"VEHICLE::_SET_PETROL_LEVEL_FRACTION"};
inline Nat N_HAS_NITRO{"VEHICLE::_HAS_NITROUS"};  // capacity > 0
inline Nat N_SET_NITRO{"VEHICLE::_SET_NITROUS_LEVEL"};
inline Nat N_SET_NITRO_CAPACITY{"VEHICLE::_OVERRIDE_NITROUS_CAPACITY"};
inline Nat N_SET_VEHICLE_DOORS_LOCKED{"VEHICLE::SET_VEHICLE_DOORS_LOCKED"};
inline Nat N_SET_VEHICLE_NEEDS_KEYS{"VEHICLE::_SET_VEHICLE_NEEDS_KEYS"};
inline Nat N_SET_VEHICLE_NEVER_UNLOCKS{"VEHICLE::_SET_VEHICLE_NEVER_UNLOCKS"};
inline Nat N_GET_MOD_ITEM_IN_SLOT{"VEHICLE::_GET_CURRENT_MOD_ITEM_IN_SLOT_ON_VEHICLE"};
inline Nat N_REMOVE_MOD_ITEM{"VEHICLE::_REMOVE_MOD_ITEM_FROM_VEHICLE"};
inline Nat N_GET_ENTITY_SPEED{"ENTITY::GET_ENTITY_SPEED"};
inline Nat N_SET_VEHICLE_FORWARD_SPEED{"VEHICLE::SET_VEHICLE_FORWARD_SPEED"};
inline Nat N_MODIFY_VEHICLE_TOP_SPEED{"VEHICLE::MODIFY_VEHICLE_TOP_SPEED"};
inline Nat N_SET_VEHICLE_CHEAT_POWER_INCREASE{"VEHICLE::SET_VEHICLE_CHEAT_POWER_INCREASE"};

// world
inline Nat N_SET_CLOCK_TIME{"CLOCK::SET_CLOCK_TIME"};
inline Nat N_PAUSE_CLOCK{"CLOCK::PAUSE_CLOCK"};
inline Nat N_SET_CURR_WEATHER_STATE{"MISC::SET_CURR_WEATHER_STATE"};

// weapons
inline Nat N_SET_PED_INFINITE_AMMO_ALL{"WEAPON::_SET_PED_INFINITE_AMMO_ALL"};
inline Nat N_SET_PED_INFINITE_AMMO_CLIP{"WEAPON::_SET_PED_INFINITE_AMMO_CLIP"};

// vehicle spawner
inline Nat N_GET_PED_NEARBY_VEHICLES{"PED::GET_PED_NEARBY_VEHICLES"};
inline Nat N_GET_ENTITY_MODEL{"ENTITY::GET_ENTITY_MODEL"};
inline Nat N_GET_ENTITY_COORDS{"ENTITY::GET_ENTITY_COORDS"};
inline Nat N_IS_MODEL_VALID{"STREAMING::IS_MODEL_VALID"};
inline Nat N_IS_MODEL_A_VEHICLE{"STREAMING::IS_MODEL_A_VEHICLE"};

// Model type queries (null-checked model lookup, then the type byte; read 2026-12-12).
inline Nat N_IS_MODEL_A_BOAT{"VEHICLE::IS_THIS_MODEL_A_BOAT"};
inline Nat N_IS_MODEL_A_HELI{"VEHICLE::IS_THIS_MODEL_A_HELI"};
inline Nat N_IS_MODEL_A_PLANE{"VEHICLE::IS_THIS_MODEL_A_PLANE"};
inline Nat N_IS_MODEL_A_BICYCLE{"VEHICLE::IS_THIS_MODEL_A_BICYCLE"};
inline Nat N_IS_MODEL_A_BIKE{"VEHICLE::IS_THIS_MODEL_A_BIKE"};
  // vehicle type 7 or 8 (read 2026-12-20, same lookup)
inline Nat N_REQUEST_MODEL{"STREAMING::REQUEST_MODEL"};
inline Nat N_HAS_MODEL_LOADED{"STREAMING::HAS_MODEL_LOADED"};
inline Nat N_SET_MODEL_AS_NO_LONGER_NEEDED{"STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED"};
inline Nat N_SET_ENTITY_AS_MISSION_ENTITY{"ENTITY::SET_ENTITY_AS_MISSION_ENTITY"};
inline Nat N_TASK_WARP_PED_INTO_VEHICLE{"TASK::TASK_WARP_PED_INTO_VEHICLE"};
inline Nat N_SET_VEHICLE_ENGINE_ON{"VEHICLE::SET_VEHICLE_ENGINE_ON"};
inline Nat N_DELETE_ENTITY_DEFERRED{"ENTITY::_DELETE_ENTITY_DEFERRED"};
inline Nat N_GET_ENTITY_POPULATION_TYPE{"ENTITY::GET_ENTITY_POPULATION_TYPE"};  // bits 18-21 of [e+0xE8], mapped
inline Nat N_IS_ENTITY_A_MISSION_ENTITY{"ENTITY::IS_ENTITY_A_MISSION_ENTITY"};  // ([e+0xE8] & 0x380000) == 0x180000

// Read offline (2026-12-12): camera getters only read the camera (rot: 1 int order -> v3 radians, checked live);
// gravity sets a flag on the physics block (null-checked); force HD sets a bit on the vehicle draw component and
// IS_VEHICLE_HIGH_DETAIL reads one (both null-checked). Not used: REQUEST_VEHICLE_HIGH_DETAIL_MODEL (writes through an
// unchecked component lookup) and SET_ENTITY_COLLISION (on vehicles it takes the same per-script lock as
// FREEZE_ENTITY_POSITION, which hung the game on the player).
// SET_ENTITY_COMPLETELY_DISABLE_COLLISION (2026-12-13) skips that lock: it goes straight to title+0x20833E0 (null-
// checked; on vehicles it writes component 0x32 only after title+0x4ED28B0 confirmed that same component).
// SET_ENTITY_ALPHA keeps the alpha value only for entity types 2 and 4: on vehicles only 0 (invisible) does anything.
inline Nat N_DISABLE_COLLISION{"ENTITY::SET_ENTITY_COMPLETELY_DISABLE_COLLISION"};  // h, toggle, keep physics
inline Nat N_CAM_COORD{"CAMERA::GET_FINAL_RENDERED_CAM_COORD"};

// Stored vehicle states (read offline 2026-12-13): one global list, count title+0xA4B9C2C, entry pointers
// title+0xA4B9C30. Entry: +0x00 flags (bit 32 = kept: only those can be released), +0x10 id (dword), +0x1C model
// (joaat), +0x20/+0x28 part hashes, +0x30/+0x38 paint records, +0x60 plate (8 chars).
// _ADD_VEHICLE_TO_STORED_VEHICLES (title+0x4ABDBB0): null-checked, appends a kept entry (flags 0x1FFFFFFFF) through
// title+0x594B040 and returns its id (0 = refused). _RELEASE_KEPT_VEHICLE_STATE (title+0x24EF5C0): removes the entry
// with that id only if it is kept. _EQUIP_VEHICLE_SETUP_FORCED (title+0x4AB6070): null-checked, applies the state with
// that id to the vehicle (title+0x57DFE60), reading the entry only; its third argument clears an in-use flag on a
// baked setup with that id (we pass -1, none).
inline Nat N_SET_OWNED_BY_PLAYER{"VEHICLE::SET_VEHICLE_HAS_BEEN_OWNED_BY_PLAYER"};

// Relationship (read offline 2026-12-13): object [title+0xA94B7A8]: +0x17C value (int 0..100), +0x188 high bound,
// +0x18C low bound, +0x190 / +0x191 "no changes" bytes, +0x194 state (grade). _SET_RELATIONSHIP_VALUE(points, reason)
// (title+0x2851BD0) null-checks the object, does nothing while +0x190 or +0x191 is set, clamps to [low, high].
// _SET_RELATIONSHIP_STATE (title+0x2853590) has the same gates. _GET_RELATIONSHIP_VALUE returns float(+0x17C).
inline Nat N_GET_RELATIONSHIP{"PLAYER::_GET_RELATIONSHIP_VALUE"};

// ESP / silent aim (read offline 2026-12-13). GET_PED_NEARBY_PEDS (title+0x4BEAD50) allocates a new managed script
// array and writes its pointer to arg 1's first cell: {.., +0x10 count, .., +0x28 16-byte handles} (layout per
// Kerosene src/game.cpp, MIT). Copied at once, never kept. GET_SCREEN_COORD_FROM_WORLD_COORD(v3, float*, float*) -> bool.
// GET_PED_BONE_COORDS(ped, joaat(bone name), v3 offset) -> v3: bone ids are joaat("skel_head") etc. (checked live:
// GTA V's numeric ids return the entity position); it reads the skeleton component unchecked, see PedHasSkeleton.
// IS_PED_IN_COMBAT / _DEAD_OR_DYING / _A_PLAYER / _INCAPACITATED are null-checked. SHOOT_SINGLE_BULLET_BETWEEN_COORDS
// (v3 from, v3 to, damage, perfect, weapon, owner, audible, speed, invisible): weapon info looked up and checked.
inline Nat N_NEARBY_PEDS{"PED::GET_PED_NEARBY_PEDS"};
inline Nat N_WORLD_TO_SCREEN{"GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD"};
inline Nat N_BONE_COORDS{"PED::GET_PED_BONE_COORDS"};
inline Nat N_IN_COMBAT{"PED::IS_PED_IN_COMBAT"};
inline Nat N_DEAD_OR_DYING{"PED::IS_PED_DEAD_OR_DYING"};
inline Nat N_IS_PED_PLAYER{"PED::IS_PED_A_PLAYER"};

// _IS_INCAPACITATED(ped, false, false) (title+0x4F8BE40): the incapacitated task (0x13F) runs and the recovery one
// (0x12C) doesn't. IS_PED_INCAPACITATED reads a flag that was set on standing, fighting peds (owner, 2026-12-13).
inline Nat N_INCAPACITATED{"PED::_IS_INCAPACITATED"};

// _IN_DOWNED_MOTION_STATE (title+0x4BE8760, null-checked); _GET_PED_HEALTH_STATE (a byte per entity index,
// title+0x4E23950; values not mapped yet, logged on change). IS_PED_IN_WRITHE is NOT used: unchecked lookup.
inline Nat N_DOWNED_MOTION{"PED::_IN_DOWNED_MOTION_STATE"};

// Threat signals (all read offline 2026-12-13, pointers checked): relationship group (title+0x21454B0), armed
// (title+0x4AA7FF0), suspicion of the player (title+0x4516250, float), alerted (title+0x3EA0360).
inline Nat N_REL_GROUP{"PED::GET_PED_RELATIONSHIP_GROUP_HASH"};
inline Nat N_IS_ARMED{"WEAPON::IS_PED_ARMED"};
inline Nat N_SUSPICION{"PLAYER::_GET_SUSPICION_LEVEL_OF_PED"};
inline Nat N_ALERTED{"PED::_IS_PED_ALERTED"};

// The game's entity highlight (entity, on, colour): null-checked (title+0x3C25010 -> title+0xD0F1E0, priority 5).
// The colour is ONE global for every highlight (title+0x35D52D0 stores it at title+0x6B531E0).
// Entity mask (what Focus glows with; read offline 2026-12-15): both look the entity up null-checked, take the lock
// title+0x8528380 themselves; channel 0-5, strength clamped to 0..1.
inline Nat N_MASK_ADD{"GRAPHICS::_ADD_ENTITY_TO_ENTITY_MASK_WITH_INTENSITY"};
inline Nat N_MASK_REMOVE{"GRAPHICS::_REMOVE_ENTITY_FROM_ENTITY_MASK"};

// GTA V's SET_SEETHROUGH: starts / stops postfx 0x26B87DAC (title+0x3C236B0), no entity; game scripts use it.
inline Nat N_IS_ANIMAL{"ENTITY::GET_IS_ANIMAL"};
inline Nat N_IS_PREDATOR{"ENTITY::GET_IS_PREDATOR"};
inline Nat N_IS_DANGEROUS{"ENTITY::_GET_IS_DANGEROUS_ANIMAL"};

// Gym stats = ped attribute ranks (index 0 health, 1 stamina, 3 special ability = Focus; Kerosene asplayer.cpp, after
// VIper). Read offline: ped and index (< 37) checked, attribute null-checked, rank clamped to the attribute's max
// (title+0x18AF670). Live 2026-12-13: player 65/65/50; 999 reads back 100.
inline Nat N_GET_ATTR_RANK{"ATTRIBUTE::GET_ATTRIBUTE_RANK"};
inline Nat N_SET_ATTR_RANK{"ATTRIBUTE::SET_ATTRIBUTE_BASE_RANK"};

// The player's radio (read offline 2026-12-14): all three read the radio manager [title+0xAB5CDF8] unchecked, then the
// player's own emitter or the vehicle radio, null-checked (title+0x643DB0 / +0x643E10 / +0x4FD4560). Off/on send the
// game's category-8 radio message; the station hash is 0 while the radio is off.
inline Nat N_RADIO_STATION{"AUDIO::_GET_PLAYER_RADIO_STATION_HASH"};

// wardrobe (handlers read offline 2026-12-14; see the wardrobe section)
inline Nat N_APPLY_ITEM{"INVENTORY::_APPLY_INVENTORY_ITEM_TO_PED"};
inline Nat N_REMOVE_KIT{"PED::_REMOVE_OUTFIT_KIT_FROM_PED"};

// _GET_ENTITY_RADIO_IS_ON(entity, raw) (read offline 2026-12-14): entity and vehicle audio entity null-checked
// (title+0x350170, +0x1BE5130); raw = true returns the vehicle audio entity's radio-on byte +0x3D7. The station hash
// above keeps the last station after the radio is switched off (owner), so this decides "on".
inline Nat N_ENTITY_RADIO_ON{"AUDIO::_GET_ENTITY_RADIO_IS_ON"};
inline Nat N_PERSCHAR_OF_PED{"PERSCHAR::_GET_PERSCHAR_INDEX_FROM_PED_INDEX"};  // handlers + callees read offline,
inline Nat N_PERSCHAR_HASH{"PERSCHAR::_GET_PERSCHAR_INFO_HASH"};                // null-checked; live on Lucia: D058819F
inline Nat N_SET_VELOCITY{"ENTITY::SET_ENTITY_VELOCITY"};  // handler title+0x3C14F10 read: entity + component null-checked
inline Nat N_STAT_GET_INT{"STATS::STAT_ID_GET_INT"};  // handler + impl title+0xCA3540 read offline: unknown id -> false
inline Nat N_STAT_SET_INT{"STATS::STAT_ID_SET_INT"};  // handler read offline, set live: applied a frame later
inline Nat N_LOADING_SCREEN{"DLC::GET_IS_LOADING_SCREEN_ACTIVE"};  // handlers read offline: no arguments, plain getters
inline Nat N_FADED_IN{"CAMERA::IS_SCREEN_FADED_IN"};
inline Nat N_HEALTH_STATE{"PED::_GET_PED_HEALTH_STATE"};
inline Nat N_GET_ENTITY_HEALTH{"ENTITY::GET_ENTITY_HEALTH"};

// GET_ENTITY_TYPE: title+0x5DAB0D0 -> +0x10C8610, null-checked; 1 ped, 2 vehicle, 3 object (internal 3/2/4)
inline Nat N_ENTITY_TYPE{"ENTITY::GET_ENTITY_TYPE"};
inline Nat N_SHOOT_BULLET{"MISC::SHOOT_SINGLE_BULLET_BETWEEN_COORDS"};

// (amplitude) -> title+0x3CDDB90: the gameplay camera [title+0x99FECE8] (read unchecked: we check it) sets +0x30 of
// each of its active shakes (count +0x244, array +0x248, entries null-checked).
inline Nat N_CAM_SHAKE_AMPLITUDE{"CAMERA::SET_GAMEPLAY_CAM_SHAKE_AMPLITUDE"};
inline Nat N_SET_RELATIONSHIP{"PLAYER::_SET_RELATIONSHIP_VALUE"};
inline Nat N_SET_RELATIONSHIP_STATE{"PLAYER::_SET_RELATIONSHIP_STATE"};

// Criminal profile ("temperament"): per story character, keyed joaat("jason") / joaat("lucia"); the lookup
// (title+0x1B36C20) reads [title+0xA94B7A8] without a null check (we check it), the setters write a found entry only:
// +0x144 score (float), +0x148 condition (3 = Irredeemable).
inline Nat N_GET_TEMPERAMENT{"PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_VALUE"};
inline Nat N_SET_TEMPERAMENT{"PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_VALUE"};
inline Nat N_GET_TEMPERAMENT_LEVEL{"PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_LEVEL"};
inline Nat N_GET_TEMPERAMENT_COND{"PLAYER::_GET_STORY_CHARACTER_TEMPERAMENT_CONDITION"};
inline Nat N_SET_TEMPERAMENT_COND{"PLAYER::_SET_STORY_CHARACTER_TEMPERAMENT_CONDITION"};
inline Nat N_ADD_STORED_VEHICLE{"VEHICLE::_ADD_VEHICLE_TO_STORED_VEHICLES"};
inline Nat N_RELEASE_KEPT_STATE{"VEHICLE::_RELEASE_KEPT_VEHICLE_STATE"};
inline Nat N_EQUIP_SETUP_FORCED{"VEHICLE::_EQUIP_VEHICLE_SETUP_FORCED"};

// Fits one part (item hash). title+0x4ABE000: reads the mods component unchecked when the hash is a known part, so
// it is called only after VehHasMods. _IS_MOD_INSTALLED_ON_VEHICLE is null-checked (title+0x3817CB0).
inline Nat N_ADD_MOD_ITEM{"VEHICLE::_ADD_MOD_ITEM_TO_VEHICLE"};
inline Nat N_IS_MOD_INSTALLED{"VEHICLE::_IS_MOD_INSTALLED_ON_VEHICLE"};

// Focus = the player's special ability, slot 0 (Kerosene, MIT: in game the bar stayed full through 45 s).
// Read offline 2026-12-13: (ped, slot[, float, bool, bool]); the ped lookups are null-checked (title+0x504FD40,
// title+0x1248370) and slot indexes the ped's ability table (+0x70) with a null check on the entry.
inline Nat N_ABILITY_ENABLED{"PLAYER::IS_SPECIAL_ABILITY_ENABLED"};
inline Nat N_ABILITY_CHARGE{"PLAYER::_CHANGE_PED_SPECIAL_ABILITY_METER"};
inline Nat N_ABILITY_METER{"PLAYER::_GET_PLAYER_SPECIAL_ABILITY_METER"};

// Weapons (read offline 2026-12-13, all ped lookups null-checked; layouts as Kerosene calls them, checked in game
// there): GET_SHAPE_TEST_RESULT writes the end point and normal with aligned 16-byte stores (title+0x1ABA1A0).
inline Nat N_IS_PED_SHOOTING{"PED::IS_PED_SHOOTING"};
inline Nat N_LOS_PROBE{"SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE"};  // v3 from, v3 to, flags, ignore, 7
inline Nat N_SHAPE_RESULT{"SHAPETEST::GET_SHAPE_TEST_RESULT"};  // id, int* hit, v3* end, v3* normal, handle* ent, bool
inline Nat N_ADD_EXPLOSION{"FIRE::ADD_EXPLOSION"};  // v3, type, scale, audible, invisible, shake
inline Nat N_GET_CURRENT_WEAPON{"WEAPON::GET_CURRENT_PED_WEAPON"};  // ped, Hash*, int, bool
inline Nat N_AMMO_TYPE{"WEAPON::GET_PED_AMMO_TYPE_FROM_WEAPON"};  // ped, weapon
inline Nat N_MAX_AMMO{"WEAPON::GET_MAX_AMMO"};  // ped, int*, weapon
inline Nat N_SET_AMMO_BY_TYPE{"WEAPON::SET_PED_AMMO_BY_TYPE"};  // ped, ammo type, amount, int
inline Nat N_IS_ENTITY_A_PED{"ENTITY::IS_ENTITY_A_PED"};

// Null-checked, acts only on helicopter-type vehicles (type byte +0xFA = 1, 5 or 6), read offline 2026-12-13.
inline Nat N_HELI_BLADES_FULL{"VEHICLE::SET_HELI_BLADES_FULL_SPEED"};

// The game's vehicle class: model info +0x3DA & 0x1F through the null-checked model lookup title+0xBF810 (read
// offline 2026-12-13). Numbers follow GTA V's order; mapping below from all 293 catalog models in game.
inline Nat N_VEH_CLASS_FROM_NAME{"VEHICLE::GET_VEHICLE_CLASS_FROM_NAME"};
inline Nat N_CAM_ROT{"CAMERA::GET_FINAL_RENDERED_CAM_ROT"};
inline Nat N_SET_HAS_GRAVITY{"ENTITY::SET_ENTITY_HAS_GRAVITY"};
inline Nat N_SET_FORCE_HD{"VEHICLE::SET_FORCE_HD_VEHICLE"};
inline Nat N_IS_VEH_HD{"VEHICLE::IS_VEHICLE_HIGH_DETAIL"};
inline Nat N_CREATE_VEHICLE_ASYNC{"VEHICLE::_CREATE_VEHICLE_FROM_SETUP_ASYNC"};  // 14 cells -> task
inline Nat N_DELETE_VEHICLE{"VEHICLE::DELETE_VEHICLE"};  // (Handle* aligned 16, zeroed): no script-owner gate
inline Nat N_SET_ENTITY_ALPHA{"ENTITY::SET_ENTITY_ALPHA"};      // (h, alpha 0..255, b skin): null-checked
inline Nat N_RESET_ENTITY_ALPHA{"ENTITY::RESET_ENTITY_ALPHA"};
inline Nat N_SET_ENTITY_HEADING{"ENTITY::SET_ENTITY_HEADING"};  // radians; |h| > 8*pi is ignored

inline Nat N_APPLY_FORCE{"ENTITY::APPLY_FORCE_TO_ENTITY"};  // (entity, type, v3 force, v3 offset, bone, local dir, ..., 13 slots); null-checked
inline Nat N_IN_AIR{"ENTITY::IS_ENTITY_IN_AIR"};
inline Nat N_PED_FALLING{"PED::IS_PED_FALLING"};
inline Nat N_ON_FOOT{"PED::IS_PED_ON_FOOT"};
inline Nat N_PED_RAGDOLL{"PED::IS_PED_RAGDOLL"};
inline Nat N_CLIMBING{"PED::IS_PED_CLIMBING"};
inline Nat N_VAULTING{"PED::IS_PED_VAULTING"};
inline Nat N_SPRINTING{"TASK::IS_PED_SPRINTING"};
inline Nat N_RUNNING{"TASK::IS_PED_RUNNING"};
inline Nat N_WALKING{"TASK::IS_PED_WALKING"};
inline Nat N_FORWARD_VECTOR{"ENTITY::GET_ENTITY_FORWARD_VECTOR"};
// (entity) -> world angular velocity in DEGREES per second, z + = turning left (title+0x3C2FA50: entity + collider
// null-checked, read offline; units measured live 2026-12-22: the sum of z over 8 s = the heading's change, 3.09 vs 3.1 deg)
inline Nat N_ROTATION_VELOCITY{"ENTITY::GET_ENTITY_ROTATION_VELOCITY"};
inline Nat N_CLEAR_TASKS_NOW{"TASK::CLEAR_PED_TASKS_IMMEDIATELY"};
inline Nat N_JUMPING{"PED::IS_PED_JUMPING"};
inline Nat N_SWIMMING{"PED::IS_PED_SWIMMING"};
inline Nat N_UNDERWATER{"PED::IS_PED_SWIMMING_UNDER_WATER"};
inline Nat N_MOVE_RATE{"PED::SET_PED_MOVE_RATE_OVERRIDE"};  // rate clamped by the game to 0..1.15
inline Nat N_CAN_KNOCK_OFF{"PED::SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE"};  // 0 default, 1 never (3 bits at comp +0xB08, <= 4)
inline Nat N_REDUCE_GRIP{"VEHICLE::SET_VEHICLE_REDUCE_GRIP"};  // bit 5 of [comp+0xFC]
inline Nat N_PRESSING_HORN{"PED::_IS_PED_PRESSING_HORN"};
inline Nat N_ARMOUR_MAX{"PED::_GET_PED_MAX_ARMOUR_ON_BODY_PART"};  // -1 when the ped has no armour there (no vest)
inline Nat N_ARMOUR_GET{"PED::_GET_PED_ARMOUR_ON_BODY_PART"};
inline Nat N_ARMOUR_SET{"PED::_FORCE_SET_PED_ARMOUR_ON_BODY_PART"};  // (ped, value, part, flag)
inline Nat N_PED_DENSITY{"PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME"};
inline Nat N_SCENARIO_DENSITY{"PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME"};
inline Nat N_VEH_DENSITY{"VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME"};
inline Nat N_RANDOM_VEH_DENSITY{"VEHICLE::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME"};
inline Nat N_PARKED_DENSITY{"VEHICLE::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME"};
inline Nat N_CAN_BE_DAMAGED{"ENTITY::SET_ENTITY_CAN_BE_DAMAGED"};
inline Nat N_GIVE_WEAPON{"WEAPON::_GIVE_WEAPON_TO_PED_WITH_OPTIONS"};  // async: returns a task (vehicle_create.cpp StartGive)
inline Nat N_SET_CURRENT_WEAPON{"WEAPON::SET_CURRENT_PED_WEAPON"};  // (ped, weapon, equip now, 0, false, false, 0)
inline Nat N_CARRYING_WEAPON{"WEAPON::IS_PED_CARRYING_WEAPON"};  // on the body (the wheel's places)
inline Nat N_HAS_WEAPON{"WEAPON::HAS_PED_GOT_WEAPON"};
inline Nat N_WEAPON_VALID{"WEAPON::IS_WEAPON_VALID"};
inline Nat N_FREE_AIMING{"PLAYER::IS_PLAYER_FREE_AIMING"};
inline Nat N_RELOADING{"PED::IS_PED_RELOADING"};
inline Nat N_DISCHARGE{"WEAPON::_DISCHARGE_PED_WEAPON"};  // starts the ped's own use-weapon task with the equipped weapon (title+0x4AB6B40, null-checked)
inline Nat N_CREATE_WEAPON_OBJECT{"WEAPON::_CREATE_WEAPON_OBJECT_ASYNC"};  // 0x90-byte request + cancel + task token (StartWeaponObject)
inline Nat N_DELETE_OBJECT{"OBJECT::DELETE_OBJECT"};  // (Object*): title+0x19BAF90 resolves it, clears the handle when gone
inline Nat N_MOD_SLOTS{"VEHICLE::_GET_MOD_SLOTS_FOR_VEHICLE"};  // (veh, &array): title+0x4AAFF30 -> title+0x3816DB0, both null-checked; writes a new game array of slot hashes
// (veh, slot, &array of shop types, &array): what those shops sell for the vehicle in that slot. title+0x4AB0790 -> title+0x3817A10 ->
// title+0x32ECB40, null-checked: a part has 44 bits (which shops sell it) and is listed when it shares one with the wanted ones.
inline Nat N_MOD_ITEMS_FOR_SLOT{"VEHICLE::_GET_MOD_ITEMS_FOR_SLOT"};
inline Nat N_MOD_ITEM_SLOT{"VEHICLE::_GET_VEHICLE_MOD_ITEM_SLOT"};  // (part) -> its slot, -1 = not a part (title+0x4AAADF0, catalog lookup only)
inline Nat N_PAINT_RGB{"VEHICLE::_GET_PURCHASABLE_PAINT_RGB"};  // (part, &r, &g, &b) -> it is a paint (title+0x4AADA80, null-checked)
// A car you own is a record in the game's list of stored vehicles, and the save holds that list. The second makes the
// record again from the vehicle (parts, plate, paint, condition): title+0x4A98D00, vehicle null-checked, an unknown id
// is refused. Its last argument keeps or drops the "detailed" part: pass what the first one says.
inline Nat N_STATE_DETAILED{"VEHICLE::_GET_STORED_VEHICLE_STATE_DETAILED"};
inline Nat N_UPDATE_KEPT_STATE{"VEHICLE::_UPDATE_KEPT_VEHICLE_STATE"};

inline Nat* kAll[] = {&N_PLAYER_PED_ID,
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
               &N_SET_ENTITY_ROTATION,
               &N_VEHICLE_ON_GROUND,
               &N_ENTITY_UPRIGHT,
               &N_LAST_VEHICLE,
               &N_SET_VEHICLE_ENGINE_HEALTH,
               &N_SET_VEHICLE_BODY_HEALTH,
               &N_SET_VEHICLE_PETROL_TANK_HEALTH,
               &N_SET_VEHICLE_DIRT_LEVEL,
               &N_FUEL,
               &N_VEH_RPM, &N_CINEMATIC_CAM, &N_CUTSCENE_PLAYING, &N_ENTITY_SPEED_VECTOR,
               &N_SET_FUEL,
               &N_HAS_NITRO,
               &N_SET_NITRO,
               &N_SET_NITRO_CAPACITY,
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
               &N_STAT_SET_INT,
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
               &N_IS_MODEL_A_BIKE,
               &N_SET_ENTITY_ALPHA,
               &N_RESET_ENTITY_ALPHA,
               &N_SET_ENTITY_HEADING,
               &N_APPLY_FORCE,
               &N_ROTATION_VELOCITY,
               &N_IN_AIR,
               &N_PED_FALLING,
               &N_ON_FOOT,
               &N_PED_RAGDOLL,
               &N_CLIMBING,
               &N_VAULTING,
               &N_SPRINTING,
               &N_RUNNING,
               &N_WALKING,
               &N_FORWARD_VECTOR,
               &N_CLEAR_TASKS_NOW,
               &N_JUMPING,
               &N_SWIMMING,
               &N_UNDERWATER,
               &N_MOVE_RATE,
               &N_CAN_KNOCK_OFF,
               &N_REDUCE_GRIP,
               &N_PRESSING_HORN,
               &N_ARMOUR_MAX,
               &N_ARMOUR_GET,
               &N_ARMOUR_SET,
               &N_PED_DENSITY,
               &N_SCENARIO_DENSITY,
               &N_VEH_DENSITY,
               &N_RANDOM_VEH_DENSITY,
               &N_PARKED_DENSITY,
               &N_CAN_BE_DAMAGED,
               &N_GIVE_WEAPON,
               &N_SET_CURRENT_WEAPON,
               &N_CARRYING_WEAPON,
               &N_HAS_WEAPON,
               &N_WEAPON_VALID,
               &N_FREE_AIMING,
               &N_RELOADING,
               &N_DISCHARGE,
               &N_CREATE_WEAPON_OBJECT,
               &N_DELETE_OBJECT,
               &N_MOD_SLOTS,
               &N_MOD_ITEMS_FOR_SLOT,
               &N_MOD_ITEM_SLOT,
               &N_PAINT_RGB,
               &N_STATE_DETAILED,
               &N_UPDATE_KEPT_STATE};

}  // namespace features
