#pragma once
// Soft light around HUD shapes: Gaussian blur baked once into the font atlas, then drawn as a few textured triangles.
// Replaces stacking see-through copies (owner, 2026-12-21). Render thread only.
//   - a line profile (a blurred line, across) and a dot (a blurred point): lines, arcs, outlines and dots
//   - blurred glyphs per font, baked on first use (they show from the next frame on): text glow and soft shadows
// radius = how far the light reaches from the shape's middle line; col's alpha scales it.
#include <imgui.h>

namespace glow {

void Prepare();  // before ImGui::NewFrame (bakes what was asked for)

// A look over all glow drawn while it is set (the speedometer's Glow / Glow Colour): alpha times amount (0 = no glow), and the
// colour's RGB if rgb's alpha is set. Dark colours are shadows and are left alone. Plain: draws inside its scope without it.
struct Tint {
    float amount = 1;
    ImU32 rgb = 0;
};
void SetTint(const Tint* t);  // nullptr: none
struct Plain {
    Plain();
    ~Plain();
};

void Dot(ImDrawList* dl, ImVec2 c, float radius, ImU32 col);
void Line(ImDrawList* dl, ImVec2 a, ImVec2 b, float radius, ImU32 col);
void Path(ImDrawList* dl, const ImVec2* pts, int n, bool closed, float radius, ImU32 col);
void Arc(ImDrawList* dl, ImVec2 c, float r, float a0, float a1, float radius, ImU32 col);
void Rect(ImDrawList* dl, ImVec2 a, ImVec2 b, float rounding, float radius, ImU32 col);
// The text blurred (about a tenth of its size); shear like features' slanted text (around the middle line).
void Text(ImDrawList* dl, ImFont* f, float size, ImVec2 pos, ImU32 col, const char* s, float shear = 0);

}  // namespace glow
