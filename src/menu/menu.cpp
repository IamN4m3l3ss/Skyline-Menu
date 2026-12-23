#include "core/keys.h"
#include "menu/menu.h"
#include "menu/glow.h"

#include "core/core.h"
#include "radio/cover.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>

#include <initializer_list>
#include <utility>

namespace menu {
namespace {

// ------------------------------------------------------------------ theme (1080p units, scaled to the back buffer)
// The look of 2026-12-13 (Stand's layout with our own night-sky banner; owner prefers it) with a row of tab icons.
struct Theme {
    ImU32 accentA = 0, accentB = 0, divider = 0;        // SetColour
    ImU32 skyTop = 0, skyMid = 0, skyLow = 0, cityFar = 0;
    ImU32 city = IM_COL32(8, 6, 18, 255);
    ImU32 window = IM_COL32(255, 206, 120, 255);
    ImU32 panel = IM_COL32(12, 12, 18, 228);       // rows
    ImU32 bar = IM_COL32(6, 6, 10, 242);           // tabs, address bar, footer
    ImU32 text = IM_COL32(236, 236, 244, 255);
    ImU32 textDim = IM_COL32(140, 140, 158, 255);
    ImU32 checkOff = IM_COL32(92, 92, 110, 255);
    float x = 56, y = 72, w = 432;
    float header = 112, tab = 36, addr = 34, row = 34, footer = 26, gap = 8;
    int maxRows = 14;
    float rounding = 8;
    bool right = false;                            // menu at the right edge (x from there)
    ImU32 glow = IM_COL32(255, 64, 140, 40);       // behind the banner title
} T;
const Theme kBaseTheme = T;

float g_scale = 1;
bool g_sideRight = false;  // Settings > Menu X past the middle (the picker opens on the other side)
float g_posX = 75, g_posY = 96;  // Settings > Menu X / Y in pixels: >= 0 from the left / top edge, < 0 from the right / bottom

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

ImFont* g_body = nullptr;
ImFont* g_bold = nullptr;
ImFont* g_title = nullptr;
ImFont* g_heading = nullptr;

// ------------------------------------------------------------------ themes: <home>themes/<name>.ini (documented in THEMES.md)
// Values are applied over the built-in look and the chosen Colour; pictures and fonts are loaded on the render thread
// (Update, before the frame) and kept while the core runs.
std::map<std::string, std::string> g_themeKeys;  // "section.key" (lower case) -> value
std::string g_themeName = "Default", g_themeWant;  // g_themeWant: picked, not loaded yet
std::mutex g_themeMu;
std::filesystem::path g_themeDir;
int g_colourIdx = 0;
struct Picture {
    ImTextureData* tex = nullptr;
    int w = 0, h = 0;
};
std::map<std::string, Picture> g_pictures;  // by file
Picture* g_banner = nullptr;
std::string g_bannerTitle = "SKYLINE";
bool g_bannerSky = true;
std::map<std::string, ImFont*> g_fontFiles;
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
bool ThemeFile(const std::string& name, std::filesystem::path& out) {
    if (name.empty() || name.find("..") != std::string::npos)
        return false;
    out = g_themeDir / U8(name);
    std::error_code ec;
    return std::filesystem::is_regular_file(out, ec);
}
ImFont* ThemeFont(const char* k, ImFont* dflt) {
    const std::string* v = Key(k);
    std::filesystem::path f;
    if (!v || v->empty())
        return dflt;
    if (!ThemeFile(*v, f)) {
        LOG_W("menu: theme %s: font %s not found in the themes folder", g_themeName.c_str(), v->c_str());
        return dflt;
    }
    const std::string key = Str(f);
    if (auto it = g_fontFiles.find(key); it != g_fontFiles.end())
        return it->second ? it->second : dflt;
    ImFontConfig cfg;
    cfg.OversampleH = 2;
    ImFont* font = ImGui::GetIO().Fonts->AddFontFromFileTTF(key.c_str(), 20.0f, &cfg);
    g_fontFiles[key] = font;
    if (!font)
        LOG_W("menu: theme %s: could not load the font %s", g_themeName.c_str(), v->c_str());
    return font ? font : dflt;
}
Picture* ThemePicture(const char* k) {
    const std::string* v = Key(k);
    std::filesystem::path f;
    if (!v || v->empty())
        return nullptr;
    if (!ThemeFile(*v, f)) {
        LOG_W("menu: theme %s: picture %s not found in the themes folder", g_themeName.c_str(), v->c_str());
        return nullptr;
    }
    const std::string key = Str(f);
    if (auto it = g_pictures.find(key); it != g_pictures.end())
        return it->second.tex ? &it->second : nullptr;
    Picture& p = g_pictures[key];
    std::vector<uint8_t> px;
    if (!radio::DecodeImage(f, px, p.w, p.h)) {
        LOG_W("menu: theme %s: could not read the picture %s (PNG / JPG, up to 4096 x 4096)", g_themeName.c_str(), v->c_str());
        return nullptr;
    }
    p.tex = IM_NEW(ImTextureData)();
    p.tex->Create(ImTextureFormat_RGBA32, p.w, p.h);
    std::memcpy(p.tex->GetPixels(), px.data(), px.size());
    ImGui::RegisterUserTexture(p.tex);
    return &p;
}
// Render thread, before the frame: load the picked theme.
void LoadTheme() {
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
            line = Trim(line);
            if (line.empty() || line[0] == ';' || line[0] == '#')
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

std::vector<Page> g_pages;
std::vector<int> g_stack;                        // [0] is the tab
std::vector<std::pair<int, Icon>> g_tabs;        // page, icon
int g_hotkeysPage = -1;
int g_pickerPage = -1, g_optionsPage = -1;     // built by the menu itself (AddTab makes them, before anything can point into g_pages)
float g_lrHeld = 0;                              // seconds left / right have been held (numbers speed up)
bool g_pad = false;                              // hints: pad buttons or keys
std::atomic<bool> g_open{false};
float g_alpha = 0;   // open/close fade
float g_selY = -1;   // animated highlight position (row), -1 = jump
float g_tabX = -1;   // animated tab underline (tab index)
int g_lastPage = -1;

// Number entry (Kind::Input)
struct Edit {
    Item* item = nullptr;
    std::string digits;
    int active = 0;  // the digit the pad's up/down change
} g_edit;
std::atomic<bool> g_editing{false};

struct Toast {
    std::string text;
    double born = -1;  // set when first drawn
    bool stay = false, leave = false;  // stays until the menu is opened; leave: fade out now
};
std::mutex g_toastMutex;
std::deque<Toast> g_toasts;
constexpr double kToastLife = 4.0;

ImU32 Fade(ImU32 c, float a) {
    unsigned alpha = unsigned(((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.0f, 1.0f) + 0.5f);
    return (c & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
}

ImU32 Mix(ImU32 a, ImU32 b, float t) {
    auto ch = [&](int sh) {
        float x = float((a >> sh) & 0xFF), y = float((b >> sh) & 0xFF);
        return unsigned(x + (y - x) * t + 0.5f) << sh;
    };
    return ch(0) | ch(8) | ch(16) | ch(24);
}

float Approach(float cur, float target, float rate, float dt) {
    return cur + (target - cur) * std::min(1.0f, rate * dt);
}

Page* Current() {
    if (g_stack.empty() || g_stack.back() < 0 || g_stack.back() >= int(g_pages.size()))
        return nullptr;
    return &g_pages[g_stack.back()];
}

bool Selectable(const Item& it) { return it.kind != Kind::Divider; }

// Rows listed: hidden items are all at the end.
int Rows(const Page& p) {
    int n = int(p.items.size());
    while (n > 0 && p.items[n - 1].hidden)
        n--;
    return n;
}

// The nearest selectable item from `from` going `dir` (wrapping); `from` itself if nothing else is.
int NextSelectable(const Page& p, int from, int dir) {
    int n = Rows(p);
    for (int k = 1; k <= n; k++) {
        int i = ((from + dir * k) % n + n) % n;
        if (Selectable(p.items[i]))
            return i;
    }
    return from;
}

void FixSelection(Page& p) {
    int n = Rows(p);
    if (n == 0)
        return;
    p.selected = std::clamp(p.selected, 0, n - 1);
    if (!Selectable(p.items[p.selected]))
        p.selected = NextSelectable(p, p.selected, 1);
}

int GetI(const Item& it) { return it.vget ? it.vget() : it.ivalue->load(); }
void SetI(Item& it, int v) {
    if (it.vset)
        it.vset(v);
    else
        it.ivalue->store(v);
}

// "<page key>/<label>": the id in menu.ini and hotkeys.ini.
std::string KeyOf(const Page& p, const Item& it) {
    return !it.key.empty() ? it.key : (p.key.empty() ? p.title : p.key) + "/" + it.label;
}

void EnterPage(int page) {
    Page& t = g_pages[page];
    if (t.onEnter) {
        t.onEnter(t);
        t.selected = std::clamp(t.selected, 0, std::max(Rows(t) - 1, 0));
    }
    FixSelection(t);
    g_selY = -1;
}

int TabIndex() {
    for (size_t i = 0; i < g_tabs.size(); i++)
        if (!g_stack.empty() && g_tabs[i].first == g_stack[0])
            return int(i);
    return 0;
}

// Another tab: always its own page (a list deep inside would be confusing), with the selection it had.
void GoTab(int dir) {
    int n = int(g_tabs.size());
    if (n < 2 || g_stack.empty())
        return;
    g_stack = {g_tabs[(TabIndex() + dir + n) % n].first};
    EnterPage(g_stack.back());
}

void Changed(Item& it) {
    if (it.action)
        it.action();
}

void Step(Item& it, int dir) {
    switch (it.kind) {
    case Kind::Int:
    case Kind::List: {
        int lo = it.kind == Kind::List ? 0 : it.imin;
        int hi = it.kind == Kind::List ? int(it.options.size()) - 1 : it.imax;
        if (hi < lo)
            return;
        int step = it.kind == Kind::List ? 1 : it.istep;
        if (it.kind == Kind::Int && (it.imax - it.imin) / std::max(1, it.istep) > 40)  // long ranges speed up while held
            step *= g_lrHeld > 2.5f ? 10 : g_lrHeld > 1.0f ? 4 : 1;
        int v = GetI(it) + dir * step;
        if (v > hi)
            v = it.wrap ? lo : hi;
        if (v < lo)
            v = it.wrap ? hi : lo;
        SetI(it, v);
        if (!it.enterApplies)
            Changed(it);
        break;
    }
    case Kind::Float: {
        float v = std::clamp(it.fvalue->load() + dir * it.fstep, it.fmin, it.fmax);
        it.fvalue->store(std::round(v / it.fstep) * it.fstep);
        Changed(it);
        break;
    }
    default:
        break;
    }
}


// ------------------------------------------------------------------ colour picker
// One shared page edits whichever colour was opened. Hue / saturation / brightness are kept as the truth while it is
// open (grey keeps its hue); the colour is written on every change and the item's action runs.
struct Pick {
    Colour* target = nullptr;
    std::function<void()> changed;
    uint32_t before = 0;
    float h = 0, s = 0, v = 1, a = 1;
} g_pick;
bool g_wheelGrab = false;     // moving on the wheel
struct PickerGeo {            // where Draw put the picker (screen pixels), for the mouse
    bool valid = false, alpha = false;
    ImVec2 c;
    float R = 0;
    ImVec2 bar[2][2];         // brightness, opacity: top left, bottom right
} g_geo;
int g_drag = 0;               // what the left button holds: 1 wheel, 2 brightness, 3 opacity
bool g_mouseWas = false;
bool g_mouseFree = false;     // the system pointer is shown (the hint says click)
ImVec2 g_mousePos;
float g_wheelHeld = 0;        // seconds a direction has been held there
uint32_t g_clip = 0;          // Copy / Paste
bool g_clipSet = false;

struct Named {
    const char* name;
    uint32_t c;
};
const Named kPresets[] = {
    {"White", IM_COL32(255, 255, 255, 255)},  {"Silver", IM_COL32(176, 182, 196, 255)}, {"Black", IM_COL32(0, 0, 0, 255)},
    {"Red", IM_COL32(255, 48, 64, 255)},      {"Orange", IM_COL32(255, 140, 40, 255)},  {"Gold", IM_COL32(255, 196, 40, 255)},
    {"Yellow", IM_COL32(255, 236, 60, 255)},  {"Lime", IM_COL32(160, 255, 60, 255)},    {"Green", IM_COL32(40, 220, 100, 255)},
    {"Teal", IM_COL32(30, 200, 170, 255)},    {"Cyan", IM_COL32(40, 220, 255, 255)},    {"Sky", IM_COL32(70, 160, 255, 255)},
    {"Blue", IM_COL32(60, 90, 255, 255)},     {"Violet", IM_COL32(128, 72, 255, 255)},  {"Purple", IM_COL32(180, 70, 255, 255)},
    {"Magenta", IM_COL32(255, 60, 220, 255)}, {"Pink", IM_COL32(255, 64, 140, 255)},    {"Rose", IM_COL32(255, 128, 168, 255)},
};

int Ch(uint32_t c, int i) { return int((c >> (i * 8)) & 0xFF); }  // 0 r, 1 g, 2 b, 3 a

void ToHsv(uint32_t c, float& h, float& s, float& v) {
    const float r = float(Ch(c, 0)) / 255, g = float(Ch(c, 1)) / 255, b = float(Ch(c, 2)) / 255;
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
    v = mx;
    if (mx <= 0)  // black: keep hue and saturation
        return;
    s = d / mx;
    if (d <= 1e-6f)  // grey: keep hue
        return;
    float hh = mx == r ? (g - b) / d : mx == g ? 2 + (b - r) / d : 4 + (r - g) / d;
    hh *= 60;
    h = hh < 0 ? hh + 360 : hh;
}

uint32_t FromHsv(float h, float s, float v, float a) {
    h = std::fmod(h, 360.0f) / 60;
    if (h < 0)
        h += 6;
    const int i = int(h) % 6;
    const float f = h - std::floor(h), p = v * (1 - s), q = v * (1 - s * f), t = v * (1 - s * (1 - f));
    float r = v, g = t, b = p;
    switch (i) {
    case 1: r = q, g = v, b = p; break;
    case 2: r = p, g = v, b = t; break;
    case 3: r = p, g = q, b = v; break;
    case 4: r = t, g = p, b = v; break;
    case 5: r = v, g = p, b = q; break;
    default: break;
    }
    auto u = [](float x) { return unsigned(std::clamp(x, 0.0f, 1.0f) * 255 + 0.5f); };
    return IM_COL32(u(r), u(g), u(b), u(a));
}

std::string Hex(uint32_t c, bool alpha) {
    char b[16];
    if (alpha)
        snprintf(b, sizeof b, "#%02X%02X%02X%02X", Ch(c, 0), Ch(c, 1), Ch(c, 2), Ch(c, 3));
    else
        snprintf(b, sizeof b, "#%02X%02X%02X", Ch(c, 0), Ch(c, 1), Ch(c, 2));
    return b;
}

void PickFrom(uint32_t c) {
    ToHsv(c, g_pick.h, g_pick.s, g_pick.v);
    g_pick.a = float(Ch(c, 3)) / 255;
}

void PickWrite() {
    if (!g_pick.target)
        return;
    const float a = g_pick.target->alpha ? g_pick.a : 1.0f;
    g_pick.target->v.store(FromHsv(g_pick.h, g_pick.s, g_pick.v, a));
    if (g_pick.changed)
        g_pick.changed();
}

void PickSet(uint32_t c, bool keepAlpha) {
    if (!g_pick.target)
        return;
    const float a = g_pick.a;
    PickFrom(c);
    if (keepAlpha)
        g_pick.a = a;
    PickWrite();
}

uint32_t PickNow() { return g_pick.target ? g_pick.target->get() : 0; }

void OpenPicker(Item& it) {
    if (g_pickerPage < 0 || !it.colour)
        return;
    g_pick = Pick{it.colour, it.action, it.colour->get()};
    PickFrom(g_pick.before);
    Page& pg = g_pages[g_pickerPage];
    pg.title = it.label;
    pg.selected = 0;
    g_wheelGrab = false;
    for (Item& o : pg.items)  // a colour without opacity hides its row
        o.hidden = o.label == "Opacity" && !it.colour->alpha;
    std::stable_sort(pg.items.begin(), pg.items.end(), [](const Item& a, const Item& b) {
        return a.hidden != b.hidden ? !a.hidden : a.order < b.order;
    });
    g_stack.push_back(g_pickerPage);
    g_selY = -1;
}

void BuildPickerPage() {
    Page& pg = g_pages[g_pickerPage];
    auto add = [&](Item it) {
        it.noSave = it.noHotkey = true;
        it.order = int(pg.items.size());
        pg.items.push_back(std::move(it));
    };
    auto num = [&](const char* label, int lo, int hi, int step, const char* fmt, std::function<int()> get,
                   std::function<void(int)> set, bool wrap = false) {
        Item it;
        it.kind = Kind::Int, it.label = label, it.imin = lo, it.imax = hi, it.istep = step, it.fmt = fmt, it.wrap = wrap;
        it.vget = std::move(get), it.vset = std::move(set);
        add(std::move(it));
    };
    {
        Item it;
        it.kind = Kind::Action, it.label = "Wheel";
        it.action = [] { g_wheelGrab = true, g_wheelHeld = 0; };
        it.right = [] { return Hex(PickNow(), false); };
        add(std::move(it));
    }
    num("Hue", 0, 359, 2, "%d\xC2\xB0", [] { return int(std::lround(g_pick.h)) % 360; },
        [](int v) { g_pick.h = float(v), PickWrite(); }, true);
    num("Saturation", 0, 100, 2, "%d%%", [] { return int(std::lround(g_pick.s * 100)); },
        [](int v) { g_pick.s = float(v) / 100, PickWrite(); });
    num("Brightness", 0, 100, 2, "%d%%", [] { return int(std::lround(g_pick.v * 100)); },
        [](int v) { g_pick.v = float(v) / 100, PickWrite(); });
    num("Opacity", 0, 100, 2, "%d%%", [] { return int(std::lround(g_pick.a * 100)); },
        [](int v) { g_pick.a = float(v) / 100, PickWrite(); });
    {
        Item d;
        d.kind = Kind::Divider, d.label = "RGB";
        add(std::move(d));
    }
    for (int ch = 0; ch < 3; ++ch) {
        static const char* names[] = {"Red", "Green", "Blue"};
        num(names[ch], 0, 255, 1, "%d", [ch] { return Ch(PickNow(), ch); }, [ch](int v) {
            uint32_t c = PickNow();
            c = (c & ~(0xFFu << (ch * 8))) | (uint32_t(std::clamp(v, 0, 255)) << (ch * 8));
            PickSet(c, true);
        });
    }
    {
        Item d;
        d.kind = Kind::Divider, d.label = "Quick";
        add(std::move(d));
    }
    {
        Item it;
        it.kind = Kind::List, it.label = "Preset", it.wrap = true;
        it.options.push_back("Own");
        for (const Named& n : kPresets)
            it.options.push_back(n.name);
        it.vget = [] {
            const uint32_t c = PickNow() | IM_COL32_A_MASK;
            for (size_t i = 0; i < std::size(kPresets); ++i)
                if (kPresets[i].c == c)
                    return int(i) + 1;
            return 0;
        };
        it.vset = [](int i) {
            if (i >= 1 && i <= int(std::size(kPresets)))
                PickSet(kPresets[i - 1].c, true);
        };
        add(std::move(it));
    }
    {
        Item it;
        it.kind = Kind::Action, it.label = "Copy";
        it.action = [] {
            g_clip = PickNow(), g_clipSet = true;
            Notify("Colour: copied " + Hex(g_clip, true));
        };
        add(std::move(it));
    }
    {
        Item it;
        it.kind = Kind::Action, it.label = "Paste";
        it.action = [] {
            if (g_clipSet)
                PickSet(g_clip, false);
        };
        it.right = [] { return g_clipSet ? Hex(g_clip, false) : std::string("Empty"); };
        add(std::move(it));
    }
    {
        Item it;
        it.kind = Kind::Action, it.label = "Undo Changes";
        it.action = [] { PickSet(g_pick.before, false); };
        add(std::move(it));
    }
    {
        Item it;
        it.kind = Kind::Action, it.label = "Default";
        it.action = [] {
            if (g_pick.target)
                PickSet(g_pick.target->def, false);
        };
        add(std::move(it));
    }
}

// Moving on the wheel: d-pad / arrows (faster the longer they are held) or the left stick; Enter / A or Back / B ends it.
void UpdateWheel(const Input& in, float dt) {
    if (in.select || in.back) {
        g_wheelGrab = false;
        return;
    }
    float dx = float((in.held & 8) != 0) - float((in.held & 4) != 0), dy = float((in.held & 2) != 0) - float((in.held & 1) != 0);
    g_wheelHeld = in.held ? g_wheelHeld + dt : 0;
    float speed = 0.25f + std::min(1.0f, g_wheelHeld * 0.8f);
    const float sx = std::fabs(in.stickX) > 0.15f ? in.stickX : 0, sy = std::fabs(in.stickY) > 0.15f ? -in.stickY : 0;
    if (sx != 0 || sy != 0)
        dx = sx, dy = sy, speed = 1.1f;
    if (dx == 0 && dy == 0)
        return;
    constexpr float kRad = 3.14159265f / 180;
    const float th = (g_pick.h - 90) * kRad;
    float x = std::cos(th) * g_pick.s + dx * speed * dt, y = std::sin(th) * g_pick.s + dy * speed * dt;
    const float r = std::sqrt(x * x + y * y);
    if (r > 1)
        x /= r, y /= r;
    g_pick.s = std::min(r, 1.0f);
    if (r > 1e-4f) {
        float h = std::atan2(y, x) / kRad + 90;
        g_pick.h = h < 0 ? h + 360 : (h >= 360 ? h - 360 : h);
    }
    PickWrite();
}

// The mouse on the picker: press on the wheel or a bar, drag to change (keeps hold of it outside, until let go).
void UpdateMouse(const Input& in) {
    const bool press = in.mouseDown && !g_mouseWas;
    g_mouseWas = in.mouseDown;
    g_mouseFree = in.mouse, g_mousePos = ImVec2(in.mouseX, in.mouseY);
    if (!in.mouse || !in.mouseDown || !g_geo.valid || !g_pick.target) {
        g_drag = 0;
        return;
    }
    const ImVec2 m(in.mouseX, in.mouseY);
    auto inBar = [&](int i) {
        const ImVec2 a = g_geo.bar[i][0], b = g_geo.bar[i][1];
        return m.x >= a.x - 6 && m.x <= b.x + 6 && m.y >= a.y - 6 && m.y <= b.y + 6;
    };
    if (press) {
        const float dx = m.x - g_geo.c.x, dy = m.y - g_geo.c.y;
        g_drag = dx * dx + dy * dy <= g_geo.R * g_geo.R * 1.1f ? 1 : inBar(0) ? 2 : g_geo.alpha && inBar(1) ? 3 : 0;
        if (g_drag)
            g_wheelGrab = false;
    }
    if (g_drag == 1) {
        constexpr float kRad = 3.14159265f / 180;
        const float dx = m.x - g_geo.c.x, dy = m.y - g_geo.c.y, r = std::sqrt(dx * dx + dy * dy);
        g_pick.s = std::min(1.0f, r / std::max(1.0f, g_geo.R));
        if (r > 0.5f) {
            const float h = std::atan2(dy, dx) / kRad + 90;
            g_pick.h = h < 0 ? h + 360 : (h >= 360 ? h - 360 : h);
        }
        PickWrite();
    } else if (g_drag == 2 || g_drag == 3) {
        const ImVec2 a = g_geo.bar[g_drag - 2][0], b = g_geo.bar[g_drag - 2][1];
        const float knob = (b.y - a.y) * 0.5f;
        const float t = std::clamp((m.x - a.x - knob) / std::max(1.0f, b.x - a.x - knob * 2), 0.0f, 1.0f);
        (g_drag == 2 ? g_pick.v : g_pick.a) = t;
        PickWrite();
    }
}

// ------------------------------------------------------------------ list choices
// Enter / A on a list: every choice on its own row; picking one sets it (and applies it). Each row can get a hotkey,
// "<list id>#<choice>".
void OpenOptions(Page& owner, Item& list) {
    if (g_optionsPage < 0 || list.options.empty())
        return;
    const int ownerPage = int(&owner - g_pages.data());
    const std::string id = KeyOf(owner, list);
    Page& pg = g_pages[g_optionsPage];
    pg.title = list.label;
    pg.items.clear();
    auto find = [ownerPage, id]() -> Item* {
        if (ownerPage < 0 || ownerPage >= int(g_pages.size()))
            return nullptr;
        Page& op = g_pages[ownerPage];
        for (Item& i : op.items)
            if (i.kind == Kind::List && KeyOf(op, i) == id)
                return &i;
        return nullptr;
    };
    for (size_t i = 0; i < list.options.size(); ++i) {
        Item it;
        it.kind = Kind::Action, it.label = list.options[i], it.noSave = true, it.noHotkey = list.noHotkey;
        it.key = id + "#" + list.options[i];
        it.order = int(i);
        it.right = [find, i] {
            Item* l = find();
            return l && GetI(*l) == int(i) ? std::string("Current") : std::string();
        };
        it.action = [find, i] {
            if (Item* l = find()) {
                SetI(*l, int(i));
                Changed(*l);
            }
            if (g_stack.size() > 1 && g_stack.back() == g_optionsPage)
                g_stack.pop_back(), g_selY = -1;
        };
        pg.items.push_back(std::move(it));
    }
    pg.selected = std::clamp(GetI(list), 0, int(pg.items.size()) - 1);
    pg.top = 0;
    g_stack.push_back(g_optionsPage);
    g_selY = -1;
}

void StartEdit(Item& it) {
    g_edit = Edit{&it, "0", 0};
    g_editing = true;
}

void EndEdit() {
    g_edit = Edit{};
    g_editing = false;
}

long long EditValue() {
    long long v = 0;
    for (char c : g_edit.digits)
        v = v * 10 + (c - '0');
    return v;
}

void Activate(Item& it) {
    switch (it.kind) {
    case Kind::Action:
        Changed(it);
        break;
    case Kind::Toggle:
        it.flag->store(!it.flag->load());
        Changed(it);
        break;
    case Kind::Submenu:
        if (it.page >= 0 && it.page < int(g_pages.size())) {
            if (it.action)
                it.action();  // e.g. which entry the page is about, before its onEnter builds it
            g_stack.push_back(it.page);
            EnterPage(it.page);
        }
        break;
    case Kind::Input:
        StartEdit(it);
        break;
    case Kind::Divider:
        break;
    case Kind::Colour:
        OpenPicker(it);
        break;
    case Kind::List:
        if (Page* p = Current())
            OpenOptions(*p, it);
        break;
    default:
        Changed(it);  // Int/Float: apply the shown value again
        break;
    }
}

// Keyboard digits and Backspace (text), pad up/down/left/right; select submits, back cancels.
void UpdateEdit(const Input& in) {
    std::string& d = g_edit.digits;
    constexpr size_t kMaxDigits = 12;
    for (char c : in.text) {
        if (c == '\b' && d == "0") {  // Backspace on an empty field: cancel
            EndEdit();
            return;
        }
        if (c == '\b') {
            if (d.size() > 1)
                d.pop_back();
            else
                d = "0";
        } else if (c >= '0' && c <= '9') {
            if (d == "0")
                d = std::string(1, c);
            else if (d.size() < kMaxDigits)
                d += c;
        }
        g_edit.active = int(d.size()) - 1;
    }
    auto bump = [&](int dir) {
        char& c = d[g_edit.active];
        c = char('0' + ((c - '0' + dir + 10) % 10));
        while (d.size() > 1 && d[0] == '0' && g_edit.active > 0)  // no leading zeros
            d.erase(d.begin()), g_edit.active--;
    };
    if (in.up)
        bump(+1);
    if (in.down)
        bump(-1);
    if (in.left)
        g_edit.active = std::max(0, g_edit.active - 1);
    if (in.right) {
        if (g_edit.active == int(d.size()) - 1 && d.size() < kMaxDigits && d != "0")
            d += '0';
        g_edit.active = std::min(int(d.size()) - 1, g_edit.active + 1);
    }
    if (g_edit.item && g_edit.item->inMax > 0 && EditValue() > g_edit.item->inMax)
        d = std::to_string(g_edit.item->inMax), g_edit.active = std::min(g_edit.active, int(d.size()) - 1);
    if (in.select) {
        Item* it = g_edit.item;
        long long v = EditValue();
        EndEdit();
        if (it && it->submit)
            it->submit(v);
    } else if (in.back) {
        EndEdit();
    }
}

// ------------------------------------------------------------------ drawing helpers
void Text(ImDrawList* dl, ImFont* f, float size, ImVec2 p, ImU32 c, const char* s, float wrap = 0) {
    dl->AddText(f, size, p, c, s, nullptr, wrap);
}

ImVec2 Measure(ImFont* f, float size, const char* s, float wrap = 0) {
    return f->CalcTextSizeA(size, FLT_MAX, wrap, s);
}

void GradientRect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 c0, ImU32 c1, float rounding, ImDrawFlags flags,
                  ImVec2 g0, ImVec2 g1) {
    // ShadeVerts...KeepAlpha keeps the vertices' own alpha: draw them with the gradient's alpha (the menu's fade).
    unsigned alpha = std::min((c0 >> IM_COL32_A_SHIFT) & 0xFF, (c1 >> IM_COL32_A_SHIFT) & 0xFF);
    if (alpha == 0)
        return;
    int start = dl->VtxBuffer.Size;
    dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, alpha), rounding, flags);
    ImGui::ShadeVertsLinearColorGradientKeepAlpha(dl, start, dl->VtxBuffer.Size, g0, g1, c0, c1);
}

void Chevron(ImDrawList* dl, ImVec2 c, float size, int dir, ImU32 col, float thick) {
    // dir: 1 right, -1 left
    ImVec2 pts[3] = {{c.x - dir * size * 0.5f, c.y - size}, {c.x + dir * size * 0.5f, c.y},
                     {c.x - dir * size * 0.5f, c.y + size}};
    dl->AddPolyline(pts, 3, col, ImDrawFlags_None, thick);
}

// A colour on a checkerboard (so opacity shows), rounded, outlined.
void Swatch(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float r, float s, float alpha, ImU32 outline) {
    dl->AddRectFilled(a, b, Fade(IM_COL32(200, 200, 208, 255), alpha), r);
    const float cell = 5 * s;
    dl->PushClipRect(a, b, true);
    for (float y = a.y; y < b.y; y += cell)
        for (float x = a.x + (int((y - a.y) / cell) % 2 ? cell : 0); x < b.x; x += cell * 2)
            dl->AddRectFilled({x, y}, {std::min(x + cell, b.x), std::min(y + cell, b.y)}, Fade(IM_COL32(120, 120, 130, 255), alpha));
    dl->PopClipRect();
    dl->AddRectFilled(a, b, Fade(col, alpha), r);
    dl->AddRect(a, b, Fade(outline, alpha), r, 0, 1.2f * s);
}

// The picker beside the menu: the wheel (hue around, saturation outwards, at the chosen brightness), brightness and
// opacity bars, before / now, the hex value. Lit: the part the selected row changes.
void DrawPicker(ImDrawList* dl, float x, float y, float w, float s, float a, const Item* selItem, double now) {
    const uint32_t cur = PickNow();
    const bool withAlpha = g_pick.target && g_pick.target->alpha;
    const float pad = 14 * s, R = (w - pad * 2) * 0.5f;
    const float barH = 14 * s, gap = 12 * s;
    const float hintH = 26 * s;
    const float h = pad + R * 2 + gap + (barH + gap) * (withAlpha ? 2 : 1) + 30 * s + hintH + pad;
    const std::string sel = selItem ? selItem->label : "";
    auto over = [&](ImVec2 c0, ImVec2 c1) {  // the free pointer is on it (or holds it)
        return g_mouseFree && g_mousePos.x >= c0.x && g_mousePos.x <= c1.x && g_mousePos.y >= c0.y && g_mousePos.y <= c1.y;
    };
    const ImVec2 wc(x + w * 0.5f, y + pad + R);
    const bool wheelHover = g_drag == 1 || (g_mouseFree && (g_mousePos.x - wc.x) * (g_mousePos.x - wc.x) +
                                                                   (g_mousePos.y - wc.y) * (g_mousePos.y - wc.y) <= R * R * 1.1f);
    const bool wheelLit = g_wheelGrab || wheelHover || sel == "Wheel" || sel == "Hue" || sel == "Saturation";
    dl->AddRectFilled({x, y}, {x + w, y + h}, Fade(T.panel, a), T.rounding * s);
    GradientRect(dl, {x, y}, {x + w, y + 2 * s}, Fade(T.accentA, a), Fade(T.accentB, a), 0, 0, {x, y}, {x + w, y});

    // wheel: a fan, white (times brightness) in the middle, full hue at the rim
    const ImVec2 c = wc;
    g_geo.valid = true, g_geo.alpha = withAlpha, g_geo.c = c, g_geo.R = R;
    constexpr int kSeg = 120;
    constexpr float kRad = 3.14159265f / 180;
    const ImVec2 uv = ImGui::GetDrawListSharedData()->TexUvWhitePixel;
    const ImU32 mid = Fade(FromHsv(0, 0, g_pick.v, 1), a);
    dl->PrimReserve(kSeg * 3, kSeg + 1);
    const ImDrawIdx base = ImDrawIdx(dl->_VtxCurrentIdx);
    dl->PrimWriteVtx(c, uv, mid);
    for (int i = 0; i < kSeg; ++i) {
        const float hue = 360.0f * float(i) / kSeg, th = (hue - 90) * kRad;
        dl->PrimWriteVtx({c.x + std::cos(th) * R, c.y + std::sin(th) * R}, uv, Fade(FromHsv(hue, 1, g_pick.v, 1), a));
    }
    for (int i = 0; i < kSeg; ++i)
        dl->PrimWriteIdx(base), dl->PrimWriteIdx(ImDrawIdx(base + 1 + i)), dl->PrimWriteIdx(ImDrawIdx(base + 1 + (i + 1) % kSeg));
    dl->AddCircle(c, R + 1.5f * s, Fade(wheelLit ? Mix(T.accentA, T.accentB, 0.5f) : IM_COL32(255, 255, 255, 40), a), 96,
                  (wheelLit ? 2.5f : 1.2f) * s);
    {  // the cursor
        const float th = (g_pick.h - 90) * kRad;
        const ImVec2 p(c.x + std::cos(th) * g_pick.s * R, c.y + std::sin(th) * g_pick.s * R);
        const float pr = (g_wheelGrab ? 9.0f + std::sin(float(now) * 6) * 1.2f : 7.0f) * s;
        dl->AddCircleFilled(p, pr, Fade(cur | IM_COL32_A_MASK, a), 24);
        dl->AddCircle(p, pr, Fade(IM_COL32(255, 255, 255, 255), a), 24, 2.2f * s);
        dl->AddCircle(p, pr + 1.6f * s, Fade(IM_COL32(0, 0, 0, 140), a), 24, 1.2f * s);
    }
    float by = y + pad + R * 2 + gap;
    auto bar = [&](ImU32 c0, ImU32 c1, float t, bool lit, bool checker) {
        const ImVec2 b0(x + pad, by), b1(x + w - pad, by + barH);
        lit = lit || g_drag == (checker ? 3 : 2) || over({b0.x - 6 * s, b0.y - 6 * s}, {b1.x + 6 * s, b1.y + 6 * s});
        g_geo.bar[checker ? 1 : 0][0] = b0, g_geo.bar[checker ? 1 : 0][1] = b1;
        if (checker)
            Swatch(dl, b0, b1, 0, 0, s, a, 0);
        const ImU32 f0 = Fade(c0, a), f1 = Fade(c1, a);  // Fade keeps each end's own alpha (times the menu's)
        dl->AddRectFilledMultiColor(b0, b1, f0, f1, f1, f0);
        dl->AddRect(b0, b1, Fade(lit ? Mix(T.accentA, T.accentB, 0.5f) : IM_COL32(255, 255, 255, 40), a), 0, 0, (lit ? 2.0f : 1.0f) * s);
        const float mx = b0.x + barH * 0.5f + (b1.x - b0.x - barH) * std::clamp(t, 0.0f, 1.0f);
        dl->AddCircleFilled({mx, by + barH * 0.5f}, barH * 0.62f, Fade(IM_COL32(255, 255, 255, 255), a), 20);
        dl->AddCircle({mx, by + barH * 0.5f}, barH * 0.62f, Fade(IM_COL32(0, 0, 0, 150), a), 20, 1.2f * s);
        by += barH + gap;
    };
    bar(IM_COL32(0, 0, 0, 255), FromHsv(g_pick.h, g_pick.s, 1, 1), g_pick.v, sel == "Brightness", false);
    if (withAlpha)
        bar(cur & ~IM_COL32_A_MASK, cur | IM_COL32_A_MASK, g_pick.a, sel == "Opacity", true);
    // before / now, the value
    const float sw = 42 * s, sh = 22 * s;
    Swatch(dl, {x + pad, by}, {x + pad + sw, by + sh}, g_pick.before, 4 * s, s, a, IM_COL32(255, 255, 255, 60));
    Swatch(dl, {x + pad + sw + 4 * s, by}, {x + pad + sw * 2 + 4 * s, by + sh}, cur, 4 * s, s, a, IM_COL32(255, 255, 255, 90));
    const std::string hex = Hex(cur, withAlpha);
    const ImVec2 hs = Measure(g_bold ? g_bold : g_body, 17 * s, hex.c_str());
    Text(dl, g_bold ? g_bold : g_body, 17 * s, {x + w - pad - hs.x, by + (sh - hs.y) * 0.5f}, Fade(T.text, a), hex.c_str());
    // how to pick: the mouse when the pointer is free, else the Wheel row
    const char* hint = g_wheelGrab  ? "MOVE, THEN A / ENTER TO KEEP"
                       : g_mouseFree ? "CLICK OR DRAG TO PICK"
                                     : "A / ENTER ON WHEEL TO PICK";
    by += sh + 10 * s;
    dl->AddLine({x + pad, by}, {x + w - pad, by}, Fade(IM_COL32(255, 255, 255, 30), a), 1 * s);
    ImFont* hf = g_heading ? g_heading : g_body;
    const ImVec2 ts = Measure(hf, 15 * s, hint);
    Text(dl, hf, 15 * s, {x + (w - ts.x) * 0.5f, by + (hintH - 6 * s - ts.y) * 0.5f + 3 * s},
         Fade(g_wheelGrab || g_drag ? Mix(T.accentA, T.accentB, 0.5f) : T.textDim, a), hint);
}

std::string ValueText(const Item& it) {
    char buf[64];
    switch (it.kind) {
    case Kind::Int:
        snprintf(buf, sizeof(buf), it.fmt && std::strchr(it.fmt, 'd') ? it.fmt : "%d", GetI(it));
        return buf;
    case Kind::Float:
        snprintf(buf, sizeof(buf), it.fmt, double(it.fvalue->load()));
        return buf;
    case Kind::List: {
        int i = GetI(it);
        return i >= 0 && i < int(it.options.size()) ? it.options[i] : "-";
    }
    default:
        return {};
    }
}

// Deterministic "random" for the skyline.
float Hash01(int i) {
    uint32_t h = uint32_t(i) * 2654435761u;
    h ^= h >> 13, h *= 0x5bd1e995u, h ^= h >> 15;
    return float(h & 0xFFFF) / 65535.0f;
}

void DrawBannerTitle(ImDrawList* dl, float x, float y, float w, float h, float s, float a);

// The banner: a night sky over a city skyline (or the theme's picture), the name across it.
void DrawBanner(ImDrawList* dl, float x, float y, float w, float h, float s, float a, double now) {
    const float r = T.rounding * s;
    if (h <= 0)
        return;
    if (g_banner && g_banner->tex) {  // the theme's picture, filling the banner (cropped to keep its shape)
        const float pa = float(g_banner->w) / float(g_banner->h), ba = w / h;
        ImVec2 uv0(0, 0), uv1(1, 1);
        if (pa > ba)
            uv0.x = (1 - ba / pa) * 0.5f, uv1.x = 1 - uv0.x;
        else
            uv0.y = (1 - pa / ba) * 0.5f, uv1.y = 1 - uv0.y;
        dl->AddImageRounded(ImTextureRef(g_banner->tex), {x, y}, {x + w, y + h}, uv0, uv1, Fade(IM_COL32_WHITE, a), r,
                            ImDrawFlags_RoundCornersTop);
    }
    if (!g_bannerSky) {
        DrawBannerTitle(dl, x, y, w, h, s, a);
        return;
    }
    dl->PushClipRect({x, y}, {x + w, y + h}, true);
    // sky: night blue to violet (rounded top corners), violet to a pink horizon
    float h1 = h * 0.55f;
    GradientRect(dl, {x, y}, {x + w, y + h1 + 1}, Fade(T.skyTop, a), Fade(T.skyMid, a), r,
                 ImDrawFlags_RoundCornersTop, {x, y}, {x, y + h1});
    GradientRect(dl, {x, y + h1}, {x + w, y + h}, Fade(T.skyMid, a), Fade(T.skyLow, a), 0, 0, {x, y + h1},
                 {x, y + h});
    // stars, twinkling (clear of the rounded corners)
    for (int i = 0; i < 46; i++) {
        float sx = x + r + Hash01(i * 3 + 1) * (w - 2 * r), sy = y + 4 * s + Hash01(i * 3 + 2) * h * 0.5f;
        float tw = 0.55f + 0.45f * std::sin(float(now) * (1.3f + Hash01(i * 7) * 2.0f) + i);
        float rad = (0.6f + Hash01(i * 5) * 0.9f) * s;
        dl->AddCircleFilled({sx, sy}, rad, Fade(IM_COL32(255, 255, 255, 200), a * tw), 6);
    }
    // moon
    ImVec2 moon{x + w * 0.83f, y + h * 0.27f};
    dl->AddCircleFilled(moon, 13 * s, Fade(IM_COL32(255, 236, 214, 60), a), 32);
    dl->AddCircleFilled(moon, 9 * s, Fade(IM_COL32(255, 240, 222, 235), a), 32);
    // far skyline, then the near one with lit windows
    auto skyline = [&](int seed, float base, float minH, float maxH, ImU32 col, bool windows) {
        float bx = x - 6 * s;
        int i = 0;
        while (bx < x + w) {
            float bw = (14 + Hash01(seed + i * 11) * 26) * s;
            float bh = (minH + Hash01(seed + i * 17) * (maxH - minH)) * s;
            float top = y + h - base * s - bh;
            dl->AddRectFilled({bx, top}, {bx + bw - 2 * s, y + h}, Fade(col, a));
            if (Hash01(seed + i * 23) > 0.7f)  // antenna
                dl->AddLine({bx + bw * 0.5f, top}, {bx + bw * 0.5f, top - 7 * s}, Fade(col, a), 1.5f * s);
            if (windows)
                for (float wy = top + 5 * s; wy < y + h - 6 * s; wy += 6 * s)
                    for (float wx = bx + 3 * s; wx < bx + bw - 6 * s; wx += 5 * s) {
                        int k = int(wx * 7 + wy * 13);
                        if (Hash01(k) > 0.78f)
                            dl->AddRectFilled({wx, wy}, {wx + 2 * s, wy + 2.5f * s},
                                              Fade(T.window, a * (0.45f + 0.55f * Hash01(k + 1))));
                    }
            bx += bw;
            i++;
        }
    };
    skyline(100, 6, 22, 52, T.cityFar, false);
    skyline(300, 0, 12, 40, T.city, true);
    // depth: a dark fade at the bottom, a light line at the top
    dl->AddRectFilledMultiColor({x, y + h * 0.7f}, {x + w, y + h}, 0, 0, Fade(IM_COL32(0, 0, 0, 110), a),
                                Fade(IM_COL32(0, 0, 0, 110), a));
    dl->PopClipRect();
    DrawBannerTitle(dl, x, y, w, h, s, a);
}

void DrawBannerTitle(ImDrawList* dl, float x, float y, float w, float h, float s, float a) {
    if (g_bannerTitle.empty())
        return;
    // title with a soft glow
    const char* title = g_bannerTitle.c_str();
    float size = 60 * s * std::min(1.0f, h / (112 * s));
    ImVec2 ts = Measure(g_title, size, title);
    ImVec2 pos{x + (w - ts.x) * 0.5f, y + (h - ts.y) * 0.42f};
    const ImU32 glowCol = (T.glow & ~IM_COL32_A_MASK) | (std::min(255u, ((T.glow >> IM_COL32_A_SHIFT) & 0xFF) * 4) << IM_COL32_A_SHIFT);
    glow::Text(dl, g_title, size, {pos.x, pos.y + 2 * s}, Fade(glowCol, a), title);  // soft light under the name
    glow::Text(dl, g_title, size, {pos.x + 2 * s, pos.y + 3 * s}, Fade(IM_COL32(0, 0, 0, 150), a), title);  // and a soft shadow
    Text(dl, g_title, size, pos, Fade(T.text, a), title);
}

// Line icons on a 24 x 24 grid.
void DrawIcon(ImDrawList* dl, Icon icon, ImVec2 c, float size, ImU32 col) {
    const float k = size / 24, th = 1.8f * k;
    auto P = [&](float x, float y) { return ImVec2{c.x + (x - 12) * k, c.y + (y - 12) * k}; };
    auto line = [&](std::initializer_list<ImVec2> pts, bool closed = false) {
        for (const ImVec2& v : pts)
            dl->PathLineTo(v);
        dl->PathStroke(col, closed ? ImDrawFlags_Closed : ImDrawFlags_None, th);
    };
    auto curve = [&](ImVec2 start, std::initializer_list<ImVec2> b) {  // cubic segments: 3 points each
        dl->PathLineTo(start);
        for (auto it = b.begin(); it != b.end(); it += 3)
            dl->PathBezierCubicCurveTo(it[0], it[1], it[2], 12);
        dl->PathStroke(col, ImDrawFlags_None, th);
    };
    auto circle = [&](float x, float y, float r) { dl->AddCircle(P(x, y), r * k, col, 32, th); };
    switch (icon) {
    case Icon::Player:
        circle(12, 8, 4);
        curve(P(4, 20), {P(5, 16), P(8, 14), P(12, 14), P(16, 14), P(19, 16), P(20, 20)});
        break;
    case Icon::Vehicle:
        line({P(3, 16), P(3, 13), P(5, 12), P(7, 7), P(17, 7), P(19, 12), P(21, 13), P(21, 16)}, true);
        line({P(5, 12), P(19, 12)});
        line({P(6, 16), P(6, 18.5f)});
        line({P(18, 16), P(18, 18.5f)});
        break;
    case Icon::Combat:
        circle(12, 12, 7);
        line({P(12, 2), P(12, 7)});
        line({P(12, 17), P(12, 22)});
        line({P(2, 12), P(7, 12)});
        line({P(17, 12), P(22, 12)});
        break;
    case Icon::View:
        curve(P(2, 12), {P(5, 7), P(8, 5), P(12, 5), P(16, 5), P(19, 7), P(22, 12)});
        curve(P(22, 12), {P(19, 17), P(16, 19), P(12, 19), P(8, 19), P(5, 17), P(2, 12)});
        circle(12, 12, 3);
        break;
    case Icon::World:
        circle(12, 12, 9);
        line({P(3, 12), P(21, 12)});
        curve(P(12, 3), {P(15, 6), P(16, 9), P(16, 12), P(16, 15), P(15, 18), P(12, 21)});
        curve(P(12, 21), {P(9, 18), P(8, 15), P(8, 12), P(8, 9), P(9, 6), P(12, 3)});
        break;
    case Icon::Story:
        dl->AddRect(P(5, 4), P(19, 20), col, 2.5f * k, 0, th);
        line({P(9, 9), P(15, 9)});
        line({P(9, 13), P(15, 13)});
        break;
    case Icon::Radio:
        line({P(9, 18), P(9, 6), P(19, 4), P(19, 16)});
        circle(6.5f, 18, 2.5f);
        circle(16.5f, 16, 2.5f);
        break;
    case Icon::Scripts:  // </>
        line({P(8, 7), P(3, 12), P(8, 17)});
        line({P(16, 7), P(21, 12), P(16, 17)});
        line({P(14, 5), P(10, 19)});
        break;
    case Icon::Settings:
        line({P(4, 7), P(13, 7)});
        circle(15.5f, 7, 2.5f);
        line({P(18, 7), P(20.5f, 7)});
        line({P(3.5f, 17), P(6, 17)});
        circle(8.5f, 17, 2.5f);
        line({P(11, 17), P(20, 17)});
        break;
    }
}

// Notifications (2026-12-21, owner: smaller, calmer): a slim dark strip at the top right, a coloured edge (red for
// problems), the title (text before ": " when short) in the accent colour, the message, a hairline running down its life.
void DrawToasts(ImDrawList* dl, float W, float s, double now) {
    std::lock_guard<std::mutex> lock(g_toastMutex);
    std::erase_if(g_toasts, [&](Toast& t) { return !t.stay && !t.leave && t.born >= 0 && now - t.born > kToastLife; });
    ImFont* bold = g_bold ? g_bold : g_body;
    float y = 28 * s;
    const float w = 320 * s, padX = 12 * s, padY = 8 * s, size = 15 * s, wrap = w - padX * 2 - 3 * s;
    int shown = 0;
    for (auto& t : g_toasts) {
        if (shown++ == 4)
            break;
        if (t.born < 0)
            t.born = now;
        if (t.leave)
            t.stay = t.leave = false, t.born = now - kToastLife + 0.4;
        double age = now - t.born;
        if (t.stay)
            age = std::min(age, 1.0);
        float a = std::clamp(float(std::min({1.0, age / 0.18, (kToastLife - age) / 0.4})), 0.0f, 1.0f);
        const float e = 1 - (1 - a) * (1 - a) * (1 - a);
        const float x = W - 28 * s - w + (1 - e) * 30 * s;

        std::string title, body = t.text;
        if (size_t c = t.text.find(": "); c != std::string::npos && c > 0 && c <= 28 && t.text.find('\n') > c)
            title = t.text.substr(0, c), body = t.text.substr(c + 2);
        if (!body.empty() && body[0] >= 'a' && body[0] <= 'z' && !title.empty())
            body[0] = char(body[0] - 'a' + 'A');
        auto has = [&](const char* w) { return t.text.find(w) != std::string::npos; };
        const bool bad = has("Unavailable") || has("unavailable") || has("failed") || has("cannot") || has("not given") ||
                         has("refused") || has("not found");
        const ImU32 accent = bad ? IM_COL32(255, 84, 84, 255) : T.accentA, accent2 = bad ? IM_COL32(200, 40, 60, 255) : T.accentB;

        const float tw = title.empty() ? 0 : Measure(bold, size, title.c_str()).x + 8 * s;
        const ImVec2 bs = Measure(g_body, size, body.c_str(), wrap - tw);
        const float h = bs.y + padY * 2;
        dl->AddRectFilled({x, y}, {x + w, y + h}, Fade(T.bar, a * 0.92f), 6 * s);
        GradientRect(dl, {x, y}, {x + 3 * s, y + h}, Fade(accent, a), Fade(accent2, a), 6 * s, ImDrawFlags_RoundCornersLeft,
                     {x, y}, {x, y + h});
        if (!title.empty())
            Text(dl, bold, size, {x + padX + 3 * s, y + padY}, Fade(accent, a), title.c_str());
        Text(dl, g_body, size, {x + padX + 3 * s + tw, y + padY}, Fade(T.text, a), body.c_str(), wrap - tw);
        if (!t.stay) {
            const float left = std::clamp(float(1 - age / kToastLife), 0.0f, 1.0f);
            dl->AddLine({x + 3 * s, y + h - 1 * s}, {x + 3 * s + (w - 9 * s) * left, y + h - 1 * s}, Fade(accent, a * 0.6f), 1 * s);
        }
        y += h + 6 * s;
    }
}

}  // namespace

// ------------------------------------------------------------------ building
int AddPage(const std::string& title, const std::string& key) {
    Page& p = g_pages.emplace_back();
    p.title = title;
    p.key = key;
    return int(g_pages.size()) - 1;
}

int AddTab(const std::string& title, Icon icon, const std::string& key) {
    if (g_pickerPage < 0) {  // the menu's own pages, made before anything can hold a pointer into g_pages
        g_pickerPage = AddPage("Colour", "Colour Picker");
        BuildPickerPage();
        g_optionsPage = AddPage("Choices", "Choices");
    }
    int page = AddPage(title, key);
    g_tabs.push_back({page, icon});
    return page;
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

void SetOnEnter(int page, std::function<void(Page&)> fn) { g_pages.at(page).onEnter = std::move(fn); }

Item& Add(int page, Item item) {
    auto& items = g_pages.at(page).items;
    item.order = int(items.size());
    return items.emplace_back(std::move(item));
}

Item& Last(int page) { return g_pages.at(page).items.back(); }

Item& AddAction(int page, std::string label, std::string desc, std::function<void()> fn) {
    Item it;
    it.kind = Kind::Action;
    it.label = std::move(label);
    it.desc = std::move(desc);
    it.action = std::move(fn);
    return Add(page, std::move(it));
}

Item& AddToggle(int page, std::string label, std::string desc, std::atomic<bool>* flag, std::function<void()> fn) {
    Item it;
    it.kind = Kind::Toggle;
    it.label = std::move(label);
    it.desc = std::move(desc);
    it.flag = flag;
    it.action = std::move(fn);
    it.anim = flag->load() ? 1.0f : 0.0f;
    return Add(page, std::move(it));
}

Item& AddSubmenu(int page, std::string label, std::string desc, int target) {
    Item it;
    it.kind = Kind::Submenu;
    it.label = std::move(label);
    it.desc = std::move(desc);
    it.page = target;
    return Add(page, std::move(it));
}

Item& AddInt(int page, std::string label, std::string desc, std::atomic<int>* v, int lo, int hi, int step,
             std::function<void()> fn) {
    Item it;
    it.kind = Kind::Int;
    it.label = std::move(label);
    it.desc = std::move(desc);
    it.ivalue = v;
    it.imin = lo;
    it.imax = hi;
    it.istep = step;
    it.wrap = false;
    it.action = std::move(fn);
    return Add(page, std::move(it));
}

Item& AddFloat(int page, std::string label, std::string desc, std::atomic<float>* v, float lo, float hi, float step,
               const char* fmt, std::function<void()> fn) {
    Item it;
    it.kind = Kind::Float;
    it.label = std::move(label);
    it.desc = std::move(desc);
    it.fvalue = v;
    it.fmin = lo;
    it.fmax = hi;
    it.fstep = step;
    it.fmt = fmt;
    it.action = std::move(fn);
    return Add(page, std::move(it));
}

Item& AddList(int page, std::string label, std::string desc, std::atomic<int>* index, std::vector<std::string> options,
              std::function<void()> fn) {
    Item it;
    it.kind = Kind::List;
    it.label = std::move(label);
    it.desc = std::move(desc);
    it.ivalue = index;
    it.options = std::move(options);
    it.action = std::move(fn);
    return Add(page, std::move(it));
}

Item& AddDivider(int page, std::string label) {
    Item it;
    it.kind = Kind::Divider;
    it.label = std::move(label);
    return Add(page, std::move(it));
}

Item& AddColour(int page, std::string label, std::string desc, Colour* c, std::function<void()> fn) {
    Item it;
    it.kind = Kind::Colour;
    it.label = std::move(label);
    it.desc = std::move(desc);
    it.colour = c;
    it.action = std::move(fn);
    return Add(page, std::move(it));
}

Item& AddInput(int page, std::string label, std::string desc, long long max, std::string prefix,
               std::function<void(long long)> submit) {
    Item it;
    it.kind = Kind::Input;
    it.label = std::move(label);
    it.desc = std::move(desc);
    it.inMax = max;
    it.inPrefix = std::move(prefix);
    it.submit = std::move(submit);
    return Add(page, std::move(it));
}

static std::atomic<bool> g_refresh{false};  // set from any thread, handled on the render thread
void Refresh() { g_refresh = true; }
void ShowOnly(Page& p, const std::function<bool(const Item&)>& show) {
    for (Item& it : p.items)
        it.hidden = !show(it);
    std::stable_sort(p.items.begin(), p.items.end(), [](const Item& a, const Item& b) {
        return a.hidden != b.hidden ? !a.hidden : a.order < b.order;
    });
}

// ------------------------------------------------------------------ hotkeys
namespace {
std::mutex g_hkMutex;                        // g_hotkeys is read by the input thread
std::vector<std::pair<std::string, uint32_t>> g_hotkeys;  // "Page/Label" -> code
std::filesystem::path g_hkPath;
std::atomic<bool> g_binding{false};
std::string g_bindKey, g_bindLabel;          // render thread: the item being bound

constexpr const char *kOpenKeyId = "Skyline/Open Key", *kOpenPadId = "Skyline/Open Pad";
constexpr int kOpenKeys[] = {VK_F9, VK_F10, VK_F12};
constexpr uint16_t kOpenPads[] = {0x0208, 0x0104, 0x0108};  // RB + right, LB + left, LB + right
std::atomic<int> g_openKey{kOpenKeys[0]};
std::atomic<uint16_t> g_openPad{kOpenPads[0]};
std::atomic<bool> g_openKeyPicked{false}, g_openPadPicked{false}, g_bindingOpen{false};

// "" = can open the menu
std::string WhyNotOpen(uint32_t code) {
    const uint32_t v = code & 0xFFFF;
    if (code & kHotkeyPad)
        return v & (v - 1) ? "" : "Hold at least two buttons";
    for (int k : std::initializer_list<int>{VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_RETURN, VK_BACK, kBindKey, VK_SPACE, VK_SHIFT, VK_LSHIFT, VK_LCONTROL,
                  int('Q'), int('E'), int('W'), int('A'), int('S'), int('D')})
        if (int(v) == k)
            return HotkeyName(code) + " is needed elsewhere";
    return v >= VK_NUMPAD0 && v <= VK_NUMPAD9 ? "The numpad moves in the menu" : "";
}

uint32_t HotkeyOf(const std::string& key) {
    std::lock_guard lk(g_hkMutex);
    for (auto& [k, c] : g_hotkeys)
        if (k == key)
            return c;
    return 0;
}

void SaveHotkeys() {
    std::string text;
    {
        std::lock_guard lk(g_hkMutex);
        for (auto& [k, c] : g_hotkeys) {
            char v[32];
            snprintf(v, sizeof v, "%s:%X", (c & kHotkeyPad) ? "P" : "K", c & 0xFFFF);
            text += k + "=" + v + "\n";
        }
        char v[64];
        if (g_openKeyPicked)
            snprintf(v, sizeof v, "%s=K:%X\n", kOpenKeyId, g_openKey.load()), text += v;
        if (g_openPadPicked)
            snprintf(v, sizeof v, "%s=P:%X\n", kOpenPadId, g_openPad.load()), text += v;
    }
    if (g_hkPath.empty())
        return;
    const std::string tmp = g_hkPath.string() + ".tmp";
    if (FILE* f = fopen(tmp.c_str(), "wb")) {
        bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
        ok = fclose(f) == 0 && ok;
        if (ok)
            rename(tmp.c_str(), g_hkPath.c_str());
    }
}

void SetHotkey(const std::string& key, uint32_t code) {
    {
        std::lock_guard lk(g_hkMutex);
        std::erase_if(g_hotkeys, [&](auto& kv) { return kv.first == key || (code && kv.second == code); });
        if (code)
            g_hotkeys.push_back({key, code});
    }
    SaveHotkeys();
}

void StartBind(Page& p, Item& it) {
    if (it.noHotkey)
        return;
    if ((it.kind != Kind::Toggle && it.kind != Kind::Action && it.kind != Kind::List) || it.enterApplies)
        return Notify(it.kind == Kind::Int || it.kind == Kind::Float ? "Hotkeys work on switches, choices and actions"
                                                                     : "Hotkeys work on switches, choices and actions (A on a choice lists each one)");
    g_bindKey = KeyOf(p, it);
    g_bindLabel = it.label;
    g_bindingOpen = false;
    g_binding = true;
}

void FinishBind(uint32_t result) {
    g_binding = false;
    const bool open = g_bindingOpen.exchange(false);
    if (result == kBindCancel)
        return;
    if (open) {
        if (result == kBindClear)
            result = g_bindKey == kOpenPadId ? kHotkeyPad | kOpenPads[0] : kHotkeyKey | uint32_t(kOpenKeys[0]);
        if (std::string why = WhyNotOpen(result); !why.empty())
            return Notify(why);
        {
            std::lock_guard lk(g_hkMutex);
            std::erase_if(g_hotkeys, [&](auto& kv) { return kv.second == result; });
        }
        if (result & kHotkeyPad)
            g_openPad = uint16_t(result), g_openPadPicked = true;
        else
            g_openKey = int(result & 0xFF), g_openKeyPicked = true;
        SaveHotkeys();
        return Notify("Skyline opens with " + HotkeyName(kHotkeyKey | uint32_t(g_openKey.load())) + " or " + HotkeyName(kHotkeyPad | g_openPad.load()));
    }
    if (Page* p = Current(); p && g_hotkeysPage >= 0 && p == &g_pages[g_hotkeysPage])
        Refresh();
    if (result == kBindClear) {
        SetHotkey(g_bindKey, 0);
        return Notify(g_bindLabel + ": hotkey removed");
    }
    SetHotkey(g_bindKey, result);
    Notify(g_bindLabel + ": " + HotkeyName(result));
}

// A pressed hotkey: every item bound to it (pages built later find theirs by key).
void Fire(uint32_t code) {
    std::string key;
    {
        std::lock_guard lk(g_hkMutex);
        for (auto& [k, c] : g_hotkeys)
            if (c == code)
                key = k;
    }
    if (key.empty())
        return;
    if (const size_t hash = key.find('#'); hash != std::string::npos) {  // one choice of a list
        const std::string list = key.substr(0, hash), choice = key.substr(hash + 1);
        for (Page& p : g_pages)
            for (Item& it : p.items)
                if (!it.proxy && it.kind == Kind::List && int(&p - g_pages.data()) != g_optionsPage && KeyOf(p, it) == list) {
                    auto at = std::find(it.options.begin(), it.options.end(), choice);
                    if (at == it.options.end())
                        return Notify(it.label + ": " + choice + " not found");
                    SetI(it, int(at - it.options.begin()));
                    Changed(it);
                    Notify(it.label + ": " + choice);
                    return;
                }
        return;
    }
    for (Page& p : g_pages)
        for (Item& it : p.items)
            if (!it.proxy && KeyOf(p, it) == key) {
                if (it.kind == Kind::Toggle) {
                    it.flag->store(!it.flag->load());
                    Changed(it);
                    Notify(it.label + (it.flag->load() ? ": On" : ": Off"));
                } else if (it.kind == Kind::List) {
                    Step(it, +1);
                    Notify(it.label + ": " + ValueText(it));
                } else if (it.kind == Kind::Action) {
                    Changed(it);
                }
                return;
            }
}
}  // namespace

void LoadHotkeys(const std::filesystem::path& path) {
    g_hkPath = path;
    std::vector<std::pair<std::string, uint32_t>> v;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            std::string s = line;
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
                s.pop_back();
            size_t eq = s.rfind('=');
            if (eq == std::string::npos || eq + 3 > s.size() || s[eq + 2] != ':')
                continue;
            uint32_t c = uint32_t(strtoul(s.c_str() + eq + 3, nullptr, 16)) & 0xFFFF;
            if (!c)
                continue;
            const uint32_t code = c | (s[eq + 1] == 'P' ? kHotkeyPad : kHotkeyKey);
            const std::string id = s.substr(0, eq);
            if (id == kOpenKeyId || id == kOpenPadId) {
                if ((id == kOpenPadId) != bool(code & kHotkeyPad) || !WhyNotOpen(code).empty())
                    continue;
                if (code & kHotkeyPad)
                    g_openPad = uint16_t(code), g_openPadPicked = true;
                else
                    g_openKey = int(code & 0xFF), g_openKeyPicked = true;
                continue;
            }
            v.push_back({id, code});
        }
        fclose(f);
    }
    std::lock_guard lk(g_hkMutex);
    g_hotkeys = std::move(v);
}

bool Binding() { return g_binding.load(); }
bool BindingOpen() { return g_bindingOpen.load(); }
int OpenKey() { return g_openKey.load(); }
uint16_t OpenPad() { return g_openPad.load(); }

void BindOpen(bool pad) {
    g_bindKey = pad ? kOpenPadId : kOpenKeyId;
    g_bindLabel = "Open";
    g_bindingOpen = true;
    g_binding = true;
}

bool MoveOpen(const std::vector<int>& takenKeys, uint16_t takenPad) {
    bool changed = false;
    std::lock_guard lk(g_hkMutex);
    auto used = [](uint32_t code) { return std::any_of(g_hotkeys.begin(), g_hotkeys.end(), [&](auto& kv) { return kv.second == code; }); };
    auto taken = [&](int k) { return std::find(takenKeys.begin(), takenKeys.end(), k) != takenKeys.end(); };
    if (!g_openKeyPicked && taken(g_openKey))
        for (int k : kOpenKeys)
            if (!taken(k) && !used(kHotkeyKey | uint32_t(k))) {
                g_openKey = k, changed = true;
                break;
            }
    if (!g_openPadPicked && takenPad == g_openPad)
        for (uint16_t p : kOpenPads)
            if (p != takenPad && !used(kHotkeyPad | p)) {
                g_openPad = p, changed = true;
                break;
            }
    return changed;
}

int HotkeyCount() {
    std::lock_guard lk(g_hkMutex);
    return int(g_hotkeys.size());
}

int AddHotkeysPage() {
    g_hotkeysPage = AddPage("Hotkeys");
    SetOnEnter(g_hotkeysPage, [](Page& pg) {
        pg.items.clear();
        std::vector<std::pair<std::string, uint32_t>> all;
        {
            std::lock_guard lk(g_hkMutex);
            all = g_hotkeys;
        }
        for (auto& [key, code] : all) {
            Item it;
            it.label = key;
            const size_t hash = key.find('#');
            const std::string base = hash == std::string::npos ? key : key.substr(0, hash);
            for (Page& p : g_pages)
                for (Item& o : p.items)
                    if (!o.proxy && &p != &pg && int(&p - g_pages.data()) != g_optionsPage && KeyOf(p, o) == base && it.label == key)
                        it.label = hash == std::string::npos ? o.label : o.label + ": " + key.substr(hash + 1);
            it.key = key;
            it.proxy = true;
            it.right = [key] { return HotkeyName(HotkeyOf(key)); };
            it.action = [key, label = it.label] {
                g_bindKey = key;
                g_bindLabel = label;
                g_binding = true;
            };
            pg.items.push_back(std::move(it));
        }
        if (pg.items.empty()) {
            Item it;
            it.label = "No hotkeys yet";
            it.desc = "Press " + HotkeyName(kHotkeyKey | kBindKey) + " or Y on an option to add one";
            it.proxy = true;
            it.action = [] {};
            pg.items.push_back(std::move(it));
        }
    });
    return g_hotkeysPage;
}

std::vector<uint32_t> HotkeyCodes() {
    std::lock_guard lk(g_hkMutex);
    std::vector<uint32_t> v;
    for (auto& kv : g_hotkeys)
        v.push_back(kv.second);
    return v;
}

std::string HotkeyName(uint32_t code) {
    uint32_t v = code & 0xFFFF;
    if (code & kHotkeyPad) {
        static const std::pair<uint32_t, const char*> names[] = {
            {0x0100, "LB"},   {0x0200, "RB"},    {0x0040, "LS"},   {0x0080, "RS"},    {0x0010, "Start"},
            {0x0020, "Back"}, {0x1000, "A"},     {0x2000, "B"},    {0x4000, "X"},     {0x8000, "Y"},
            {0x0001, "Up"},   {0x0002, "Down"},  {0x0004, "Left"}, {0x0008, "Right"}};
        std::string s;
        for (auto [bit, n] : names)
            if (v & bit)
                s += (s.empty() ? "" : "+") + std::string(n);
        return s.empty() ? "Pad ?" : s;
    }
    if (v >= 'A' && v <= 'Z')
        return std::string(1, char(v));
    if (v >= '0' && v <= '9')
        return std::string(1, char(v));
    if (v >= VK_F1 && v <= VK_F24)
        return "F" + std::to_string(v - VK_F1 + 1);
    if (v >= VK_NUMPAD0 && v <= VK_NUMPAD9)
        return "Num " + std::to_string(v - VK_NUMPAD0);
    static const std::pair<uint32_t, const char*> keys[] = {
        {VK_INSERT, "Insert"},  {VK_HOME, "Home"},       {VK_END, "End"},          {VK_PRIOR, "Page Up"},
        {VK_NEXT, "Page Down"}, {VK_SPACE, "Space"},     {VK_TAB, "Tab"},          {VK_CAPITAL, "Caps Lock"},
        {VK_LSHIFT, "L Shift"}, {VK_RSHIFT, "R Shift"},  {VK_LCONTROL, "L Ctrl"},  {VK_RCONTROL, "R Ctrl"},
        {VK_LMENU, "L Alt"},    {VK_RMENU, "R Alt"},     {VK_MULTIPLY, "Num *"},   {VK_ADD, "Num +"},
        {VK_SUBTRACT, "Num -"}, {VK_DIVIDE, "Num /"},    {VK_DECIMAL, "Num ."},    {VK_PAUSE, "Pause"},
        {VK_SCROLL, "Scroll Lock"}, {VK_OEM_3, "`"},     {VK_OEM_MINUS, "-"},      {VK_OEM_PLUS, "="},
        {VK_OEM_4, "["},        {VK_OEM_6, "]"},         {VK_OEM_1, ";"},          {VK_OEM_7, "'"},
        {VK_OEM_COMMA, ","},    {VK_OEM_PERIOD, "."},    {VK_OEM_2, "/"},          {VK_OEM_5, "\\"}};
    for (auto [k, n] : keys)
        if (k == v)
            return n;
    char b[16];
    snprintf(b, sizeof b, "Key %02X", v);
    return b;
}

// ------------------------------------------------------------------ saved values
namespace {
std::filesystem::path g_valuesPath;
std::string g_savedText;
double g_nextSave = 0;

template <class F>
void ForEachSaved(F&& f) {
    for (Page& p : g_pages)
        for (Item& it : p.items)
            if (!it.noSave && (it.kind == Kind::Toggle || it.kind == Kind::Int || it.kind == Kind::Float ||
                               it.kind == Kind::List || (it.kind == Kind::Colour && it.colour)))
                f(KeyOf(p, it), it);
}

std::string ValuesText() {
    std::string out;
    ForEachSaved([&](const std::string& key, Item& it) {
        char v[48];
        switch (it.kind) {
        case Kind::Toggle: snprintf(v, sizeof v, "%d", it.flag->load() ? 1 : 0); break;
        case Kind::Float: snprintf(v, sizeof v, "%.4g", double(it.fvalue->load())); break;
        case Kind::Colour: snprintf(v, sizeof v, "%s", Hex(it.colour->get(), true).c_str()); break;
        default: snprintf(v, sizeof v, "%d", GetI(it)); break;
        }
        out += key + "=" + v + "\n";
    });
    return out;
}

void SaveValues(double now) {
    if (g_valuesPath.empty() || now < g_nextSave)
        return;
    g_nextSave = now + 1.0;
    std::string text = ValuesText();
    if (text == g_savedText)
        return;
    const std::string tmp = g_valuesPath.string() + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f)
        return;
    bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    ok = fclose(f) == 0 && ok;
    if (ok && rename(tmp.c_str(), g_valuesPath.c_str()) == 0)
        g_savedText = text;
}

}  // namespace

void LoadValues(const std::filesystem::path& path) {
    g_valuesPath = path;
    g_savedText.clear();
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) {
        g_savedText = ValuesText();  // nothing saved yet: write only once something changes
        return;
    }
    std::string text;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        text.append(buf, n);
    fclose(f);
    std::vector<std::pair<std::string, std::string>> kv;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t end = text.find('\n', pos);
        if (end == std::string::npos)
            end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        size_t eq = line.rfind('=');
        if (eq != std::string::npos)
            kv.emplace_back(line.substr(0, eq), line.substr(eq + 1));
    }
    ForEachSaved([&](const std::string& key, Item& it) {
        for (auto& [k, v] : kv) {
            if (k != key)
                continue;
            switch (it.kind) {
            case Kind::Toggle:
                it.flag->store(v == "1");
                it.anim = v == "1" ? 1.0f : 0.0f;
                break;
            case Kind::Float:
                it.fvalue->store(std::clamp(strtof(v.c_str(), nullptr), it.fmin, it.fmax));
                break;
            case Kind::Int:
                SetI(it, std::clamp(atoi(v.c_str()), it.imin, it.imax));
                break;
            case Kind::List:
                SetI(it, std::clamp(atoi(v.c_str()), 0, std::max(0, int(it.options.size()) - 1)));
                break;
            case Kind::Colour:
                if (v.size() == 9 && v[0] == '#' && v.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos) {
                    const uint32_t x = uint32_t(std::stoul(v.substr(1), nullptr, 16));
                    it.colour->v.store(IM_COL32((x >> 24) & 0xFF, (x >> 16) & 0xFF, (x >> 8) & 0xFF, x & 0xFF));
                } else if (!v.empty() && v[0] != '#' && !it.legacy.empty()) {  // was a list of named colours
                    it.colour->v.store(it.legacy[size_t(std::clamp(atoi(v.c_str()), 0, int(it.legacy.size()) - 1))]);
                }
                break;
            default:
                break;
            }
            break;
        }
    });
    g_savedText = ValuesText();
}

std::pair<int, int> g_hover{-1, -1};
void Clear() {
    g_hover = {-1, -1};
    EndEdit();
    g_pages.clear();
    g_tabs.clear();
    g_hotkeysPage = g_pickerPage = g_optionsPage = -1;
    g_wheelGrab = false;
    g_stack.clear();
    g_open = false;
    g_alpha = 0;
}

void Notify(const std::string& text) {
    std::lock_guard<std::mutex> lock(g_toastMutex);
    g_toasts.push_back(Toast{text, -1});
    for (auto it = g_toasts.begin(); g_toasts.size() > 8 && it != g_toasts.end();)
        it = it->stay ? it + 1 : g_toasts.erase(it);
}

static std::vector<std::string> g_later;  // under g_toastMutex
static std::atomic<bool> g_inGame{false};
static void Stay(const std::string& text) {  // g_toastMutex held
    g_toasts.push_front(Toast{text + "\nOpen the menu to dismiss", -1, !g_open});
}
void NotifyInGame(const std::string& text) {
    std::lock_guard<std::mutex> lock(g_toastMutex);
    if (g_inGame)
        Stay(text);
    else
        g_later.push_back(text);
}

void InGame() {
    if (g_inGame)
        return;
    std::lock_guard<std::mutex> lock(g_toastMutex);
    g_inGame = true;
    for (auto& t : g_later)
        Stay(t);
    g_later.clear();
}

void SetFonts(void* body, void* bold, void* title, void* heading) {
    g_body = static_cast<ImFont*>(body);
    g_bold = static_cast<ImFont*>(bold);
    g_title = static_cast<ImFont*>(title);
    g_heading = static_cast<ImFont*>(heading);
    g_defBody = g_body, g_defBold = g_bold, g_defTitle = g_title, g_defHeading = g_heading;
}

// ------------------------------------------------------------------ input
bool Open() { return g_open; }
bool Editing() { return g_editing.load(); }
bool OnWheel() { return g_open && g_wheelGrab; }
bool WantsPointer() { return g_open && !g_stack.empty() && g_stack.back() == g_pickerPage && g_pick.target; }

void SetOpen(bool open) {
    if (open && g_stack.empty() && !g_tabs.empty())
        g_stack.push_back(g_tabs[0].first);
    if (open && !g_open && g_stack.size() == 1)
        EnterPage(g_stack.back());  // values shown on it may have changed since
    g_open = open && !g_tabs.empty();
    if (!g_open)
        EndEdit(), g_wheelGrab = false;
    if (g_open) {
        g_selY = -1;
        std::lock_guard<std::mutex> lock(g_toastMutex);
        for (Toast& t : g_toasts)
            t.leave = t.stay;
    }
}

bool Visible() { return g_open || g_alpha > 0.002f; }

bool WantsDraw() {
    if (Visible())
        return true;
    std::lock_guard<std::mutex> lock(g_toastMutex);
    return !g_toasts.empty();
}

void UpdateInner(const Input& in, float dt);

// The selected item of the open menu gets onHover(true); the one before gets onHover(false) (also when the menu
// closes or the page changes).
void SyncHover() {
    std::pair<int, int> now{-1, -1};
    if (g_open && !g_stack.empty()) {
        int pg = g_stack.back();
        if (pg >= 0 && pg < int(g_pages.size()) && !g_pages[pg].items.empty())
            now = {pg, std::clamp(g_pages[pg].selected, 0, int(g_pages[pg].items.size()) - 1)};
    }
    if (now == g_hover)
        return;
    auto item = [](std::pair<int, int> h) -> Item* {
        if (h.first < 0 || h.first >= int(g_pages.size()))
            return nullptr;
        auto& items = g_pages[h.first].items;
        return h.second >= 0 && h.second < int(items.size()) ? &items[h.second] : nullptr;
    };
    if (Item* old = item(g_hover); old && old->onHover)
        old->onHover(false);
    g_hover = now;
    if (Item* cur = item(now); cur && cur->onHover)
        cur->onHover(true);
}


void Update(const Input& in, double now, float dt) {
    LoadTheme();
    UpdateInner(in, dt);
    if (g_refresh.exchange(false)) {
        if (Page* p = Current(); p && p->onEnter) {
            p->onEnter(*p);
            p->selected = std::clamp(p->selected, 0, std::max(Rows(*p) - 1, 0));
            FixSelection(*p);
        }
    }
    SyncHover();
    SaveValues(now);
}

void UpdateInner(const Input& in, float dt) {
    g_pad = in.pad;
    for (uint32_t c : in.fired)
        Fire(c);
    if (g_binding) {
        if (in.bound)
            FinishBind(in.bound);
        else if (!g_open)
            g_binding = g_bindingOpen = false;
        return;  // nothing else while waiting for the key
    }
    if (in.toggle)
        SetOpen(!g_open);
    g_alpha = Approach(g_alpha, g_open ? 1.0f : 0.0f, 14.0f, dt);
    if (g_open && g_alpha > 0.995f)
        g_alpha = 1;
    if (!g_open)
        return;
    if (g_editing) {
        UpdateEdit(in);
        return;
    }
    g_lrHeld = (in.held & 12) ? g_lrHeld + dt : 0;
    UpdateMouse(in);
    if (g_wheelGrab) {
        if (g_stack.empty() || g_stack.back() != g_pickerPage)
            g_wheelGrab = false;
        else
            return UpdateWheel(in, dt);
    }
    if (in.tabLeft != in.tabRight)
        GoTab(in.tabRight ? 1 : -1);
    Page* p = Current();
    if (!p)
        return;
    int n = Rows(*p);
    if (n == 0) {
        if (in.back && g_stack.size() > 1)
            g_stack.pop_back();
        else if (in.back)
            SetOpen(false);
        return;
    }
    FixSelection(*p);
    if (in.up)
        p->selected = NextSelectable(*p, p->selected, -1);
    if (in.down)
        p->selected = NextSelectable(*p, p->selected, +1);
    Item& it = p->items[p->selected];
    if (in.left)
        Step(it, -1);
    if (in.right)
        Step(it, +1);
    if (in.select)
        Activate(it);
    if (in.bind)
        StartBind(*p, it);
    if (in.back && !g_editing) {
        if (g_stack.size() > 1) {
            g_stack.pop_back();
            g_selY = -1;
        } else {
            SetOpen(false);
        }
    }
}

std::string State() {
    Page* p = Current();
    if (!p)
        return g_open ? "open, no page" : "closed";
    std::string s = std::string(g_open ? "open: " : "closed: ") + p->title;
    if (!p->items.empty()) {
        const Item& it = p->items[std::clamp(p->selected, 0, std::max(Rows(*p) - 1, 0))];
        s += " > " + it.label;
        if (it.kind == Kind::Toggle)
            s += it.flag->load() ? " [on]" : " [off]";
        else if (it.kind == Kind::Int || it.kind == Kind::Float || it.kind == Kind::List)
            s += " [" + ValueText(it) + "]";
    }
    if (g_editing)
        s += " (typing " + g_edit.digits + ")";
    return s;
}

// ------------------------------------------------------------------ drawing
void Draw(ImDrawList* dl, float W, float H, double now, float dt) {
    g_geo.valid = false;
    if (g_body)
        DrawToasts(dl, W, H / 1080.0f, now);
    Page* p = Current();
    if (!Visible() || !p || !g_body)
        return;
    const float s = H / 1080.0f * g_scale;
    const float a = g_alpha;
    const float w = T.w * s;
    // X / Y in pixels: from the left / top edge, or (negative) from the right / bottom edge to the menu's far side; the
    // tallest page counts for the bottom, so the menu never moves while you browse
    const float tall = (T.header + (g_tabs.empty() ? 0 : T.tab) + T.addr + T.row * float(T.maxRows) + T.footer) * s;
    const float slide = (1 - a) * 18 * H / 1080.0f * (g_posX < 0 ? -1 : 1);
    const float x = std::clamp(g_posX >= 0 ? g_posX : W + g_posX - w, -w * 0.5f, W - w * 0.5f) - slide;
    float y = std::clamp(g_posY >= 0 ? g_posY : H + g_posY - tall, -tall * 0.5f, H - 100 * s);
    const float r = T.rounding * s;

    // Banner
    const float hh = T.header * s;
    DrawBanner(dl, x, y, w, hh, s, a, now);
    y += hh;
    GradientRect(dl, {x, y - 2 * s}, {x + w, y}, Fade(T.accentA, a), Fade(T.accentB, a), 0, 0, {x, y}, {x + w, y});

    // Tabs: icons, the current one lit with an underline that slides over
    if (!g_tabs.empty()) {
        const float th = T.tab * s, tw = w / float(g_tabs.size());
        const int cur = TabIndex();
        dl->AddRectFilled({x, y}, {x + w, y + th}, Fade(T.bar, a));
        g_tabX = g_tabX < 0 ? float(cur) : Approach(g_tabX, float(cur), 20.0f, dt);
        const float tx = x + tw * g_tabX;
        GradientRect(dl, {tx, y}, {tx + tw, y + th}, Fade(T.accentA, a * 0.28f), Fade(T.accentB, a * 0.28f), 0, 0,
                     {tx, y}, {tx + tw, y});
        GradientRect(dl, {tx, y + th - 2 * s}, {tx + tw, y + th}, Fade(T.accentA, a), Fade(T.accentB, a), 0, 0, {tx, y},
                     {tx + tw, y});
        for (int i = 0; i < int(g_tabs.size()); i++)
            DrawIcon(dl, g_tabs[i].second, {x + tw * (i + 0.5f), y + th * 0.5f - 1 * s}, 20 * s,
                     Fade(i == cur ? IM_COL32_WHITE : T.textDim, a));
        y += th;
    }

    // Address bar: where you are (the page path), "n / total"
    const float ab = T.addr * s;
    dl->AddRectFilled({x, y}, {x + w, y + ab}, Fade(T.bar, a));
    {
        float size = 18 * s, tx = x + 14 * s;
        float right = x + w - 14 * s;
        char cnt[32];
        int sel = 0, total = 0;
        for (int i = 0; i < Rows(*p); i++)
            if (Selectable(p->items[i])) {
                total++;
                if (i <= p->selected)
                    sel = total;
            }
        snprintf(cnt, sizeof(cnt), "%d / %d", sel, total);
        ImVec2 cs = Measure(g_body, 17 * s, cnt);
        Text(dl, g_body, 17 * s, {right - cs.x, y + (ab - cs.y) * 0.5f}, Fade(T.textDim, a), cnt);
        float maxX = right - cs.x - 14 * s;
        // the last two levels fit; deeper paths start with "..."
        std::vector<std::string> path;
        for (int pg : g_stack)
            path.push_back(g_pages[pg].title);
        size_t from = path.size() > 3 ? path.size() - 2 : 0;
        if (from > 0) {
            ImVec2 es = Measure(g_heading, size, "...");
            Text(dl, g_heading, size, {tx, y + (ab - es.y) * 0.5f}, Fade(T.textDim, a), "...");
            tx += es.x + 6 * s;
            Chevron(dl, {tx + 2 * s, y + ab * 0.5f}, 3.5f * s, 1, Fade(T.textDim, a), 1.6f * s);
            tx += 12 * s;
        }
        for (size_t i = from; i < path.size(); i++) {
            std::string t = path[i];
            std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return char(toupper(c)); });
            bool last = i + 1 == path.size();
            ImVec2 ts = Measure(g_heading, size, t.c_str());
            if (tx + ts.x > maxX)
                break;
            Text(dl, g_heading, size, {tx, y + (ab - ts.y) * 0.5f}, Fade(last ? T.text : T.textDim, a), t.c_str());
            tx += ts.x + 6 * s;
            if (!last) {
                Chevron(dl, {tx + 2 * s, y + ab * 0.5f}, 3.5f * s, 1, Fade(T.textDim, a), 1.6f * s);
                tx += 12 * s;
            }
        }
    }
    y += ab;

    // Rows
    const float rh = T.row * s;
    const int n = Rows(*p);
    const int visible = std::min(n, T.maxRows);
    const float listTop = y, listH = rh * std::max(visible, 1);
    dl->AddRectFilled({x, y}, {x + w, y + listH}, Fade(T.panel, a));
    if (g_stack.back() != g_lastPage) {
        g_lastPage = g_stack.back();
        g_selY = -1;
    }
    const bool jump = g_selY < 0;  // page just opened: no sliding
    {
        // keep the selection (and its heading) in view; p->top is the first row, p->scroll slides after it
        int first = p->selected;
        if (first > 0 && n > 0 && !Selectable(p->items[first - 1]))
            first--;
        p->top = std::clamp(p->top, p->selected - T.maxRows + 1, first);
        p->top = std::clamp(p->top, 0, std::max(0, n - visible));
        p->scroll = jump ? float(p->top) : Approach(p->scroll, float(p->top), 24.0f, dt);
        g_selY = jump ? float(p->selected) : Approach(g_selY, float(p->selected), 24.0f, dt);
    }
    bool scrollbar = n > T.maxRows;
    const float sbw = scrollbar ? 6 * s : 0;
    dl->PushClipRect({x, y}, {x + w, y + listH}, true);
    if (n > 0) {  // highlight: the accent gradient, a lighter line on top
        float hy = y + (g_selY - p->scroll) * rh;
        GradientRect(dl, {x, hy}, {x + w - sbw, hy + rh}, Fade(T.accentA, a), Fade(T.accentB, a), 0, 0, {x, hy},
                     {x + w, hy});
        dl->AddLine({x, hy + 0.5f * s}, {x + w - sbw, hy + 0.5f * s}, Fade(IM_COL32(255, 255, 255, 60), a), 1.0f * s);
    }
    const float ts = 18 * s;
    for (int idx = std::max(0, int(p->scroll)); idx < std::min(n, int(p->scroll) + visible + 2); idx++) {
        Item& it = p->items[idx];
        bool sel = idx == p->selected;
        float ry = y + (float(idx) - p->scroll) * rh;
        float right = x + w - sbw - 14 * s, cy = ry + rh * 0.5f;
        if (it.kind == Kind::Divider) {
            std::string t = it.label;
            std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return char(toupper(c)); });
            float size = 15 * s;
            ImVec2 ds = Measure(g_heading, size, t.c_str());
            float tx = x + 14 * s;
            Text(dl, g_heading, size, {tx, ry + (rh - ds.y) * 0.5f + 2 * s}, Fade(T.divider, a), t.c_str());
            dl->AddLine({tx + ds.x + 10 * s, cy + 2 * s}, {right, cy + 2 * s}, Fade(IM_COL32(255, 255, 255, 28), a),
                        1.0f * s);
            continue;
        }
        ImU32 tc = Fade(sel ? IM_COL32_WHITE : T.text, a);
        ImU32 dim = Fade(sel ? IM_COL32(255, 255, 255, 200) : T.textDim, a);
        ImFont* lf = sel ? g_bold : g_body;
        ImVec2 ls = Measure(lf, ts, it.label.c_str());
        Text(dl, lf, ts, {x + 16 * s, ry + (rh - ls.y) * 0.5f}, tc, it.label.c_str());
        if (it.right) {  // a summary: On / Off, how many, which key
            std::string v = it.right();
            ImVec2 vs = Measure(g_body, 17 * s, v.c_str());
            Text(dl, g_body, 17 * s, {right - (it.kind == Kind::Submenu ? 18 * s : 0) - vs.x, ry + (rh - vs.y) * 0.5f},
                 dim, v.c_str());
        }
        if (!it.proxy && !it.noHotkey && (it.kind == Kind::Toggle || it.kind == Kind::Action || it.kind == Kind::List))
            if (uint32_t hk = HotkeyOf(KeyOf(*p, it))) {
                std::string hn = "[" + HotkeyName(hk) + "]";
                float hs = 14 * s;
                ImVec2 hsz = Measure(g_body, hs, hn.c_str());
                Text(dl, g_body, hs, {x + 16 * s + ls.x + 10 * s, ry + (rh - hsz.y) * 0.5f}, dim, hn.c_str());
            }
        switch (it.kind) {
        case Kind::Submenu:
            Chevron(dl, {right - 3 * s, cy}, 5.5f * s, 1, sel ? tc : dim, 2.0f * s);
            break;
        case Kind::Colour:
            if (it.colour)
                Swatch(dl, {right - 44 * s, cy - 8 * s}, {right, cy + 8 * s}, it.colour->get(), 4 * s, s, a,
                       sel ? IM_COL32(255, 255, 255, 230) : IM_COL32(255, 255, 255, 70));
            break;
        case Kind::Toggle: {  // Stand's checkbox, filled when on
            bool on = it.flag->load();
            it.anim = Approach(it.anim, on ? 1.0f : 0.0f, 18.0f, dt);
            float bs = 17 * s;
            ImVec2 b0{right - bs, cy - bs * 0.5f}, b1{right, cy + bs * 0.5f};
            if (it.anim > 0.01f)
                dl->AddRectFilled(b0, b1, Fade(sel ? IM_COL32_WHITE : Mix(T.accentA, T.accentB, 0.5f), a * it.anim),
                                  3.5f * s);
            dl->AddRect(b0, b1, Fade(sel ? IM_COL32_WHITE : (on ? Mix(T.accentA, T.accentB, 0.5f) : T.checkOff), a),
                        3.5f * s, 0, 1.6f * s);
            if (it.anim > 0.3f) {
                ImU32 ck = Fade(sel ? Mix(T.accentA, T.accentB, 0.5f) : IM_COL32_WHITE, a * it.anim);
                ImVec2 pts[3] = {{b0.x + bs * 0.22f, cy + bs * 0.02f}, {b0.x + bs * 0.42f, cy + bs * 0.22f},
                                 {b0.x + bs * 0.78f, cy - bs * 0.2f}};
                dl->AddPolyline(pts, 3, ck, ImDrawFlags_None, 2.2f * s);
            }
            break;
        }
        case Kind::Int:
        case Kind::Float:
        case Kind::List: {
            std::string v = ValueText(it);
            ImVec2 vs = Measure(sel ? g_bold : g_body, ts, v.c_str());
            if (sel) {
                float ax = right - 3 * s;
                Chevron(dl, {ax, cy}, 4.5f * s, 1, tc, 2.0f * s);
                float vx = ax - 12 * s - vs.x;
                Text(dl, g_bold, ts, {vx, ry + (rh - vs.y) * 0.5f}, tc, v.c_str());
                Chevron(dl, {vx - 10 * s, cy}, 4.5f * s, -1, tc, 2.0f * s);
            } else {
                Text(dl, g_body, ts, {right - vs.x, ry + (rh - vs.y) * 0.5f}, dim, v.c_str());
            }
            break;
        }
        case Kind::Input: {
            bool editing = g_editing && g_edit.item == &it;
            if (!editing) {
                const char* hint = "Type...";
                ImVec2 hs = Measure(g_body, ts, hint);
                Text(dl, g_body, ts, {right - hs.x, ry + (rh - hs.y) * 0.5f}, dim, hint);
                break;
            }
            // the typed number in a box, the pad's digit underlined, a blinking caret
            std::string pre = it.inPrefix, digits = g_edit.digits;
            ImVec2 ps = Measure(g_bold, ts, pre.c_str()), dsz = Measure(g_bold, ts, digits.c_str());
            float bw = ps.x + dsz.x + 20 * s, bx = right - bw;
            dl->AddRectFilled({bx, ry + 5 * s}, {right + 4 * s, ry + rh - 5 * s}, Fade(IM_COL32(0, 0, 0, 120), a),
                              4 * s);
            float tx = bx + 8 * s, ty = ry + (rh - dsz.y) * 0.5f;
            Text(dl, g_bold, ts, {tx, ty}, tc, pre.c_str());
            tx += ps.x;
            Text(dl, g_bold, ts, {tx, ty}, tc, digits.c_str());
            std::string before = digits.substr(0, size_t(g_edit.active));
            float ux = tx + Measure(g_bold, ts, before.c_str()).x;
            float uw = Measure(g_bold, ts, digits.substr(size_t(g_edit.active), 1).c_str()).x;
            dl->AddLine({ux, ty + dsz.y}, {ux + uw, ty + dsz.y}, tc, 1.5f * s);
            if (std::fmod(now, 1.0) < 0.55)
                dl->AddLine({tx + dsz.x + 2 * s, ry + 9 * s}, {tx + dsz.x + 2 * s, ry + rh - 9 * s}, tc, 1.5f * s);
            break;
        }
        default:
            break;
        }
    }
    if (scrollbar) {  // a thin bar along the right edge of the rows
        float track = listH - 8 * s, th = std::max(track * float(T.maxRows) / float(n), 18 * s);
        float t = p->scroll / float(n - T.maxRows);
        float ty = listTop + 4 * s + (track - th) * t;
        dl->AddRectFilled({x + w - 4.5f * s, listTop + 4 * s}, {x + w - 2 * s, listTop + 4 * s + track},
                          Fade(IM_COL32(255, 255, 255, 18), a), 2 * s);
        GradientRect(dl, {x + w - 4.5f * s, ty}, {x + w - 2 * s, ty + th}, Fade(T.accentA, a), Fade(T.accentB, a),
                     2 * s, 0, {x, ty}, {x, ty + th});
    }
    dl->PopClipRect();
    y += listH;
    if (g_stack.back() == g_pickerPage && g_pick.target) {  // beside the menu, level with the rows
        const float pw = 250 * s, gapX = 12 * s;
        const float px = T.right ? x - gapX - pw : x + w + gapX;
        DrawPicker(dl, px, listTop, pw, s, a, n > 0 ? &p->items[p->selected] : nullptr, now);
    }

    // Footer: controls
    const float fh = T.footer * s;
    dl->AddRectFilled({x, y}, {x + w, y + fh}, Fade(T.bar, a), r, ImDrawFlags_RoundCornersBottom);
    {
        static const std::string keys = "Q / E TABS   ENTER SELECT   BACK RETURN   " + HotkeyName(kHotkeyKey | kBindKey) + " HOTKEY";
        const char* hint = g_binding   ? "PRESS A KEY OR PAD BUTTONS   ESC / B CANCEL   DEL / Y REMOVE"
                           : g_editing ? "TYPE A NUMBER   ENTER CONFIRM   BACK CANCEL"
                           : g_wheelGrab ? (g_pad ? "D-PAD / STICK MOVE   A / B DONE" : "ARROWS MOVE   ENTER / BACK DONE")
                           : g_pad     ? "LB / RB TABS   A SELECT   B RETURN   Y HOTKEY"
                                       : keys.c_str();
        float size = 14 * s;
        ImVec2 hs = Measure(g_heading, size, hint);
        Text(dl, g_heading, size, {x + (w - hs.x) * 0.5f, y + (fh - hs.y) * 0.5f}, Fade(T.textDim, a), hint);
    }
    y += fh;

    // Help text for the selection
    std::string d;
    if (g_binding)
        d = "Press a key or buttons for " + g_bindLabel;
    else if (n > 0)
        d = p->items[p->selected].desc;
    d.erase(0, d.find_first_not_of(' '));  // "" + " Unavailable: ..."
    if (!d.empty()) {
        y += T.gap * s;
        float pad = 13 * s, size = 16.5f * s;
        ImVec2 ds = Measure(g_body, size, d.c_str(), w - pad * 2 - 4 * s);
        float h = ds.y + pad * 1.6f;
        dl->AddRectFilled({x, y}, {x + w, y + h}, Fade(T.panel, a), r);
        GradientRect(dl, {x, y}, {x + 3 * s, y + h}, Fade(T.accentA, a), Fade(T.accentB, a), r,
                     ImDrawFlags_RoundCornersLeft, {x, y}, {x, y + h});
        dl->AddText(g_body, size, {x + pad + 4 * s, y + pad * 0.8f}, Fade(T.text, a), d.c_str(), nullptr,
                    w - pad * 2 - 4 * s);
    }
}

}  // namespace menu
