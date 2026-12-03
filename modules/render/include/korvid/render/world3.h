// Korvid render: the 3D render world, the half of the 3D renderer that knows no GPU. The
// meshes and their geometry, the materials' records, the instances the deltas describe and
// the rows they become, the draw groups (a mesh and a material) with their live counts, and
// what changed since it was last uploaded. Each backend's 3D half keeps one and draws from
// it; renderer3_* (korvid/render3/render3.h) are written on it once, for every backend. It is
// render's so the backends see it, and in an object of its own (render is not a unity build),
// so a 2D program that never calls it links none of it. Plain data in, plain data out: its
// tests run without a GPU.
//
// The GPU rows below are mirrored by render3's shaders/render3_common.slangh, std430.
#pragma once
#include "korvid/core/array.h"
#include "korvid/core/map.h"
#include "korvid/core/name.h"
#include "korvid/core/pool.h"
#include "korvid/render/types3.h"

namespace kv {

constexpr u32 kR3MaxMeshes    = 16384;
constexpr u32 kR3MaxMaterials = 4096;
constexpr u32 kR3MaxInstances = 1u << 20;
constexpr u32 kR3Pipelines    = 8;     // opaque, opaque double-sided, mask, mask double-sided; then the same for quantized vertices
constexpr u32 kR3Formats      = 2;     // Vertex3, Vertex3Q
constexpr u32 kR3Maps         = 5;     // base color, metal/rough, normal, occlusion, emissive
constexpr u32 kR3Samplers     = 54;    // (mag 2 x min 3 x wrap s 3 x wrap t 3): rw3_sampler_of
constexpr u32 kR3Group        = 256;   // threads per workgroup in the 3D compute passes
constexpr u32 kR3Culled       = 0xFFFFFFFFu;
constexpr u32 kR3Alive        = 1;     // GpuInstance3::flags

struct GpuInstance3 {
    f32 prev_pos[4];   // xyz; at the start of the stamped tick
    f32 prev_rot[4];   // a unit quaternion, xyzw
    f32 prev_scale[4]; // xyz
    f32 cur_pos[4];
    f32 cur_rot[4];
    f32 cur_scale[4];
    u32 material, group, stamp, flags; // flags: bit 0 alive
    u32 view_mask, pad0, pad1, pad2;
};
static_assert(sizeof(GpuInstance3) == 128, "std430 instance row");

// A material's map: its texture's bindless slot (0: none), its sampler (rw3_sampler_of), its
// uv set, and its texture transform as two rows of a 2 x 3 matrix (uv' = m * (u, v, 1)).
struct GpuMap3 {
    u32 slot, sampler, uv_set, pad;
    f32 row0[4], row1[4]; // a b c _, d e f _
};
static_assert(sizeof(GpuMap3) == 48, "std430 map");

struct GpuMaterial3 {
    f32 base_color[4]; // linear
    f32 emissive[4];   // linear, its strength in it
    f32 metallic, roughness, normal_scale, occlusion_strength;
    u32 alpha_mode;    // 0 opaque, 1 mask
    u32 flags;         // bit 0 double-sided, bit 1 unlit
    f32 alpha_cutoff;
    u32 pad;
    GpuMap3 maps[kR3Maps]; // base color, metal/rough, normal, occlusion, emissive
    f32 reserved[4];
};
static_assert(sizeof(GpuMaterial3) == 320, "std430 material row");

struct GpuMesh3 {
    f32 sphere[4];     // center xyz, radius, in the mesh's space
    f32 qmin[4];       // quantized: the box's min, and its size over 65535: p = qmin + q * qscale
    f32 qscale[4];
    u32 first_index, index_count;
    i32 vertex_offset;
    u32 format;        // 0 Vertex3, 1 Vertex3Q
};
static_assert(sizeof(GpuMesh3) == 64, "std430 mesh row");

struct GpuGroup3 {
    u32 mesh, material, pipeline, pad;
};

// What the compute passes and the vertex shader read of the frame's view: one per frame in
// flight, host-visible.
struct GpuView3 {
    f32 view_proj[16]; // world to clip, column-major
    f32 planes[6][4];  // the frustum, world space, facing in
    f32 alpha;         // interpolation point for rows stamped with `tick`
    u32 tick;
    u32 rows;          // instance rows the cull looks at
    u32 draws;         // entries of the draw order the scan writes commands for
    u32 view_mask;
    u32 groups;        // the group table's length: the scan clears every group's start
    u32 pad[2];
};
static_assert(sizeof(GpuView3) == 192, "std430 view");

struct Mesh3Record {
    u32     format = 0;     // 0 Vertex3, 1 Vertex3Q
    f32     qmin[3] = {}, qmax[3] = {};
    u32     first_vertex = 0, vertex_count = 0;
    u32     first_index = 0, index_count = 0;
    aabb3   box;
    sphere3 sphere;
    Name    name;
};

struct Material3Record {
    Material3Desc desc;   // name pointer cleared; the name is below
    Name          name;
};

struct RenderInstance3 {
    Handle       entity;
    u32          group = 0;
    GpuInstance3 gpu{};
};

struct Group3 {
    u32 mesh = 0, material = 0; // slots
    u32 pipeline = 0;
    u32 live = 0;               // instances in it now
};

// A run of the geometry arrays, and when it was let go of (the frame count): reused once the
// frames in flight that could read it are done.
struct Range3 { u32 first, count; u64 freed_at; };

struct RenderWorld3 {
    Pool<Mesh3Record>     meshes;
    Pool<Material3Record> materials;   // row = index; 0 the default
    Pool<RenderInstance3> instances;   // slot = GPU row
    Map<Handle, u32>      instance_of_entity;

    // Every mesh's geometry, packed: what the GPU's vertex and index buffers hold. Indices are
    // relative to their mesh's first vertex (the draw's vertex offset adds it).
    Array<Vertex3> vertices;
    Array<Vertex3Q> qvertices;          // a cooked model's, in their own buffer
    Array<u32>     indices;
    Array<Range3>  free_vertices, free_indices, free_qvertices; // reusable runs (freed_at past the frames in flight)
    Array<Range3>  retiring_vertices, retiring_indices, retiring_qvertices;
    u32            vertices_dirty_a = 0, vertices_dirty_b = 0; // [a, b) to upload; a == b: none
    u32            qvertices_dirty_a = 0, qvertices_dirty_b = 0;
    u32            indices_dirty_a = 0, indices_dirty_b = 0;

    Array<Group3>  groups;
    Map<u64, u32>  group_of;           // mesh slot << 32 | material row -> group
    // The groups with instances, in draw order: by pipeline, then material, then mesh. Made
    // again only when a group's count goes to or from zero, or a material's pipeline moves.
    Array<u32>     draw_order;
    u32            pipeline_first[kR3Pipelines] = {}, pipeline_count[kR3Pipelines] = {};
    bool           draws_dirty = true;

    Array<u64>     instance_dirty;     // bit per row
    Array<u64>     material_dirty;     // bit per row
    Array<u64>     mesh_dirty;         // bit per slot
    bool           groups_dirty = true; // the group table to upload whole

    u32            tick = 0;           // Tick deltas seen
    u64            frame = 0;          // frames begun (rw3_frame)
    bool           has_view = false;
    View3          view;
    u32            frames_in_flight = 2;
    Array<DebugLine3> debug_lines;     // drawn by the next frame with a view, then cleared (dev and debug builds)
    u64            rows_uploaded = 0;
    // Moves with anything a picture of the world depends on but the view: an instance set or
    // removed, a mesh or a material made, changed or destroyed, a tick that ends interpolation.
    // A renderer that keeps last frame's picture (the CPU's) draws again only when it or the
    // view moved; `sets_this_tick` says whether the alpha matters (rows set in the newest tick
    // interpolate by it).
    u64            version = 1;
    u32            sets_this_tick = 0;
    u64            deltas_applied = 0;
};

bool rw3_init(RenderWorld3& w, Allocator* general);
void rw3_free(RenderWorld3& w);

// The API's bodies (render3.h): the backend-blind halves of renderer3_*.
Handle rw3_mesh_create(RenderWorld3& w, const MeshDesc& desc);
void   rw3_mesh_destroy(RenderWorld3& w, Handle mesh);
Handle rw3_material_create(RenderWorld3& w, const Material3Desc& desc);
bool   rw3_material_set(RenderWorld3& w, Handle material, const Material3Desc& desc);
void   rw3_material_destroy(RenderWorld3& w, Handle material);
void   rw3_apply(RenderWorld3& w, Span<const Mesh3Delta> deltas);

// A frame begins: geometry let go of long enough ago becomes reusable; the draw order is
// made again if it must be.
void rw3_frame(RenderWorld3& w);
void rw3_build_draws(RenderWorld3& w);

// The rows as the GPU holds them.
u32  rw3_material_row_of(const RenderWorld3& w, Handle material);
u32  rw3_mesh_slot_of(const RenderWorld3& w, Handle mesh); // 0xFFFFFFFF when null or stale
// A material's row; `slots` its maps' texture slots (the backend's), in GpuMaterial3's order.
void rw3_material_row(const RenderWorld3& w, u32 row, const u32 slots[kR3Maps], GpuMaterial3& out);
// The maps' textures of a material, in that order (null where it has none).
void rw3_material_maps(const Material3Desc& m, Handle out[kR3Maps]);
// The sampler a map names: ((mag * 3 + min) * 3 + wrap_s) * 3 + wrap_t, mag Nearest or Linear.
u32  rw3_sampler_of(const TextureMap3& m);
void rw3_mesh_row(const RenderWorld3& w, u32 slot, GpuMesh3& out);
void rw3_group_row(const RenderWorld3& w, u32 group, GpuGroup3& out);
void rw3_stage_instances(const RenderWorld3& w, u32 a, u32 b, GpuInstance3* dst);
u32  rw3_pipeline_of(const Material3Desc& m, u32 format = 0);

// The frame's view constants for an output of `aspect`: the matrix, the frustum, the alpha.
void rw3_view_block(const RenderWorld3& w, f32 aspect, f32 alpha, GpuView3& out);

} // namespace kv
