// The menu's pages and items, moving through them, and building them. How it looks: draw.cpp and themes.cpp.
#include "menu/internal.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>

namespace menu {

std::vector<Page> g_pages;
std::vector<int> g_stack;                        // [0] is the tab
std::vector<std::pair<int, Icon>> g_tabs;        // page, icon
int g_hotkeysPage = -1;
int g_pickerPage = -1, g_optionsPage = -1;     // built by the menu itself (AddTab makes them, before anything can point into g_pages)
bool g_pad = false;                              // hints: pad buttons or keys
std::atomic<bool> g_open{false};
float g_alpha = 0;   // open/close fade
float g_selY = -1;   // animated highlight position (row), -1 = jump
Edit g_edit;
std::atomic<bool> g_editing{false};
std::mutex g_toastMutex;
std::deque<Toast> g_toasts;

namespace {
float g_lrHeld = 0;                              // seconds left / right have been held (numbers speed up)
}  // namespace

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

namespace {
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
}  // namespace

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

namespace {
void EnterPage(int page) {
    Page& t = g_pages[page];
    if (t.onEnter) {
        t.onEnter(t);
        t.selected = std::clamp(t.selected, 0, std::max(Rows(t) - 1, 0));
    }
    FixSelection(t);
    g_selY = -1;
}
}  // namespace

int TabIndex() {
    for (size_t i = 0; i < g_tabs.size(); i++)
        if (!g_stack.empty() && g_tabs[i].first == g_stack[0])
            return int(i);
    return 0;
}

namespace {
// Another tab: always its own page (a list deep inside would be confusing), with the selection it had.
void GoTab(int dir) {
    int n = int(g_tabs.size());
    if (n < 2 || g_stack.empty())
        return;
    g_stack = {g_tabs[(TabIndex() + dir + n) % n].first};
    EnterPage(g_stack.back());
}
}  // namespace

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

namespace {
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
            g_stack.pop_back(), Refresh();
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
            Refresh();  // what was changed on the page above shows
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

}  // namespace menu
