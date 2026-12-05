// Korvid render3: the blended list's keys, sort and draws, per view (3D slice 5). After the
// cull has placed every visible row (its matrix, its lights, its rank), these order the blended
// instances far to near and write one draw each:
//
//   cs_blend_keys   per slot of the blended list, padded to a power of two: a visible row's
//                   distance along the view's forward axis as a key that sorts farther first
//                   (render/world3.h's rw3_blend_key); kR3Culled for the rest, which sort last
//   cs_blend_sort   one step (j, k) of a bitonic sort of the (key, slot) pairs: equal keys are
//                   ordered by slot, so the order is the same every frame, on every backend
//   cs_blend_draws  per slot: the row at its place in the sorted order, and its draw (none for
//                   a culled one)
//
// The list's slots are the blended instances' and then the frame's particle items (3D slice
// 5): a particle, keyed by its position, or a run drawn whole, by its bounds' center; each
// tested against the view's mask and frustum here, since the cull does not see them.
#define R3_WRITES 1
#include "render3_common.slangh"

struct BlendPush {
    uint count;     // slots in the blended list: the instances', then the particles' items
    uint size;      // the sorted span: count rounded up to a power of two
    uint j, k;      // the bitonic step
    uint instances; // the blended instances' slots, the first of them
    uint pad0, pad1, pad2;
};
[[vk::push_constant]] ConstantBuffer<BlendPush> gBlendPush;

#if defined(KV_R3_BLEND)

uint blend_key(float3 center, float bias) {
    GpuView3 v = gView[0];
    float d = dot(center - v.camera.xyz, v.forward.xyz) - bias;
    uint u = asuint(d);
    u = (u & 0x80000000u) != 0u ? ~u : (u | 0x80000000u);
    u = ~u;
    return u == kR3Culled ? kR3Culled - 1u : u;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void cs_blend_keys(uint3 id : SV_DispatchThreadID) {
    uint b = id.x;
    if (b >= gBlendPush.size) return;
    uint2 pair = uint2(kR3Culled, b);
    if (b < gBlendPush.count && b >= gBlendPush.instances) { // a particle's item
        GpuView3 v = gView[0];
        uint c = gParticleItems[b - gBlendPush.instances];
        float3 center;
        float radius;
        GpuParticleRun3 run;
        if ((c & kR3ItemGroup) != 0u) {
            run = gParticleRuns[c & kR3ItemIndex];
            center = run.center.xyz;
            radius = run.center.w;
        } else {
            Particle3 p = gParticles[c & kR3ItemIndex];
            run = gParticleRuns[p.run];
            center = p.position_size.xyz;
            radius = particle_radius(p, run);
        }
        bool seen = (run.view_mask & v.view_mask) != 0u;
        for (uint i = 0; i < 6 && seen; ++i) seen = dot(v.planes[i].xyz, center) + v.planes[i].w >= -radius;
        if (seen) pair.x = blend_key(center, 0.0);
    } else if (b < gBlendPush.count) {
        uint row = gBlended[b];
        if (gRanks[row] != kR3Culled) { // the cull placed it: visible in this view
            GpuInstance3 s = gInstances[row];
            InstanceMatrix m = gMatrices[row];
            float3 local = gMeshes[gGroups[s.group].mesh].sphere.xyz;
            float4 p = float4(local, 1.0);
            pair.x = blend_key(float3(dot(m.r0, p), dot(m.r1, p), dot(m.r2, p)), s.sort_bias);
        }
    }
    gBlendKeys[b] = pair;
}

bool before(uint2 a, uint2 b) { return a.x < b.x || (a.x == b.x && a.y < b.y); }

[shader("compute")]
[numthreads(256, 1, 1)]
void cs_blend_sort(uint3 id : SV_DispatchThreadID) {
    uint i = id.x;
    uint l = i ^ gBlendPush.j;
    if (i >= gBlendPush.size || l <= i) return;
    uint2 a = gBlendKeys[i], b = gBlendKeys[l];
    bool up = (i & gBlendPush.k) == 0u;
    if (up ? before(b, a) : before(a, b)) {
        gBlendKeys[i] = b;
        gBlendKeys[l] = a;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void cs_blend_draws(uint3 id : SV_DispatchThreadID) {
    uint i = id.x;
    if (i >= gBlendPush.count) return;
    uint2 pair = gBlendKeys[i];
    uint n = 0u, row = 0u;
    if (pair.x != kR3Culled && pair.y >= gBlendPush.instances) { // a particle's six vertices, or a run's six each
        row = gParticleItems[pair.y - gBlendPush.instances];
        n = (row & kR3ItemGroup) != 0u ? gParticleRuns[row & kR3ItemIndex].count * 6u : 6u;
    } else if (pair.x != kR3Culled) {
        row = gBlended[pair.y];
        n = gMeshes[gGroups[gInstances[row].group].mesh].index_count;
    }
    gBlendOrder[i] = row;
    // VkDrawIndirectCommand: vertex count, instance count, first vertex, first instance.
    gBlendDraws[i * 4 + 0] = n;
    gBlendDraws[i * 4 + 1] = n != 0u ? 1u : 0u;
    gBlendDraws[i * 4 + 2] = 0u;
    gBlendDraws[i * 4 + 3] = i;
}

#else

// Where the backend does not blend yet: entry points that do nothing, so every target builds.
[shader("compute")] [numthreads(1, 1, 1)] void cs_blend_keys(uint3 id : SV_DispatchThreadID) {}
[shader("compute")] [numthreads(1, 1, 1)] void cs_blend_sort(uint3 id : SV_DispatchThreadID) {}
[shader("compute")] [numthreads(1, 1, 1)] void cs_blend_draws(uint3 id : SV_DispatchThreadID) {}

#endif
