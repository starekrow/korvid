// The navmesh bake (korvid/navbake/bake.h): Recast's solo-mesh pipeline, as its sample has it.
#include "korvid/navbake/bake.h"
#include "korvid/core/format.h"
#include "korvid/core/memory.h"
#include "korvid/detour/detour.h"
#include "korvid/lok/nav.h"
#include "korvid/recast/recast.h"
#include <string.h>

namespace kv {

namespace {

// What a bake holds, let go however it ends.
struct Bake {
    rcHeightfield*        solid = nullptr;
    rcCompactHeightfield* compact = nullptr;
    rcContourSet*         contours = nullptr;
    rcPolyMesh*           mesh = nullptr;
    rcPolyMeshDetail*     detail = nullptr;
    unsigned char*        tile = nullptr;
    ~Bake() {
        rcFreeHeightField(solid);
        rcFreeCompactHeightfield(compact);
        rcFreeContourSet(contours);
        rcFreePolyMesh(mesh);
        rcFreePolyMeshDetail(detail);
        dtFree(tile);
    }
};

// A hull's faces as triangles: each plane's corners in order round it, fanned.
void hull_triangles(const Static3Writer& sw, const Static3Hull& h, Array<f32>& verts, Array<int>& tris) {
    int base = (int)(verts.len / 3);
    for (u32 i = 0; i < h.point_count; ++i) {
        const point3& p = sw.hull_points[h.first_point + i];
        verts.push(p.x); verts.push(p.y); verts.push(p.z);
    }
    f32 size = length(point3{h.box_max[0], h.box_max[1], h.box_max[2]} - point3{h.box_min[0], h.box_min[1], h.box_min[2]});
    f32 eps = size * 1e-4f;
    for (u32 f = 0; f < h.plane_count; ++f) {
        const plane3& pl = sw.hull_planes[h.first_plane + f];
        u32 on[k_hull3_max_points];
        f32 angle[k_hull3_max_points];
        u32 n = 0;
        vec3 mid{};
        for (u32 i = 0; i < h.point_count; ++i)
            if (fabs(plane3_distance(pl, sw.hull_points[h.first_point + i])) <= eps) { on[n++] = i; mid += as_vec(sw.hull_points[h.first_point + i]); }
        if (n < 3) continue;
        mid = mid / (f32)n;
        // Counter-clockwise seen from outside: angles about the normal, in a frame on the plane.
        vec3 u = normalize(cross(pl.n, fabs(pl.n.y) < 0.9f ? vec3_y() : vec3_x()));
        vec3 v = cross(pl.n, u);
        for (u32 k = 0; k < n; ++k) {
            vec3 d = as_vec(sw.hull_points[h.first_point + on[k]]) - mid;
            angle[k] = atan2(dot(d, v), dot(d, u));
        }
        for (u32 a = 1; a < n; ++a) // a handful: an insertion sort, ties by the corner's index
            for (u32 b = a; b > 0 && (angle[b - 1] > angle[b] || (angle[b - 1] == angle[b] && on[b - 1] > on[b])); --b) {
                f32 ta = angle[b]; angle[b] = angle[b - 1]; angle[b - 1] = ta;
                u32 to = on[b]; on[b] = on[b - 1]; on[b - 1] = to;
            }
        for (u32 k = 1; k + 1 < n; ++k) { tris.push(base + (int)on[0]); tris.push(base + (int)on[k]); tris.push(base + (int)on[k + 1]); }
    }
}

} // namespace

bool nav_bake(const Static3Writer& sw, const LokAgent& agent, const u32* nowalk, Array<u8>& nok, char* why, usize cap) {
    static bool memory = false; // once a process: the libraries' allocations are the engine's
    if (!memory) { recast_use_engine_memory(); detour_use_engine_memory(); memory = true; }
    auto fail = [&](const char* text) { format(why, cap, "%s", text); return false; };

    Array<f32> verts = array_in<f32>(mem_general());
    Array<int> tris = array_in<int>(mem_general());
    struct Free { Array<f32>& v; Array<int>& t; Array<u8> areas; ~Free() { v.free(); t.free(); areas.free(); } } keep{verts, tris, array_in<u8>(mem_general())};
    for (const point3& p : sw.vertices) { verts.push(p.x); verts.push(p.y); verts.push(p.z); }
    // Every shape is in the way; which triangles may not be stood on, by their surface, is
    // kept beside them for after Recast has marked the rest by slope.
    Array<u8> barred = array_in<u8>(mem_general());
    for (const Static3Triangle& t : sw.triangles) {
        tris.push((int)t.v[0]); tris.push((int)t.v[1]); tris.push((int)t.v[2]);
        barred.push(nowalk && t.surface == *nowalk);
    }
    for (const Static3Hull& h : sw.hulls) {
        hull_triangles(sw, h, verts, tris);
        barred.resize_fill(tris.len / 3, nowalk && h.surface == *nowalk);
    }
    struct FreeBarred { Array<u8>& b; ~FreeBarred() { b.free(); } } keep_barred{barred};
    int nverts = (int)(verts.len / 3), ntris = (int)(tris.len / 3);
    if (!ntris) return fail("the level has no static collision to walk on");

    rcContext ctx(false); // no log, no timers
    rcConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.cs = agent.radius * 0.5f > 0.05f ? agent.radius * 0.5f : 0.05f;
    cfg.ch = 0.1f;
    cfg.walkableSlopeAngle = agent.slope_limit * (180.0f / KV_PI);
    cfg.walkableHeight = (int)ceil(agent.height / cfg.ch);
    cfg.walkableClimb = (int)floor(agent.step_height / cfg.ch);
    cfg.walkableRadius = (int)ceil(agent.radius / cfg.cs);
    cfg.maxEdgeLen = (int)(12.0f / cfg.cs);
    cfg.maxSimplificationError = 1.3f;
    cfg.minRegionArea = 8 * 8;
    cfg.mergeRegionArea = 20 * 20;
    cfg.maxVertsPerPoly = 6;
    cfg.detailSampleDist = cfg.cs * 6.0f;
    cfg.detailSampleMaxError = cfg.ch * 1.0f;
    rcCalcBounds(verts.data, nverts, cfg.bmin, cfg.bmax);
    rcCalcGridSize(cfg.bmin, cfg.bmax, cfg.cs, &cfg.width, &cfg.height);
    if (cfg.width <= 0 || cfg.height <= 0 || (i64)cfg.width * cfg.height > (i64)8192 * 8192) return fail("the level is too large for one navmesh at this agent's size");

    Bake b;
    b.solid = rcAllocHeightfield();
    if (!b.solid || !rcCreateHeightfield(&ctx, *b.solid, cfg.width, cfg.height, cfg.bmin, cfg.bmax, cfg.cs, cfg.ch)) return fail("Recast: no heightfield");
    keep.areas.resize_fill((u32)ntris, 0);
    rcMarkWalkableTriangles(&ctx, cfg.walkableSlopeAngle, verts.data, nverts, tris.data, ntris, keep.areas.data);
    for (int i = 0; i < ntris; ++i)
        if (barred[(u32)i]) keep.areas[(u32)i] = RC_NULL_AREA; // "no walk": in the way, and no ground
    if (!rcRasterizeTriangles(&ctx, verts.data, nverts, tris.data, keep.areas.data, ntris, *b.solid, cfg.walkableClimb)) return fail("Recast: the triangles would not rasterize");
    rcFilterLowHangingWalkableObstacles(&ctx, cfg.walkableClimb, *b.solid);
    rcFilterLedgeSpans(&ctx, cfg.walkableHeight, cfg.walkableClimb, *b.solid);
    rcFilterWalkableLowHeightSpans(&ctx, cfg.walkableHeight, *b.solid);
    b.compact = rcAllocCompactHeightfield();
    if (!b.compact || !rcBuildCompactHeightfield(&ctx, cfg.walkableHeight, cfg.walkableClimb, *b.solid, *b.compact)) return fail("Recast: no compact heightfield");
    if (!rcErodeWalkableArea(&ctx, cfg.walkableRadius, *b.compact)) return fail("Recast: the walkable area would not erode");
    if (!rcBuildDistanceField(&ctx, *b.compact) || !rcBuildRegions(&ctx, *b.compact, 0, cfg.minRegionArea, cfg.mergeRegionArea)) return fail("Recast: no regions");
    b.contours = rcAllocContourSet();
    if (!b.contours || !rcBuildContours(&ctx, *b.compact, cfg.maxSimplificationError, cfg.maxEdgeLen, *b.contours)) return fail("Recast: no contours");
    b.mesh = rcAllocPolyMesh();
    if (!b.mesh || !rcBuildPolyMesh(&ctx, *b.contours, cfg.maxVertsPerPoly, *b.mesh)) return fail("Recast: no polygons");
    b.detail = rcAllocPolyMeshDetail();
    if (!b.detail || !rcBuildPolyMeshDetail(&ctx, *b.mesh, *b.compact, cfg.detailSampleDist, cfg.detailSampleMaxError, *b.detail)) return fail("Recast: no detail mesh");
    if (!b.mesh->npolys) return fail("nowhere in the level is ground this agent can walk on");
    if (b.mesh->nverts >= 0xffff) return fail("the navmesh has more vertices than one Detour tile holds");
    for (int i = 0; i < b.mesh->npolys; ++i) b.mesh->flags[i] = 1; // every polygon is walked alike

    dtNavMeshCreateParams params;
    memset(&params, 0, sizeof params);
    params.verts = b.mesh->verts;
    params.vertCount = b.mesh->nverts;
    params.polys = b.mesh->polys;
    params.polyAreas = b.mesh->areas;
    params.polyFlags = b.mesh->flags;
    params.polyCount = b.mesh->npolys;
    params.nvp = b.mesh->nvp;
    params.detailMeshes = b.detail->meshes;
    params.detailVerts = b.detail->verts;
    params.detailVertsCount = b.detail->nverts;
    params.detailTris = b.detail->tris;
    params.detailTriCount = b.detail->ntris;
    params.walkableHeight = agent.height;
    params.walkableRadius = agent.radius;
    params.walkableClimb = agent.step_height;
    rcVcopy(params.bmin, b.mesh->bmin);
    rcVcopy(params.bmax, b.mesh->bmax);
    params.cs = cfg.cs;
    params.ch = cfg.ch;
    params.buildBvTree = true;
    int size = 0;
    if (!dtCreateNavMeshData(&params, &b.tile, &size) || size <= 0) return fail("Detour: no navmesh data");

    NokHeader h{};
    h.agent = agent;
    for (u32 k = 0; k < 3; ++k) { h.box_min[k] = b.mesh->bmin[k]; h.box_max[k] = b.mesh->bmax[k]; }
    h.cell_size = cfg.cs;
    h.cell_height = cfg.ch;
    h.polygons = (u32)b.mesh->npolys;
    h.vertices = (u32)b.mesh->nverts;
    nok_write(h, b.tile, (usize)size, nok);
    return true;
}

} // namespace kv
