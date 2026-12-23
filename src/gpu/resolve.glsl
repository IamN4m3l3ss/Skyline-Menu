// PengVIn chams: steadies the copied mask like a TAA resolve. The game draws the mask with its per-frame camera shift (TAA
// jitter) and dithered edges; plain averaging of frames trailed behind moving people (owner, 2026-12-19). So the history
// is clamped to the range of the current mask's 3x3 neighbourhood first: where a body was and is no more, the history
// drops out; where an edge only shakes by a pixel, it is kept and blended.
// chams_spv.h holds it compiled (glslc, compute).
#version 460
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require

layout(local_size_x = 8, local_size_y = 8) in;
layout(buffer_reference, std430, buffer_reference_align = 4) buffer Px { uint px[]; };

layout(push_constant, std430) uniform P {
    uint64_t cur[4];           // this frame's copies (the game draws the bodies in several passes: the largest of them)
    uint64_t prev, outp;       // RGBA8 masks: last resolved, this resolved
    uint w, h, n, pad;
    float keep;  // history weight 0..1
    uint fresh;  // 1: no history yet
} pc;

vec4 Cur(ivec2 p) {
    p = clamp(p, ivec2(0), ivec2(pc.w - 1, pc.h - 1));
    const uint at = uint(p.y) * pc.w + uint(p.x);
    vec4 v = vec4(0);
    for (uint k = 0; k < pc.n; ++k)
        v = max(v, unpackUnorm4x8(Px(pc.cur[k]).px[at]));
    return v;
}

void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= int(pc.w) || p.y >= int(pc.h))
        return;
    vec4 c = Cur(p), lo = c, hi = c;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            vec4 n = Cur(p + ivec2(x, y));
            lo = min(lo, n), hi = max(hi, n);
        }
    const uint at = uint(p.y) * pc.w + uint(p.x);
    vec4 h = pc.fresh != 0 ? c : clamp(unpackUnorm4x8(Px(pc.prev).px[at]), lo, hi);
    Px(pc.outp).px[at] = packUnorm4x8(mix(c, h, pc.keep));
}
