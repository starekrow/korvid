// Korvid model3: a cooked model (.mok) made into the renderer's meshes, materials and textures,
// and placed. model3_build works on bytes and needs no engine; model3_load is the asset layer,
// which reads the .mok and its textures through the asset module and builds once they are in.
//
// A model is nodes (names, local placements, glTF extras), each with a mesh or none; a mesh is
// primitives, each with its material. Spawned, every node is a row (Transform3, Local3, Parent,
// Mesh3 with no mesh) and every primitive a row under its node (Local3 the identity, Mesh3 its
// mesh and material), all under one root row placed where asked, so scene3 composes them and
// mesh3 draws them.
//
// A model's colliders (what the cook found by convention: a `*_col` node, a `collider`
// property) are read into Model3::colliders as plain records and nothing is made of them
// here: a game or level3 turns them into rows or static collision, and viewer3 draws them.
//
// Skins and clips (3D slice 4) are read as plain records too: a skin's joints (node
// indices) and inverse binds, a node's skin, and the clips' tracks and keys, which anim3
// samples. Spawning a skinned model spawns its nodes, the joints among them, as any other;
// what poses them is anim3's.
#pragma once
#include "korvid/core/array.h"
#include "korvid/core/name.h"
#include "korvid/math/math3.h"
#include "korvid/render/types3.h"

namespace kv {

struct Renderer;
struct Engine;
struct KTable;
struct TickContext;

struct Model3Node {
    Name       name;
    u32        parent = 0xFFFFFFFFu; // a node index, or none
    u32        first_primitive = 0, primitive_count = 0; // into Model3::primitives
    Placement3 local;
    const char* extras = "";        // its glTF extras as JSON text, "" for none (in the model's bytes, or a copy)
    u32        skin = 0xFFFFFFFFu;  // the skin that draws its mesh, or none
};

// A skin: its joints (node indices) and their inverse binds, from `first_joint` in
// Model3::skin_joints and Model3::inverse_binds alike.
struct Model3Skin {
    Name name;
    u32  first_joint = 0, joint_count = 0;
};

enum class Model3Channel : u8 { Translation, Rotation, Scale };

// A track: one node's channel by keys, step or linear. Its times are from `first_key` in
// Model3::key_times; its values from `first_value` in Model3::key_values, three floats a
// key (four, x y z w, for a rotation). `node` is none when the clip names a node the
// model does not have.
struct Model3Track {
    u32           node = 0xFFFFFFFFu;
    Name          node_name;
    Model3Channel channel = Model3Channel::Translation;
    bool          step = false;
    u32           first_key = 0, key_count = 0, first_value = 0;
};

struct Model3Clip {
    Name name;
    f32  duration = 0.0f; // seconds
    u32  first_track = 0, track_count = 0;
};

struct Model3Primitive {
    Handle  mesh;      // render3's
    Handle  material;  // render3's
    aabb3   box;       // in its node's space
    bool    skinned = false; // its mesh has a skin stream: drawn by its node's skin's pose, at the
                             // model's root (its box is in the model's space, not its node's)
};

enum class Model3ColliderShape : u8 { Hull, Mesh, Box, Sphere, Capsule };

// A collider, in the space of the node it belongs to (the model's own for node none).
struct Model3Collider {
    Name                name;           // the collider node's
    u32                 node = 0xFFFFFFFFu; // a node index, or none: the model's
    Model3ColliderShape shape = Model3ColliderShape::Hull;
    u32                 layer = 1;      // bits, as a Collider3's
    u32                 surface = 0;    // the game's word
    point3              a, b;           // Box, Sphere: the center in `a`; Capsule: the segment's ends
    quat                rotation;       // Box
    vec3                half;           // Box
    f32                 radius = 0.0f;  // Sphere, Capsule
    hull3               hull;           // Hull: its points, planes and edges, in the model's arrays
    Span<const point3>  points;         // Mesh: its vertices,
    Span<const u32>     indices;        // and three indices a triangle
};

struct Model3 {
    Array<Model3Node>      nodes;
    Array<Model3Primitive> primitives;
    Array<u32>             roots;
    Array<Model3Collider>  colliders;
    Array<point3>          collider_points;  // what the colliders point into
    Array<plane3>          collider_planes;
    Array<u8>              collider_edges;
    Array<u32>             collider_indices;
    Array<Model3Skin>      skins;
    Array<u32>             skin_joints;   // node indices
    Array<affine3>         inverse_binds; // beside skin_joints
    Array<Model3Clip>      clips;
    Array<Model3Track>     tracks;
    Array<f32>             key_times, key_values;
    Array<Handle>          meshes, materials, textures; // what it made, to destroy
    Array<char>            strings; // the extras' text
    aabb3                  box;     // every primitive's box at its node's world placement, the model at the origin
    bool                   ok = false;
};

// Reads a texture's cooked bytes by its asset path; false when there are none. The bytes are
// the callee's: valid until the next call.
using Model3ReadFn = bool (*)(void* user, const char* asset_path, const u8** data, usize* size);

// Builds `out` from a .mok's bytes (16-aligned): its textures through `read`, then its
// materials and meshes. False with `why` when the .mok is refused; a texture that will not read
// is left out (its map draws white), logged once. Frees what `out` held before.
bool model3_build(Renderer* r, const u8* mok, usize size, Model3ReadFn read, void* user, Model3& out, const char** why);
void model3_free(Renderer* r, Model3& m);

// Each primitive's world placement, the model at `at`: what a program outside the schedule
// hands render3 as Mesh3Deltas (the gallery). (mesh, material, placement) per primitive.
struct Model3Instance { Handle mesh, material; Placement3 placement; };
void model3_instances(const Model3& m, const Placement3& at, Array<Model3Instance>& out);

// A node and a clip by name; none (0xFFFFFFFF) when the model has none of that name.
u32 model3_node_find(const Model3& m, Name name);
u32 model3_clip_find(const Model3& m, Name name);

// Each node's world placement, the model at `at`, into `out` (cleared first), by node index.
void model3_node_placements(const Model3& m, const Placement3& at, Array<Placement3>& out);

// A hull, box, sphere or capsule collider as a collision shape (korvid/math/collide3.h),
// placed by `node`: its node's world placement (model3_node_placements), or the model's
// for a collider of no node. The placement's scale is not applied: a collider's sizes are
// meters as cooked, as a Collider3's are. A hull's shape points at the model's arrays.
// Returns: false for a mesh collider, which is triangles and no one convex shape.
bool model3_collider_convex(const Model3Collider& c, const Placement3& node, convex3* out);

// Rows in `table` (Transform3, Local3, Parent, Mesh3): a root at `at`, the nodes under it, the
// primitives under their nodes; a skinned one under the root, where glTF draws it (its node's
// placement does not move a skinned mesh). A skinned primitive's row gets a Skin3 naming the root and
// its node when the table has the column: an Animator3 on the root (anim3) poses it. The root's handle, null when the table is full or the model not
// built. Call from a system that holds the write on the table. `nodes`, if given (m.nodes.len
// of them), gets each node's row by node index, null for one the table had no room for.
Handle model3_spawn(KTable& table, const Model3& m, const Placement3& at, Handle* nodes = nullptr);

// A node's row by name (3D slice 4): from the rows model3_spawn gave `nodes`, for what a game
// parents to a node of the model that is not a joint (a joint's row is not moved by the pose:
// hang a row at a joint with anim3's Socket3). Null when the model has no node of that name.
Handle model3_node(const Model3& m, const Handle* nodes, Name name);

// ---- the asset layer ------------------------------------------------------------------------

enum class Model3State : u8 { Pending, Ready, Failed };

struct Model3Asset {
    Model3State state = Model3State::Pending;
    Model3      model;      // once Ready
    u32         generation = 0; // times built again from a changed file
};

// The model at `path` (an asset path: "samples3/MetalRoughSpheres/MetalRoughSpheres.mok"); the
// same path is the same handle. Built on the main thread once its bytes and its textures are in.
Handle             model3_load(Engine& e, const char* path);
const Model3Asset* model3_asset(Engine& e, Handle model);

} // namespace kv
