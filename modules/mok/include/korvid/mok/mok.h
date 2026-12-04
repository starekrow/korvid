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
//
// Skins and clips (3D slice 4, version 3). A skin is its joints (nodes, at most 240) and
// each joint's inverse bind; a node that draws a skinned mesh names its skin. A skinned
// primitive has a second stream beside its vertices, a MokSkinVertex each: four joints (into
// its skin's joints) and four weights summing to 255. A clip is a name, a length and tracks;
// a track moves one node's translation, rotation or scale by keys, step or linear, and names
// its node by index and by name, so a file of clips and a skeleton with no mesh can be bound
// to another model's nodes by their names. Rotation keys are unit quaternions (x, y, z, w),
// each in the same hemisphere as the one before. The skin and clip sections are written only
// when a model has them.
#pragma once
#include "korvid/core/array.h"
#include "korvid/math/math3.h"

namespace kv {

constexpr u32 kMokMagic   = 0x4B4F4D4Bu; // "KMOK"
constexpr u32 kMokVersion = 3; // 2: colliders; 3: skins and clips
constexpr u32 kMokNone    = 0xFFFFFFFFu;

enum class MokSection : u32 {
    Strings = 1, Meshes, Primitives, Vertices, Indices, Materials, Nodes, Roots,
    Colliders, ColliderPoints, ColliderPlanes, ColliderEdges, ColliderIndices,
    Skins, SkinJoints, InverseBinds, SkinVertices, Clips, Tracks, KeyTimes, KeyValues,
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
    u32 first_skin_vertex; // with kMokHasSkin: its MokSkinVertex stream's first, vertex_count of them
    u32 pad[2];
};
enum MokPrimitiveFlags : u32 { kMokHasTangents = 1, kMokHasColors = 2, kMokHasUv1 = 4, kMokHasSkin = 8 };

// A skinned vertex's joints and weights, beside its MokVertex.
struct MokSkinVertex {
    u8 joints[4];  // into its node's skin's joints
    u8 weights[4]; // unorm; they sum to 255
};
static_assert(sizeof(MokSkinVertex) == 8, "the skin stream's vertex");

// The most joints a skin has (3D roadmap: 240, the rest of 256 kept for effects to come).
constexpr u32 kMokMaxJoints = 240;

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
    u32 skin = kMokNone; // skin index, or kMokNone: its mesh drawn by this skin's pose
    u32 pad = 0;
};
static_assert(sizeof(MokNode) == 64, "the node record");
static_assert(sizeof(affine3) == 48, "an inverse bind: three columns, then the translation");

struct MokSkin {
    u32 name;            // string offset, or kMokNone
    u32 first_joint, joint_count; // into the skin joints (node indices) and the inverse binds alike
    u32 skeleton;        // glTF's common root of the joints, or kMokNone
};

enum class MokChannel : u32 { Translation, Rotation, Scale };
enum class MokInterp : u32 { Step, Linear };

struct MokClip {
    u32 name;            // string offset
    f32 duration;        // seconds: its last key's time
    u32 first_track, track_count;
};

struct MokTrack {
    u32 node;            // node index, or kMokNone in a file of clips bound by name
    u32 node_name;       // string offset of the node's name
    u32 channel;         // MokChannel
    u32 interp;          // MokInterp
    u32 first_key, key_count;   // into the key times
    u32 first_value;     // into the key values: key_count * 3 floats, or * 4 for rotation
    u32 pad;
};
static_assert(sizeof(MokTrack) == 32, "the track record");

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
    Span<const MokSkin>       skins;
    Span<const u32>           skin_joints;   // node indices
    Span<const affine3>       inverse_binds; // a joint's, beside it in skin_joints
    Span<const MokSkinVertex> skin_vertices;
    Span<const MokClip>       clips;
    Span<const MokTrack>      tracks;
    Span<const f32>           key_times;
    Span<const f32>           key_values;

    // A hull collider's hull, in place.
    hull3 hull(const MokCollider& c) const {
        return hull3{collider_points.data + c.first_point, collider_planes.data + c.first_plane, collider_edges + (usize)c.first_edge * 2, c.point_count, c.plane_count, c.edge_count};
    }
    const char* str(u32 at) const { return at == kMokNone || at >= strings_size ? "" : strings + at; }
};

// False, with why, unless every bound holds: the header, the sections, every string, every
// primitive's vertices and indices (and each index below its vertex count), every material,
// mesh and parent reference, the tree acyclic, every collider's node, shape and ranges (a
// hull's edges and a mesh's indices each below its point count), every skin's joints (nodes,
// at most 240) and every skinned primitive's stream (its joints below its skin's count, its
// weights summing to 255, under a node with a skin), every clip's tracks and keys (times
// finite, from 0, never going back; rotations unit). `data` must be 16-aligned.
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
    Array<MokSkin>       skins;
    Array<u32>           skin_joints;
    Array<affine3>       inverse_binds;
    Array<MokSkinVertex> skin_vertices;
    Array<MokClip>       clips;
    Array<MokTrack>      tracks;
    Array<f32>           key_times;
    Array<f32>           key_values;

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
