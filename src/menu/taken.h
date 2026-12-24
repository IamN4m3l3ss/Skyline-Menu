#pragma once
// Which keys and pad buttons other mods use. PengVIn has no list of them, so they are read from what the mods say
// themselves: mod.toml, readme and settings files in their folders. A guess, good enough to ask the player.
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace taken {

struct Mod {
    std::string name;
    uint32_t keys = 0;   // bit n: F<n + 1>
    uint8_t chords = 0;  // a shoulder button + a d-pad direction: LB up, down, left, right, then RB
};

// Adds the keys and chords a text names.
void Read(std::string_view text, Mod& m);
// Every other mod in the mods folder that names some. `own`: our folder in it, `data`: our
// folder in the mods' data.
std::vector<Mod> Scan(const std::filesystem::path& own, const std::filesystem::path& data);
// code: menu::kHotkeyKey | virtual key or menu::kHotkeyPad | XInput buttons. Only F keys and the chords above are known.
bool Uses(const Mod& m, uint32_t code);

}  // namespace taken
