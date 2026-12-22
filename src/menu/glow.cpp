#include "menu/glow.h"

#include "core/core.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace glow {
namespace {

// Sprites (white, the light in alpha) with a 1-texel empty border so bilinear sampling never reaches a neighbour.
constexpr int kProfileW = 64, kProfileH = 4;  // across a line; every row the same
constexpr int kDot = 64;                       // a point, radial
constexpr float kBake = 48;                    // glyphs are blurred at this size and scaled when drawn
constexpr float kSigma = 0.075f;               // of the text size
constexpr float kTextGain = 1.6f;              // thin strokes blur to little: lift them

ImFontAtlasRectId g_profile = ImFontAtlasRectId_Invalid, g_dot = ImFontAtlasRectId_Invalid;
bool g_failed = false;

struct Glyph {
    ImFontAtlasRectId id = ImFontAtlasRectId_Invalid;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0, advance = 0;  // at kBake, from the pen position, blur margin included
};
std::map<std::pair<ImFont*, ImWchar>, Glyph> g_glyphs;  // id invalid: nothing to draw (space) or could not bake
std::set<std::pair<ImFont*, ImWchar>> g_want;

// Gaussian falling to exactly 0 at |x| = 1 (3 sigma), 1 in the middle.
float Falloff(float x) {
    x = std::fabs(x);
    if (x >= 1)
        return 0;
    const float e = std::exp(-4.5f), g = std::exp(-4.5f * x * x);
    return (g - e) / (1 - e);
}

ImFontAtlas* Atlas() { return ImGui::GetIO().Fonts; }

// A new rect, cleared, filled by fn(x, y) -> alpha 0..1 inside the border; false if the atlas refused it.
template <class F>
ImFontAtlasRectId Bake(int w, int h, F&& fn) {
    ImFontAtlas* atlas = Atlas();
    const ImFontAtlasRectId id = atlas->AddCustomRect(w + 2, h + 2);
    ImFontAtlasRect r;
    if (id == ImFontAtlasRectId_Invalid || !atlas->GetCustomRect(id, &r))
        return ImFontAtlasRectId_Invalid;
    ImTextureData* tex = atlas->TexData;
    for (int y = 0; y < h + 2; ++y)
        for (int x = 0; x < w + 2; ++x) {
            const bool in = x > 0 && y > 0 && x <= w && y <= h;
            const float v = in ? std::clamp(float(fn(x - 1, y - 1)), 0.0f, 1.0f) : 0.0f;
            const unsigned char a = (unsigned char)(v * 255 + 0.5f);
            unsigned char* p = static_cast<unsigned char*>(tex->GetPixelsAt(r.x + x, r.y + y));
            if (tex->Format == ImTextureFormat_Alpha8)
                p[0] = a;
            else
                p[0] = p[1] = p[2] = 255, p[3] = a;
        }
    ImFontAtlasTextureBlockQueueUpload(atlas, tex, r.x, r.y, r.w, r.h);
    return id;
}

// Inside of a sprite (border left out) in the atlas' current UVs.
bool Uv(ImFontAtlasRectId id, ImVec2& uv0, ImVec2& uv1) {
    ImFontAtlasRect r;
    if (id == ImFontAtlasRectId_Invalid || !Atlas()->GetCustomRect(id, &r))
        return false;
    const ImVec2 tx((r.uv1.x - r.uv0.x) / float(r.w), (r.uv1.y - r.uv0.y) / float(r.h));
    uv0 = {r.uv0.x + tx.x, r.uv0.y + tx.y}, uv1 = {r.uv1.x - tx.x, r.uv1.y - tx.y};
    return true;
}

// Separable Gaussian blur of a w x h alpha picture (sigma in texels), in place.
void Blur(std::vector<float>& img, int w, int h, float sigma) {
    const int rad = int(std::ceil(sigma * 3));
    std::vector<float> k(size_t(rad * 2 + 1)), tmp(img.size());
    float sum = 0;
    for (int i = -rad; i <= rad; ++i)
        sum += k[size_t(i + rad)] = std::exp(-0.5f * float(i * i) / (sigma * sigma));
    for (float& v : k)
        v /= sum;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float a = 0;
            for (int i = -rad; i <= rad; ++i)
                if (int xx = x + i; xx >= 0 && xx < w)
                    a += img[size_t(y * w + xx)] * k[size_t(i + rad)];
            tmp[size_t(y * w + x)] = a;
        }
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float a = 0;
            for (int i = -rad; i <= rad; ++i)
                if (int yy = y + i; yy >= 0 && yy < h)
                    a += tmp[size_t(yy * w + x)] * k[size_t(i + rad)];
            img[size_t(y * w + x)] = a;
        }
}

// The glyph at kBake read back from the atlas, blurred, stored as its own sprite.
Glyph BakeGlyph(ImFont* f, ImWchar c) {
    Glyph g;
    ImFontBaked* baked = f->GetFontBaked(kBake);
    ImFontGlyph* src = baked ? baked->FindGlyphNoFallback(c) : nullptr;
    if (!src)
        return g;
    g.advance = src->AdvanceX;
    if (!src->Visible || src->X1 <= src->X0 || src->Y1 <= src->Y0)
        return g;
    ImTextureData* tex = Atlas()->TexData;  // after FindGlyph: it may have grown the atlas
    const float sigma = kSigma * kBake;
    const int pad = int(std::ceil(sigma * 3)) + 1;
    const int gw = int(std::ceil(src->X1 - src->X0)), gh = int(std::ceil(src->Y1 - src->Y0));
    const int w = gw + pad * 2, h = gh + pad * 2;
    std::vector<float> img(size_t(w * h), 0.0f);
    // The atlas bitmap may be wider than the glyph (oversampling): box-sample it onto the glyph's own pixels.
    const float u0 = src->U0 * float(tex->Width), v0 = src->V0 * float(tex->Height);
    const float bw = (src->U1 - src->U0) * float(tex->Width), bh = (src->V1 - src->V0) * float(tex->Height);
    const float sx = bw / (src->X1 - src->X0), sy = bh / (src->Y1 - src->Y0);
    auto at = [&](int x, int y) -> float {
        x = std::clamp(x, 0, tex->Width - 1), y = std::clamp(y, 0, tex->Height - 1);
        const unsigned char* p = static_cast<const unsigned char*>(tex->GetPixelsAt(x, y));
        return float(tex->Format == ImTextureFormat_Alpha8 ? p[0] : p[3]) / 255.0f;
    };
    for (int y = 0; y < gh; ++y)
        for (int x = 0; x < gw; ++x) {
            const int ax0 = int(u0 + float(x) * sx), ax1 = std::max(ax0 + 1, int(u0 + float(x + 1) * sx));
            const int ay0 = int(v0 + float(y) * sy), ay1 = std::max(ay0 + 1, int(v0 + float(y + 1) * sy));
            float sum = 0;
            int n = 0;
            for (int yy = ay0; yy < ay1 && yy < int(v0 + bh + 0.5f); ++yy)
                for (int xx = ax0; xx < ax1 && xx < int(u0 + bw + 0.5f); ++xx)
                    sum += at(xx, yy), ++n;
            img[size_t((y + pad) * w + x + pad)] = n ? sum / float(n) : 0;
        }
    Blur(img, w, h, sigma);
    g.id = Bake(w, h, [&](int x, int y) { return img[size_t(y * w + x)] * kTextGain; });
    g.x0 = src->X0 - float(pad), g.y0 = src->Y0 - float(pad);
    g.x1 = g.x0 + float(w), g.y1 = g.y0 + float(h);
    return g;
}

// One quad, corners a b c d (clockwise), uv per corner.
void Quad(ImDrawList* dl, const ImVec2 (&p)[4], const ImVec2 (&uv)[4], ImU32 col) {
    dl->PrimReserve(6, 4);
    const ImDrawIdx i = ImDrawIdx(dl->_VtxCurrentIdx);
    for (int k = 0; k < 4; ++k)
        dl->PrimWriteVtx(p[k], uv[k], col);
    dl->PrimWriteIdx(i), dl->PrimWriteIdx(ImDrawIdx(i + 1)), dl->PrimWriteIdx(ImDrawIdx(i + 2));
    dl->PrimWriteIdx(i), dl->PrimWriteIdx(ImDrawIdx(i + 2)), dl->PrimWriteIdx(ImDrawIdx(i + 3));
}

ImVec2 Norm(ImVec2 v) {
    const float l = std::sqrt(v.x * v.x + v.y * v.y);
    return l > 1e-6f ? ImVec2(v.x / l, v.y / l) : ImVec2(1, 0);
}

// Half a dot behind p (the light past a line's end): along = -t direction.
void Cap(ImDrawList* dl, ImVec2 p, ImVec2 t, float r, ImU32 col) {
    ImVec2 d0, d1;
    if (!Uv(g_dot, d0, d1))
        return;
    const ImVec2 n(-t.y, t.x), m((d0.x + d1.x) * 0.5f, (d0.y + d1.y) * 0.5f);
    // dot texture: u across (n), v along (t); its middle row lies on p
    const ImVec2 pts[4] = {{p.x + n.x * r, p.y + n.y * r}, {p.x - n.x * r, p.y - n.y * r},
                           {p.x - n.x * r - t.x * r, p.y - n.y * r - t.y * r}, {p.x + n.x * r - t.x * r, p.y + n.y * r - t.y * r}};
    const ImVec2 uv[4] = {{d1.x, m.y}, {d0.x, m.y}, {d0.x, d0.y}, {d1.x, d0.y}};
    Quad(dl, pts, uv, col);
}

}  // namespace

void Prepare() {
    if (g_failed || !ImGui::GetCurrentContext() || ImGui::GetFrameCount() < 1)  // the atlas is built by the first frame
        return;
    if (g_profile == ImFontAtlasRectId_Invalid) {
        g_profile = Bake(kProfileW, kProfileH, [](int x, int) { return Falloff((float(x) + 0.5f - kProfileW * 0.5f) / (kProfileW * 0.5f)); });
        g_dot = Bake(kDot, kDot, [](int x, int y) {
            const float dx = (float(x) + 0.5f - kDot * 0.5f) / (kDot * 0.5f), dy = (float(y) + 0.5f - kDot * 0.5f) / (kDot * 0.5f);
            return Falloff(std::sqrt(dx * dx + dy * dy));
        });
        if (g_profile == ImFontAtlasRectId_Invalid || g_dot == ImFontAtlasRectId_Invalid) {
            g_failed = true;
            LOG_W("glow: no room in the font atlas, HUD glow is off");
            return;
        }
    }
    for (const auto& key : g_want)
        if (!g_glyphs.count(key))
            g_glyphs[key] = BakeGlyph(key.first, key.second);
    g_want.clear();
}

namespace {
const Tint* g_tint = nullptr;
int g_plain = 0;
// The colour with the tint on it (0 = draw nothing).
ImU32 Tinted(ImU32 col) {
    if (!g_tint || g_plain)
        return col;
    const int r = int(col >> IM_COL32_R_SHIFT & 0xFF), g = int(col >> IM_COL32_G_SHIFT & 0xFF), b = int(col >> IM_COL32_B_SHIFT & 0xFF);
    if (r * 3 + g * 6 + b < 10 * 48)  // dark: a shadow, not light
        return col;
    const bool own = g_tint->rgb & IM_COL32_A_MASK;  // a picked colour, with its own opacity
    const float a = float(col >> IM_COL32_A_SHIFT & 0xFF) * std::clamp(g_tint->amount, 0.0f, 1.0f) *
                    (own ? float(g_tint->rgb >> IM_COL32_A_SHIFT & 0xFF) / 255.0f : 1.0f);
    if (a < 1)
        return 0;
    const ImU32 rgb = own ? g_tint->rgb : col;
    return (rgb & ~IM_COL32_A_MASK) | (ImU32(a) << IM_COL32_A_SHIFT);
}
}  // namespace

void SetTint(const Tint* t) { g_tint = t; }
Plain::Plain() { ++g_plain; }
Plain::~Plain() { --g_plain; }

void Dot(ImDrawList* dl, ImVec2 c, float r, ImU32 col) {
    if (!(col = Tinted(col)))
        return;
    ImVec2 d0, d1;
    if (r <= 0 || !Uv(g_dot, d0, d1))
        return;
    const ImVec2 pts[4] = {{c.x - r, c.y - r}, {c.x + r, c.y - r}, {c.x + r, c.y + r}, {c.x - r, c.y + r}};
    const ImVec2 uv[4] = {{d0.x, d0.y}, {d1.x, d0.y}, {d1.x, d1.y}, {d0.x, d1.y}};
    Quad(dl, pts, uv, col);
}

void Path(ImDrawList* dl, const ImVec2* pts, int n, bool closed, float r, ImU32 col) {
    if (!(col = Tinted(col)))
        return;
    ImVec2 p0, p1;
    if (n < 2 || r <= 0 || !Uv(g_profile, p0, p1))
        return;
    const float v = (p0.y + p1.y) * 0.5f;
    // two vertices per point, offset along the averaged normal (mitred, at most 2x for sharp corners)
    dl->PrimReserve((closed ? n : n - 1) * 6, n * 2);
    const ImDrawIdx base = ImDrawIdx(dl->_VtxCurrentIdx);
    for (int i = 0; i < n; ++i) {
        const ImVec2 prev = i > 0 ? pts[i - 1] : (closed ? pts[n - 1] : pts[i]);
        const ImVec2 next = i < n - 1 ? pts[i + 1] : (closed ? pts[0] : pts[i]);
        const ImVec2 t0 = Norm({pts[i].x - prev.x, pts[i].y - prev.y}), t1 = Norm({next.x - pts[i].x, next.y - pts[i].y});
        ImVec2 t = (i == 0 && !closed) ? t1 : (i == n - 1 && !closed) ? t0 : Norm({t0.x + t1.x, t0.y + t1.y});
        const ImVec2 nrm(-t.y, t.x), n0(-t0.y, t0.x);
        const float dot = (i == 0 && !closed) || (i == n - 1 && !closed) ? 1.0f : std::max(0.5f, nrm.x * n0.x + nrm.y * n0.y);
        const float m = r / dot;
        dl->PrimWriteVtx({pts[i].x + nrm.x * m, pts[i].y + nrm.y * m}, {p1.x, v}, col);
        dl->PrimWriteVtx({pts[i].x - nrm.x * m, pts[i].y - nrm.y * m}, {p0.x, v}, col);
    }
    for (int i = 0; i < (closed ? n : n - 1); ++i) {
        const ImDrawIdx a = ImDrawIdx(base + i * 2), b = ImDrawIdx(base + ((i + 1) % n) * 2);
        dl->PrimWriteIdx(a), dl->PrimWriteIdx(ImDrawIdx(a + 1)), dl->PrimWriteIdx(ImDrawIdx(b + 1));
        dl->PrimWriteIdx(a), dl->PrimWriteIdx(ImDrawIdx(b + 1)), dl->PrimWriteIdx(b);
    }
    if (!closed) {
        Cap(dl, pts[0], Norm({pts[1].x - pts[0].x, pts[1].y - pts[0].y}), r, col);
        Cap(dl, pts[n - 1], Norm({pts[n - 2].x - pts[n - 1].x, pts[n - 2].y - pts[n - 1].y}), r, col);
    }
}

void Line(ImDrawList* dl, ImVec2 a, ImVec2 b, float r, ImU32 col) {
    const ImVec2 pts[2] = {a, b};
    Path(dl, pts, 2, false, r, col);
}

void Arc(ImDrawList* dl, ImVec2 c, float rad, float a0, float a1, float r, ImU32 col) {
    const int n = std::clamp(int(std::fabs(a1 - a0) * rad / 6.0f), 6, 160);
    std::vector<ImVec2> pts(size_t(n) + 1);
    for (int i = 0; i <= n; ++i) {
        const float a = a0 + (a1 - a0) * float(i) / float(n);
        pts[size_t(i)] = {c.x + std::cos(a) * rad, c.y + std::sin(a) * rad};
    }
    const bool full = std::fabs(a1 - a0) >= 6.28f;
    Path(dl, pts.data(), full ? n : n + 1, full, r, col);
}

void Rect(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, float r, ImU32 col) {
    rounding = std::clamp(rounding, 0.0f, std::min(b.x - a.x, b.y - a.y) * 0.5f);
    std::vector<ImVec2> pts;
    const ImVec2 cs[4] = {{b.x - rounding, a.y + rounding}, {b.x - rounding, b.y - rounding}, {a.x + rounding, b.y - rounding},
                          {a.x + rounding, a.y + rounding}};
    constexpr float kPi = 3.14159265f;
    for (int k = 0; k < 4; ++k) {
        const float s = -0.5f * kPi + 0.5f * kPi * float(k);
        for (int i = 0; i <= 6; ++i) {
            const float t = s + 0.5f * kPi * float(i) / 6;
            pts.push_back({cs[k].x + std::cos(t) * rounding, cs[k].y + std::sin(t) * rounding});
        }
    }
    Path(dl, pts.data(), int(pts.size()), true, r, col);
}

void Text(ImDrawList* dl, ImFont* f, float size, ImVec2 pos, ImU32 col, const char* s, float shear) {
    if (!(col = Tinted(col)))
        return;
    if (!f || !s || g_failed)
        return;
    const float k = size / kBake, mid = pos.y + size * 0.5f;
    float x = pos.x;
    for (const char* p = s; *p;) {
        unsigned int c = 0;
        const int len = ImTextCharFromUtf8(&c, p, nullptr);
        if (len <= 0)
            break;
        p += len;
        const auto key = std::make_pair(f, ImWchar(c));
        auto it = g_glyphs.find(key);
        if (it == g_glyphs.end()) {
            g_want.insert(key);  // next frame
            if (ImFontBaked* b = f->GetFontBaked(size); b)
                if (ImFontGlyph* g = b->FindGlyphNoFallback(ImWchar(c)))
                    x += g->AdvanceX;
            continue;
        }
        const Glyph& g = it->second;
        ImVec2 u0, u1;
        if (Uv(g.id, u0, u1)) {
            const float x0 = x + g.x0 * k, x1 = x + g.x1 * k, y0 = pos.y + g.y0 * k, y1 = pos.y + g.y1 * k;
            auto sx = [&](float px, float py) { return ImVec2(px + (mid - py) * shear, py); };
            const ImVec2 pts[4] = {sx(x0, y0), sx(x1, y0), sx(x1, y1), sx(x0, y1)};
            const ImVec2 uv[4] = {{u0.x, u0.y}, {u1.x, u0.y}, {u1.x, u1.y}, {u0.x, u1.y}};
            Quad(dl, pts, uv, col);
        }
        x += g.advance * k;
    }
}

}  // namespace glow
