#include "radio/eq.h"

#include "core/core.h"

#include <algorithm>
#include <cstdio>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <strings.h>
#include <sstream>

namespace eq {

std::string Folder() { return (core::Home() / "eq").string() + "/"; }

std::vector<std::string> List() {
    std::vector<std::string> v;
    std::error_code ec;
    std::filesystem::create_directories(Folder(), ec);
    for (auto it = std::filesystem::directory_iterator(Folder(), ec); !ec && it != std::filesystem::directory_iterator();
         it.increment(ec)) {
        std::string ext = it->path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (it->is_regular_file(ec) && ext == ".txt")
            v.push_back(it->path().filename().string());
    }
    std::sort(v.begin(), v.end());
    return v;
}

namespace {
// The number after `key` in the tokens ("Fc 105 Hz" -> 105), or `def`.
double After(const std::vector<std::string>& t, const char* key, double def) {
    for (size_t i = 0; i + 1 < t.size(); i++)
        if (strcasecmp(t[i].c_str(), key) == 0) {
            try {
                return std::stod(t[i + 1]);
            } catch (...) {
                return def;
            }
        }
    return def;
}
}  // namespace

bool Load(const std::string& name, Preset& out, std::string& why) {
    out = Preset{};
    FILE* f = fopen((Folder() + name).c_str(), "rb");
    if (!f) {
        why = "can't open " + name;
        return false;
    }
    std::string text;
    char buf[4096];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0 && text.size() < (1 << 20);)
        text.append(buf, n);
    fclose(f);
    bool graphic = false;
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
        std::replace(line.begin(), line.end(), ':', ' ');
        std::istringstream ls(line);
        std::vector<std::string> t;
        for (std::string w; ls >> w;)
            t.push_back(w);
        if (t.empty() || t[0][0] == '#')
            continue;
        if (strcasecmp(t[0].c_str(), "Preamp") == 0 && t.size() >= 2) {
            try {
                out.preamp += std::stod(t[1]);
            } catch (...) {
            }
        } else if (strcasecmp(t[0].c_str(), "GraphicEQ") == 0) {
            graphic = true;
        } else if (strcasecmp(t[0].c_str(), "Filter") == 0 && t.size() >= 4) {
            // "Filter 1 ON PK Fc ..." (the number is optional in Equalizer APO)
            size_t k = 1;
            if (k < t.size() && std::isdigit(static_cast<unsigned char>(t[k][0])))
                k++;
            if (k + 1 >= t.size() || strcasecmp(t[k].c_str(), "ON") != 0)
                continue;
            std::string type = t[k + 1];
            std::transform(type.begin(), type.end(), type.begin(), [](unsigned char c) { return char(std::toupper(c)); });
            char kind = 0;
            if (type == "PK" || type == "PEQ" || type == "MODAL")
                kind = 'P';
            else if (type == "LS" || type == "LSC" || type == "LSQ")
                kind = 'L';
            else if (type == "HS" || type == "HSC" || type == "HSQ")
                kind = 'H';
            else if (type == "LP" || type == "LPQ")
                kind = 'l';
            else if (type == "HP" || type == "HPQ")
                kind = 'h';
            else if (type == "NO")
                kind = 'N';
            if (!kind)
                continue;
            Band b{kind, After(t, "Fc", 0), After(t, "Gain", 0), After(t, "Q", 0.7071)};
            if (b.fc < 10 || b.fc > 23000 || b.q <= 0.01 || b.q > 50 || std::fabs(b.gain) > 30)
                continue;
            if (out.bands.size() < 32)
                out.bands.push_back(b);
        }
    }
    if (out.bands.empty()) {
        why = graphic ? name + " is a GraphicEQ file: use AutoEQ's ParametricEQ.txt" : "no filters in " + name;
        return false;
    }
    out.preamp = std::clamp(out.preamp, -30.0, 10.0);
    return true;
}

}  // namespace eq
