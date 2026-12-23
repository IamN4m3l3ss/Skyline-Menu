// Drawing the menu: banner, tabs, page path, rows, footer, notifications.
#include "menu/internal.h"

#include "menu/glow.h"

#include <imgui_internal.h>

#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace menu {

void Text(ImDrawList* dl, ImFont* f, float size, ImVec2 p, ImU32 c, const char* s, float wrap) {
    dl->AddText(f, size, p, c, s, nullptr, wrap);
}

ImVec2 Measure(ImFont* f, float size, const char* s, float wrap) {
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

namespace {
float g_tabX = -1;   // animated tab underline (tab index)
int g_lastPage = -1;

void Chevron(ImDrawList* dl, ImVec2 c, float size, int dir, ImU32 col, float thick) {
    // dir: 1 right, -1 left
    ImVec2 pts[3] = {{c.x - dir * size * 0.5f, c.y - size}, {c.x + dir * size * 0.5f, c.y},
                     {c.x - dir * size * 0.5f, c.y + size}};
    dl->AddPolyline(pts, 3, col, ImDrawFlags_None, thick);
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
        dl->AddImageRounded(g_banner->tex->GetTexRef(), {x, y}, {x + w, y + h}, uv0, uv1, Fade(IM_COL32_WHITE, a), r,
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
