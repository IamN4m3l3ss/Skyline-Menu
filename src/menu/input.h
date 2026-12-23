#pragma once
// Keys and pad buttons -> what the menu does with them: opening, moving, typing numbers, hotkeys, setting hotkeys. Runs on
// its own thread; where keys come from and how they are kept from the game is the platform's (Source).
#include "menu/menu.h"

#include <cstdint>
#include <string>
#include <vector>

namespace input {

// All called from the input thread.
struct Source {
    void (*poll)(double now);  // once per round, first
    bool (*focused)();         // the game's window has the keyboard
    bool (*key)(int vk);       // held
    void (*pads)(double now, uint16_t& buttons, bool& triggers);  // XInput buttons of all pads together; a trigger is pulled
    // What the game must not see: keys (256, nonzero = blocked), pad buttons, triggers. hold: the menu is open.
    void (*block)(const uint8_t* keys, uint16_t buttons, bool triggers, bool hold, bool focus);
};
void Start(const Source& s);
void Stop();

// Render thread
menu::Input Take();  // once per frame
void SetOpen(bool open);
bool IsOpen();

// Any thread: when a d-pad button was last held with the menu closed (host seconds; 0 = never). The game's
// wheels (radio, character, camera mode) are open while one is held.
double DpadAt();
double DpadHeldAt();  // the same, whatever else is pressed with it

void Inject(const std::vector<std::string>& keys);  // MCP menu_input, one per frame
bool Injected();                                    // some are still waiting

}  // namespace input
