// Korvid mok: the model format (docs/PRDs/3D-Slice-2-PRD.md, "The model format"). A file a
// program reads in place: a header, a table of sections (each 16-aligned), little-endian, no
// pointers. mok_read checks the header, the version and every section's and every reference's
// bounds before a program trusts the file; MokView then points into the bytes.
//
// Vertices are quantized (MokVertex, 28 bytes): position as three unsigned 16-bit fractions of
// the primitive's box, the tangent's handedness in the fourth; normal and tangent octahedral,
// two signed 16-bit each; two uv sets as half floats; a linear color in four bytes. Indices are
// 16-bit where a primitive's vertices allow, else 32-bit.
//
// Colliders (3D slice 3, version 2) are what the cook found by convention (a `*_col` node,
// a `collider` property): each belongs to a node and is in that node's space, a hull with
// its planes and edges baked, a triangle mesh, or a box, sphere or capsule fitted to its
// bounds, with a layer and a surface word. Plain floats, not quantized. A model's reader
// makes nothing of them: a game or level3 turns them into rows or static collision.
#pragma once
#include "korvid/core/array.h"
#include "korvid/math/math3.h"

namespace kv {

constexpr u32 kMokMagic   = 0x4B4F4D4Bu; // "KMOK"
constexpr u32 kMokVersion = 2; // 2: colliders
constexpr u32 kMokNone    = 0xFFFFFFFFu;

enum class MokSection : u32 {
    Strings = 1, Meshes, Primitives, Vertices, Indices, Materials, Nodes, Roots,
    Colliders, ColliderPoints, ColliderPlanes, ColliderEdges, ColliderIndices,
    Count
};

struct MokHeader {
    u32 magic, version, sections, flags;
    u64 file_size;
    u32 pad[2];
};

struct MokSectionEntry {
    u32 kind;   // MokSection
    u32 count;  // items (bytes for Strings, Vertices, Indices)
    u64 offset; // from the file's start, 16-aligned
    u64 size;   // bytes
    u64 pad;
};

struct MokVertex {
    u16 pos[3];     // fractions of the primitive's box: min + pos / 65535 * (max - min)
    i16 handedness; // the tangent's bitangent sign: 32767 or -32767; 0 with no tangent
    i16 normal[2];  // octahedral, snorm
    i16 tangent[2]; // octahedral, snorm; zero with no tangent
    u16 uv0[2];     // half floats
    u16 uv1[2];     // half floats; uv0 again when the mesh has one set
    u8  color[4];   // linear, unorm; white when the mesh has none
};
static_assert(sizeof(MokVertex) == 28, "the GPU's quantized vertex");

struct MokPrimitive {
    u32 material;       // index into the materials, or kMokNone: the default
    u32 vertex_count, index_count;
    u32 index_width;    // 2 or 4
    u64 first_vertex;   // MokVertex index into the vertex section
    u64 index_offset;   // byte offset into the index section
    f32 box_min[3], box_max[3]; // its bounds, which are its positions' range
    f32 sphere[4];      // center, radius
    u32 flags;          // MokPrimitiveFlags
    u32 pad[3];
};
enum MokPrimitiveFlags : u32 { kMokHasTangents = 1, kMokHasColors = 2, kMokHasUv1 = 4 };

struct MokMesh {
    u32 name;            // string offset, or kMokNone
    u32 first_primitive, primitive_count;
    u32 pad;
};

// A texture as a material binds it: its cooked file by asset path, how it is sampled, which uv
// set, and KHR_texture_transform's offset, rotation and scale.
struct MokTexture {
    u32 path;            // string offset of the .ktex's asset path, or kMokNone: no texture
    u8  uv_set;
    u8  mag_linear;      // 0 nearest, 1 linear
    u8  min_filter;      // 0 nearest, 1 linear, 2 trilinear
    u8  wrap_s, wrap_t;  // 0 repeat, 1 clamp, 2 mirror
    u8  pad[3];
    f32 offset[2], rotation, scale[2];
};

enum class MokAlpha : u32 { Opaque, Mask, Blend };
enum MokMaterialFlags : u32 { kMokDoubleSided = 1, kMokUnlit = 2 };

struct MokMaterial {
    u32 name;
    u32 alpha_mode;      // MokAlpha
    u32 flags;           // MokMaterialFlags
    f32 alpha_cutoff;
    f32 base_color[4];   // linear
    f32 metallic, roughness;
    f32 normal_scale, occlusion_strength;
    f32 emissive[3];     // linear
    f32 emissive_strength;
    MokTexture base_color_tex, metal_rough_tex, normal_tex, occlusion_tex, emissive_tex;
};

struct MokNode {
    u32 name;
    u32 parent;          // node index, or kMokNone
    u32 mesh;            // mesh index, or kMokNone
    u32 extras;          // string offset of its glTF extras as JSON, or kMokNone
    f32 translation[3], rotation[4], scale[3];
};

enum class MokColliderShape : u32 {
    Hull,    // its points, planes and edges: a hull3 (korvid/math/collide3.h)
    Mesh,    // its points and indices: triangles, for the static world
    Box,     // `half` sizes turned by `rotation` around `a`
    Sphere,  // `radius` around `a`
    Capsule, // `radius` around the segment from `a` to `b`
};

struct MokCollider {
    u32 node;            // the node it belongs to and whose space it is in, or kMokNone: the model's
    u32 name;            // string offset of the collider node's name, or kMokNone
    u32 shape;           // MokColliderShape
    u32 layer;           // bits, as a Collider3's
    u32 surface;         // the game's word
    f32 a[3], b[3];
    f32 rotation[4];
    f32 half[3];
    f32 radius;
    u32 first_point, point_count; // into the collider points (three floats a point)
    u32 first_plane, plane_count; // into the collider planes (a normal and d): a hull's
    u32 first_edge, edge_count;   // into the collider edges (two u8 an edge, indices of its own points): a hull's
    u32 first_index, index_count; // into the collider indices (u32, of its own points): a mesh's
    u32 pad;
};
static_assert(sizeof(MokCollider) == 112, "the collider record");

// A checked file, its sections in place.
struct MokView {
    const char*         strings = nullptr;
    u32                 strings_size = 0;
    Span<const MokMesh>      meshes;
    Span<const MokPrimitive> primitives;
    Span<const MokVertex>    vertices;
    const u8*           indices = nullptr;
    u64                 indices_size = 0;
    Span<const MokMaterial>  materials;
    Span<const MokNode>      nodes;
    Span<const u32>          roots;
    Span<const MokCollider>  colliders;
    Span<const point3>       collider_points;
    Span<const plane3>       collider_planes;
    const u8*                collider_edges = nullptr;
    u64                      collider_edges_size = 0; // bytes: two an edge
    Span<const u32>          collider_indices;

    // A hull collider's hull, in place.
    hull3 hull(const MokCollider& c) const {
        return hull3{collider_points.data + c.first_point, collider_planes.data + c.first_plane, collider_edges + (usize)c.first_edge * 2, c.point_count, c.plane_count, c.edge_count};
    }
    const char* str(u32 at) const { return at == kMokNone || at >= strings_size ? "" : strings + at; }
};

// False, with why, unless every bound holds: the header, the sections, every string, every
// primitive's vertices and indices (and each index below its vertex count), every material,
// mesh and parent reference, the tree acyclic, every collider's node, shape and ranges (a
// hull's edges and a mesh's indices each below its point count). `data` must be 16-aligned.
bool mok_read(const u8* data, usize size, MokView* out, const char** why);

// ---- writing (the cook) ---------------------------------------------------------------------

struct MokWriter {
    Array<char>         strings;
    Array<MokMesh>      meshes;
    Array<MokPrimitive> primitives;
    Array<MokVertex>    vertices;
    Array<u8>           indices;
    Array<MokMaterial>  materials;
    Array<MokNode>      nodes;
    Array<u32>          roots;
    Array<MokCollider>  colliders;
    Array<point3>       collider_points;
    Array<plane3>       collider_planes;
    Array<u8>           collider_edges;
    Array<u32>          collider_indices;

    void init(Allocator* a);
    void free();
    u32  add_string(const char* s); // its offset; equal strings are not merged (the order is the input's)
    // The file, appended to `out`.
    void write(Array<u8>& out) const;
};

// ---- vertex packing --------------------------------------------------------------------------

u16  mok_half(f32 v);                 // round to nearest even; overflow to infinity
f32  mok_half_to_float(u16 h);
void mok_oct_encode(vec3 n, i16 out[2]); // n unit length
vec3 mok_oct_decode(const i16 in[2]);

} // namespace kv
