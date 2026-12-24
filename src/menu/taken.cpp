#include "menu/taken.h"

#include "core/keys.h"
#include "menu/menu.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

namespace taken {
namespace fs = std::filesystem;
namespace {

struct Token {
    std::string s;  // lower case
    size_t at, end;
};

std::vector<Token> Tokens(std::string_view line) {
    std::vector<Token> out;
    for (size_t i = 0; i < line.size();) {
        if (!std::isalnum(uint8_t(line[i]))) {
            ++i;
            continue;
        }
        Token t{{}, i, i};
        while (t.end < line.size() && std::isalnum(uint8_t(line[t.end])))
            t.s += char(std::tolower(uint8_t(line[t.end++])));
        i = t.end;
        out.push_back(std::move(t));
    }
    return out;
}

int FKey(const std::string& s) {  // "f4" -> 4, else 0
    if (s.size() < 2 || s.size() > 3 || s[0] != 'f' || s[1] == '0' || !std::all_of(s.begin() + 1, s.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return 0;
    const int n = std::atoi(s.c_str() + 1);
    return n <= 24 ? n : 0;
}
bool HexByte(const std::string& s) {
    return s.size() == 2 && std::isxdigit(uint8_t(s[0])) && std::isxdigit(uint8_t(s[1])) && !FKey(s);
}

// 0 up, 1 down, 2 left, 3 right, -1 none; a joined "dpadleft" too.
int Direction(std::string s, bool& dpad) {
    if (s.rfind("dpad", 0) == 0 && s.size() > 4)
        s = s.substr(4), dpad = true;
    static const char* const names[] = {"up", "down", "left", "right"};
    for (int i = 0; i < 4; ++i)
        if (s == names[i])
            return i;
    return -1;
}

void ReadLine(std::string_view line, Mod& m) {
    const std::vector<Token> t = Tokens(line);
    const size_t n = t.size();
    bool key = false;
    for (const Token& x : t) {
        if (x.s == "skyline")  // about us ("Skyline opens with F4 too")
            return;
        key |= x.s == "vk" || x.s.find("key") != std::string::npos;
    }
    if (line.find("??") != std::string_view::npos)  // a byte pattern
        return;
    for (size_t i = 0; i < n; ++i) {
        const int f = FKey(t[i].s);
        if (!f || (t[i].at && line[t[i].at - 1] == '#') || (i && t[i - 1].s == "alt") || (i && HexByte(t[i - 1].s)) || (i + 1 < n && HexByte(t[i + 1].s)))
            continue;  // no key: a colour, Alt+F4, bytes
        m.keys |= 1u << (f - 1);
    }
    // A settings line with the key's code: toggle_key = 115, "openKey": "0x73"
    if (key && n >= 2 && line.find_first_of("=:") != std::string_view::npos) {
        const std::string& v = t[n - 1].s;
        const bool hex = v.rfind("0x", 0) == 0;
        if (hex || std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; }))
            if (const long code = std::strtol(v.c_str(), nullptr, hex ? 16 : 10); v.size() < 8 && code >= VK_F1 && code <= VK_F24)
                m.keys |= 1u << (code - VK_F1);
    }
    // "RB + D-pad left", "RB+Left", "D-pad left + RB", "right bumper + dpad left", "R1 + left"
    const auto joined = [&](size_t a, size_t b) {  // nothing that ends a phrase between the two
        return line.substr(t[a].end, t[b].at - t[a].end).find_first_of(",.;|()") == std::string_view::npos;
    };
    for (size_t i = 0; i < n; ++i) {
        size_t last = i;
        int side = -1;
        if (t[i].s == "lb" || t[i].s == "l1" || t[i].s == "leftshoulder" || t[i].s == "leftbumper")
            side = 0;
        else if (t[i].s == "rb" || t[i].s == "r1" || t[i].s == "rightshoulder" || t[i].s == "rightbumper")
            side = 1;
        else if ((t[i].s == "left" || t[i].s == "right") && i + 1 < n && (t[i + 1].s == "shoulder" || t[i + 1].s == "bumper"))
            side = t[i].s == "right", last = i + 1;
        if (side < 0)
            continue;
        size_t j = last + 1;
        bool dpad = false;
        if (j < n && t[j].s == "dpad")
            dpad = true, ++j;
        else if (j + 1 < n && t[j].s == "d" && t[j + 1].s == "pad")
            dpad = true, j += 2;
        if (j < n && joined(last, j))
            if (const int d = Direction(t[j].s, dpad); d >= 0) {
                const std::string after = j + 1 < n ? t[j + 1].s : "";
                if (dpad || (after != "stick" && after != "trigger" && after != "thumb" && after != "bumper" && after != "shoulder" && after != "mouse"))
                    m.chords |= uint8_t(1 << (side * 4 + d));
            }
        if (i) {  // the d-pad first
            bool before = false;
            const int d = Direction(t[i - 1].s, before);
            before |= (i >= 2 && t[i - 2].s == "dpad") || (i >= 3 && t[i - 2].s == "pad" && t[i - 3].s == "d");
            if (d >= 0 && before && joined(i - 1, i))
                m.chords |= uint8_t(1 << (side * 4 + d));
        }
    }
}

std::string Lower(std::string s) {
    for (char& c : s)
        c = char(std::tolower(uint8_t(c)));
    return s;
}

std::string File(const fs::path& p) {
    std::error_code ec;
    if (const auto size = fs::file_size(p, ec); ec || size > 64 * 1024)
        return {};
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

void ReadFolder(const fs::path& dir, Mod& m) {
    std::error_code ec;
    int left = 40;
    for (auto it = fs::directory_iterator(dir, ec); !ec && it != fs::directory_iterator() && left; it.increment(ec)) {
        const std::string name = Lower(it->path().filename().string()), ext = Lower(it->path().extension().string());
        const bool readme = name.rfind("readme", 0) == 0;
        if (std::error_code no; !it->is_regular_file(no) || (!readme && ext != ".toml" && ext != ".ini" && ext != ".cfg" && ext != ".conf" && ext != ".json"))
            continue;
        Read(File(it->path()), m), --left;
    }
}

// name = "..." of a mod.toml, or empty
std::string Value(const std::string& toml, const std::string& key) {
    for (size_t at = 0; at < toml.size();) {
        size_t end = toml.find('\n', at);
        end = end == std::string::npos ? toml.size() : end;
        const std::string line = toml.substr(at, end - at);
        at = end + 1;
        const size_t k = line.find_first_not_of(" \t"), eq = line.find('=');
        if (k == std::string::npos || eq == std::string::npos || line.compare(k, key.size(), key) != 0 || line.find_first_not_of(" \t", k + key.size()) != eq)
            continue;
        const size_t a = line.find_first_of("\"'", eq), b = a == std::string::npos ? a : line.find(line[a], a + 1);
        return b == std::string::npos ? "" : line.substr(a + 1, b - a - 1);
    }
    return {};
}

// What the host loaded this time, relative to the mods folder ("kerosene/kerosene.so", or a loose "Kerosene.so"): it writes the
// list before the game starts. Empty: an older host, or no list.
std::vector<fs::path> Loaded(const fs::path& mods) {
    std::vector<fs::path> out;
    const std::string text = File(mods / ".last-load");
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        end = end == std::string::npos ? text.size() : end;
        const std::string line = text.substr(at, end - at);  // loaded<TAB>time<TAB>file
        at = end + 1;
        const size_t a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1);
        if (b != std::string::npos && line.compare(0, a, "loaded") == 0)
            out.push_back(line.substr(b + 1, line.find('\t', b + 1) - b - 1));
    }
    return out;
}

// Menus whose own files don't always name their default buttons (from the community catalog).
void AddKnown(Mod& m) {
    static const struct {
        const char *name, *buttons;
    } kKnown[] = {{"vise", "RB + D-pad left"}, {"villainwear", "F5, RB + D-pad left"}, {"kerosene", "F4, RB + D-pad up"}, {"vicehook", "F4, RB + D-pad right"}};
    std::string name;
    for (char c : Lower(m.name))
        if (std::isalnum(uint8_t(c)))
            name += c;
    for (const auto& k : kKnown)
        if (name == k.name)
            Read(k.buttons, m);
}

}  // namespace

void Read(std::string_view text, Mod& m) {
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        end = end == std::string_view::npos ? text.size() : end;
        if (end - at < 4000)  // else data, not something written
            ReadLine(text.substr(at, end - at), m);
        at = end + 1;
    }
}

std::vector<Mod> Scan(const fs::path& own, const fs::path& data) {
    std::vector<Mod> out;
    const auto clean = [](const fs::path& p) { return p.has_filename() ? p : p.parent_path(); };  // without a / at the end
    const fs::path mine = clean(own), dataRoot = clean(data).parent_path(), mods = mine.parent_path();
    const std::vector<fs::path> libs = Loaded(mods);
    const auto loaded = [&](const fs::path& folder) { return std::any_of(libs.begin(), libs.end(), [&](const fs::path& l) { return l.parent_path() == folder; }); };
    const bool known = loaded(mine.filename());  // we are on the list, so it is this start's: a mod that isn't on it is off
    const auto add = [&](Mod m, const std::string& id) {
        for (const char* sub : {"", "settings", "config"})
            ReadFolder(dataRoot / id / sub, m);
        AddKnown(m);
        if (m.keys || m.chords)
            out.push_back(std::move(m));
    };
    std::error_code ec;
    for (auto it = fs::directory_iterator(mods, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        const std::string folder = it->path().filename().string();
        if (std::error_code no; folder.empty() || folder[0] == '.' || folder == mine.filename().string() || !it->is_directory(no))
            continue;
        const std::string toml = File(it->path() / "mod.toml");
        if (toml.empty() || Value(toml, "library") == "skyline.so" || (known && !loaded(folder)))
            continue;
        Mod m;
        m.name = Value(toml, "name");
        if (m.name.empty())
            m.name = folder;
        ReadFolder(it->path(), m);
        add(std::move(m), folder);
    }
    for (const fs::path& l : libs)  // a library without a folder of its own
        if (known && !l.has_parent_path())
            add({l.stem().string()}, l.stem().string());
    std::sort(out.begin(), out.end(), [](const Mod& a, const Mod& b) { return a.name < b.name; });
    return out;
}

bool Uses(const Mod& m, uint32_t code) {
    const uint32_t v = code & 0xFFFF;
    if (!(code & menu::kHotkeyPad))
        return v >= VK_F1 && v <= VK_F24 && (m.keys >> (v - VK_F1) & 1);
    for (int side = 0; side < 2; ++side)
        for (int d = 0; d < 4; ++d)
            if (v == uint32_t(side ? XINPUT_GAMEPAD_RIGHT_SHOULDER : XINPUT_GAMEPAD_LEFT_SHOULDER) + (1u << d))
                return m.chords >> (side * 4 + d) & 1;
    return false;
}

}  // namespace taken
