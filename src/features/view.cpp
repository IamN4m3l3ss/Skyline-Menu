#include "features/view.h"

#include "core/core.h"
#include "features/skyline_radio.h"
#include "game/camera.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>

namespace features {

void DrawCrosshair(ImDrawList* dl, float w, float h) {
    bool on = g_cross.load(std::memory_order_relaxed), screen = g_screenOk.load(std::memory_order_relaxed);
    bool fpOnly = g_crossFpOnly.load(std::memory_order_relaxed), fp = camera::InFirstPerson();
    int why = !on ? 0 : !screen ? 1 : fpOnly && !fp ? 2 : 3;
#if SKYLINE_DEV
    static int lastWhy = -1;
    if (why != lastWhy) {  // owner 2026-12-14: "it's hiding itself": log every change and its reason
        static const char* text[] = {"off", "hidden (loading screen or fade)", "hidden (not first person)", "shown"};
        LOG_I("features: crosshair %s", text[why]);
        lastWhy = why;
    }
#endif
    if (why != 3)
        return;
    float k = h / 1080.0f;  // sizes are pixels at 1080p
    const ImU32 picked = g_crossColour.get();
    // the picked opacity times the Opacity setting
    ImU32 a = ImU32(std::clamp(g_crossAlpha.load(std::memory_order_relaxed), 10, 100)) * ((picked >> IM_COL32_A_SHIFT) & 0xFF) / 100;
    ImU32 col = (picked & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
    const int lum = (int(picked & 0xFF) * 3 + int((picked >> 8) & 0xFF) * 6 + int((picked >> 16) & 0xFF)) / 10;
    ImU32 sh = lum < 60 ? IM_COL32(255, 255, 255, a * 2 / 5) : IM_COL32(0, 0, 0, a * 3 / 5);  // dark colours: a light edge
    float len = g_crossSize.load(std::memory_order_relaxed) * k, gap = g_crossGap.load(std::memory_order_relaxed) * k;
    float t = std::max(1.0f, g_crossThick.load(std::memory_order_relaxed) * k);
    ImVec2 c(std::floor(w * 0.5f) + 0.5f, std::floor(h * 0.5f) + 0.5f);
    int st = g_crossStyle.load(std::memory_order_relaxed);
    auto line = [&](float x0, float y0, float x1, float y1) {
        dl->AddLine({c.x + x0, c.y + y0}, {c.x + x1, c.y + y1}, sh, t + 2.0f);
        dl->AddLine({c.x + x0, c.y + y0}, {c.x + x1, c.y + y1}, col, t);
    };
    auto dot = [&] {
        float r = std::max(1.0f, t);
        dl->AddCircleFilled(c, r + 1.0f, sh, 16);
        dl->AddCircleFilled(c, r, col, 16);
    };
    if (st == 0 || st == 2 || st == 5) {
        if (st != 5)
            line(0, -gap, 0, -gap - len);
        line(0, gap, 0, gap + len);
        line(-gap, 0, -gap - len, 0);
        line(gap, 0, gap + len, 0);
    }
    if (st == 3 || st == 4) {
        float r = std::max(2.0f, len);
        dl->AddCircle(c, r, sh, 40, t + 2.0f);
        dl->AddCircle(c, r, col, 40, t);
    }
    if (st == 1 || st == 2 || st == 4)
        dot();
}

}  // namespace features
