// Korvid render3: an unlit mesh instance. The draw is indexed and indirect, one per group;
// the instance index (base included: Slang's SV_InstanceID excludes it) selects a row through
// the order cs_scatter wrote, and its world matrix is the one cs_cull wrote. The color is the
// vertex's times the material's base color times its texture's texel, all linear; the world
// target holds it in RGBA16F until the composite tonemaps it.
#include "render3_common.slangh"

[[vk::binding(0, 1)]] SamplerState gSamplers[2]  KV_REG(s0);             // nearest, linear
[[vk::binding(1, 1)]] Texture2D    gTextures[]   KV_REG_SPACE(t0, space1);

struct MeshIn {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal   : NORMAL;
    [[vk::location(2)]] float2 uv       : TEXCOORD0;
    [[vk::location(3)]] float4 color    : COLOR;
};

// A cooked model's vertex (Vertex3Q): the position as fractions of its mesh's box, the normal
// and tangent octahedral, two uv sets as halves, a linear color.
struct MeshInQ {
    [[vk::location(0)]] float4 position : POSITION; // xyz unorm16 fractions; w the handedness (snorm16, read as unorm: unused here)
    [[vk::location(1)]] float2 normal   : NORMAL;   // octahedral
    [[vk::location(2)]] float2 tangent  : TANGENT;
    [[vk::location(3)]] float2 uv0      : TEXCOORD0;
    [[vk::location(4)]] float2 uv1      : TEXCOORD1;
    [[vk::location(5)]] float4 color    : COLOR;
};

struct MeshVaryings {
    float4 pos   : SV_Position;
    float2 uv0   : UV0;
    float2 uv1   : UV1;
    float4 color : COLOR;
    nointerpolation uint material : MATERIAL;
};

MeshVaryings place(float3 local, float2 uv0, float2 uv1, float4 color, uint row) {
    InstanceMatrix m = gMatrices[row];
    float4 p = float4(local, 1.0);
    float3 world = float3(dot(m.r0, p), dot(m.r1, p), dot(m.r2, p));
    uint material = gInstances[row].material;
    MeshVaryings o;
    o.pos = clip_of(world);
    o.uv0 = uv0;
    o.uv1 = uv1;
    o.color = color * gMaterials3[material].base_color;
    o.material = material;
    return o;
}

[shader("vertex")]
MeshVaryings vs_mesh(MeshIn i, uint iid : SV_InstanceID, uint base : SV_StartInstanceLocation) {
    uint row = gOrder[base + iid];
    return place(i.position, i.uv, i.uv, i.color, row);
}

[shader("vertex")]
MeshVaryings vs_mesh_q(MeshInQ i, uint iid : SV_InstanceID, uint base : SV_StartInstanceLocation) {
    uint row = gOrder[base + iid];
    GpuMesh3 mesh = gMeshes[gGroups[gInstances[row].group].mesh];
    float3 local = mesh.qmin.xyz + i.position.xyz * 65535.0 * mesh.qscale.xyz;
    return place(local, i.uv0, i.uv1, i.color, row);
}

// A map's texel at the varyings' uv: its uv set, its transform, its sampler. White without a texture.
float4 map_texel(GpuMap3 map, MeshVaryings i) {
    if (map.slot == 0u) return float4(1.0, 1.0, 1.0, 1.0);
    float3 uv = float3(map.uv_set == 1u ? i.uv1 : i.uv0, 1.0);
    float2 t = float2(dot(map.row0.xyz, uv), dot(map.row1.xyz, uv));
    return gTextures[NonUniformResourceIndex(map.slot)].Sample(gSamplers3[NonUniformResourceIndex(map.sampler)], t);
}

float4 shade(MeshVaryings i) {
    GpuMaterial3 m = gMaterials3[i.material];
    return i.color * map_texel(m.maps[0], i);
}

[shader("fragment")]
float4 fs_opaque(MeshVaryings i) : SV_Target {
    return float4(shade(i).rgb, 1.0);
}

[shader("fragment")]
float4 fs_mask(MeshVaryings i) : SV_Target {
    float4 c = shade(i);
    if (c.a < gMaterials3[i.material].alpha_cutoff) discard;
    return float4(c.rgb, 1.0);
}
