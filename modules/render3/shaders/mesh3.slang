// Korvid render3: a mesh instance. The draw is indexed and indirect, one per group; the
// instance index (base included: Slang's SV_InstanceID excludes it) selects a row through the
// order cs_scatter wrote, and its world matrix and its four point lights are the ones cs_cull
// chose. An unlit material is the vertex's color times the material's base color times its
// texture's texel, all linear (3D slice 1). A lit one is glTF's metal/roughness (3D slice 2):
// Lambert diffuse, GGX specular with the height-correlated Smith visibility and Schlick's
// Fresnel, under the view's ambient (its specular by an analytic fit of the split sum), its
// directional lights and the instance's point lights; then its emission; then the view's fog.
// A mask material takes its coverage from its alpha under MSAA.
// The world target holds it in RGBA16F until the composite tonemaps it.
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

static const float kPi = 3.14159265358979;

struct MeshIn {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal   : NORMAL;
    [[vk::location(2)]] float2 uv       : TEXCOORD0;
    [[vk::location(3)]] float4 color    : COLOR;
};

// A cooked model's vertex (Vertex3Q): the position as fractions of its mesh's box, the normal
// and tangent octahedral, two uv sets as halves, a linear color.
struct MeshInQ {
    [[vk::location(0)]] float4 position : POSITION; // xyz unorm16 fractions; w the handedness, an snorm16 read as unorm
    [[vk::location(1)]] float2 normal   : NORMAL;   // octahedral
    [[vk::location(2)]] float2 tangent  : TANGENT;  // octahedral; zero with none
    [[vk::location(3)]] float2 uv0      : TEXCOORD0;
    [[vk::location(4)]] float2 uv1      : TEXCOORD1;
    [[vk::location(5)]] float4 color    : COLOR;
};

struct MeshVaryings {
    float4 pos     : SV_Position;
    float3 world   : WORLD;
    float3 normal  : NORMAL;
    float4 tangent : TANGENT; // xyz; w the bitangent's sign, 0 with no tangent
    float2 uv0     : UV0;
    float2 uv1     : UV1;
    float4 color   : COLOR;
    nointerpolation uint material : MATERIAL;
    nointerpolation uint row      : ROW;
};

float3 oct_decode(float2 e) {
    float3 n = float3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * float2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

MeshVaryings place(float3 local, float3 normal, float4 tangent, float2 uv0, float2 uv1, float4 color, uint row) {
    InstanceMatrix m = gMatrices[row];
    float4 p = float4(local, 1.0);
    float3 world = float3(dot(m.r0, p), dot(m.r1, p), dot(m.r2, p));
    // The matrix's columns: rotation times scale. A normal goes by its inverse transpose
    // (each column over its length squared); a tangent by the matrix; a mirror flips the
    // bitangent.
    float3 c0 = float3(m.r0.x, m.r1.x, m.r2.x), c1 = float3(m.r0.y, m.r1.y, m.r2.y), c2 = float3(m.r0.z, m.r1.z, m.r2.z);
    float3 n = c0 * (normal.x / max(dot(c0, c0), 1e-20)) + c1 * (normal.y / max(dot(c1, c1), 1e-20)) + c2 * (normal.z / max(dot(c2, c2), 1e-20));
    float3 t = c0 * tangent.x + c1 * tangent.y + c2 * tangent.z;
    float mirror = dot(c0, cross(c1, c2)) < 0.0 ? -1.0 : 1.0;
    uint material = gInstances[row].material;
    MeshVaryings o;
    o.pos = clip_of(world);
    o.world = world;
    o.normal = n;
    o.tangent = float4(t, tangent.w * mirror);
    o.uv0 = uv0;
    o.uv1 = uv1;
    o.color = color * gMaterials3[material].base_color;
    o.material = material;
    o.row = row;
    return o;
}

// D3D12 has no base instance in a shader before SM 6.8 (SV_StartInstanceLocation), so there
// the order is bound as an instance-rate vertex buffer too, as the sprites' sorted rows are
// (sprite.slang): a per-instance fetch honours the draw's StartInstanceLocation.
#if defined(KV_TARGET_D3D12)
#define R3_ROW_IN uint order_row : ROW
#define R3_ROW order_row
#else
#define R3_ROW_IN uint iid : SV_InstanceID, uint base : SV_StartInstanceLocation
#define R3_ROW gOrder[base + iid]
#endif

// A billboard's quad (3D slice 5): moved by its pivot, its uv into its rect (v down the
// texture, the quad's top at the rect's top), its color times its tint.
void billboard(uint row, inout float3 p, inout float2 uv, inout float4 color) {
#if defined(KV_R3_BLEND)
    if ((gInstances[row].flags & kR3Billboard) == 0u) return;
    GpuBillboard3 b = gBillboards[row];
    p.xy -= b.pivot.xy - 0.5;
    uv = float2(b.uv.x + (p.x + b.pivot.x) * b.uv.z, b.uv.y + (0.5 - (p.y + b.pivot.y - 0.5)) * b.uv.w);
    color *= b.tint;
#endif
}

[shader("vertex")]
MeshVaryings vs_mesh(MeshIn i, R3_ROW_IN) {
    uint row = R3_ROW;
    float3 p = i.position;
    float2 uv = i.uv;
    float4 color = i.color;
    billboard(row, p, uv, color);
    return place(p, i.normal, float4(0.0, 0.0, 0.0, 0.0), uv, uv, color, row);
}

// A quantized vertex of `row`'s mesh; `vid` its index (without the mesh's vertex offset).
MeshVaryings mesh_q(MeshInQ i, uint row, uint vid) {
    GpuMesh3 mesh = gMeshes[gGroups[gInstances[row].group].mesh];
    float3 local = mesh.qmin.xyz + i.position.xyz * 65535.0 * mesh.qscale.xyz;
    bool has_tangent = any(i.tangent != float2(0.0, 0.0));
    float sign = i.position.w * 65535.0 >= 32768.0 ? -1.0 : 1.0; // the i16's sign bit
    float4 tangent = has_tangent ? float4(oct_decode(i.tangent), sign) : float4(0.0, 0.0, 0.0, 0.0);
    float3 normal = oct_decode(i.normal);
#if defined(KV_R3_SKIN)
    // Skinned (3D slice 4): the four joints' matrices blended by the weights, applied before
    // the instance's. SV_VertexID is the index within the draw, without its vertex offset (as
    // D3D has it, and Slang keeps it on Vulkan): the mesh's offset is added for the skin
    // stream, which lies beside every mesh's vertices. The normal and tangent go by the
    // blend's linear part: right for rotation and uniform scale, as joints are.
    GpuInstance3 inst = gInstances[row];
    if ((inst.flags & kR3Skinned) != 0) {
        uint2 sv = gSkin[uint(mesh.vertex_offset) + vid];
        float4 r0 = float4(0.0, 0.0, 0.0, 0.0), r1 = r0, r2 = r0;
        [unroll] for (uint k = 0; k < 4; ++k) {
            float w = float((sv.y >> (8 * k)) & 0xFFu) / 255.0;
            InstanceMatrix j = gPalette[inst.palette + ((sv.x >> (8 * k)) & 0xFFu)];
            r0 += j.r0 * w; r1 += j.r1 * w; r2 += j.r2 * w;
        }
        float4 p = float4(local, 1.0);
        local = float3(dot(r0, p), dot(r1, p), dot(r2, p));
        normal = normalize(float3(dot(r0.xyz, normal), dot(r1.xyz, normal), dot(r2.xyz, normal)));
        if (has_tangent) tangent.xyz = normalize(float3(dot(r0.xyz, tangent.xyz), dot(r1.xyz, tangent.xyz), dot(r2.xyz, tangent.xyz)));
    }
#endif
    return place(local, normal, tangent, i.uv0, i.uv1, i.color, row);
}

[shader("vertex")]
MeshVaryings vs_mesh_q(MeshInQ i, R3_ROW_IN, uint vid : SV_VertexID) {
    return mesh_q(i, R3_ROW, vid);
}

#if defined(KV_R3_BLEND)
// The blended pipeline's vertex (3D slice 5): one draw a blended instance, in the sorted order,
// with no vertex input. The draw's first instance is its place in the order; its vertex is the
// mesh's index at SV_VertexID, read here, and the vertex at that index, decoded here as the
// vertex input would (Vertex3: twelve floats; Vertex3Q: seven words, render/types3.h).
float unorm16(uint w, uint hi) { return (float)((w >> (hi * 16u)) & 0xFFFFu) / 65535.0; }
float snorm16(uint w, uint hi) { int v = (int)(w << ((1u - hi) * 16u)) >> 16; return max((float)v / 32767.0, -1.0); }
// A half float's value by its bits (f16tof32 would ask the device for 16-bit types).
float half_bits(uint h) {
    uint sign = (h & 0x8000u) << 16, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
    if (e == 0u) { float v = (float)m * (1.0 / 16777216.0); return sign != 0u ? -v : v; }
    if (e == 31u) return asfloat(sign | 0x7F800000u | (m << 13));
    return asfloat(sign | ((e + 112u) << 23) | (m << 13));
}

// A ribbon's corner (3D slice 5): of the quad from point `i` to the next of its strip (none past
// its strip's last: then every corner is at `i`, no area), its width there across the view or
// along the point's own way (its velocity), u its rotation, v across.
MeshVaryings ribbon_vertex(GpuParticleRun3 run, uint i, uint corner) {
    GpuView3 v = gView[0];
    Particle3 a = gParticles[i];
    bool open = (a.frame & 1u) == 0u && i + 1u < run.first + run.count;
    static const uint2 kAt[6] = {uint2(0, 0), uint2(1, 0), uint2(1, 1), uint2(0, 0), uint2(1, 1), uint2(0, 1)}; // (which point, which edge)
    uint2 at = kAt[corner];
    uint k = open && at.x == 1u ? i + 1u : i;
    Particle3 p = gParticles[k];
    uint prev = (p.frame & 2u) != 0u ? k : k - 1u;
    uint next = (p.frame & 1u) != 0u ? k : k + 1u;
    float3 along = gParticles[next].position_size.xyz - gParticles[prev].position_size.xyz;
    float3 side = p.velocity_rot.xyz;
    if (dot(side, side) < 1e-12) {
        float3 to_eye = v.camera.w > 0.5 ? -v.forward.xyz : v.camera.xyz - p.position_size.xyz;
        side = cross(along, to_eye);
        float sl = length(side);
        side = sl > 1e-6 ? side / sl : v.right.xyz;
    }
    float edge = (float)at.y - 0.5;
    float3 world = open ? p.position_size.xyz + side * ((edge + run.pivot.x) * p.position_size.w) : a.position_size.xyz;
    float2 uv = float2((float)at.y, p.velocity_rot.w); // as Effekseer: u across, left to right; v along
    MeshVaryings o;
    o.pos = clip_of(world);
    o.world = world;
    o.normal = -v.forward.xyz;
    o.tangent = float4(0.0, 0.0, 0.0, 0.0);
    o.uv0 = uv;
    o.uv1 = uv;
    o.color = p.color * gMaterials3[run.material].base_color;
    o.material = run.material;
    o.row = kR3ItemParticle | a.run;
    return o;
}

// A particle's corner (3D slice 5): its quad in the view's plane, turned by its rotation, or
// stretched along its velocity as the screen sees it; its flipbook cell's uv; its color; a
// normal toward the camera; as its row its run, marked kR3ItemParticle (it has no instance row,
// so no point lights; fs_blend reads its run's soft distance).
MeshVaryings particle_vertex(uint code, uint vid) {
    GpuView3 v = gView[0];
    uint index;
    GpuParticleRun3 run;
    if ((code & kR3ItemGroup) != 0u) {
        run = gParticleRuns[code & kR3ItemIndex];
        index = run.first + vid / 6u;
    } else {
        index = code & kR3ItemIndex;
    }
    Particle3 p = gParticles[index];
    run = gParticleRuns[p.run];
    if ((run.flags & 8u) != 0u) return ribbon_vertex(run, index, vid % 6u);
    static const float2 kCorner[6] = {float2(-0.5, -0.5), float2(0.5, -0.5), float2(0.5, 0.5), float2(-0.5, -0.5), float2(0.5, 0.5), float2(-0.5, 0.5)};
    float2 c = kCorner[vid % 6u];
    float size = p.position_size.w;
    float3 ax = v.right.xyz, ay = v.up.xyz;
    float ly = size * p.aspect;
    if ((run.flags & 1u) != 0u) { // along the velocity seen on the screen
        float3 vel = p.velocity_rot.xyz;
        float3 seen = vel - v.forward.xyz * dot(vel, v.forward.xyz);
        float sl = length(seen);
        if (sl > 1e-5) {
            ay = seen / sl;
            ax = cross(ay, -v.forward.xyz);
            ly = size * p.aspect + length(vel) * run.stretch;
        }
    } else if ((run.flags & 4u) != 0u) { // along the run's axis, turned about it toward the camera
        float3 to_eye = v.camera.w > 0.5 ? -v.forward.xyz : v.camera.xyz - p.position_size.xyz;
        float3 axis = dot(p.velocity_rot.xyz, p.velocity_rot.xyz) > 1e-12 ? normalize(p.velocity_rot.xyz) : run.axis.xyz; // its own, else the run's
        float3 side = cross(axis, to_eye);
        float sl = length(side);
        if (sl > 1e-6) {
            ay = axis;
            ax = side / sl;
        }
    } else if ((run.flags & 16u) != 0u) { // fixed in the world: up its velocity, across by its rotation about it
        float3 up = normalize(p.velocity_rot.xyz);
        float sign = up.z >= 0.0 ? 1.0 : -1.0; // types3.h's particle3_fixed_basis
        float fa = -1.0 / (sign + up.z), fb = up.x * up.y * fa;
        float3 b1 = float3(1.0 + sign * up.x * up.x * fa, sign * fb, -sign * up.x);
        float3 b2 = float3(fb, sign + up.y * up.y * fa, -up.y);
        ay = up;
        ax = b1 * cos(p.velocity_rot.w) + b2 * sin(p.velocity_rot.w);
    } else {
        float cs = cos(p.velocity_rot.w), sn = sin(p.velocity_rot.w);
        float3 rx = ax * cs + ay * sn, ry = ay * cs - ax * sn;
        ax = rx; ay = ry;
    }
    float3 world = p.position_size.xyz + ax * ((c.x + run.pivot.x) * size) + ay * ((c.y + run.pivot.y) * ly);
    uint cell = p.frame % max(run.cols * run.rows, 1u);
    float2 uv = float2(((float)(cell % run.cols) + c.x + 0.5) / (float)run.cols, ((float)(cell / run.cols) + 0.5 - c.y) / (float)run.rows);
    MeshVaryings o;
    o.pos = clip_of(world);
    o.world = world;
    o.normal = -v.forward.xyz;
    o.tangent = float4(0.0, 0.0, 0.0, 0.0);
    o.uv0 = uv;
    o.uv1 = uv;
    o.color = p.color * gMaterials3[run.material].base_color;
    o.material = run.material;
    o.row = kR3ItemParticle | p.run;
    return o;
}

[shader("vertex")]
MeshVaryings vs_blend(uint vid : SV_VertexID, uint iid : SV_InstanceID, uint base : SV_StartInstanceLocation) {
    uint row = gBlendOrder[base + iid];
    if ((row & kR3ItemParticle) != 0u) return particle_vertex(row, vid);
    GpuMesh3 mesh = gMeshes[gGroups[gInstances[row].group].mesh];
    uint index = gIndices3[mesh.first_index + vid];
    uint at = (uint)mesh.vertex_offset + index;
    if (mesh.format == 0u) {
        uint o = at * 12u;
        float3 p = asfloat(uint3(gVertices3[o], gVertices3[o + 1u], gVertices3[o + 2u]));
        float3 n = asfloat(uint3(gVertices3[o + 3u], gVertices3[o + 4u], gVertices3[o + 5u]));
        float2 uv = asfloat(uint2(gVertices3[o + 6u], gVertices3[o + 7u]));
        float4 c = asfloat(uint4(gVertices3[o + 8u], gVertices3[o + 9u], gVertices3[o + 10u], gVertices3[o + 11u]));
        billboard(row, p, uv, c);
        return place(p, n, float4(0.0, 0.0, 0.0, 0.0), uv, uv, c, row);
    }
    uint o = at * 7u;
    uint w0 = gVertices3Q[o], w1 = gVertices3Q[o + 1u], w2 = gVertices3Q[o + 2u], w3 = gVertices3Q[o + 3u];
    uint w4 = gVertices3Q[o + 4u], w5 = gVertices3Q[o + 5u], w6 = gVertices3Q[o + 6u];
    MeshInQ q;
    q.position = float4(unorm16(w0, 0u), unorm16(w0, 1u), unorm16(w1, 0u), unorm16(w1, 1u));
    q.normal   = float2(snorm16(w2, 0u), snorm16(w2, 1u));
    q.tangent  = float2(snorm16(w3, 0u), snorm16(w3, 1u));
    q.uv0      = float2(half_bits(w4 & 0xFFFFu), half_bits(w4 >> 16u));
    q.uv1      = float2(half_bits(w5 & 0xFFFFu), half_bits(w5 >> 16u));
    q.color    = float4((float)(w6 & 0xFFu), (float)((w6 >> 8u) & 0xFFu), (float)((w6 >> 16u) & 0xFFu), (float)(w6 >> 24u)) / 255.0;
    return mesh_q(q, row, index);
}
#endif

// A map's uv: its set, its transform.
float2 map_uv(GpuMap3 map, MeshVaryings i) {
    float3 uv = float3(map.uv_set == 1u ? i.uv1 : i.uv0, 1.0);
    return float2(dot(map.row0.xyz, uv), dot(map.row1.xyz, uv));
}

// A map's texel. White without a texture.
float4 map_texel(GpuMap3 map, MeshVaryings i) {
    if (map.slot == 0u) return float4(1.0, 1.0, 1.0, 1.0);
    return gTextures[NonUniformResourceIndex(map.slot)].Sample(gSamplers3[NonUniformResourceIndex(map.sampler)], map_uv(map, i));
}

// The shading normal: the vertex's (turned to the viewer on a two-sided back face), bent by the
// normal map through the vertex's tangent, or through a frame from the screen derivatives of
// the position and the map's uv where the mesh has none.
float3 surface_normal(GpuMaterial3 m, MeshVaryings i, bool front) {
    float3 n = normalize(i.normal);
    float side = front ? 1.0 : -1.0;
    if (m.maps[2].slot == 0u) return n * side;
    float3 tn = map_texel(m.maps[2], i).xyz * 2.0 - 1.0;
    tn.xy *= m.normal_scale;
    float3 t, b;
    if (i.tangent.w != 0.0) {
        t = normalize(i.tangent.xyz - n * dot(n, i.tangent.xyz));
        b = cross(n, t) * i.tangent.w;
    } else {
        float2 uv = map_uv(m.maps[2], i);
        float2 dx = ddx(uv), dy = ddy(uv);
        float det = dx.x * dy.y - dy.x * dx.y;
        float3 tt = (dy.y * ddx(i.world) - dx.y * ddy(i.world)) / (abs(det) > 1e-12 ? det : 1e-12);
        t = normalize(tt - n * dot(n, tt));
        b = cross(n, t);
    }
    return normalize(t * tn.x + b * tn.y + n * tn.z) * side;
}

float3 fresnel(float3 f0, float vh) {
    float k = 1.0 - vh, k2 = k * k;
    return f0 + (1.0 - f0) * (k2 * k2 * k);
}

// glTF's BRDF for one light from `l`, times the cosine.
float3 brdf(float3 n, float3 v, float3 l, float3 c_diff, float3 f0, float a) {
    float nl = saturate(dot(n, l));
    if (nl <= 0.0) return float3(0.0, 0.0, 0.0);
    float3 h = normalize(v + l);
    float nv = max(dot(n, v), 1e-4), nh = saturate(dot(n, h)), vh = saturate(dot(v, h));
    float a2 = a * a;
    float dd = nh * nh * (a2 - 1.0) + 1.0;
    float d = a2 / (kPi * dd * dd);
    float vis = 0.5 / max(nl * sqrt(nv * nv * (1.0 - a2) + a2) + nv * sqrt(nl * nl * (1.0 - a2) + a2), 1e-6);
    float3 f = fresnel(f0, vh);
    return ((1.0 - f) * c_diff / kPi + f * d * vis) * nl;
}

// The ambient's specular: Karis's analytic fit of the split sum's scale and bias.
float3 env_specular(float3 f0, float roughness, float nv) {
    float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022), c1 = float4(1.0, 0.0425, 1.04, -0.04);
    float4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
    float2 ab = float2(-1.04, 1.04) * a004 + r.zw;
    return f0 * ab.x + ab.y;
}

float3 fogged(float3 c, float3 world) {
    GpuView3 v = gView[0];
    uint mode = (uint)v.fog.w;
    if (mode == 0u) return c;
    float3 to = world - v.camera.xyz;
    float d = v.camera.w > 0.5 ? abs(dot(to, v.forward.xyz)) : length(to);
    float f = mode == 1u ? saturate((d - v.fog.x) / (v.fog.y - v.fog.x))
            : mode == 2u ? 1.0 - exp(-d * v.fog.z)
                         : 1.0 - exp(-(d * v.fog.z) * (d * v.fog.z));
    return lerp(c, v.fog_color.rgb, f);
}

// The debug views' colors for counts and levels (renderer-cpu's k_debug_heat).
float3 debug_heat(uint k) {
    static const float3 kHeat[7] = {float3(0.01, 0.01, 0.04), float3(0.0, 0.08, 0.8), float3(0.0, 0.5, 0.06),
                                    float3(0.8, 0.65, 0.0), float3(0.8, 0.04, 0.0), float3(0.6, 0.0, 0.65), float3(0.8, 0.8, 0.8)};
    return kHeat[min(k, 6u)];
}

// A value in [0, 1] as the light that shows it as itself once encoded to sRGB.
float3 debug_show(float3 x) { return pow(saturate(x), 2.2); }

// The base map's level of detail at the pixel, as the sampler finds it.
float mip_level(GpuMaterial3 m, MeshVaryings i) {
    uint w, h;
    gTextures[NonUniformResourceIndex(m.maps[0].slot)].GetDimensions(w, h);
    float2 uv = map_uv(m.maps[0], i), size = float2((float)w, (float)h);
    float2 dx = ddx(uv) * size, dy = ddy(uv) * size;
    return 0.5 * log2(max(max(dot(dx, dx), dot(dy, dy)), 1e-20));
}

float4 shade(MeshVaryings i, bool front) {
    GpuMaterial3 m = gMaterials3[i.material];
    float4 base = i.color * map_texel(m.maps[0], i);
    GpuView3 v = gView[0];
    uint debug = v.sky_slots[1].z;
    if (debug == 8u) // the mip level, lit or not
        return float4(m.maps[0].slot == 0u ? float3(0.2, 0.2, 0.2) : debug_heat((uint)clamp(round(mip_level(m, i)) + 1.0, 0.0, 6.0)), base.a);
    if ((m.flags & 2u) != 0u) {
        if (debug == 0u || debug == 1u || debug == 6u) return float4(fogged(base.rgb, i.world), base.a);
        return float4(0.2, 0.2, 0.2, base.a);
    }
    if (debug == 1u) return float4(base.rgb, base.a);
    float3 n = surface_normal(m, i, front);
    float3 view_dir = v.camera.w > 0.5 ? -v.forward.xyz : normalize(v.camera.xyz - i.world);
    float4 mr = map_texel(m.maps[1], i);
    float roughness = clamp(m.roughness * mr.g, 0.03, 1.0);
    float metallic = saturate(m.metallic * mr.b);
    // A particle (3D slice 5) has no instance row (its row is its run, with the top bit): its
    // run's four for this view.
    uint4 chosen = uint4(kR3Culled, kR3Culled, kR3Culled, kR3Culled);
    if (i.row < 0x80000000u) chosen = gInstanceLights[i.row];
#if defined(KV_R3_BLEND)
    else if ((i.row & 0xC0000000u) == kR3ItemParticle) chosen = gParticleRuns[i.row & kR3ItemIndex].lights[min(v.sky_slots[1].w, 3u)];
#endif
    if (debug != 0u) {
        uint4 ch = chosen;
        uint count = 0;
        for (uint k = 0; k < kR3LightsEach; ++k) if (ch[k] != kR3Culled) ++count; else break;
        float3 c = debug == 2u ? debug_show(n * 0.5 + 0.5)
                 : debug == 3u ? debug_show(float3(roughness, roughness, roughness))
                 : debug == 4u ? debug_show(float3(metallic, metallic, metallic))
                 : debug == 5u ? debug_show((1.0 + m.occlusion_strength * (map_texel(m.maps[3], i).r - 1.0)).xxx)
                 : debug == 6u ? m.emissive.rgb * map_texel(m.maps[4], i).rgb
                               : debug_heat(v.lights == 0u ? 0u : count);
        return float4(c, base.a);
    }
    float a = roughness * roughness;
    float3 c_diff = lerp(base.rgb, float3(0.0, 0.0, 0.0), metallic);
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), base.rgb, metallic);

    float3 light = float3(0.0, 0.0, 0.0);
    for (uint k = 0; k < v.suns; ++k) light += brdf(n, view_dir, v.sun_dir[k].xyz, c_diff, f0, a) * v.sun_color[k].rgb;
    for (uint k = 0; k < kR3LightsEach; ++k) {
        uint idx = chosen[k];
        if (idx == kR3Culled) break;
        GpuLight3 l = gLights[idx];
        float3 to = l.position.xyz - i.world;
        float d2 = max(dot(to, to), 1e-8);
        float fall = 1.0 / max(d2, 1e-4);
        if (l.position.w > 0.0) {
            float q = d2 / (l.position.w * l.position.w);
            float win = saturate(1.0 - q * q);
            fall *= win * win;
        }
        light += brdf(n, view_dir, to * rsqrt(d2), c_diff, f0, a) * l.color.rgb * fall;
    }
    float3 ambient = v.ambient_up.w > 0.5 ? lerp(v.ambient_ground.rgb, v.ambient.rgb, dot(n, v.ambient_up.xyz) * 0.5 + 0.5) : v.ambient.rgb;
    float occlusion = 1.0 + m.occlusion_strength * (map_texel(m.maps[3], i).r - 1.0);
    light += ambient * (c_diff + env_specular(f0, roughness, max(dot(n, view_dir), 1e-4))) * occlusion;
    light += m.emissive.rgb * map_texel(m.maps[4], i).rgb;
    return float4(fogged(light, i.world), base.a);
}

[shader("fragment")]
float4 fs_opaque(MeshVaryings i, bool front : SV_IsFrontFace) : SV_Target {
    return float4(shade(i, front).rgb, 1.0);
}

#if defined(KV_R3_BLEND)
// The view's opaque depth (3D slice 5), single-sampled (under MSAA its resolve: the nearest
// sample where the device has it), when the world pass is split around a read of it: then soft
// particles fade against it. Unsplit, a texel no fragment reads.
[[vk::binding(28, 0)]] Texture2D<float> gDepth3;

// How much of a soft particle's fragment shows: none where it meets the opaque behind it, all
// from its run's soft distance in front of that, along the view's forward axis. 1 for the rest,
// and where nothing opaque is behind it.
float soft_fade(MeshVaryings i) {
    if (i.row == kR3Culled || (i.row & kR3ItemParticle) == 0u) return 1.0;
    float soft = gParticleRuns[i.row & kR3ItemIndex].pivot.z;
    if (soft <= 0.0) return 1.0;
    float depth = gDepth3.Load(int3(int2(i.pos.xy), 0));
    if (depth <= 0.0) return 1.0; // reverse-Z: the far plane, nothing drawn there
    GpuView3 v = gView[0];
    float4 c = clip_of(i.world);
    float4 behind = v.inv_view_proj[0] * (c.x / c.w) + v.inv_view_proj[1] * (c.y / c.w) + v.inv_view_proj[2] * depth + v.inv_view_proj[3];
    float gap = dot(behind.xyz / behind.w - i.world, v.forward.xyz);
    return saturate(gap / soft);
}

// A blended surface (3D slice 5): shaded as an opaque one, its alpha the base color's, written
// premultiplied (the pipeline blends one over one minus alpha). A single-sided material's back
// faces are dropped here, since the one pipeline culls none. A soft particle fades by soft_fade.
[shader("fragment")]
float4 fs_blend(MeshVaryings i, bool front : SV_IsFrontFace) : SV_Target {
    uint flags = gMaterials3[i.material].flags;
    if (!front && (flags & 1u) == 0u) discard;
    float4 c = shade(i, front);
    float a = saturate(c.a) * soft_fade(i);
    // Additive: its light added to what is behind, none of that taken away.
    return float4(c.rgb * a, (flags & 4u) != 0u ? 0.0 : a);
}

// ---- decals (3D slice 5) ---------------------------------------------------------------------
// render/world3.h's GpuDecal3: a box that projects its texture down its -y onto the opaque.
struct GpuDecal3 {
    float4 to_local[3];   // world to the unit box, three rows of a 3x4 matrix
    float4 to_world[3];
    float4 uv;            // the texture's rect: x, y, width, height
    float4 color;         // linear; alpha its strength
    uint   material, flags, view_mask; // flags: 1 multiply, 2 lit, 4 round, 8 height fade
    float  pad;
    float4 fade;          // cos(fade start), cos(fade end)
};
[[vk::binding(29, 0)]] StructuredBuffer<GpuDecal3> gDecals;

struct DecalVaryings {
    float4 pos   : SV_Position;
    float3 world : WORLD;
    nointerpolation uint index : DECAL;
};

// The unit box's corners, and its twelve triangles wound counter-clockwise seen from outside.
// The decal pipelines cull front faces: each box is drawn by its back faces with no depth test,
// so a camera inside a box still draws it.
static const uint kBoxIndices[36] = {0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5, 0, 1, 5, 0, 5, 4,
                                     2, 6, 7, 2, 7, 3, 0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6};

float3 row3(float4 r[3], float3 p) { return float3(dot(r[0].xyz, p) + r[0].w, dot(r[1].xyz, p) + r[1].w, dot(r[2].xyz, p) + r[2].w); }

[shader("vertex")]
DecalVaryings vs_decal(uint vid : SV_VertexID, uint iid : SV_InstanceID, uint base : SV_StartInstanceLocation) {
    uint index = base + iid;
    GpuDecal3 d = gDecals[index];
    uint c = kBoxIndices[vid];
    float3 local = float3((c & 1u) != 0u ? 0.5 : -0.5, (c & 2u) != 0u ? 0.5 : -0.5, (c & 4u) != 0u ? 0.5 : -0.5);
    DecalVaryings o;
    o.world = row3(d.to_world, local);
    o.pos = (d.view_mask & gView[0].view_mask) != 0u ? clip_of(o.world) : float4(0.0, 0.0, 0.0, 0.0); // not this view's: nothing
    o.index = index;
    return o;
}

// How much of a surface at `world` the view's fog has taken (fogged()'s amount).
float fog_amount(float3 world) {
    GpuView3 v = gView[0];
    uint mode = (uint)v.fog.w;
    if (mode == 0u) return 0.0;
    float3 to = world - v.camera.xyz;
    float d = v.camera.w > 0.5 ? abs(dot(to, v.forward.xyz)) : length(to);
    return mode == 1u ? saturate((d - v.fog.x) / (v.fog.y - v.fog.x))
         : mode == 2u ? 1.0 - exp(-d * v.fog.z)
                      : 1.0 - exp(-(d * v.fog.z) * (d * v.fog.z));
}

// The surface at a pixel of the view's depth, from its clip xy.
float3 surface_at(GpuView3 v, float2 ndc, float depth) {
    float4 h = v.inv_view_proj[0] * ndc.x + v.inv_view_proj[1] * ndc.y + v.inv_view_proj[2] * depth + v.inv_view_proj[3];
    return h.xyz / h.w;
}

// A decal's pixel: the opaque surface there made from the view's depth (sample 0's, or the
// samples' nearest, the resolve), dropped outside the box; its normal from the surface's change
// toward its nearer neighbour each way (so a silhouette's pixel takes its own surface's), for
// the angle fade and the light; its texel at level 0 of its map (or the soft
// disc), times the material's color and the decal's. Multiply: the surface times it, fading to
// white in fog. Alpha: premultiplied, lit by the ambient and the suns when it asks, fogged. Both
// leave the target's alpha (the world's coverage) as it is.
[shader("fragment")]
float4 fs_decal(DecalVaryings i) : SV_Target {
    GpuView3 v = gView[0];
    GpuDecal3 d = gDecals[i.index];
    int2 px = int2(i.pos.xy);
    float depth = gDepth3.Load(int3(px, 0));
    float4 c = clip_of(i.world);
    float2 ndc = c.xy / c.w;
    float2 step = float2(ddx_fine(ndc.x), ddy_fine(ndc.y)); // a pixel in clip xy; before any discard
    if (depth <= 0.0) discard;                 // reverse-Z: nothing drawn there
    float3 p = surface_at(v, ndc, depth);
    float3 local = row3(d.to_local, p);
    if (any(abs(local) > 0.5)) discard;
    uint tw, th;
    gDepth3.GetDimensions(tw, th);
    int2 hi = int2((int)tw - 1, (int)th - 1);
    float3 l = surface_at(v, ndc - float2(step.x, 0.0), gDepth3.Load(int3(clamp(px - int2(1, 0), int2(0, 0), hi), 0)));
    float3 r = surface_at(v, ndc + float2(step.x, 0.0), gDepth3.Load(int3(clamp(px + int2(1, 0), int2(0, 0), hi), 0)));
    float3 u = surface_at(v, ndc - float2(0.0, step.y), gDepth3.Load(int3(clamp(px - int2(0, 1), int2(0, 0), hi), 0)));
    float3 b = surface_at(v, ndc + float2(0.0, step.y), gDepth3.Load(int3(clamp(px + int2(0, 1), int2(0, 0), hi), 0)));
    float3 dx = dot(r - p, r - p) < dot(p - l, p - l) ? r - p : p - l;
    float3 dy = dot(b - p, b - p) < dot(p - u, p - u) ? b - p : p - u;
    float3 n = cross(dy, dx);
    float nl = length(n);
    n = nl > 1e-20 ? n / nl : -v.forward.xyz;
    float3 to_eye = v.camera.w > 0.5 ? -v.forward.xyz : v.camera.xyz - p;
    if (dot(n, to_eye) < 0.0) n = -n;
    float3 up = normalize(float3(d.to_world[0].y, d.to_world[1].y, d.to_world[2].y));
    float fade = saturate((dot(n, up) - d.fade.y) / (d.fade.x - d.fade.y));
    GpuMaterial3 m = gMaterials3[d.material];
    float4 texel;
    if ((d.flags & 4u) != 0u) {
        float t = saturate(1.0 - length(local.xz) * 2.0);
        texel = float4(1.0, 1.0, 1.0, t * t * (3.0 - 2.0 * t));
    } else if (m.maps[0].slot == 0u) {
        texel = float4(1.0, 1.0, 1.0, 1.0);
    } else {
        float2 uv = d.uv.xy + float2(local.x + 0.5, local.z + 0.5) * d.uv.zw;
        texel = gTextures[NonUniformResourceIndex(m.maps[0].slot)].SampleLevel(gSamplers3[NonUniformResourceIndex(m.maps[0].sampler)], uv, 0.0);
    }
    float4 col = texel * m.base_color * d.color;
    float a = saturate(col.a * fade);
    if ((d.flags & 8u) != 0u) a *= saturate(local.y + 0.5);
    if ((d.flags & 1u) != 0u) {
        float3 mul = lerp(float3(1.0, 1.0, 1.0), col.rgb, a);
        return float4(lerp(mul, float3(1.0, 1.0, 1.0), fog_amount(p)), 1.0);
    }
    float3 light = col.rgb;
    if ((d.flags & 2u) != 0u) {
        float3 amb = v.ambient_up.w > 0.5 ? lerp(v.ambient_ground.rgb, v.ambient.rgb, dot(n, v.ambient_up.xyz) * 0.5 + 0.5) : v.ambient.rgb;
        light = amb * col.rgb;
        for (uint k = 0; k < v.suns; ++k) light += col.rgb * (saturate(dot(n, v.sun_dir[k].xyz)) / kPi) * v.sun_color[k].rgb;
    }
    light = lerp(light, v.fog_color.rgb, fog_amount(p));
    return float4(light * a, a);
}
#endif

struct MaskOut {
    float4 color    : SV_Target;
    uint   coverage : SV_Coverage;
};

// A mask material: under one sample, what falls below the cutoff is discarded; under more,
// alpha to coverage, done here so the target's alpha stays 1: the alpha sharpened about the
// cutoff over a pixel's change of it, as that many of the samples.
[shader("fragment")]
MaskOut fs_mask(MeshVaryings i, bool front : SV_IsFrontFace) {
    GpuMaterial3 m = gMaterials3[i.material];
    float alpha = (i.color * map_texel(m.maps[0], i)).a;
    uint n = (uint)gView[0].forward.w;
    MaskOut o;
    o.coverage = 0xFFFFFFFFu;
    if (n <= 1u) {
        if (alpha < m.alpha_cutoff) discard;
    } else {
        float a = (alpha - m.alpha_cutoff) / max(fwidth(alpha), 1e-4) + 0.5;
        uint k = (uint)round(saturate(a) * (float)n);
        if (k == 0u) discard;
        o.coverage = (1u << k) - 1u;
    }
    o.color = float4(shade(i, front).rgb, 1.0);
    return o;
}
