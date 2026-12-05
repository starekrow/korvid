// Korvid mesh3: the component. A row with Transform3 (scene3) and Mesh3 is drawn as an
// instance of `mesh` with `material`, by views whose mask shares a bit with `view_mask`.
// The handles are render3's (renderer3_mesh_create, renderer3_material_create): a null or
// stale material draws with the default, a null or stale mesh draws nothing.
#pragma once
#include "korvid/core/handle.h"
#include "korvid/scene3/transform3.h"

namespace kv {

struct Mesh3 {
    Handle mesh;
    Handle material;
    u32    view_mask = 0xFFFFFFFFu;
};

// A blended mesh's sort point moved `meters` toward the camera (3D slice 5), beside its Mesh3:
// the candle in a glass case drawn after the case, the case's own blended faces before a pane
// in front of it. Nothing for a mesh that does not blend. A component of its own, so a game
// that never sets it hashes and saves what it did.
struct SortBias3 {
    f32 meters = 0.0f;
};

// A mesh that takes no decals (3D slice 5), beside its Mesh3 while `on` is not 0: a body
// standing in its own blob shadow, a character walking through a scorch mark. Render3 keeps it
// out of the decals by the stencil beside the depth (where the device has one). A component of its
// own, as SortBias3 is.
struct NoDecals3 {
    u32 on = 1;
};

// A skinned primitive's pose (3D slice 4), beside its Mesh3: the entity whose palette draws
// it (the one with the model's Animator3) and the model node it belongs to. model3_spawn
// writes it on a skinned model's primitive rows when the ktable has the column; anim3 sets
// the palettes every frame. Without one, or with none set, the mesh is drawn as cooked.
struct Skin3 {
    Handle owner;
    u32    node = 0xFFFFFFFFu;
};

inline Mesh3 mesh3_of(Handle mesh, Handle material = Handle{}, u32 view_mask = 0xFFFFFFFFu) {
    Mesh3 m;
    m.mesh = mesh;
    m.material = material;
    m.view_mask = view_mask;
    return m;
}

} // namespace kv
