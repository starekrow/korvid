// Korvid math: the 3D affine transform (a 3x4 matrix: a linear part, rotation and scale,
// then a translation) and the 3D placement the sim stores, Placement3: position, rotation,
// scale. scene3 and render3 share it without depending on each other.
#pragma once
#include "korvid/math/quat.h"

namespace kv {

struct affine3 {
    mat3 m;    // rotation and scale: column i is where the i axis goes
    vec3 t;    // translation
};

inline affine3 affine3_identity() { return affine3{}; }
inline point3  transform_point(const affine3& a, point3 p) { return as_point(a.m * as_vec(p) + a.t); }
inline vec3    transform_vec(const affine3& a, vec3 v)     { return a.m * v; }
inline point3  operator*(const affine3& a, point3 p) { return transform_point(a, p); }
inline vec3    operator*(const affine3& a, vec3 v)   { return transform_vec(a, v); }
// (a * b) applies b first.
inline affine3 operator*(const affine3& a, const affine3& b) { return affine3{a.m * b.m, a.m * b.t + a.t}; }
// A singular input returns the identity.
inline affine3 inverse(const affine3& a) {
    if (determinant(a.m) == 0.0f) return affine3{};
    mat3 im = inverse(a.m);
    return affine3{im, -(im * a.t)};
}
inline mat4 mat4_of(const affine3& a) { return mat4_from_mat3(a.m, a.t); }
inline affine3 affine3_of(const mat4& m) { return affine3{mat3_of(m), xyz(m.w)}; } // drops the bottom row
inline bool nearly(const affine3& a, const affine3& b, f32 eps = 1e-5f) { return nearly(a.m, b.m, eps) && nearly(a.t, b.t, eps); }

// ---- Placement3 -------------------------------------------------------------

struct Placement3 {
    point3 position;
    quat   rotation;       // unit
    vec3   scale{1.0f, 1.0f, 1.0f};
};

inline Placement3 placement3_at(point3 position, quat rotation = quat{}, vec3 scale = vec3_one()) {
    Placement3 p;
    p.position = position;
    p.rotation = rotation;
    p.scale    = scale;
    return p;
}

// Translate * Rotate * Scale: scale first, then rotate, then move.
inline affine3 affine3_trs(const Placement3& p) {
    mat3 r = quat_to_mat3(p.rotation);
    return affine3{mat3{r.x * p.scale.x, r.y * p.scale.y, r.z * p.scale.z}, as_vec(p.position)};
}
inline mat4 mat4_trs(const Placement3& p) { return mat4_of(affine3_trs(p)); }

// Per field: position and scale linearly, rotation by nlerp (the shorter way). What the
// renderer interpolates with between ticks; for constant-rate turning, quat_slerp.
inline Placement3 lerp(const Placement3& a, const Placement3& b, f32 t) {
    Placement3 r;
    r.position = lerp(a.position, b.position, t);
    r.rotation = quat_nlerp(a.rotation, b.rotation, t);
    r.scale    = lerp(a.scale, b.scale, t);
    return r;
}

inline bool operator==(const Placement3& a, const Placement3& b) {
    return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale;
}
inline bool operator!=(const Placement3& a, const Placement3& b) { return !(a == b); }
inline bool nearly(const Placement3& a, const Placement3& b, f32 eps = 1e-5f) {
    return nearly(a.position, b.position, eps) && nearly(a.rotation, b.rotation, eps) && nearly(a.scale, b.scale, eps);
}

// parent composed with local, as glTF composes nodes: the local position is moved by the
// parent's scale, rotation and position; rotations multiply; scales multiply per axis.
// Under a rotated parent with a non-uniform scale the true product shears, which a
// placement cannot hold: the result keeps the parent's scale along the child's own axes.
inline Placement3 placement3_compose(const Placement3& parent, const Placement3& local) {
    Placement3 w;
    w.position = parent.position + rotate(parent.rotation, parent.scale * as_vec(local.position));
    w.rotation = normalize(parent.rotation * local.rotation);
    w.scale    = parent.scale * local.scale;
    return w;
}

// A matrix as position, rotation and scale (for an importer's node matrices). The scale
// is the columns' lengths, the first negated when the matrix mirrors; shear is lost.
Placement3 placement3_decompose(const mat4& m);

} // namespace kv
