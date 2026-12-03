// Korvid mesh3: shapes made in code, as plain data for renderer3_mesh_create. Each is centered
// on its origin, with outward normals, uvs and one vertex color, counter-clockwise seen from
// outside. Round shapes are rings of `segments` about +y; a capsule's height is end to end.
#pragma once
#include "korvid/core/array.h"
#include "korvid/render/types3.h"

namespace kv {

struct MeshData {
    Array<Vertex3> vertices;
    Array<u32>     indices;
    const char*    name = "";

    MeshDesc desc() const {
        MeshDesc d;
        d.vertices  = vertices.span();
        d.indices32 = indices.span();
        d.name      = name;
        return d;
    }
    void free() { vertices.free(); indices.free(); }
};

// Each fills `out` (cleared first) and returns it. Sizes are in meters.
MeshData& shape3_box(MeshData& out, vec3 size, color c = color_white());
MeshData& shape3_plane(MeshData& out, vec2 size, u32 tiles = 1, color c = color_white()); // in xz, facing +y; uv repeats per tile
MeshData& shape3_sphere(MeshData& out, f32 radius, u32 segments = 24, u32 rings = 12, color c = color_white());
MeshData& shape3_cylinder(MeshData& out, f32 radius, f32 height, u32 segments = 24, color c = color_white());
MeshData& shape3_cone(MeshData& out, f32 radius, f32 height, u32 segments = 24, color c = color_white());
MeshData& shape3_capsule(MeshData& out, f32 radius, f32 height, u32 segments = 24, u32 rings = 6, color c = color_white());

} // namespace kv
