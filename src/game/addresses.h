#pragma once
// Every place in the game Skyline uses, by name. Where each one is, and the bytes that must be there, is in
// db/addresses.json (filled in by a tool that is not in this repository); Init checks them all once at start. A feature
// asks with Need() and is unavailable, with the reason, when one is missing.
#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace addr {

struct Address {
    explicit Address(const char* n) : name(n), next(first) { first = this; }
    explicit operator bool() const { return at != 0; }
    template <class F> F as() const { return reinterpret_cast<F>(at); }

    const char* name;
    uintptr_t at = 0;            // 0: not usable (why)
    std::vector<uint8_t> bytes;  // the game's bytes from here (functions)
    bool hook = false;           // the list allows a hook here
    std::string why = "the address list is not loaded";
    Address* next;
    static inline Address* first = nullptr;
};

bool Init();  // once at start; false: something is missing (logged)
bool Need(std::initializer_list<const Address*> all, std::string& why);  // false: the first missing one's reason

// functions
inline Address inventory_transfer{"inventory_transfer"};  // _INVENTORY_TRANSFER_ITEM's work
inline Address inventory_move{"inventory_move"};        // (inventory id, &move object): _INVENTORY_MOVE_INVENTORY_ITEM's work
inline Address inventory_move_tx{"inventory_move_tx"};  // (inventory*, int* out, request*, bool): makes the move transaction
inline Address bank_new_transaction{"bank_new_transaction"};  // the game's credit, step by step (money.cpp BankAdd)
inline Address bank_find_slots{"bank_find_slots"};
inline Address bank_make_change{"bank_make_change"};
inline Address bank_add_change{"bank_add_change"};
inline Address bank_free_change{"bank_free_change"};
inline Address bank_commit{"bank_commit"};
inline Address game_free{"game_free"};
inline Address no_item_id{"no_item_id"};  // 16 bytes
inline Address transaction_base{"transaction_base"};    // base constructor of the inventory transactions (dev recorder)
inline Address inventory_commit{"inventory_commit"};            // (context index, &request object): commit native 0x3478D513180FEE2F's work
inline Address inventory_commit_move{"inventory_commit_move"};  // (context*, &move object, out*): ATM deposit / withdraw
inline Address inventory_transaction{"inventory_transaction"};  // makes an inventory transaction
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
inline Address player_station_hash{"player_station_hash"};  // (u32* out): the station the player's radio is on
inline Address radio_song_text{"radio_song_text"};  // (vehicle handle*) -> song text key of its radio's track
inline Address radio_artist_text{"radio_artist_text"};  // (vehicle handle*) -> artist text key
inline Address station_alloc{"station_alloc"};
inline Address station_construct{"station_construct"};
inline Address station_init{"station_init"};
inline Address task_pin{"task_pin"};  // script task: keep
inline Address task_release{"task_release"};  // script task: let go
inline Address file_index_find_locked{"file_index_find_locked"};  // (key) -> file record, with the lock (dev trace)
inline Address image_size{"image_size"};  // (out float[2], picture key): its width and height if loaded, else 0
inline Address image_resolve{"image_resolve"};  // (context, data, picture key, rectangle) -> image, for the game's menus
inline Address image_wrap{"image_wrap"};  // (renderer, texture, 0, flags, 0x3fffff, key, rectangle) -> image
inline Address texture_create{"texture_create"};  // a picture from pixels
inline Address texture_release{"texture_release"};  // one holder less; the last one frees it
inline Address text_lookup{"text_lookup"};  // (table, hash, exact, out) -> entry
inline Address text_lookup_locked{"text_lookup_locked"};  // (pack handle, hash, out)
inline Address vehicle_entity{"vehicle_entity"};  // entity from a vehicle handle (pointer to 16 bytes)
inline Address vehicle_mods_lookup{"vehicle_mods_lookup"};  // not called: shows how the vehicle mods component is looked up
inline Address vehicle_plate_find{"vehicle_plate_find"};  // (vehicle drawable) -> its number plate, or 0
inline Address vehicle_plate_text{"vehicle_plate_text"};  // (number plate) -> its text, 8 characters
inline Address weapon_fire{"weapon_fire"};  // (weapon, fire parameters, 0, 0)

// data
inline Address audio_mixer{"audio_mixer"};  // pointer; +0x1548 u32 = mixer tick (256 frames)
inline Address camera_final_frame{"camera_final_frame"};  // matrix, position +0x30, field of view +0x50
inline Address camera_gameplay{"camera_gameplay"};  // pointer
inline Address camera_vtable{"camera_vtable"};  // the on-foot camera component
inline Address entity_mask_bits{"entity_mask_bits"};  // who switched the mask pass on
inline Address hud_screens{"hud_screens"};  // pointer to the table of HUD screens
inline Address hud_layers{"hud_layers"};  // the HUD's layers of elements (game/corner.cpp)
inline Address hud_wheel_state{"hud_wheel_state"};  // u32: 2 while a d-pad menu is open, a text message shows or a number is dialled, 0 without
inline Address native_lock{"native_lock"};  // taken by every native
inline Address no_transaction{"no_transaction"};  // u32
inline Address pause_flag_a{"pause_flag_a"};  // u8; the four parts of _GET_PAUSE_STATE_FLAGS
inline Address pause_flag_b{"pause_flag_b"};  // u8
inline Address pause_flag_c{"pause_flag_c"};  // u8
inline Address pause_mode{"pause_mode"};  // pointer to a u32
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
inline Address voice_bits{"voice_bits"};  // in-use bits of the audio voice pool
inline Address voice_count{"voice_count"};  // u32
inline Address voice_pool{"voice_pool"};  // pointer; voice i at pool + i * step
inline Address voice_step{"voice_step"};  // u32
inline Address voice_vtable{"voice_vtable"};  // a sound voice: decoder +0x60, data +0x70
inline Address vehicle_component_pool{"vehicle_component_pool"};
inline Address vehicle_component_slots{"vehicle_component_slots"};
inline Address vehicle_component_step{"vehicle_component_step"};

}  // namespace addr
