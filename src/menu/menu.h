#pragma once
// The in-game menu: banner, a row of tab icons, the page path with a counter, rows, footer with the controls, and a
// description below. Each tab is a page; pages open on top of it.
// Driven by keyboard or pad. Pages and items are built once (pages.cpp) and used only on
// the render thread; actions that touch the game go to the script thread themselves (script::Post).
#include <atomic>
#include <functional>
#include <filesystem>
#include <string>
#include <vector>

struct ImDrawList;

namespace menu {

enum class Kind { Action, Toggle, Submenu, Int, Float, List, Divider, Input, Colour };
// Divider: a section heading, never selected. Input: select to type a whole number (keyboard digits, or the pad:
// up/down change the marked digit, left/right move), Enter / A submits it to `submit`.
// List: Enter / A opens a page with every choice (each can get its own hotkey: "<id>#<choice>").
// Colour: Enter / A opens the colour picker (wheel, hue / saturation / brightness / opacity, RGB, presets).

// An RGBA colour a picker edits (IM_COL32 layout: 0xAABBGGRR). Saved as #RRGGBBAA.
struct Colour {
    std::atomic<uint32_t> v;
    const uint32_t def;
    const bool alpha;  // the opacity can be picked
    explicit Colour(uint32_t d, bool withAlpha = true) : v(d), def(d), alpha(withAlpha) {}
    uint32_t get() const { return v.load(std::memory_order_relaxed); }
};

struct Item {
    Kind kind = Kind::Action;
    std::string label, desc;
    std::function<void()> action;          // Action; after a Toggle/Int/Float/List changes; Submenu: before entering
    std::function<void(bool)> onHover;     // render thread: true when it becomes the selected item, false when not
    std::atomic<bool>* flag = nullptr;     // Toggle
    int page = -1;                         // Submenu
    std::atomic<int>* ivalue = nullptr;    // Int, List (index)
    int imin = 0, imax = 0, istep = 1;
    std::atomic<float>* fvalue = nullptr;  // Float
    float fmin = 0, fmax = 1, fstep = 0.1f;
    const char* fmt = "%.1f";
    std::vector<std::string> options;      // List
    bool wrap = true;                      // Int/List wrap around at the ends
    std::function<void(long long)> submit; // Input
    long long inMax = 0;                   // Input: largest value accepted
    int order = 0;                         // place on its page (set by Add)
    std::string inPrefix;                  // Input: shown before the digits ("$")
    std::string key;                       // saved / hotkey id when it isn't "<page key>/<label>" (keeps old ids)
    std::function<std::string()> right;    // Action, Submenu: text at the right edge (a summary)
    std::function<int()> vget;             // List: value from / to elsewhere instead of ivalue
    std::function<void(int)> vset;
    bool enterApplies = false;             // Int, List: left / right only pick, Enter runs the action
    bool proxy = false;                    // Hotkeys page: stands for the item with the same key
    bool noSave = false;                   // not kept across reloads / restarts (locks, one-shot values)
    bool hidden = false;                   // not listed, value still saved: ShowOnly keeps these behind the others
    bool noHotkey = false;                 // can't get a hotkey (pages the menu builds itself)
    Colour* colour = nullptr;              // Colour
    std::vector<uint32_t> legacy;          // Colour: what an older List value (its index) stood for, read from menu.ini
    float anim = 0;                        // render state (toggle knob)
};

struct Page {
    std::string title;
    std::vector<Item> items;
    std::string key;         // first part of the items' ids when it isn't the title (keeps old ids)
    int selected = 0;
    int top = 0;             // first row shown
    float scroll = 0;        // slides after top
    std::function<void(Page&)> onEnter;  // render thread, before the page is shown (pages built from game data)
    bool anytime = false;    // onEnter needs nothing picked on another page first: a hotkey for one of its items may run it
};

// Building (before the overlay starts drawing)
int AddPage(const std::string& title, const std::string& key = {});
enum class Icon { Player, Vehicle, Combat, View, World, Story, Radio, Settings };
int AddTab(const std::string& title, Icon icon, const std::string& key = {});
int AddHotkeysPage();  // lists every hotkey; Enter changes one
int HotkeyCount();
void SetOnEnter(int page, std::function<void(Page&)> fn);
void SetAnytime(int page);  // Page::anytime
Item& Add(int page, Item item);
Item& Last(int page);  // the item added last
Item& AddAction(int page, std::string label, std::string desc, std::function<void()> fn);
Item& AddToggle(int page, std::string label, std::string desc, std::atomic<bool>* flag,
                std::function<void()> onChange = {});
Item& AddSubmenu(int page, std::string label, std::string desc, int target);
Item& AddInt(int page, std::string label, std::string desc, std::atomic<int>* v, int lo, int hi, int step = 1,
             std::function<void()> onChange = {});
Item& AddFloat(int page, std::string label, std::string desc, std::atomic<float>* v, float lo, float hi, float step,
               const char* fmt, std::function<void()> onChange = {});
Item& AddList(int page, std::string label, std::string desc, std::atomic<int>* index, std::vector<std::string> options,
              std::function<void()> onChange = {});
Item& AddDivider(int page, std::string label);
Item& AddColour(int page, std::string label, std::string desc, Colour* c, std::function<void()> onChange = {});
Item& AddInput(int page, std::string label, std::string desc, long long max, std::string prefix,
               std::function<void(long long)> submit);
void Clear();
void SetScale(float scale);   // 1 = the design size
void SetPosition(float x, float y);  // pixels: >= 0 from the left / top edge, < 0 from the right / bottom edge
extern const std::vector<std::string> kColours;
void SetColour(int index);    // of kColours; the last one ("Custom") uses CustomColour()
constexpr int kCustomColour = 4;
// Settings > Appearance > Custom: accent, second accent, background (rows)
Colour& CustomColour(int which);
// Themes: <home>themes/<name>.ini (THEMES.md). Applied at the next frame; "Default" = the built-in look.
std::vector<std::string> ThemeNames();
void SetTheme(const std::string& name);
std::string ThemeName();
// Rebuild the current page (its onEnter) before the next frame: for actions that change what a page lists. Safe to
// call from an item's own action (the rebuild runs after it returns). Render thread.
void Refresh();
// From a page's onEnter: lists the items for which `show` is true, in the order they were added.
void ShowOnly(Page& p, const std::function<bool(const Item&)>& show);

// Saved values: toggles, numbers and lists ("Page/Label=value"). Load sets the values without running their
// actions; Update writes the file (at most once a second) when a value changed.
void LoadValues(const std::filesystem::path& path);
void FlushValues();  // at the end: writes what changed since the last time, nothing is drawn any more

// Hotkeys for toggles and actions (saved in hotkeys.ini as "Page/Label=K:<vk hex>" or "P:<XInput buttons hex>").
// A code is kHotkeyKey | virtual key, or kHotkeyPad | a chord of XInput buttons.
constexpr uint32_t kHotkeyKey = 0x10000, kHotkeyPad = 0x20000;
constexpr uint32_t kBindCancel = 1, kBindClear = 2;  // Input::bound results besides a code
inline constexpr int kBindKey = 0x77;  // F8: hotkey for the selected item
void LoadHotkeys(const std::filesystem::path& path);
bool Binding();                       // any thread: waiting for the key or pad chord to bind
bool BindingOpen();                   // ... for opening the menu itself
// What opens the menu: a virtual key, and a chord of XInput buttons. Saved in hotkeys.ini too, once the player picked one.
int OpenKey();
uint16_t OpenPad();
void BindOpen(bool pad);              // from the Settings items: wait for a new one
void ScanMods();                      // input thread, every round: looks once which keys other mods use
std::vector<uint32_t> HotkeyCodes();  // any thread: the codes in use
std::string HotkeyName(uint32_t code);

// Feed notifications (any thread). Shown a few seconds at the top right.
void Notify(const std::string& text);
void NotifyInGame(const std::string& text);  // once the loading screens are over; stays until the menu is opened
void InGame();                               // they are (features)

// Render thread
struct Input {
    bool toggle, up, down, left, right, select, back;  // edges / repeats this frame
    std::string text;  // while Editing(): typed digits, '\b' = delete
    bool bind = false;             // Y / F8 on the selected item: wait for a hotkey
    uint32_t bound = 0;            // while Binding(): the captured code, kBindCancel or kBindClear
    std::vector<uint32_t> fired;   // hotkeys pressed since the last frame
    bool tabLeft = false, tabRight = false;  // Q / E, LB / RB
    bool pad = false;              // the pad was used last: show its buttons in the hints
    uint8_t held = 0;              // directions held now: 1 up, 2 down, 4 left, 8 right
    float stickX = 0, stickY = 0;  // left stick (-1..1, y up), for the colour wheel
    bool mouse = false;            // the pointer is free and over the picture (WantsPointer)
    float mouseX = 0, mouseY = 0;  // in screen pixels
    bool mouseDown = false;        // left button
};
bool Editing();  // a number is being typed (the overlay then sends digits and Backspace as text)
bool OnWheel();  // moving on the colour wheel: the left stick is the menu's
bool WantsPointer();  // the colour picker is open: show the system pointer to click on it
void Update(const Input& in, double now, float dt);
bool Visible();         // open, or still fading out
bool WantsDraw();       // anything to draw this frame (menu or notifications)
bool Open();
void SetOpen(bool open);
void Draw(ImDrawList* dl, float screenW, float screenH, double now, float dt);
std::string State();  // "Page > item [value]" for status tools (render-thread data, read racily)
void SetFonts(void* body, void* bold, void* title, void* heading);  // ImFont*
// For HUD pieces drawn outside the menu: the chosen colour set's two accents, and the menu's fonts (ImFont*).
void Accents(uint32_t& a, uint32_t& b);
void* TitleFont();
void* BodyFont();
void* HeadingFont();  // condensed semibold (labels)

}  // namespace menu
