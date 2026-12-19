// PengVIn: the menu / HUD (ImGui draw data) drawn on the card (vk.cpp GuiDraw), instead of PengVIn's CPU overlay.
// Vertices (ImDrawVert: pos, uv, col = 5 words) and 32-bit indices are read by address; the texture is RGBA8 in a buffer,
// sampled bilinear here. Build: tools/build-shaders.sh (-DVERTEX / -DFRAGMENT).
#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer U32 { uint v[]; };
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer F32 { float v[]; };

layout(push_constant, std430) uniform P {
    uint64_t vtx, idx, tex;
    vec2 scale;  // 2 / output size
    uint tw, th;
} pc;

#ifdef VERTEX
layout(location = 0) out vec2 uv;
layout(location = 1) out vec4 col;
void main() {
    const uint b = U32(pc.idx).v[gl_VertexIndex] * 5u;
    F32 f = F32(pc.vtx);
    uv = vec2(f.v[b + 2], f.v[b + 3]);
    col = unpackUnorm4x8(U32(pc.vtx).v[b + 4]);
    gl_Position = vec4(vec2(f.v[b], f.v[b + 1]) * pc.scale - 1.0, 0, 1);
}
#else
layout(location = 0) in vec2 uv;
layout(location = 1) in vec4 col;
layout(location = 0) out vec4 outColour;
vec4 T(ivec2 p) {
    p = clamp(p, ivec2(0), ivec2(int(pc.tw) - 1, int(pc.th) - 1));
    return unpackUnorm4x8(U32(pc.tex).v[uint(p.y) * pc.tw + uint(p.x)]);
}
void main() {
    vec4 t = vec4(1);
    if (pc.tex != 0) {
        const vec2 m = uv * vec2(pc.tw, pc.th) - 0.5, f = fract(m);
        const ivec2 i = ivec2(floor(m));
        t = mix(mix(T(i), T(i + ivec2(1, 0)), f.x), mix(T(i + ivec2(0, 1)), T(i + ivec2(1, 1)), f.x), f.y);
    }
    outColour = col * t;
}
#endif
