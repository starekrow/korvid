// Korvid render3: an unlit mesh instance. The draw is indexed and indirect, one per group;
// the instance index (base included: Slang's SV_InstanceID excludes it) selects a row through
// the order cs_scatter wrote, and its world matrix is the one cs_cull wrote. The color is the
// vertex's times the material's base color times its texture's texel, all linear; the world
// target holds it in RGBA16F until the composite tonemaps it.
#include "render3_common.slangh"

#if defined(KV_TARGET_METAL)
// The sprites' argument buffer, as sprite_fragment.slangh declares it (MSL has no unbounded
// texture array): samplers then textures, kMaxTextures of them. renderer-metal binds the
// frame's at the buffer index after the tables.
struct BindlessSet {
    SamplerState samplers[2];    // nearest, linear
    Texture2D    textures[1024]; // kMaxTextures
};
ParameterBlock<BindlessSet> gBindless;
#define gSamplers gBindless.samplers
#define gTextures gBindless.textures
#else
[[vk::binding(0, 1)]] SamplerState gSamplers[2]  KV_REG(s0);             // nearest, linear
[[vk::binding(1, 1)]] Texture2D    gTextures[]   KV_REG_SPACE(t0, space1);
#endif

struct MeshIn {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal   : NORMAL;
    [[vk::location(2)]] float2 uv       : TEXCOORD0;
    [[vk::location(3)]] float4 color    : COLOR;
};

struct MeshVaryings {
    float4 pos   : SV_Position;
    float2 uv    : UV;
    float4 color : COLOR;
    nointerpolation uint material : MATERIAL;
};

[shader("vertex")]
MeshVaryings vs_mesh(MeshIn i, uint iid : SV_InstanceID, uint base : SV_StartInstanceLocation) {
    uint row = gOrder[base + iid];
    InstanceMatrix m = gMatrices[row];
    float4 p = float4(i.position, 1.0);
    float3 world = float3(dot(m.r0, p), dot(m.r1, p), dot(m.r2, p));
    uint material = gInstances[row].material;
    MeshVaryings o;
    o.pos = clip_of(world);
    o.uv = i.uv;
    o.color = i.color * gMaterials3[material].base_color;
    o.material = material;
    return o;
}

float4 shade(MeshVaryings i) {
    GpuMaterial3 m = gMaterials3[i.material];
    float4 c = i.color;
    if ((m.flags & 4u) != 0) c *= gTextures[NonUniformResourceIndex(m.texture)].Sample(gSamplers[min(m.filter, 1u)], i.uv);
    return c;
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
