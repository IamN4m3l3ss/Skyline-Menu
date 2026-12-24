// Hotkeys for the menu's items and for opening the menu itself.
#include "core/core.h"
#include "core/keys.h"
#include "menu/internal.h"
#include "menu/taken.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>

namespace menu {

std::atomic<bool> g_binding{false}, g_bindingOpen{false};
std::string g_bindLabel;

namespace {
std::mutex g_hkMutex;                        // g_hotkeys is read by the input thread
std::vector<std::pair<std::string, uint32_t>> g_hotkeys;  // "Page/Label" -> code
std::filesystem::path g_hkPath;
std::string g_bindKey;  // render thread: the item being bound

// Told: the open key the player was told about (F9 until 0.5.0), so a new one is announced once.
constexpr const char *kOpenKeyId = "Skyline/Open Key", *kOpenPadId = "Skyline/Open Pad", *kToldId = "Skyline/Told Open Key",
                     *kAskedKeyId = "Skyline/Asked Open Key", *kAskedPadId = "Skyline/Asked Open Pad";
constexpr int kOpenKey = VK_F4;
constexpr uint16_t kOpenPad = XINPUT_GAMEPAD_RIGHT_SHOULDER | XINPUT_GAMEPAD_DPAD_LEFT;
std::atomic<int> g_openKey{kOpenKey};
std::atomic<uint16_t> g_openPad{kOpenPad};
std::atomic<bool> g_openKeyPicked{false}, g_openPadPicked{false};
std::atomic<int> g_told{0};
std::atomic<uint32_t> g_asked[2] = {};  // key, pad: the code the player was asked about, so the menu opens for it only once

// Other mods' keys (taken.h), read once by the input thread; the rest is the render thread's.
std::atomic<int> g_scan{0};  // 1: g_mods is filled, not looked at yet; 2: done
std::vector<taken::Mod> g_mods;
int g_askPage = -1;
bool g_again[2] = {};  // key, pad: picked on the ask page, but used by another mod as well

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
}  // namespace

uint32_t HotkeyOf(const std::string& key) {
    std::lock_guard lk(g_hkMutex);
    for (auto& [k, c] : g_hotkeys)
        if (k == key)
            return c;
    return 0;
}

namespace {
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
        if (g_told)
            snprintf(v, sizeof v, "%s=K:%X\n", kToldId, g_told.load()), text += v;
        for (const bool pad : {false, true})
            if (const uint32_t c = g_asked[pad])
                snprintf(v, sizeof v, "%s=%c:%X\n", pad ? kAskedPadId : kAskedKeyId, pad ? 'P' : 'K', c & 0xFFFF), text += v;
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

uint32_t OpenCode(bool pad) { return pad ? kHotkeyPad | g_openPad.load() : kHotkeyKey | uint32_t(g_openKey.load()); }
std::string OpenNames() { return HotkeyName(OpenCode(false)) + " or " + HotkeyName(OpenCode(true)); }

// What else uses the code: "Mod A, Mod B", or empty. Render thread, once g_mods is filled.
std::string OtherMods(uint32_t code) {
    std::string s;
    int n = 0;
    if (g_scan == 2)
        for (const taken::Mod& m : g_mods)
            if (taken::Uses(m, code) && ++n <= 4)
                s += (s.empty() ? "" : ", ") + m.name.substr(0, 40);
    return n > 4 ? s + " and " + std::to_string(n - 4) + " more" : s;
}
std::string OwnHotkey(uint32_t code) {
    std::lock_guard lk(g_hkMutex);
    for (auto& [k, c] : g_hotkeys)
        if (c == code)
            return k;
    return {};
}
// Why the player has to say what opens the menu, or empty.
std::string AskWhy(bool pad) {
    if (pad ? g_openPadPicked && !g_again[1] : g_openKeyPicked && !g_again[0])
        return {};
    const uint32_t code = OpenCode(pad);
    if (const std::string key = OwnHotkey(code); !key.empty())
        return HotkeyName(code) + " is also your hotkey for " + key.substr(key.rfind('/') + 1) + ". Keep takes it away there.";
    const std::string mods = OtherMods(code);
    return mods.empty() ? "" : HotkeyName(code) + " may also be used by " + mods + ".";
}

void SetOpenCode(uint32_t code) {
    {
        std::lock_guard lk(g_hkMutex);
        std::erase_if(g_hotkeys, [&](auto& kv) { return kv.second == code; });
    }
    if (code & kHotkeyPad)
        g_openPad = uint16_t(code), g_openPadPicked = true;
    else
        g_openKey = int(code & 0xFF), g_openKeyPicked = true;
    SaveHotkeys();
}

// The ask page after an answer: the next question, or closed.
void Asked() {
    if (!AskWhy(false).empty() || !AskWhy(true).empty())
        return Refresh();
    if (g_stack.size() > 1 && g_stack.back() == g_askPage)
        g_stack.pop_back();
    SetOpen(false);
    Notify("Skyline opens with " + OpenNames());
}

void FillAskPage(Page& pg) {
    pg.items.clear();
    for (const bool pad : {false, true}) {
        const std::string why = AskWhy(pad), name = HotkeyName(OpenCode(pad));
        if (why.empty())
            continue;
        Item head;
        head.kind = Kind::Divider, head.label = pad ? "Open on Controller" : "Open Key";
        pg.items.push_back(std::move(head));
        Item pick;
        pick.label = pad ? "Pick Other Buttons" : "Pick Another Key";
        pick.desc = why, pick.noHotkey = true;
        pick.action = [pad] { BindOpen(pad); };
        pg.items.push_back(std::move(pick));
        Item keep;
        keep.label = "Keep " + name;
        keep.desc = why, keep.noHotkey = true;
        keep.action = [pad] {
            g_again[pad] = false;
            SetOpenCode(OpenCode(pad));
            Asked();
        };
        pg.items.push_back(std::move(keep));
    }
}
}  // namespace

// Input thread: once the game is running (all mods are loaded by then) or the menu is opened.
void ScanMods() {
    if (g_scan || (!g_inGame && !g_open))
        return;
    core::Guard("other mods' keys", [] {
        g_mods = taken::Scan(core::ModFolder(), core::Home());
        for (const taken::Mod& m : g_mods)
            if (taken::Uses(m, OpenCode(false)) || taken::Uses(m, OpenCode(true)))
                LOG_I("menu: %s names %s or %s too", m.name.c_str(), HotkeyName(OpenCode(false)).c_str(), HotkeyName(OpenCode(true)).c_str());
    });
    g_scan = 1;
}

// Render thread, every frame: asks what opens the menu when the default is taken, else says it once.
void AskOpen() {
    if (g_scan != 1 || !g_inGame || g_binding || g_editing || g_wheelGrab || g_askPage < 0)
        return;
    g_scan = 2;
    const bool ask = !AskWhy(false).empty() || !AskWhy(true).empty();
    if (g_told != kOpenKey) {
        if (!ask && !(g_openKeyPicked && g_openPadPicked))
            NotifyInGame("Skyline opens with " + OpenNames());
        g_told = kOpenKey;
        SaveHotkeys();
    }
    if (!ask)
        return;
    bool news = false;
    for (const bool pad : {false, true})
        if (!AskWhy(pad).empty() && g_asked[pad] != OpenCode(pad))
            g_asked[pad] = OpenCode(pad), news = true;
    if (!news)
        return;  // asked before and left as it is
    SaveHotkeys();
    SetOpen(true);
    g_stack.push_back(g_askPage);
    g_pages[g_askPage].selected = 0;
    Refresh();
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
            result = g_bindKey == kOpenPadId ? kHotkeyPad | kOpenPad : kHotkeyKey | uint32_t(kOpenKey);
        if (std::string why = WhyNotOpen(result); !why.empty())
            return Notify(why);
        SetOpenCode(result);
        const std::string mods = OtherMods(result);
        if (!g_stack.empty() && g_stack.back() == g_askPage) {
            g_again[(result & kHotkeyPad) != 0] = !mods.empty();
            return Asked();
        }
        return Notify(mods.empty() ? "Skyline opens with " + OpenNames() : HotkeyName(result) + " may also be used by " + mods);
    }
    if (result == OpenCode(true) || result == OpenCode(false))
        return Notify(HotkeyName(result) + " opens the menu");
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
    const auto fire = [&](Page& p) {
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
                return true;
            }
        return false;
    };
    // On a page that is only filled when it is opened (vehicles, places, songs): filled now, what it lists may have changed.
    for (Page& p : g_pages)
        if (const std::string id = (p.key.empty() ? p.title : p.key) + "/"; p.anytime && key.rfind(id, 0) == 0) {
            Rebuild(p);
            if (fire(p))
                return;
        }
    for (Page& p : g_pages)
        if (fire(p))
            return;
    Notify(key.substr(key.rfind('/') + 1) + ": not found, open its page once or set the hotkey again");
}

void LoadHotkeys(const std::filesystem::path& path) {
    g_hkPath = path;
    std::vector<std::pair<std::string, uint32_t>> v;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        char line[4096];  // a song's path is in it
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
            if (id == kAskedKeyId || id == kAskedPadId) {
                g_asked[id == kAskedPadId] = code;
                continue;
            }
            if (id == kToldId) {
                g_told = int(c);
                continue;
            }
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

int HotkeyCount() {
    std::lock_guard lk(g_hkMutex);
    return int(g_hotkeys.size());
}

int AddHotkeysPage() {
    g_askPage = AddPage("Open Buttons Taken", "Open Buttons");
    SetOnEnter(g_askPage, FillAskPage);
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

}  // namespace menu
