// The colour picker: a page every colour item opens, and the wheel beside the menu.
#include "menu/internal.h"

#include <imgui_internal.h>

#include <cmath>
#include <cstdio>

namespace menu {

// ------------------------------------------------------------------ colour picker
// One shared page edits whichever colour was opened. Hue / saturation / brightness are kept as the truth while it is
// open (grey keeps its hue); the colour is written on every change and the item's action runs.
Pick g_pick;
bool g_wheelGrab = false;     // moving on the wheel
PickerGeo g_geo;

namespace {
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
}  // namespace

std::string Hex(uint32_t c, bool alpha) {
    char b[16];
    if (alpha)
        snprintf(b, sizeof b, "#%02X%02X%02X%02X", Ch(c, 0), Ch(c, 1), Ch(c, 2), Ch(c, 3));
    else
        snprintf(b, sizeof b, "#%02X%02X%02X", Ch(c, 0), Ch(c, 1), Ch(c, 2));
    return b;
}

namespace {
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
}  // namespace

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

}  // namespace menu
