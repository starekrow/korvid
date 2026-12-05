// Korvid render3: the instances' cull, scan and scatter, per view (3D slice 1). The CPU kept a
// count of live instances per draw group; these find the visible ones and write one indexed
// indirect draw per group in the draw order, with the visible rows' indices packed by group.
//
//   cs_cull     per row: interpolate its placement by the view's alpha, test its mesh's
//               sphere against the frustum, write its world matrix, choose the four point
//               lights that light it most (3D slice 2), take a rank in its group
//   cs_scan     one thread: the groups' visible counts into starts, and the draw commands
//   cs_scatter  per row: its index at its group's start plus its rank
#define R3_WRITES 1
#include "render3_common.slangh"

float4 nlerp(float4 a, float4 b, float t) {
    if (dot(a, b) < 0.0) b = -b;
    return normalize(lerp(a, b, t));
}

float3x3 rotation_of(float4 q) {
    float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    // Rows of the rotation matrix.
    return float3x3(1.0 - 2.0 * (yy + zz), 2.0 * (xy - wz),       2.0 * (xz + wy),
                    2.0 * (xy + wz),       1.0 - 2.0 * (xx + zz), 2.0 * (yz - wx),
                    2.0 * (xz - wy),       2.0 * (yz + wx),       1.0 - 2.0 * (xx + yy));
}

// The four point lights that light a sphere most: each whose range reaches it, scored by its
// brightness over the square of its distance to the sphere's surface (at least 10 cm), best
// first. kR3Culled where there are fewer.
uint4 choose_lights(GpuView3 v, float3 center, float radius) {
    uint4  best  = uint4(kR3Culled, kR3Culled, kR3Culled, kR3Culled);
    float4 score = float4(0.0, 0.0, 0.0, 0.0);
    for (uint i = 0; i < v.lights; ++i) {
        GpuLight3 l = gLights[i];
        float d = max(length(l.position.xyz - center) - radius, 0.0);
        if (l.position.w > 0.0 && d >= l.position.w) continue;
        float sc = dot(l.color.rgb, float3(0.2126, 0.7152, 0.0722)) / max(d * d, 0.01);
        if (sc <= score.w) continue;
        // Into its place, the rest down one.
        if (sc > score.x)      { best = uint4(i, best.xyz); score = float4(sc, score.xyz); }
        else if (sc > score.y) { best = uint4(best.x, i, best.yz); score = float4(score.x, sc, score.yz); }
        else if (sc > score.z) { best = uint4(best.xy, i, best.z); score = float4(score.xy, sc, score.z); }
        else                   { best.w = i; score.w = sc; }
    }
    return best;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void cs_cull(uint3 id : SV_DispatchThreadID) {
    GpuView3 v = gView[0];
    uint row = id.x;
    if (row >= v.rows) return;
    GpuInstance3 s = gInstances[row];
    gRanks[row] = kR3Culled;
    if ((s.flags & kR3Alive) == 0 || (s.view_mask & v.view_mask) == 0) return;
    GpuMesh3 mesh = gMeshes[gGroups[s.group].mesh == kR3Culled ? 0 : gGroups[s.group].mesh];
    if (gGroups[s.group].mesh == kR3Culled || mesh.index_count == 0) return;

    float  t     = s.stamp == v.tick ? v.alpha : 1.0;
    float3 pos   = lerp(s.prev_pos.xyz, s.cur_pos.xyz, t);
    float4 rot   = nlerp(s.prev_rot, s.cur_rot, t);
    float3 scale = lerp(s.prev_scale.xyz, s.cur_scale.xyz, t);
    float3x3 r   = rotation_of(rot);
    // The rows of rotation * scale, then the translation.
    float3 c0 = float3(r[0][0], r[1][0], r[2][0]) * scale.x;
    float3 c1 = float3(r[0][1], r[1][1], r[2][1]) * scale.y;
    float3 c2 = float3(r[0][2], r[1][2], r[2][2]) * scale.z;
    // A billboard (3D slice 5) turned to the view, or about its up axis toward the camera, its
    // scale along its own axes kept (render/world3.h's rw3_billboard_turn).
    if ((s.flags & (kR3FaceCamera | kR3FaceAxis)) != 0u) {
        float3 rt, u, b;
        if ((s.flags & kR3FaceCamera) != 0u) {
            rt = v.right.xyz; u = v.up.xyz; b = -v.forward.xyz;
        } else {
            u = float3(r[0][1], r[1][1], r[2][1]);
            float3 to = v.camera.w > 0.5 ? -v.forward.xyz : v.camera.xyz - pos;
            float3 c = cross(u, to);
            float cl = length(c);
            rt = cl > 1e-6 ? c / cl : v.right.xyz;
            b = cross(rt, u);
        }
        c0 = rt * abs(scale.x); c1 = u * abs(scale.y); c2 = b * abs(scale.z);
    }
    InstanceMatrix m;
    m.r0 = float4(c0.x, c1.x, c2.x, pos.x);
    m.r1 = float4(c0.y, c1.y, c2.y, pos.y);
    m.r2 = float4(c0.z, c1.z, c2.z, pos.z);

    float3 local  = mesh.sphere.xyz;
    float3 center = float3(dot(m.r0.xyz, local), dot(m.r1.xyz, local), dot(m.r2.xyz, local)) + pos;
    float  big    = max(abs(scale.x), max(abs(scale.y), abs(scale.z)));
    float  radius = mesh.sphere.w * big;
    for (uint i = 0; i < 6; ++i)
        if (dot(v.planes[i].xyz, center) + v.planes[i].w < -radius) return;

    gMatrices[row] = m;
    gInstanceLights[row] = choose_lights(v, center, radius);
    uint rank;
    InterlockedAdd(gCounts[s.group], 1u, rank);
    gRanks[row] = rank;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void cs_scan(uint3 id : SV_DispatchThreadID) {
    GpuView3 v = gView[0];
    for (uint g = 0; g < v.groups; ++g) gStarts[g] = kR3Culled;
    uint start = 0;
    for (uint k = 0; k < v.draws; ++k) {
        uint g = gDrawOrder[k];
        GpuMesh3 mesh = gMeshes[gGroups[g].mesh];
        uint n = gCounts[g];
        gStarts[g] = start;
        // VkDrawIndexedIndirectCommand: index count, instance count, first index, vertex
        // offset, first instance.
        gIndirect[k * 5 + 0] = mesh.index_count;
        gIndirect[k * 5 + 1] = n;
        gIndirect[k * 5 + 2] = mesh.first_index;
        gIndirect[k * 5 + 3] = asuint(mesh.vertex_offset);
        gIndirect[k * 5 + 4] = start;
        start += n;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void cs_scatter(uint3 id : SV_DispatchThreadID) {
    GpuView3 v = gView[0];
    uint row = id.x;
    if (row >= v.rows) return;
    uint rank = gRanks[row];
    if (rank == kR3Culled) return;
    uint start = gStarts[gInstances[row].group];
    if (start == kR3Culled) return;
    gOrder[start + rank] = row;
}
