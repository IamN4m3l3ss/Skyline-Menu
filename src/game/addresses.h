#pragma once
// Every address in the game that Skyline uses, by name. Where they are is in db/addresses-<version>.json, made and checked by
// tools/addresses.py; a new game version needs a new file there, not a change here.
// Each one is checked once at startup: the shipped bytes must be the expected ones, and so must the bytes in memory. One that
// isn't right stays empty (`at` is 0) and says why; whatever needs it is unavailable then.
#include <nlohmann/json.hpp>

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

struct Address {
    explicit Address(const char* n) : name(n), next(first) { first = this; }
    explicit operator bool() const { return at != 0; }
    template <class F> F as() const { return reinterpret_cast<F>(at); }

    const char* name;
    uintptr_t at = 0;
    // Where our hook goes: the entry, or some instructions further on where another mod is known to hook the entry itself
    // (VISE's script extender takes the first 19 bytes of the interpreter). Both fit then, in any order.
    uintptr_t HookAt() const { return at + skip; }
    uint32_t skip = 0;
    bool hooked = false;          // our own jump is there already (left by a core before this one)
    bool shared = false;          // another mod's jump is at the entry
    std::vector<uint8_t> bytes;   // the shipped bytes from the entry on (functions)
    std::string why = "the address list is not loaded";
    Address* next;
    static inline Address* first = nullptr;
};

namespace addr {

// The list db\<kind>*.json made for the running version of the game; null with the reason if there is none.
nlohmann::json ListForThisGame(const wchar_t* kind, std::string& why);
bool Init();  // once, after the game is mapped; false: no list for this game version
bool Need(std::initializer_list<const Address*> all, std::string& why);  // false: the first missing one's reason

// functions
inline Address callback_copy{"callback_copy"};  // copies a 16-byte callback
inline Address callback_destroy{"callback_destroy"};  // does nothing
inline Address camera_frame_copy{"camera_frame_copy"};  // (to, from)
inline Address camera_update{"camera_update"};  // slot 5 of camera_vtable, the only caller of the switch
inline Address camera_view_switch{"camera_view_switch"};  // first / third person switch of the on-foot camera
inline Address clothing_key{"clothing_key"};  // (out, item, gender, pack)
inline Address clothing_loaded{"clothing_loaded"};
inline Address clothing_remove{"clothing_remove"};  // (entity handle, item, 0)
inline Address clothing_request{"clothing_request"};
inline Address currency_definition{"currency_definition"};
inline Address current_script_id{"current_script_id"};  // its thread-local load is rewritten by the host
inline Address entity_from_handle{"entity_from_handle"};  // entity from a 32-bit handle
inline Address entity_mask_pass{"entity_mask_pass"};  // (on, bit): the pass that draws marked bodies
inline Address entity_mask_set{"entity_mask_set"};  // mask values of one entity
inline Address hud_money_changed{"hud_money_changed"};
inline Address inventory_for_each{"inventory_for_each"};
inline Address inventory_item_lookup{"inventory_item_lookup"};
inline Address inventory_ready{"inventory_ready"};
inline Address lock_enter{"lock_enter"};
inline Address lock_leave{"lock_leave"};
inline Address metaped_object{"metaped_object"};
inline Address money_bank{"money_bank"};
inline Address money_cash{"money_cash"};
inline Address money_in_inventory{"money_in_inventory"};
inline Address money_pay{"money_pay"};  // the game's payment
inline Address money_stash{"money_stash"};
inline Address money_total{"money_total"};
inline Address ped_entity{"ped_entity"};  // entity from a ped handle (pointer to 16 bytes)
inline Address ped_skeleton_lookup{"ped_skeleton_lookup"};  // not called: shows how a ped component is looked up
inline Address script_interpreter{"script_interpreter"};  // runs one script thread (rcx = its context)
inline Address station_alloc{"station_alloc"};
inline Address station_construct{"station_construct"};
inline Address station_init{"station_init"};
inline Address task_pin{"task_pin"};  // script task: keep
inline Address task_release{"task_release"};  // script task: let go
inline Address image_resolve{"image_resolve"};  // (context, data, picture key, rectangle) -> image, for the game's menus
inline Address image_wrap{"image_wrap"};  // (renderer, texture, 0, flags, 0x3fffff, key, rectangle) -> image
inline Address texture_create{"texture_create"};  // a picture from pixels
inline Address texture_release{"texture_release"};  // one holder less; the last one frees it
inline Address text_lookup{"text_lookup"};  // (table, hash, exact, out) -> entry
inline Address text_lookup_locked{"text_lookup_locked"};  // (pack handle, hash, out)
inline Address vehicle_entity{"vehicle_entity"};  // entity from a vehicle handle (pointer to 16 bytes)
inline Address vehicle_mods_lookup{"vehicle_mods_lookup"};  // not called: shows how the vehicle mods component is looked up
inline Address weapon_fire{"weapon_fire"};  // (weapon, fire parameters, 0, 0)

// data
inline Address camera_final_frame{"camera_final_frame"};  // matrix, position +0x30, field of view +0x50
inline Address camera_gameplay{"camera_gameplay"};  // pointer
inline Address camera_vtable{"camera_vtable"};  // the on-foot camera component
inline Address entity_mask_bits{"entity_mask_bits"};  // who switched the mask pass on
inline Address native_lock{"native_lock"};  // taken by every native
inline Address no_transaction{"no_transaction"};  // u32
inline Address ped_component_pool{"ped_component_pool"};
inline Address ped_component_slots{"ped_component_slots"};
inline Address ped_component_step{"ped_component_step"};
inline Address player_entity{"player_entity"};  // the local player
inline Address radio_manager{"radio_manager"};  // pointer
inline Address relationship_group_count{"relationship_group_count"};  // u16
inline Address relationship_groups{"relationship_groups"};  // array
inline Address relationship_story{"relationship_story"};  // pointer
inline Address script_heap{"script_heap"};  // pointer
inline Address script_heap_size{"script_heap_size"};
inline Address simple_text_vtable{"simple_text_vtable"};  // a plain text entry
inline Address stored_vehicle_count{"stored_vehicle_count"};  // u32
inline Address stored_vehicles{"stored_vehicles"};  // array of pointers
inline Address time_scale{"time_scale"};  // float
inline Address vehicle_component_pool{"vehicle_component_pool"};
inline Address vehicle_component_slots{"vehicle_component_slots"};
inline Address vehicle_component_step{"vehicle_component_step"};

}  // namespace addr
