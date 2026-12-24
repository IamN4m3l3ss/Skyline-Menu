// The look: the built-in one, the Colour sets, and themes from <home>themes/<name>.ini.
#include "menu/internal.h"

#include "core/core.h"
#include "radio/cover.h"

#include <imgui_internal.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <utility>

namespace menu {

Theme T;
float g_scale = 1;
float g_posX = 75, g_posY = 96;  // Settings > Menu X / Y in pixels: >= 0 from the left / top edge, < 0 from the right / bottom

ImFont* g_body = nullptr;
ImFont* g_bold = nullptr;
ImFont* g_title = nullptr;
ImFont* g_heading = nullptr;

Picture* g_banner = nullptr;
std::string g_bannerTitle = "SKYLINE";
bool g_bannerSky = true;

namespace {
const Theme kBaseTheme = T;
bool g_sideRight = false;  // Settings > Menu X past the middle (the picker opens on the other side)

struct Colours {
    ImU32 accentA, accentB, divider, skyTop, skyMid, skyLow, cityFar;
};
const Colours kColourSets[] = {
    // hot pink to violet; night blue, violet, a pink horizon
    {IM_COL32(255, 64, 140, 255), IM_COL32(128, 72, 255, 255), IM_COL32(150, 120, 255, 255), IM_COL32(14, 10, 38, 255),
     IM_COL32(64, 24, 92, 255), IM_COL32(236, 84, 118, 255), IM_COL32(30, 18, 52, 255)},
    {IM_COL32(255, 138, 64, 255), IM_COL32(226, 52, 92, 255), IM_COL32(255, 150, 104, 255), IM_COL32(24, 10, 34, 255),
     IM_COL32(104, 26, 60, 255), IM_COL32(255, 138, 72, 255), IM_COL32(46, 16, 40, 255)},
    {IM_COL32(36, 196, 170, 255), IM_COL32(28, 104, 190, 255), IM_COL32(94, 214, 196, 255), IM_COL32(6, 14, 34, 255),
     IM_COL32(14, 58, 84, 255), IM_COL32(64, 190, 170, 255), IM_COL32(10, 32, 52, 255)},
    {IM_COL32(64, 168, 255, 255), IM_COL32(72, 84, 240, 255), IM_COL32(124, 178, 255, 255), IM_COL32(8, 10, 36, 255),
     IM_COL32(26, 44, 110, 255), IM_COL32(112, 156, 240, 255), IM_COL32(16, 24, 62, 255)},
};

// ------------------------------------------------------------------ themes: <home>themes/<name>.ini (documented in THEMES.md)
// Values are applied over the built-in look and the chosen Colour; pictures and fonts are loaded on the render thread
// (Update, before the frame) and kept while the core runs.
std::map<std::string, std::string> g_themeKeys;  // "section.key" (lower case) -> value
std::string g_themeName = "Default", g_themeWant;  // g_themeWant: picked, not loaded yet
std::mutex g_themeMu;
std::filesystem::path g_themeDir;
int g_colourIdx = 0;
using Stamp = std::pair<uintmax_t, std::filesystem::file_time_type>;  // size and time: another file under the same name
struct ThemePic {
    Stamp stamp;
    Picture pic;
};
struct ThemeTtf {
    Stamp stamp;
    ImFont* font = nullptr;
};
std::map<std::string, ThemePic> g_pictures;  // by file, only ones that loaded: the others are tried again
std::map<std::string, ThemeTtf> g_fontFiles;
std::vector<ImTextureData*> g_oldPictures;   // replaced: ImGui and the overlay let go of them in the next drawn frame
ImFont *g_defBody = nullptr, *g_defBold = nullptr, *g_defTitle = nullptr, *g_defHeading = nullptr;

std::filesystem::path U8(const std::string& v) { return std::filesystem::path(reinterpret_cast<const char8_t*>(v.c_str())); }
std::string Str(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
std::filesystem::path ThemeDir() { return core::Home() / "themes"; }
std::string Lower(std::string v) {
    for (char& c : v)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return v;
}
std::string Trim(const std::string& v) {
    const size_t a = v.find_first_not_of(" \t\r"), b = v.find_last_not_of(" \t\r");
    return a == std::string::npos ? "" : v.substr(a, b - a + 1);
}
// The line without its comment: ";" at the start or after a space ("#" starts a colour).
std::string Uncomment(const std::string& v) {
    for (size_t i = v.find(';'); i != std::string::npos; i = v.find(';', i + 1))
        if (i == 0 || v[i - 1] == ' ' || v[i - 1] == '\t')
            return v.substr(0, i);
    return v;
}
const std::string* Key(const char* k) {
    auto it = g_themeKeys.find(k);
    return it == g_themeKeys.end() ? nullptr : &it->second;
}
// #RRGGBB or #RRGGBBAA (0x also works)
bool ParseColour(const std::string& v, ImU32& out) {
    std::string h = v;
    if (h.rfind("#", 0) == 0)
        h = h.substr(1);
    else if (h.rfind("0x", 0) == 0 || h.rfind("0X", 0) == 0)
        h = h.substr(2);
    if ((h.size() != 6 && h.size() != 8) || h.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
        return false;
    const unsigned long x = std::stoul(h, nullptr, 16);
    const unsigned r = h.size() == 8 ? (x >> 24) & 0xFF : (x >> 16) & 0xFF, g = h.size() == 8 ? (x >> 16) & 0xFF : (x >> 8) & 0xFF,
                   b = h.size() == 8 ? (x >> 8) & 0xFF : x & 0xFF, a = h.size() == 8 ? x & 0xFF : 0xFF;
    out = IM_COL32(r, g, b, a);
    return true;
}
void ThemeColour(const char* k, ImU32& field) {
    if (const std::string* v = Key(k); v && !ParseColour(*v, field))
        LOG_W("menu: theme %s: %s is not a colour (#RRGGBB or #RRGGBBAA)", g_themeName.c_str(), k);
}
void Number(const char* k, float& field, float lo, float hi) {
    if (const std::string* v = Key(k))
        field = std::clamp(strtof(v->c_str(), nullptr), lo, hi);
}
void ApplyColour(int index);
// The built-in look, the Colour set, then the theme's values (render thread).
void ApplyLook() {
    T = kBaseTheme;
    ApplyColour(g_colourIdx);
    ThemeColour("colours.accent", T.accentA), ThemeColour("colours.accent2", T.accentB), ThemeColour("colours.divider", T.divider);
    ThemeColour("colours.panel", T.panel), ThemeColour("colours.bar", T.bar), ThemeColour("colours.text", T.text);
    ThemeColour("colours.textdim", T.textDim), ThemeColour("colours.checkoff", T.checkOff), ThemeColour("colours.glow", T.glow);
    ThemeColour("banner.skytop", T.skyTop), ThemeColour("banner.skymid", T.skyMid), ThemeColour("banner.skylow", T.skyLow);
    ThemeColour("banner.city", T.city), ThemeColour("banner.cityfar", T.cityFar), ThemeColour("banner.windows", T.window);
    Number("layout.width", T.w, 300, 900);
    Number("layout.rowheight", T.row, 24, 60), Number("layout.rounding", T.rounding, 0, 30);
    Number("banner.height", T.header, 0, 400);
    float rows = float(T.maxRows);
    Number("layout.rows", rows, 4, 30);
    T.maxRows = int(rows);
    T.right = g_sideRight;  // the user's, not the theme's
}
// A file of the theme, only inside the themes folder.
bool ThemeFile(const std::string& name, std::filesystem::path& out, Stamp& stamp) {
    if (name.empty() || name.find("..") != std::string::npos || U8(name).is_absolute())
        return false;
    out = g_themeDir / U8(name);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(out, ec))
        return false;
    stamp.first = std::filesystem::file_size(out, ec), stamp.second = std::filesystem::last_write_time(out, ec);
    return true;
}
ImFont* ThemeFont(const char* k, ImFont* dflt) {
    const std::string* v = Key(k);
    std::filesystem::path f;
    Stamp stamp;
    if (!v || v->empty())
        return dflt;
    if (!ThemeFile(*v, f, stamp)) {
        LOG_W("menu: theme %s: font %s not found in the themes folder", g_themeName.c_str(), v->c_str());
        return dflt;
    }
    const std::string key = Str(f);
    if (auto it = g_fontFiles.find(key); it != g_fontFiles.end() && it->second.stamp == stamp)
        return it->second.font;
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    ImFont* font = ImGui::GetIO().Fonts->AddFontFromFileTTF(key.c_str(), 20.0f, &cfg);
    if (!font) {
        LOG_W("menu: theme %s: could not load the font %s", g_themeName.c_str(), v->c_str());
        return dflt;
    }
    g_fontFiles[key] = {stamp, font};  // an older one stays in the atlas: glow.cpp keeps its glyphs by font
    return font;
}
Picture* ThemePicture(const char* k) {
    const std::string* v = Key(k);
    std::filesystem::path f;
    Stamp stamp;
    if (!v || v->empty())
        return nullptr;
    if (!ThemeFile(*v, f, stamp)) {
        LOG_W("menu: theme %s: picture %s not found in the themes folder", g_themeName.c_str(), v->c_str());
        return nullptr;
    }
    const std::string key = Str(f);
    if (auto it = g_pictures.find(key); it != g_pictures.end() && it->second.stamp == stamp)
        return &it->second.pic;
    Picture p;
    std::vector<uint8_t> px;
    if (!radio::DecodeImage(f, px, p.w, p.h)) {
        LOG_W("menu: theme %s: could not read the picture %s (PNG / JPG, up to 4096 x 4096)", g_themeName.c_str(), v->c_str());
        return nullptr;
    }
    p.tex = IM_NEW(ImTextureData)();
    p.tex->Create(ImTextureFormat_RGBA32, p.w, p.h);
    std::memcpy(p.tex->GetPixels(), px.data(), px.size());
    ImGui::RegisterUserTexture(p.tex);
    ThemePic& kept = g_pictures[key];
    if (kept.pic.tex)
        kept.pic.tex->WantDestroyNextFrame = true, g_oldPictures.push_back(kept.pic.tex);
    kept = {stamp, p};
    return &kept.pic;
}
void FreeOldPictures() {
    std::erase_if(g_oldPictures, [](ImTextureData* t) {
        if (t->Status != ImTextureStatus_Destroyed)
            return false;
        ImGui::UnregisterUserTexture(t);
        ImGui::GetPlatformIO().Textures.find_erase(t);  // the last frame's list, which overlay::Canvases reads
        IM_DELETE(t);
        return true;
    });
}
}  // namespace

// Render thread, before the frame: load the picked theme.
void LoadTheme() {
    FreeOldPictures();
    std::string want;
    {
        std::lock_guard lk(g_themeMu);
        if (g_themeWant.empty())
            return;
        want.swap(g_themeWant);
    }
    if (g_defBody == nullptr)
        g_defBody = g_body, g_defBold = g_bold, g_defTitle = g_title, g_defHeading = g_heading;
    g_themeDir = ThemeDir();
    g_themeKeys.clear();
    g_themeName = want;
    if (want != "Default") {
        std::ifstream f(g_themeDir / U8(want + ".ini"));
        if (!f)
            LOG_W("menu: theme %s.ini not found, using the default look", want.c_str());
        std::string line, section;
        while (std::getline(f, line)) {
            line = Trim(Uncomment(line));
            if (line.empty() || line[0] == '#')
                continue;
            if (line.front() == '[' && line.back() == ']') {
                section = Lower(Trim(line.substr(1, line.size() - 2)));
                continue;
            }
            const size_t eq = line.find('=');
            if (eq != std::string::npos)
                g_themeKeys[section + "." + Lower(Trim(line.substr(0, eq)))] = Trim(line.substr(eq + 1));
        }
    }
    ApplyLook();
    g_banner = ThemePicture("banner.image");
    const std::string* title = Key("banner.title");
    g_bannerTitle = title ? *title : "SKYLINE";
    const std::string* sky = Key("banner.sky");
    g_bannerSky = sky ? *sky != "0" && Lower(*sky) != "off" && Lower(*sky) != "false" : !g_banner;
    g_body = ThemeFont("fonts.body", g_defBody);
    g_bold = ThemeFont("fonts.bold", g_defBold);
    g_title = ThemeFont("fonts.title", g_defTitle);
    g_heading = ThemeFont("fonts.heading", g_defHeading);
    LOG_I("menu: theme %s (%zu values)%s", want.c_str(), g_themeKeys.size(), g_banner ? ", banner picture" : "");
}

const std::vector<std::string> kColours = {"Purple", "Sunset", "Teal", "Blue", "Custom"};

namespace {
Colour g_custom[3] = {Colour(IM_COL32(255, 64, 140, 255)), Colour(IM_COL32(128, 72, 255, 255)), Colour(IM_COL32(12, 12, 18, 228))};

void ApplyColour(int index) {
    if (index == kCustomColour) {  // the two accents picked; the banner's sky and the bars follow from them
        const ImU32 a = g_custom[0].get(), b = g_custom[1].get(), bg = g_custom[2].get();
        const ImU32 black = IM_COL32(0, 0, 0, 255), white = IM_COL32(255, 255, 255, 255);
        T.accentA = a, T.accentB = b, T.divider = Mix(b, white, 0.35f);
        T.skyTop = Mix(b, black, 0.9f), T.skyMid = Mix(b, black, 0.62f), T.skyLow = Mix(a, black, 0.1f), T.cityFar = Mix(b, black, 0.8f);
        T.skyTop |= IM_COL32_A_MASK, T.skyMid |= IM_COL32_A_MASK, T.skyLow |= IM_COL32_A_MASK, T.cityFar |= IM_COL32_A_MASK;
        T.panel = bg;
        T.bar = (Mix(bg, black, 0.5f) & ~IM_COL32_A_MASK) | (std::min(255u, ((bg >> IM_COL32_A_SHIFT) & 0xFF) + 14) << IM_COL32_A_SHIFT);
        T.glow = (a & ~IM_COL32_A_MASK) | (40u << IM_COL32_A_SHIFT);
        return;
    }
    const Colours& c = kColourSets[std::clamp(index, 0, int(std::size(kColourSets)) - 1)];
    T.accentA = c.accentA, T.accentB = c.accentB, T.divider = c.divider;
    T.skyTop = c.skyTop, T.skyMid = c.skyMid, T.skyLow = c.skyLow, T.cityFar = c.cityFar;
}
}  // namespace

Colour& CustomColour(int which) { return g_custom[std::clamp(which, 0, 2)]; }

void SetColour(int index) {
    g_colourIdx = index;
    ApplyLook();  // the theme's colours stay on top
}

std::vector<std::string> ThemeNames() {
    std::vector<std::string> names{"Default"};
    std::error_code ec;
    std::vector<std::string> files;
    for (auto it = std::filesystem::directory_iterator(ThemeDir(), ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
        if (std::error_code no; it->is_regular_file(no) && Lower(it->path().extension().string()) == ".ini")
            files.push_back(Str(it->path().stem()));
    std::sort(files.begin(), files.end());
    names.insert(names.end(), files.begin(), files.end());
    return names;
}

void SetTheme(const std::string& name) {
    std::lock_guard lk(g_themeMu);
    g_themeWant = name.empty() ? "Default" : name;
}

std::string ThemeName() {
    std::lock_guard lk(g_themeMu);
    return g_themeWant.empty() ? g_themeName : g_themeWant;
}

void Accents(uint32_t& a, uint32_t& b) { a = T.accentA, b = T.accentB; }
void* TitleFont() { return g_title; }
void* BodyFont() { return g_bold ? g_bold : g_body; }
void* HeadingFont() { return g_heading ? g_heading : BodyFont(); }

void SetScale(float scale) { g_scale = std::clamp(scale, 0.5f, 1.5f); }
void SetPosition(float x, float y) {
    g_posX = x, g_posY = y;
    g_sideRight = g_posX < 0;
    T.right = g_sideRight;
}

void SetFonts(void* body, void* bold, void* title, void* heading) {
    g_body = static_cast<ImFont*>(body);
    g_bold = static_cast<ImFont*>(bold);
    g_title = static_cast<ImFont*>(title);
    g_heading = static_cast<ImFont*>(heading);
    g_defBody = g_body, g_defBold = g_bold, g_defTitle = g_title, g_defHeading = g_heading;
}

}  // namespace menu
