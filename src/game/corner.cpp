#include "game/corner.h"

#include "core/core.h"
#include "game/addresses.h"
#include "game/mem.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace corner {
using mem::Rd;

namespace {
// The HUD is a tree of elements on a canvas 3840 x 2160 (read 2026-12-23: DETONATE's text box starts at x 3482.4, on a 2560 wide
// picture at 2322). 14 layers' top elements from
// +0x13B0 on, 0x1350 apart; a screen's elements share the id's low half.
// Element: +0x70 parent, +0x80 u64 id, +0x118 / +0x11C size, +0x120 / +0x124 place on the canvas, +0x148 flags, +0x157 u8 opacity
// in percent, +0x153 / +0x155 shown (title+0x2A2B0AA tests the same three); containers: +0x16C u32 children, +0x170 their list.
constexpr uint32_t kLayers = 14, kLayerSize = 0x1350, kTop = 0x13B0;
constexpr uint64_t kButtons = 0x3A4DFD74E8EA183F, kCards = 0x3E2D9D4B99DEB9C4;
constexpr uint32_t kContainers[] = {0x6310470, 0x6312440, 0x631AD00, 0x63100A0};  // classes that draw nothing themselves
constexpr int kMost = 400;                                                         // elements looked at in one go

struct Element {
    uint8_t b[0x178];
    template <class T> T At(size_t o) const {
        T v;
        memcpy(&v, b + o, sizeof v);
        return v;
    }
    bool Shown() const { return !(At<uint32_t>(0x148) & 0x400) && b[0x153] == 1 && b[0x155] == 1 && b[0x157]; }
    bool Container() const {
        const uint64_t cls = At<uint64_t>(0) - core::TitleBase();
        return std::find(std::begin(kContainers), std::end(kContainers), cls) != std::end(kContainers);
    }
};

bool Load(uint64_t at, Element& e) { return at >= 0x10000 && !(at & 7) && mem::Read(at, e.b, sizeof e.b) && mem::InTitle(e.At<uint64_t>(0)); }

template <class F> void Children(uint64_t at, const Element& e, int& left, F&& f) {
    const uint32_t n = e.At<uint32_t>(0x16C);
    const uint64_t list = e.At<uint64_t>(0x170);
    uint64_t kids[128];
    if (!n || n > std::size(kids) || list < 0x10000 || !mem::Read(list, kids, n * sizeof *kids))
        return;
    Element k;
    for (uint32_t i = 0; i < n && left > 0; ++i)
        if (--left; Load(kids[i], k) && k.At<uint64_t>(0x70) == at && !f(kids[i], k))
            return;
}

uint64_t FindIn(uint64_t at, const Element& e, uint64_t id, int depth, int& left) {
    uint64_t found = 0;
    Children(at, e, left, [&](uint64_t kid, const Element& k) {
        const uint64_t kidId = k.At<uint64_t>(0x80);
        if (uint32_t(kidId) == uint32_t(id))
            found = kidId == id ? kid : depth && k.At<uint32_t>(0x16C) <= 16 ? FindIn(kid, k, id, depth - 1, left) : 0;
        return !found;
    });
    return found;
}

// The group's element; looked up again (once a second at most) when it isn't the same any more.
struct Group {
    uint64_t id, at = 0;
    double lookedAt = -10;
    bool Find(Element& e) {
        if (at && Load(at, e) && e.At<uint64_t>(0x80) == id)
            return true;
        at = 0;
        if (core::Now() - lookedAt < 1)
            return false;
        lookedAt = core::Now();
        static std::string why;
        if (!addr::Need({&addr::hud_layers}, why))
            return false;
        for (uint32_t i = 0; i < kLayers && !at; ++i) {
            const uint64_t top = addr::hud_layers.at + i * kLayerSize + kTop;
            int left = kMost;
            if (Element t; Load(top, t))
                at = FindIn(top, t, id, 5, left);
        }
        return at && Load(at, e);
    }
} g_groups[] = {{kButtons}, {kCards}};

// All that is drawn below an element: texts, pictures, button icons.
void Add(uint64_t at, const Element& e, Box& b, int depth, int& left) {
    if (!e.Shown())
        return;
    if (e.Container()) {
        if (depth)
            Children(at, e, left, [&](uint64_t kid, const Element& k) { return Add(kid, k, b, depth - 1, left), true; });
        return;
    }
    const float w = e.At<float>(0x118), h = e.At<float>(0x11C), x = e.At<float>(0x120), y = e.At<float>(0x124);
    if (!(w >= 1 && h >= 1 && w < 20000 && h < 20000 && std::isfinite(x) && std::isfinite(y)))
        return;
    b.x0 = std::min(b.x0, x), b.y0 = std::min(b.y0, y), b.x1 = std::max(b.x1, x + w), b.y1 = std::max(b.y1, y + h);
}
}  // namespace

bool Ready() {
    Element e;
    return g_groups[0].Find(e) || g_groups[1].Find(e);
}

bool Shown(Box& out) {
    Box b{1e9f, 1e9f, -1e9f, -1e9f};
    float w = 0, h = 0;
    for (Group& g : g_groups) {
        Element e, p;
        if (!g.Find(e))
            continue;
        // everything above it has to show too; the topmost is as large as the canvas
        bool shown = true;
        p = e;
        for (int up = 0; up < 12 && shown; ++up) {
            const uint64_t parent = p.At<uint64_t>(0x70);
            if (!parent)
                break;
            shown = Load(parent, p) && p.Shown();
        }
        if (!shown || p.At<uint64_t>(0x70))
            continue;
        w = p.At<float>(0x118), h = p.At<float>(0x11C);
        int left = kMost;
        Add(g.at, e, b, 12, left);
    }
    if (!(b.x1 > b.x0 && w >= 100 && h >= 100))
        return false;
    out = {b.x0 / w, b.y0 / h, b.x1 / w, b.y1 / h};
    return out.x1 > 0 && out.y1 > 0 && out.x0 < 1 && out.y0 < 1;
}

}  // namespace corner
