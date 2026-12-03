// Korvid render3: the composite. One triangle over the target the world layer draws into;
// each pixel reads the world target's linear light, scales it by the exposure, tonemaps it,
// and is blended over what the layers below drew, premultiplied. The output's encode (the
// swapchain's sRGB, or the CPU renderer's) is the one every pixel gets.
#include "binding.slangh"

[[vk::binding(0, 0)]] Texture2D<float4> gWorld KV_REG(t0);

struct CompositePush {
    float exposure;
    uint  tonemap; // 0 none, 1 neutral, 2 filmic
    float scale;   // world pixels per output pixel (1, or 0.5 for a world drawn at half size)
    uint  pad;
};
[[vk::push_constant]] ConstantBuffer<CompositePush> gPush3 KV_REG(b0);

struct CompositeVaryings {
    float4 pos : SV_Position;
};

[shader("vertex")]
CompositeVaryings vs_composite(uint vid : SV_VertexID) {
    float2 uv = float2((vid << 1) & 2, vid & 2);
    CompositeVaryings o;
#if defined(KV_TARGET_METAL) || defined(KV_TARGET_D3D12)
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
#else
    o.pos = float4(uv * 2.0 - 1.0, 0.0, 1.0);
#endif
    return o;
}

// Khronos PBR Neutral (https://github.com/KhronosGroup/ToneMapping): colors below about
// 0.8 stay as they are, brighter ones roll off toward white without shifting hue.
float3 neutral(float3 color) {
    const float start = 0.8 - 0.04;
    const float desaturation = 0.15;
    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < start) return color;
    const float d = 1.0 - start;
    float new_peak = 1.0 - d * d / (peak + d - start);
    color *= new_peak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - new_peak) + 1.0);
    return lerp(color, float3(new_peak, new_peak, new_peak), g);
}

// An ACES fit (Narkowicz 2015).
float3 filmic(float3 x) {
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

[shader("fragment")]
float4 fs_composite(CompositeVaryings i) : SV_Target {
    float4 w = gWorld.Load(int3(int2(i.pos.xy * gPush3.scale), 0));
    float3 c = max(w.rgb * gPush3.exposure, float3(0.0, 0.0, 0.0));
    if (gPush3.tonemap == 1u) c = neutral(c);
    else if (gPush3.tonemap == 2u) c = filmic(c);
    c = saturate(c);
    return float4(c * saturate(w.a), saturate(w.a)); // premultiplied
}
