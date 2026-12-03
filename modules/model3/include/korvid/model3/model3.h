// Korvid model3: a cooked model (.mok) made into the renderer's meshes, materials and textures,
// and placed. model3_build works on bytes and needs no engine; model3_load is the asset layer,
// which reads the .mok and its textures through the asset module and builds once they are in.
//
// A model is nodes (names, local placements, glTF extras), each with a mesh or none; a mesh is
// primitives, each with its material. Spawned, every node is a row (Transform3, Local3, Parent,
// Mesh3 with no mesh) and every primitive a row under its node (Local3 the identity, Mesh3 its
// mesh and material), all under one root row placed where asked, so scene3 composes them and
// mesh3 draws them.
#pragma once
#include "korvid/core/array.h"
#include "korvid/core/name.h"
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
};

struct Model3Primitive {
    Handle  mesh;      // render3's
    Handle  material;  // render3's
    aabb3   box;       // in its node's space
};

struct Model3 {
    Array<Model3Node>      nodes;
    Array<Model3Primitive> primitives;
    Array<u32>             roots;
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

// Rows in `table` (Transform3, Local3, Parent, Mesh3): a root at `at`, the nodes under it, the
// primitives under their nodes. The root's handle, null when the table is full or the model not
// built. Call from a system that holds the write on the table.
Handle model3_spawn(KTable& table, const Model3& m, const Placement3& at);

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
