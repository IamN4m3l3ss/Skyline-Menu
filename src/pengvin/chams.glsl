// PengVIn chams: the game's entity mask, copied into a buffer of ours (vk.cpp), coloured over the output picture.
// The same colouring as render/chams.hlsl (green and alpha are ours, alpha's share is the code; the larger is ~1 in
// sight, 0.5 behind cover). Weak spots: SPOT_VERTEX / SPOT_FRAGMENT, one quad each, drawn only on the bodies.
// Build: tools/build-shaders.sh (glslc, -DVERTEX / -DFRAGMENT / -DSPOT_VERTEX / -DSPOT_FRAGMENT).
#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer Mask { uint px[]; };
layout(buffer_reference, std430, buffer_reference_align = 16) readonly buffer Spots { vec4 s[]; };

layout(push_constant, std430) uniform P {
    uint64_t mask[4];  // the last masks (RGBA8 per pixel, rows of w), newest first
    uint w, h;         // the mask's size
    uint frames, pad;  // how many of them are combined (copies of one frame's passes)
    uint64_t spots;    // vec4 x, y, radius (output pixels), red; `count` of them
    uint count;
    float bright;      // weak spots' strength
    float sx, sy;    // output pixel -> mask pixel
    float fill, edge, edgeAlpha, glow, glowSize, bySight;
    uint other, threat, hostile, downed, sight, cover;  // RGBA8
} pc;

#ifdef VERTEX
void main() {
    vec2 uv = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(uv * 2 - 1, 0, 1);
}
#elif defined(SPOT_VERTEX)
layout(location = 0) out vec2 at;
layout(location = 1) out flat float red;
void main() {
    vec4 s = Spots(pc.spots).s[gl_InstanceIndex];
    at = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1) * 2 - 1;
    vec2 px = s.xy + at * s.z;
    gl_Position = vec4(px / (vec2(pc.w, pc.h) / vec2(pc.sx, pc.sy)) * 2 - 1, 0, 1);
    red = s.w;
    if (s.z <= 0) gl_Position = vec4(2, 2, 0, 1);  // a missing spot: off screen
}
#else
layout(location = 0) out vec4 outColour;

vec4 Fetch(ivec2 p) {
    p = clamp(p, ivec2(0), ivec2(pc.w - 1, pc.h - 1));
    const uint at = uint(p.y) * pc.w + uint(p.x);
    vec4 v = vec4(0);  // the largest of them: one frame's passes together
    for (uint k = 0; k < pc.frames; ++k)
        v = max(v, unpackUnorm4x8(Mask(pc.mask[k]).px[at]));
    return v;
}
vec2 Ours(vec4 t) { return t.b > 0.2 * max(t.g, t.a) ? t.ga : vec2(0); }
vec2 At(vec2 p) {  // bilinear, like the D3D12 version's sampler: the mask has single stray pixels at edges
    vec2 m = p * vec2(pc.sx, pc.sy) - 0.5, f = fract(m);
    ivec2 i = ivec2(floor(m));
    vec4 t = mix(mix(Fetch(i), Fetch(i + ivec2(1, 0)), f.x), mix(Fetch(i + ivec2(0, 1)), Fetch(i + ivec2(1, 1)), f.x), f.y);
    return Ours(t);
}
float Body(vec2 s) { return clamp(max(s.x, s.y) * 2, 0, 1); }
// Some people come out dithered in the mask (holes every other pixel): the largest value close around closes them, so
// the fill is solid and no outline is drawn inside it.
const vec2 kRing[8] = vec2[](vec2(1, 0), vec2(0.707, 0.707), vec2(0, 1), vec2(-0.707, 0.707), vec2(-1, 0),
                             vec2(-0.707, -0.707), vec2(0, -1), vec2(0.707, -0.707));
float Solid(vec2 p) {
    float b = Body(At(p));
    for (int i = 0; i < 8; ++i)
        b = max(b, Body(At(p + kRing[i] * 1.5)));
    return b;
}
vec3 Rgb(uint c) { return unpackUnorm4x8(c).rgb; }

vec3 Colour(vec2 strongest) {
    float code = strongest.y / max(strongest.x + strongest.y, 0.001);
    if (code > 0.20 && code < 0.28) return Rgb(pc.downed);
    if (pc.bySight > 0.5) return max(strongest.x, strongest.y) > 0.66 ? Rgb(pc.sight) : Rgb(pc.cover);
    if (code >= 0.28) {
        float h = clamp((code - 0.32) / 0.68, 0, 1);
        return h > 0.5 ? mix(vec3(1, 0.85, 0.1), vec3(0.15, 1, 0.3), h * 2 - 1) : mix(vec3(1, 0.1, 0.1), vec3(1, 0.85, 0.1), h * 2);
    }
    return code < 0.04 ? Rgb(pc.other) : code < 0.12 ? Rgb(pc.threat) : Rgb(pc.hostile);
}

#ifdef SPOT_FRAGMENT
layout(location = 0) in vec2 at;
layout(location = 1) in flat float red;
void main() {  // only on the body, fading out from the middle
    float d = length(at), b = smoothstep(0.35, 0.6, Solid(gl_FragCoord.xy));
    float soft = clamp(1 - d, 0, 1);
    float a = soft * soft * (3 - 2 * soft) * b * pc.bright;
    if (a < 0.004) discard;
    outColour = vec4(red > 0.5 ? vec3(1, 0.06, 0.06) : vec3(1, 0.85, 0.1), a);
}
#else
void main() {
    vec2 p = gl_FragCoord.xy;
    vec2 c = At(p), top = c;
    // Early out (most of the screen): no body at the centre, nor on two rings as far as the outline / glow reach.
    {
        const float reach = max(pc.edge, pc.glow > 0 ? pc.glowSize : 0) + 2;
        float any = Body(c);
        for (int i = 0; i < 12 && any < 0.01; ++i) {
            const float a = float(i) * 0.5235988;
            const vec2 d = vec2(cos(a), sin(a));
            any = max(any, max(Body(At(p + d * reach)), Body(At(p + d * reach * 0.5))));
        }
        if (any < 0.01) discard;
    }
    float far = Body(c);
    for (int i = 0; i < 8; ++i) {
        vec2 s = At(p + kRing[i] * pc.edge);
        vec2 n = At(p + kRing[i] * 2);
        if (max(n.x, n.y) > max(top.x, top.y)) top = n;
        if (max(s.x, s.y) > max(top.x, top.y)) top = s;
        far = max(far, Body(s));
    }
    float body = smoothstep(0.35, 0.6, Solid(p));
    float rim = smoothstep(0.3, 0.5, far) * (1 - body) * pc.edgeAlpha;  // only outside the body
    float halo = 0;
    if (pc.glow > 0 && body < 1) {
        float sum = 0;
        for (int r = 1; r <= 3; ++r)
            for (int k = 0; k < 10; ++k) {
                float a = (k + r * 0.37) * 0.6283185;
                vec2 s = At(p + vec2(cos(a), sin(a)) * pc.glowSize * (r / 3.0));
                halo += Body(s) * (4 - r), sum += 4 - r;
                if (max(s.x, s.y) > max(top.x, top.y)) top = s;
            }
        halo = clamp(halo / sum * 2, 0, 1);
        halo = halo * halo * (3 - 2 * halo) * (1 - body) * pc.glow;
    }
    float a = max(max(body * pc.fill, rim), halo);
    if (a < 0.004) discard;
    outColour = vec4(Colour(top), a);
}
#endif
#endif
