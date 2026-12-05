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
constexpr u32 kR3MaxLights    = 4096;  // point lights in the world; every one is a candidate for every instance
constexpr u32 kR3LightsEach   = 4;     // point lights an instance is lit by, chosen in the cull
constexpr u32 kR3Pipelines    = 8;     // opaque, opaque double-sided, mask, mask double-sided; then the same for quantized vertices
constexpr u32 kR3Formats      = 2;     // Vertex3, Vertex3Q
constexpr u32 kR3Maps         = 5;     // base color, metal/rough, normal, occlusion, emissive
constexpr u32 kR3Samplers     = 54;    // (mag 2 x min 3 x wrap s 3 x wrap t 3): rw3_sampler_of
constexpr u32 kR3Group        = 256;   // threads per workgroup in the 3D compute passes
constexpr u32 kR3Culled       = 0xFFFFFFFFu;
constexpr u32 kR3Alive        = 1;     // GpuInstance3::flags
constexpr u32 kR3Skinned      = 2;     // GpuInstance3::flags: drawn by the palette from `palette`
constexpr u32 kR3Billboard    = 4;     // GpuInstance3::flags: a billboard, its uv, tint and pivot in its GpuBillboard3 (3D slice 5)
constexpr u32 kR3FaceCamera   = 8;     // GpuInstance3::flags: turned by the cull to face the view
constexpr u32 kR3FaceAxis     = 16;    // GpuInstance3::flags: turned by the cull about its up axis toward the camera
constexpr u32 kR3MaxPalette   = 1u << 16; // joint matrices a frame, every skinned instance's
// Blended groups (3D slice 5) have this pipeline: not in the draw order, drawn from the
// blended list, sorted far to near, by a pipeline of their own.
constexpr u32 kR3PipeBlend    = kR3Pipelines;
constexpr u32 kR3MaxBlended   = 1u << 16; // blended items sorted a view (instances, then particles' items); past it, not drawn
constexpr u32 kR3MaxParticles = 1u << 18; // particles a frame; past it, not drawn (3D slice 5)
constexpr u32 kR3MaxRuns      = 1u << 12; // particle runs a frame
constexpr u32 kR3ItemParticle = 0x80000000u; // a blended item code: a particle's (or a run's, with kR3ItemGroup)
constexpr u32 kR3ItemGroup    = 0x40000000u;
constexpr u32 kR3ItemIndex    = 0x3FFFFFFFu;
constexpr u32 kR3MaxDecals    = 4096;        // decals a frame (3D slice 5); past it, not drawn
constexpr u32 kR3StencilNoDecals = 1;        // the stencil bit an instance that takes no decals writes

struct GpuInstance3 {
    f32 prev_pos[4];   // xyz; at the start of the stamped tick
    f32 prev_rot[4];   // a unit quaternion, xyzw
    f32 prev_scale[4]; // xyz
    f32 cur_pos[4];
    f32 cur_rot[4];
    f32 cur_scale[4];
    u32 material, group, stamp, flags; // flags: bit 0 alive, bit 1 skinned
    u32 view_mask, palette;              // palette: its first joint matrix in the frame's palette, when skinned
    f32 sort_bias;                       // blended: meters toward the camera its sort point moves (3D slice 5)
    u32 pad2;
};
static_assert(sizeof(GpuInstance3) == 128, "std430 instance row");

// A material's map: its texture's bindless slot (0: none), its sampler (rw3_sampler_of), its
// uv set, and its texture transform as two rows of a 2 x 3 matrix (uv' = m * (u, v, 1)).
struct GpuMap3 {
    u32 slot, sampler, uv_set, pad;
    f32 row0[4], row1[4]; // a b c _, d e f _
};
static_assert(sizeof(GpuMap3) == 48, "std430 map");

// A billboard's row beside its instance's (3D slice 5), at the same slot: what the vertex stage
// makes of its quad.
struct GpuBillboard3 {
    f32 uv[4];    // x, y, width, height
    f32 tint[4];  // linear
    f32 pivot[2]; // fractions of the quad from its bottom left
    f32 pad[2];
};
static_assert(sizeof(GpuBillboard3) == 48, "std430 billboard row");

// A particle run as the GPU reads it (3D slice 5).
struct GpuParticleRun3 {
    u32 first, count, material, flags; // flags: bit 0 Velocity, bit 1 Group, bit 2 Axis, bit 3 Ribbon
    u32 cols, rows, view_mask;
    f32 stretch;
    f32 center[4];                     // xyz, radius
    f32 axis[4];                       // Axis: xyz, unit; w unused
    f32 pivot[4];                      // xy: the quad's center from the particle, in widths and lengths; z its soft distance (m); w unused
    u32 lights[kR3MaxViews][kR3LightsEach]; // each view's four point lights for its bounds (its light table's), kR3Culled past them
};
static_assert(sizeof(GpuParticleRun3) == 144, "std430 particle run");

// A decal as the GPU reads it (3D slice 5): the box's world-to-local and local-to-world as three
// rows of a 3x4 matrix each (local: the unit box, [-0.5, 0.5] each way), its uv rect, its color,
// its material row, its flags, its mask, and its angle fade as cosines.
struct GpuDecal3 {
    f32 to_local[12];
    f32 to_world[12];
    f32 uv[4];
    f32 color[4];      // linear; alpha its strength
    u32 material, flags, view_mask; // flags: bit 0 multiply, bit 1 lit, bit 2 round, bit 3 height fade
    f32 pad;
    f32 fade[4];       // cos(fade_start), cos(fade_end); zw unused
};
static_assert(sizeof(GpuDecal3) == 160, "std430 decal row");

struct GpuMaterial3 {
    f32 base_color[4]; // linear
    f32 emissive[4];   // linear, its strength in it
    f32 metallic, roughness, normal_scale, occlusion_strength;
    u32 alpha_mode;    // 0 opaque, 1 mask, 2 blend
    u32 flags;         // bit 0 double-sided, bit 1 unlit, bit 2 additive (3D slice 5)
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

// A point light as the frame sees it: interpolated, in the view's mask, packed.
struct GpuLight3 {
    f32 position[4]; // xyz, range (0: none)
    f32 color[4];    // linear, times its candela
};
static_assert(sizeof(GpuLight3) == 32, "std430 light");

// What the compute passes and the shaders read of the frame's view: one per frame in flight,
// host-visible.
struct GpuView3 {
    f32 view_proj[16]; // world to clip, column-major
    f32 planes[6][4];  // the frustum, world space, facing in
    f32 alpha;         // interpolation point for rows stamped with `tick`
    u32 tick;
    u32 rows;          // instance rows the cull looks at
    u32 draws;         // entries of the draw order the scan writes commands for
    u32 view_mask;
    u32 groups;        // the group table's length: the scan clears every group's start
    u32 lights;        // the frame's light table's length
    u32 suns;          // directional lights, up to 4
    f32 camera[4];     // xyz; w 1 for orthographic (the view's direction is then `forward`)
    f32 forward[4];    // the camera's -z in the world; w the samples a pixel (the backend's)
    f32 right[4];      // the camera's +x in the world (3D slice 5: billboards)
    f32 up[4];         // the camera's +y in the world
    f32 inv_view_proj[16]; // clip to world, column-major: the sky's directions
    f32 ambient[4];        // linear
    f32 ambient_ground[4];
    f32 ambient_up[4];     // xyz; w 1 for a hemisphere
    f32 sun_dir[4][4];     // toward the light, normalized
    f32 sun_color[4][4];   // linear, times its lux
    f32 fog_color[4];
    f32 fog[4];            // start, end, density, mode (Fog3)
    f32 sky_zenith[4], sky_horizon[4], sky_ground[4];
    f32 sky[4];            // sharpness, mode (Sky3), fogged (1), _
    u32 sky_slots[6];      // the cubemap's faces' texture slots (the backend's), +x -x +y -y +z -z
    u32 debug;             // the debug view (Debug3View)
    u32 view_index;        // its place among the frame's views (3D slice 5: its particle runs' lights); the backend's to set
};
static_assert(sizeof(GpuView3) == 624, "std430 view");

struct Mesh3Record {
    u32     format = 0;     // 0 Vertex3, 1 Vertex3Q
    f32     qmin[3] = {}, qmax[3] = {};
    u32     first_vertex = 0, vertex_count = 0;
    u32     first_index = 0, index_count = 0;
    aabb3   box;
    sphere3 sphere;   // a skinned mesh's is grown (its pose may reach past its cooked box)
    Name    name;
    bool    skinned = false; // its skin stream is in RenderWorld3::qskin beside its vertices
};

struct Material3Record {
    Material3Desc desc;   // name pointer cleared; the name is below
    Name          name;
};

struct RenderLight3 {
    Handle            entity;
    RenderLight3State state;
    point3            prev;       // where it was as the stamped tick began
    u32               stamp = 0;  // the light tick it was last set in
};

struct RenderInstance3 {
    Handle       entity;
    u32          group = 0;
    GpuInstance3 gpu{};
    GpuBillboard3 billboard{};             // a billboard's uv, tint and pivot (3D slice 5)
    Handle       skin_owner;              // whose palette poses it (3D slice 4); null: none
    u32          skin_node = 0xFFFFFFFFu;
};

// A palette as the frame has it: the joint matrices one skinned node of one entity is drawn
// by, from `first` in RenderWorld3::palette.
struct Palette3 {
    Handle owner;
    u32    node, first, count;
};

struct Group3 {
    u32 mesh = 0, material = 0; // slots
    u32 pipeline = 0;
    u32 live = 0;               // instances in it now
    bool no_decals = false;     // its instances take no decals (3D slice 5): drawn writing the stencil's bit
};

// A run of the geometry arrays, and when it was let go of (the frame count): reused once the
// frames in flight that could read it are done.
struct Range3 { u32 first, count; u64 freed_at; };

struct RenderWorld3 {
    Pool<Mesh3Record>     meshes;
    Pool<Material3Record> materials;   // row = index; 0 the default
    Pool<RenderInstance3> instances;   // slot = GPU row
    Map<Handle, u32>      instance_of_entity;
    Pool<RenderLight3>    lights;
    Map<Handle, u32>      light_of_entity;
    u32                   light_tick = 0; // Tick light deltas seen

    // Every mesh's geometry, packed: what the GPU's vertex and index buffers hold. Indices are
    // relative to their mesh's first vertex (the draw's vertex offset adds it).
    Array<Vertex3> vertices;
    Array<Vertex3Q> qvertices;          // a cooked model's, in their own buffer
    Array<SkinVertex3> qskin;           // beside qvertices, one each: a skinned mesh's joints and weights (zero for the rest)
    Array<u32>     indices;
    Array<Range3>  free_vertices, free_indices, free_qvertices; // reusable runs (freed_at past the frames in flight)
    Array<Range3>  retiring_vertices, retiring_indices, retiring_qvertices;
    u32            vertices_dirty_a = 0, vertices_dirty_b = 0; // [a, b) to upload; a == b: none
    u32            qvertices_dirty_a = 0, qvertices_dirty_b = 0;
    u32            qskin_dirty_a = 0, qskin_dirty_b = 0; // a skinned mesh's run only: the rest of qskin is never read
    u32            skinned_meshes = 0;
    u32            indices_dirty_a = 0, indices_dirty_b = 0;

    Array<Group3>  groups;
    Map<u64, u32>  group_of;           // mesh slot << 32 | material row -> group
    // The groups with instances, in draw order: by pipeline, then material, then mesh. Made
    // again only when a group's count goes to or from zero, or a material's pipeline moves.
    Array<u32>     draw_order;
    u32            pipeline_first[kR3Pipelines] = {}, pipeline_count[kR3Pipelines] = {};
    // Of each pipeline's groups, how many take decals: drawn first; the rest write the stencil's
    // kR3StencilNoDecals bit (3D slice 5).
    u32            pipeline_decals[kR3Pipelines] = {};
    bool           draws_dirty = true;

    Array<u64>     instance_dirty;     // bit per row
    Array<u64>     material_dirty;     // bit per row
    Array<u64>     mesh_dirty;         // bit per slot
    bool           groups_dirty = true; // the group table to upload whole

    u32            tick = 0;           // Tick deltas seen
    u64            frame = 0;          // frames begun (rw3_frame)
    // The views the next frames draw, in order (3D slice 5); `view` is the first, which a
    // backend that draws one view reads alone. An over_previous view's rect is the one before's.
    bool           has_view = false;
    View3          view;
    View3          views[kR3MaxViews];
    u32            view_count = 0;
    bool           views_told = false; // more views than kR3MaxViews were asked for once: logged

    // Blending (3D slice 5). Whether the backend drawing this world blends: false, and a Blend
    // material is drawn as Mask at 0.5. The blended list: the slots of the instances in a
    // blended group, in slot order, at most kR3MaxBlended, made again only when one joins or
    // leaves (`blended_dirty`); a backend uploads it when `blended_version` moves.
    bool           blend_supported = false;
    Array<u32>     blended;
    bool           blended_dirty = true;
    u64            blended_version = 0;
    u32            blended_told = 0;   // the count past kR3MaxBlended last logged
    u32            blend_mask_told = 0; // Blend materials drawn as Mask, logged (a few)
    // Whether a billboard was ever set (3D slice 5): until one is, a backend uploads no
    // billboard rows, so a world without them uploads what it did before.
    bool           has_billboards = false;

    // The frame's particles (3D slice 5): set whole by rw3_particles, kept until the next call.
    // Their blended items: a particle's index (an Each run's) or a run's with kR3ItemGroup, both
    // with kR3ItemParticle; at most kR3MaxBlended less the blended instances.
    Array<Particle3>       particles;
    Array<GpuParticleRun3> particle_runs;
    Array<u32>             particle_items;
    u32                    particles_dropped = 0;
    u32                    soft_runs = 0;         // runs with a soft distance: the world pass reads the depth for them
    // The frame's decals (3D slice 5): set whole by rw3_decals, the multiply ones first.
    Array<GpuDecal3>       decals;
    u32                    decals_multiply = 0;
    u32                    decals_dropped = 0;
    u64                    decals_told_at = 0;
    u64                    particles_told_at = 0; // the frame the dropped particles were last logged (once a second at most)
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

    // The frame's poses (3D slice 4): joint matrices (model space times inverse bind, in the
    // skinned node's space), set by renderer3_palette_set since renderer3_palette_begin, and
    // the skinned instances, each given its palette's place at the frame's begin.
    Array<affine3>  palette;
    Array<Palette3> palettes;
    u32             palette_dropped = 0, palette_dropped_said = 0; // poses the full palette left out this frame; the count last logged
    Array<u32>      skin_slots;         // instance slots with a skin owner (some may be stale)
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
void   rw3_apply_lights(RenderWorld3& w, Span<const Light3Delta> deltas);

// The frame's poses: begin forgets the last frame's; set adds one skinned node's joint
// matrices (at most kR3MaxPalette in a frame), its owner the entity whose Skin3 names it.
void rw3_palette_begin(RenderWorld3& w);
bool rw3_palette_set(RenderWorld3& w, Handle owner, u32 node, Span<const affine3> joints);
// The frame's palette as the GPU reads it: three rows of a 3x4 matrix a joint (render3's
// InstanceMatrix), into `out` (12 floats a joint, up to `cap` joints): how many.
u32  rw3_palette_rows(const RenderWorld3& w, f32* out, u32 cap);

// A frame begins: geometry let go of long enough ago becomes reusable; the draw order is
// made again if it must be; each skinned instance is given its palette (or drawn as cooked
// when it has none this frame).
void rw3_frame(RenderWorld3& w);
void rw3_build_draws(RenderWorld3& w);
void rw3_build_blended(RenderWorld3& w);
// The frame's particles (3D slice 5): copied, clamped to kR3MaxParticles and kR3MaxRuns; each
// particle's `run` set; the runs' materials resolved to rows; their blended items made.
void rw3_particles(RenderWorld3& w, Span<const ParticleRun3> runs, Span<const Particle3> particles);
// The frame's decals (3D slice 5): copied, at most kR3MaxDecals (the rest logged and left out),
// the multiply ones first, each kind in the order given; materials resolved to rows.
void rw3_decals(RenderWorld3& w, Span<const RenderDecal3> decals);
// Whether this frame reads the opaque's depth (soft particles, decals): a backend splits each
// view's pass around it.
inline bool rw3_reads_depth(const RenderWorld3& w) { return w.soft_runs > 0 || w.decals.len > 0; }
// The blended items a view sorts: the blended instances', then the particles'.
inline u32 rw3_blend_items(const RenderWorld3& w) {
    u32 n = w.blended.len + w.particle_items.len;
    return n < kR3MaxBlended ? n : kR3MaxBlended;
}

// A blended instance's sort key in a view (3D slice 5): its distance along the view's forward
// axis from the camera to `center`, less its sort bias, as a u32 that orders farther first.
// kR3Culled sorts after every visible one. The GPU's cull and the CPU renderer make it alike.
inline u32 rw3_blend_key(const f32 camera[3], const f32 forward[3], const f32 center[3], f32 sort_bias) {
    f32 d = (center[0] - camera[0]) * forward[0] + (center[1] - camera[1]) * forward[1] + (center[2] - camera[2]) * forward[2] - sort_bias;
    u32 u = __builtin_bit_cast(u32, d);
    u = (u & 0x80000000u) ? ~u : (u | 0x80000000u); // ascending as the floats are
    u = ~u;                                          // descending: farther first
    return u == kR3Culled ? kR3Culled - 1 : u;
}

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
// The billboard rows of slots [a, b), zero for the rest (3D slice 5).
void rw3_stage_billboards(const RenderWorld3& w, u32 a, u32 b, GpuBillboard3* dst);

// A billboard's world transform, turned as its flags say (3D slice 5): `x` its placement's, the
// view's camera, its right and up and whether it is orthographic. The GPU's cull and the CPU
// renderer turn it alike. Not a billboard, or Fixed: `x` as it is.
affine3 rw3_billboard_turn(const affine3& x, u32 flags, vec3 camera, vec3 forward, vec3 right, vec3 up, bool ortho);
u32  rw3_pipeline_of(const Material3Desc& m, u32 format = 0);

// The frame's view constants for an output of `aspect`: the matrix, the frustum, the alpha,
// the light, fog and sky; `lights` the frame's light table's length. The sky's slots are the
// backend's to fill.
void rw3_view_block(const RenderWorld3& w, f32 aspect, f32 alpha, u32 lights, GpuView3& out);
// The same for one of several views (3D slice 5); the one above is the first view's.
void rw3_view_block(const RenderWorld3& w, const View3& v, f32 aspect, f32 alpha, u32 lights, GpuView3& out);
// The point lights in the view's mask, interpolated by `alpha` (rows set in the newest light
// tick), packed into `out` (up to `cap`): how many.
u32  rw3_light_table(const RenderWorld3& w, f32 alpha, GpuLight3* out, u32 cap);
u32  rw3_light_table(const RenderWorld3& w, const View3& v, f32 alpha, GpuLight3* out, u32 cap);
// The four point lights of a light table that light a sphere most (cull3.slang's choose_lights):
// each whose range reaches it, by its brightness over the square of its distance to the sphere,
// best first; kR3Culled past them.
void rw3_choose_lights(const GpuLight3* lights, u32 n, point3 center, f32 radius, u32 out[kR3LightsEach]);
// Each particle run's four for view `vi`, from its light table, into `runs` (the world's runs as
// the backend holds them) at lights[vi] (3D slice 5): smoke near a torch is lit by the torch. A
// run of an unlit material takes none.
void rw3_particle_lights(const RenderWorld3& w, u32 vi, const GpuLight3* lights, u32 n, GpuParticleRun3* runs);

// Sets the views the next frames draw: at most kR3MaxViews (the rest logged and left out); a
// debug view's exposure and tonemap made 1 and None; an over_previous view given the rect,
// exposure, tonemap and layer of the one before. None: no 3D view.
void rw3_set_views(RenderWorld3& w, Span<const View3> views);
// The next world layer after `layer` among the views (the views composited at a layer are
// those whose layer it is), or false when none is above it.
bool rw3_next_layer(const RenderWorld3& w, i32 layer, i32* next);
// The lowest world layer among the views; false with none.
bool rw3_first_layer(const RenderWorld3& w, i32* first);

} // namespace kv
