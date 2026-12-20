#pragma once
// EQ presets: Equalizer APO parametric files, the format AutoEQ writes (ParametricEQ.txt):
//   Preamp: -6.2 dB
//   Filter 1: ON LSC Fc 105 Hz Gain 5.5 dB Q 0.70
// Types: PK (peak), LSC / LS (low shelf), HSC / HS (high shelf), LP / HP (low / high pass), NO (notch).
#include <string>
#include <vector>

namespace eq {

struct Band {
    char kind;  // 'P' peak, 'L' low shelf, 'H' high shelf, 'l' low pass, 'h' high pass, 'N' notch
    double fc, gain, q;
};

struct Preset {
    double preamp = 0;
    std::vector<Band> bands;
};

std::string Folder();             // <home>/eq/
std::vector<std::string> List();  // the .txt files in it, by name
bool Load(const std::string& name, Preset& out, std::string& why);

}  // namespace eq
