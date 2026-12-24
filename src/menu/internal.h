#pragma once
// What the menu's own files share (menu.cpp, draw.cpp, themes.cpp, picker.cpp, hotkeys.cpp, values.cpp). Everyone else
// uses menu.h. Render thread, unless a line says otherwise.
#include "menu/menu.h"

#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace menu {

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
};
extern Theme T;

extern float g_scale;
extern float g_posX, g_posY;  // Settings > Menu X / Y in pixels: >= 0 from the left / top edge, < 0 from the right / bottom
extern ImFont *g_body, *g_bold, *g_title, *g_heading;

struct Picture {
    ImTextureData* tex = nullptr;
    int w = 0, h = 0;
};

extern Picture* g_banner;
extern std::string g_bannerTitle;
extern bool g_bannerSky;
void LoadTheme();  // before the frame: loads the picked theme

// ------------------------------------------------------------------ state (menu.cpp)
extern std::vector<Page> g_pages;
extern std::vector<int> g_stack;                  // [0] is the tab
extern std::vector<std::pair<int, Icon>> g_tabs;  // page, icon
extern int g_hotkeysPage, g_pickerPage, g_optionsPage;
extern bool g_pad;                                // hints: pad buttons or keys
extern std::atomic<bool> g_open;
extern std::atomic<bool> g_inGame;                // the loading screens are over (InGame)
extern float g_alpha;                             // open/close fade
extern float g_selY;                              // animated highlight position (row), -1 = jump

// Number entry (Kind::Input)
struct Edit {
    Item* item = nullptr;
    std::string digits;
    int active = 0;  // the digit the pad's up/down change
};
extern Edit g_edit;
extern std::atomic<bool> g_editing;

struct Toast {
    std::string text;
    double born = -1;  // set when first drawn
    bool stay = false, leave = false;  // stays until the menu is opened; leave: fade out now
};
extern std::mutex g_toastMutex;
extern std::deque<Toast> g_toasts;  // g_toastMutex
constexpr double kToastLife = 4.0;

Page* Current();
bool Selectable(const Item& it);
int Rows(const Page& p);  // listed ones: hidden items are all at the end
int GetI(const Item& it);
void SetI(Item& it, int v);
std::string KeyOf(const Page& p, const Item& it);  // "<page key>/<label>": the id in menu.ini and hotkeys.ini
int TabIndex();
void Rebuild(Page& p);  // runs its onEnter, keeps the selection valid
void Changed(Item& it);
void Step(Item& it, int dir);
std::string ValueText(const Item& it);

// ------------------------------------------------------------------ colour picker (picker.cpp)
struct Pick {
    Colour* target = nullptr;
    std::function<void()> changed;
    uint32_t before = 0;
    float h = 0, s = 0, v = 1, a = 1;
};
extern Pick g_pick;
extern bool g_wheelGrab;     // moving on the wheel
struct PickerGeo {            // where Draw put the picker (screen pixels), for the mouse
    bool valid = false, alpha = false;
    ImVec2 c;
    float R = 0;
    ImVec2 bar[2][2];         // brightness, opacity: top left, bottom right
};
extern PickerGeo g_geo;

std::string Hex(uint32_t c, bool alpha);
void OpenPicker(Item& it);
void BuildPickerPage();
void UpdateWheel(const Input& in, float dt);
void UpdateMouse(const Input& in);
void DrawPicker(ImDrawList* dl, float x, float y, float w, float s, float a, const Item* selItem, double now);

// ------------------------------------------------------------------ hotkeys (hotkeys.cpp), saved values (values.cpp)
extern std::atomic<bool> g_binding, g_bindingOpen;
extern std::string g_bindLabel;  // the item being bound
uint32_t HotkeyOf(const std::string& key);
void StartBind(Page& p, Item& it);
void FinishBind(uint32_t result);
void Fire(uint32_t code);
void AskOpen();
void SaveValues(double now);

// ------------------------------------------------------------------ drawing helpers (draw.cpp)
inline ImU32 Fade(ImU32 c, float a) {
    unsigned alpha = unsigned(((c >> IM_COL32_A_SHIFT) & 0xFF) * std::clamp(a, 0.0f, 1.0f) + 0.5f);
    return (c & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT);
}

inline ImU32 Mix(ImU32 a, ImU32 b, float t) {
    auto ch = [&](int sh) {
        float x = float((a >> sh) & 0xFF), y = float((b >> sh) & 0xFF);
        return unsigned(x + (y - x) * t + 0.5f) << sh;
    };
    return ch(0) | ch(8) | ch(16) | ch(24);
}

inline float Approach(float cur, float target, float rate, float dt) {
    return cur + (target - cur) * std::min(1.0f, rate * dt);
}

void Text(ImDrawList* dl, ImFont* f, float size, ImVec2 p, ImU32 c, const char* s, float wrap = 0);
ImVec2 Measure(ImFont* f, float size, const char* s, float wrap = 0);
void GradientRect(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 c0, ImU32 c1, float rounding, ImDrawFlags flags,
                  ImVec2 g0, ImVec2 g1);
void Swatch(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 col, float r, float s, float alpha, ImU32 outline);

}  // namespace menu
