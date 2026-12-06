// Korvid render3: the sky (3D slice 2). One triangle over the world target at the far plane,
// depth-tested for equality with the clear (reverse-Z: 0), so it fills only where nothing was
// drawn. Each pixel's direction comes from the view's inverse matrix: a gradient from the
// ground through the horizon to the zenith, or a cubemap's six faces as six textures; unlit,
// and fogged toward the horizon when the view asks.
#include "render3_common.slangh"
#include "render3_textures.slangh"

struct SkyVaryings {
    float4 pos  : SV_Position;
    float2 clip : CLIP;
};

[shader("vertex")]
SkyVaryings vs_sky(uint id : SV_VertexID) {
    float2 c = float2(id == 1u ? 3.0 : -1.0, id == 2u ? 3.0 : -1.0);
    SkyVaryings o;
    o.pos = float4(c, 0.0, 1.0); // reverse-Z: the far plane
    o.clip = c;
    return o;
}

float3 unproject(float2 clip, float z) {
    GpuView3 v = gView[0];
    float4 p = v.inv_view_proj[0] * clip.x + v.inv_view_proj[1] * clip.y + v.inv_view_proj[2] * z + v.inv_view_proj[3];
    return p.xyz / p.w;
}

// The slot and uv of a direction on the cube's faces (+x -x +y -y +z -z), as GPUs pick them.
float3 cube_texel(float3 d) {
    GpuView3 v = gView[0];
    float3 a = abs(d);
    uint face;
    float sc, tc, ma;
    if (a.x >= a.y && a.x >= a.z) { face = d.x > 0.0 ? 0u : 1u; ma = a.x; sc = d.x > 0.0 ? -d.z : d.z; tc = -d.y; }
    else if (a.y >= a.z)          { face = d.y > 0.0 ? 2u : 3u; ma = a.y; sc = d.x; tc = d.y > 0.0 ? d.z : -d.z; }
    else                          { face = d.z > 0.0 ? 4u : 5u; ma = a.z; sc = d.z > 0.0 ? d.x : -d.x; tc = -d.y; }
    uint slot = face < 4u ? v.sky_slots[0][face] : v.sky_slots[1][face - 4u];
    if (slot == 0u) return float3(0.0, 0.0, 0.0);
    float2 uv = float2(sc / ma, tc / ma) * 0.5 + 0.5;
    // Linear, clamped, level 0: ((1 * 3 + 1) * 3 + 1) * 3 + 1.
    return gTextures[NonUniformResourceIndex(slot)].SampleLevel(gSamplers3[40], uv, 0.0).rgb;
}

[shader("fragment")]
float4 fs_sky(SkyVaryings i) : SV_Target {
    GpuView3 v = gView[0];
    // Reverse-Z: 1 is the near plane, 0.5 somewhere past it; the two points give the ray.
    float3 d = normalize(unproject(i.clip, 0.5) - unproject(i.clip, 1.0));
    float3 c;
    if ((uint)v.sky.y == 2u) {
        c = cube_texel(d);
    } else {
        float t = d.y, s = v.sky.x;
        c = t >= 0.0 ? lerp(v.sky_horizon.rgb, v.sky_zenith.rgb, pow(t, s))
                     : lerp(v.sky_horizon.rgb, v.sky_ground.rgb, pow(saturate(-t * 4.0), s));
    }
    if (v.sky.z > 0.5) c = lerp(c, v.fog_color.rgb, pow(1.0 - saturate(abs(d.y) * 3.0), 2.0));
    return float4(c, 1.0);
}

#if defined(KV_TARGET_METAL)
// Metal clears a whole attachment or none of it: a view's rectangle of a target the views share
// (3D slice 5) is cleared by vs_sky's triangle at the far plane under the view's scissor, with
// this color (or none written: the depth and stencil alone, under a view over the one before),
// the depth and stencil always written.
struct Clear3 {
    float4 color;
};
[[vk::push_constant]] ConstantBuffer<Clear3> gClear3;

[shader("fragment")]
float4 fs_clear(SkyVaryings i) : SV_Target {
    return gClear3.color;
}
#endif
