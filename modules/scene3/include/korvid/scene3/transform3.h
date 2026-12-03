// Korvid scene3: the components. Transform3 is an entity's 3D placement in the world, and
// the engine keeps a previous-tick copy of it for interpolation, as it does Transform2's:
// a system teleports by writing the previous copy too. A ktable with Transform3, Local3
// and Parent (korvid/scene/parent.h) is a 3D child ktable: each tick "scene3.compose"
// (phase PostSim, paused ticks too, after scene.compose) writes every child's Transform3
// as its parent's composed with its Local3, parents first. A parent must have a
// Transform3: one with only a Transform2 makes the child an orphan, under Parent's policy.
#pragma once
#include "korvid/math/affine3.h"
#include "korvid/scene/parent.h"

namespace kv {

// Position, rotation (a unit quaternion) and scale, in the world.
typedef Placement3 Transform3;

inline Transform3 transform3_at(point3 position, quat rotation = quat{}, vec3 scale = vec3_one()) {
    return placement3_at(position, rotation, scale);
}

// The placement relative to the parent: position in the parent's rotated, scaled frame,
// rotation after the parent's, scale multiplied per axis. Spawned rows are zero, so pass a
// Local3 (scale 1, rotation the identity) when spawning a child.
struct Local3 {
    point3 position;
    quat   rotation;
    vec3   scale{1.0f, 1.0f, 1.0f};
};

inline Local3 local3_at(point3 position, quat rotation = quat{}, vec3 scale = vec3_one()) {
    Local3 l;
    l.position = position;
    l.rotation = rotation;
    l.scale    = scale;
    return l;
}

// The parent's world placement composed with the local one: what a child's Transform3
// becomes (placement3_compose, which says what happens to a non-uniform parent scale).
inline Transform3 transform3_compose(const Transform3& parent, const Local3& local) {
    return placement3_compose(parent, placement3_at(local.position, local.rotation, local.scale));
}

} // namespace kv
