// Colours the game's entity mask (gpu.cpp copies it) and draws the weak spots on the bodies. Green and alpha are ours
// (features.cpp GlowMark): alpha's share of the two is a code (who, or health); the larger one is about 1 where the body is
// in sight and 0.5 where something is in front of it.
// Build: tools/build-shaders.sh
#define RS "RootConstants(num32BitConstants=32, b0), DescriptorTable(SRV(t0)), SRV(t1), StaticSampler(s0, filter=FILTER_MIN_MAG_LINEAR_MIP_POINT, addressU=TEXTURE_ADDRESS_CLAMP, addressV=TEXTURE_ADDRESS_CLAMP)"
cbuffer C : register(b0) {
    float2 px;  // one screen pixel in uv
    float fill, edge;  // body opacity; outline thickness in pixels
    float3 other; float edgeAlpha;
    float3 threat; float glow;
    float3 hostile; float glowSize;  // pixels
    uint count;  // spots in one set
    float bright, bySight, pad0;
    float3 downed; float pad1;
    float3 sight; float pad2;
    float3 cover; float pad3;
}
Texture2D<float4> mask : register(t0);
StructuredBuffer<float4> spots : register(t1);  // x, y, radius in pixels, red; three sets (features.h)
SamplerState smp : register(s0);

float2 At(float2 uv) { return mask.SampleLevel(smp, uv, 0).ga; }
float Body(float2 s) { return saturate(max(s.x, s.y) * 2); }

float3 Colour(float2 strongest) {
    float code = strongest.y / max(strongest.x + strongest.y, 0.001);
    if (code > 0.20 && code < 0.28) return downed;
    if (bySight > 0.5) return max(strongest.x, strongest.y) > 0.66 ? sight : cover;
    if (code >= 0.28) {
        float h = saturate((code - 0.32) / 0.68);
        return h > 0.5 ? lerp(float3(1, 0.85, 0.1), float3(0.15, 1, 0.3), h * 2 - 1) : lerp(float3(1, 0.1, 0.1), float3(1, 0.85, 0.1), h * 2);
    }
    return code < 0.04 ? other : code < 0.12 ? threat : hostile;
}

[RootSignature(RS)] void VS_Chams(uint i : SV_VertexID, out float4 p : SV_Position, out float2 uv : TEXCOORD) {
    uv = float2((i << 1) & 2, i & 2);
    p = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}

[RootSignature(RS)] float4 PS_Chams(float4 p : SV_Position, float2 uv : TEXCOORD) : SV_Target {
    static const float2 kRing[8] = {{1, 0}, {0.707, 0.707}, {0, 1}, {-0.707, 0.707}, {-1, 0}, {-0.707, -0.707}, {0, -1}, {0.707, -0.707}};
    float2 c = At(uv), top = c;  // top: the strongest sample around, it says whose pixel this is
    float far = Body(c), low = far;
    [unroll] for (int i = 0; i < 8; ++i) {
        float2 s = At(uv + kRing[i] * px * edge);
        float2 n = At(uv + kRing[i] * px * 2);
        if (max(n.x, n.y) > max(top.x, top.y)) top = n;
        if (max(s.x, s.y) > max(top.x, top.y)) top = s;
        far = max(far, Body(s)), low = min(low, Body(s));
    }
    float body = smoothstep(0.35, 0.6, Body(c));
    float rim = smoothstep(0.3, 0.5, far) * (1 - smoothstep(0.35, 0.75, low)) * edgeAlpha;
    float halo = 0;
    [branch] if (glow > 0 && body < 1) {
        float sum = 0;
        [unroll] for (int r = 1; r <= 3; ++r)
            [unroll] for (int k = 0; k < 10; ++k) {
                float a = (k + r * 0.37) * 0.6283185;
                float2 s = At(uv + float2(cos(a), sin(a)) * px * glowSize * (r / 3.0));
                halo += Body(s) * (4 - r), sum += 4 - r;
                if (max(s.x, s.y) > max(top.x, top.y)) top = s;
            }
        halo = saturate(halo / sum * 2);
        halo = halo * halo * (3 - 2 * halo) * (1 - body) * glow;
    }
    float a = max(max(body * fill, rim), halo);
    if (a < 0.004) discard;
    return float4(Colour(top), a);
}

struct Spot {
    float4 p : SV_Position;
    float2 uv : TEXCOORD0, at : TEXCOORD1;
    nointerpolation float red : TEXCOORD2;
};
[RootSignature(RS)] Spot VS_Spot(uint v : SV_VertexID, uint n : SV_InstanceID) {
    uint best = 1, most = 0;  // the set that lies on the bodies; the middle one when they tie (a still camera)
    for (uint c = 0; c < 3; ++c) {
        uint hits = 0;
        for (uint k = 0; k < min(count, 48u); ++k) hits += Body(At(spots[c * count + k].xy * px)) > 0.5;
        if (hits > most || (hits == most && c == 1)) best = c, most = hits;
    }
    float4 s = spots[best * count + n];
    Spot o;
    o.at = float2(v & 1, v >> 1) * 2 - 1;
    o.uv = (s.xy + o.at * s.z) * px;
    o.p = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    o.red = s.w;
    return o;
}
[RootSignature(RS)] float4 PS_Spot(Spot i) : SV_Target {  // only on the body
    float d = length(i.at), body = smoothstep(0.35, 0.6, Body(At(i.uv)));
    float soft = saturate(1 - d);
    float a = soft * soft * (3 - 2 * soft) * body * bright;  // fades out from the middle, no hard dot
    if (a < 0.004) discard;
    float3 col = i.red > 0.5 ? float3(1, 0.06, 0.06) : float3(1, 0.85, 0.1);
    return float4(col, a);
}
