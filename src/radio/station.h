#pragma once
// Skyline Radio's own station in the game's radio wheel. The wheel draws the first `unlocked` (22) entries of the
// radio manager's station table, so a new station object takes one of those slots (slot 20 = WKTT): the game's own
// allocator, station constructor and initializer build it from a copy of the slot's descriptor. Script thread only.
// Approach after VISE (MIT) docs/ui/radio.md and core/src/game_ui.cpp; code is ours.
#include <cstdint>
#include <string>
#include <vector>

namespace station {

bool Check(std::string& why);    // byte checks of the five title functions (once; cached)
bool Publish(std::string& why);  // our station into the slot (no-op if already ours, also after a core reload)
bool Restore(std::string& why);  // the original station back into the slot
bool Published();                // the slot holds our station now
bool KeepOnWheel();            // ours back among the unlocked stations if a later unlock left it past them
bool Outdated();                 // ours, but built by an older core (whole record copied: WKTT audio plays)
void SetFullRecord(bool on);      // our record = the whole stock record (its audio streams; we write over it) or the head
uintptr_t Object();               // our station object while published, else 0
uint32_t Key();                  // our station's name hash (what _GET_PLAYER_RADIO_STATION_HASH returns for it)

// Station name: a replace hook on the title's text lookup answers our station's key with our own text entry while
// the station is published. The entry, its code and the text live in the never-freed block (two pages), so a
// pointer the game keeps stays valid past a core unload. Any thread.
bool HookText(std::string& why);           // once per core; false = UNAVAILABLE (reason in why)
void SetLabel(const std::string& utf8);    // shown from the next lookup on (<= 255 bytes, control chars dropped)
bool SwapName(bool on, std::string& why);  // script thread: WKTT's name entry shows our label (on) or its own
void SetNameOn(bool on);                   // off: lookups of our key run the game's own (test: blank vs WKTT)
void TextStats(uint64_t& lookups, uint64_t& served);  // lookups of our key so far, and how many we answered
// Our picture instead of the slot's in the wheel, while the station is published. Script thread, again and again:
// cheap once done. False = UNAVAILABLE (reason in why).
bool ShowIcon(std::string& why);
bool SetCover(const std::vector<uint8_t>& rgba);  // 256x256 instead of our own picture (empty = ours again); false = not shown now
uint64_t IconAsked();  // how often the wheel was given it
// The wheel's song and artist lines for our station (hooks on _FIND_ENTITY_RADIO_SONG/ARTIST_TEXT's work).
bool HookLines(std::string& why);                                // once per core; false = UNAVAILABLE
void SetLines(const std::string& title, const std::string& artist);  // script thread, while published
void SetPlayerVehicle(uint64_t lo, uint64_t hi);                 // script thread: the lines are only for this vehicle
uint64_t LinesAsked();                                           // how often the wheel got our keys
#if SKYLINE_DEV
std::string IndexTrace(uint64_t key, bool start);  // dev: who looks key up in the file index (0 = our picture key)
std::string TextTrace(bool start);  // start: record every text lookup; else stop and list key, caller, count, text (script thread)
#endif
void Shutdown();                           // clears the hook's handler

}  // namespace station
