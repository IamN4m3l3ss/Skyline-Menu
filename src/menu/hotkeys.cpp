// Hotkeys for the menu's items and for opening the menu itself.
#include "core/keys.h"
#include "menu/internal.h"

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

constexpr const char *kOpenKeyId = "Skyline/Open Key", *kOpenPadId = "Skyline/Open Pad";
constexpr int kOpenKeys[] = {VK_F9, VK_F10, VK_F12};
constexpr uint16_t kOpenPads[] = {0x0208, 0x0104, 0x0108};  // RB + right, LB + left, LB + right
std::atomic<int> g_openKey{kOpenKeys[0]};
std::atomic<uint16_t> g_openPad{kOpenPads[0]};
std::atomic<bool> g_openKeyPicked{false}, g_openPadPicked{false};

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
}  // namespace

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

}  // namespace menu
