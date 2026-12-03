// Korvid render3: debug lines (dev and debug builds), drawn after the composite into the
// output, their colors exactly as given. Each line is an instance of six vertices: a quad
// its width in pixels across, made in clip space so widths work on every backend. A line
// that is not on top is hidden where the world's depth (reverse-Z) is nearer.
#include "binding.slangh"

struct DebugLine3 {
    float3 a;
    float  width;
    float3 b;
    float  on_top;
    float4 color;
};

struct DebugView {
    float4 view_proj[4]; // the first field of render3's GpuView3: the same buffer
};

struct DebugPush {
    float2 size;        // the output, pixels
    float  depth_scale; // world depth pixels per output pixel
    float  pad;
};

[[vk::binding(0, 0)]] StructuredBuffer<DebugLine3> gLines KV_REG(t0);
[[vk::binding(1, 0)]] StructuredBuffer<DebugView>  gView KV_REG(t1);
[[vk::binding(2, 0)]] Texture2D<float>             gDepth KV_REG(t2);
[[vk::push_constant]] ConstantBuffer<DebugPush>    gPushD KV_REG(b0);

struct DebugVaryings {
    float4 pos : SV_Position;
    float4 color : COLOR;
    nointerpolation float on_top : ONTOP;
};

float4 clip_of(float3 p) {
    DebugView v = gView[0];
    return v.view_proj[0] * p.x + v.view_proj[1] * p.y + v.view_proj[2] * p.z + v.view_proj[3];
}

[shader("vertex")]
DebugVaryings vs_debug(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    DebugLine3 l = gLines[iid];
    float4 ca = clip_of(l.a), cb = clip_of(l.b);
    DebugVaryings o;
    o.color = l.color;
    o.on_top = l.on_top;
    const float eps = 1e-5;
    if (ca.w < eps && cb.w < eps) { o.pos = float4(2.0, 2.0, 2.0, 1.0); return o; } // behind the camera
    // The part in front of the camera.
    if (ca.w < eps) ca = lerp(ca, cb, (eps - ca.w) / (cb.w - ca.w));
    if (cb.w < eps) cb = lerp(cb, ca, (eps - cb.w) / (ca.w - cb.w));
    float2 sa = ca.xy / ca.w, sb = cb.xy / cb.w;
    float2 d = (sb - sa) * gPushD.size * 0.5;
    float len = length(d);
    float2 dir = len > 1e-6 ? d / len : float2(1.0, 0.0);
    float2 n = float2(-dir.y, dir.x);
    // Corners: along (0 or 1), across (-1 or +1); the ends pushed out half a width.
    static const float2 k[6] = {float2(0, -1), float2(1, -1), float2(1, 1), float2(0, -1), float2(1, 1), float2(0, 1)};
    float2 c = k[vid];
    float4 p = c.x < 0.5 ? ca : cb;
    float2 px = n * (c.y * l.width * 0.5) + dir * ((c.x < 0.5 ? -0.5 : 0.5) * l.width);
    p.xy += px / (gPushD.size * 0.5) * p.w;
    o.pos = p;
    return o;
}

[shader("fragment")]
float4 fs_debug(DebugVaryings i) : SV_Target {
    if (i.on_top < 0.5) {
        float d = gDepth.Load(int3(int2(i.pos.xy * gPushD.depth_scale), 0));
        if (i.pos.z * 1.0001 < d) discard; // reverse-Z: the world is nearer
    }
    return i.color;
}
