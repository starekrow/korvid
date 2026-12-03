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

inline Mesh3 mesh3_of(Handle mesh, Handle material = Handle{}, u32 view_mask = 0xFFFFFFFFu) {
    Mesh3 m;
    m.mesh = mesh;
    m.material = material;
    m.view_mask = view_mask;
    return m;
}

} // namespace kv
