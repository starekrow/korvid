// Korvid math: 3x3 and 4x4 matrices, column-major as the shaders read them: each column is
// one vector, the columns are consecutive in memory, and (m * n) applies n first. Also the
// projections, which target the clip space the renderer's 2D path does (ortho2d): x right,
// y down (Vulkan's; the Metal and D3D12 backends flip it as they flip ortho2d), and depth 0
// to 1, reversed: the near plane is 1, the far plane (or infinity) is 0.
#pragma once
#include "korvid/math/vec3.h"

namespace kv {

struct mat3 {
    vec3 x{1.0f, 0.0f, 0.0f}; // first column: where the x axis goes
    vec3 y{0.0f, 1.0f, 0.0f};
    vec3 z{0.0f, 0.0f, 1.0f};
};

struct mat4 {
    vec4 x{1.0f, 0.0f, 0.0f, 0.0f};
    vec4 y{0.0f, 1.0f, 0.0f, 0.0f};
    vec4 z{0.0f, 0.0f, 1.0f, 0.0f};
    vec4 w{0.0f, 0.0f, 0.0f, 1.0f}; // the translation, for an affine one
};

// ---- mat3 ------------------------------------------------------------------
inline mat3 mat3_identity() { return mat3{}; }
inline mat3 mat3_scale(vec3 s) { return mat3{vec3{s.x, 0, 0}, vec3{0, s.y, 0}, vec3{0, 0, s.z}}; }
inline vec3 operator*(const mat3& m, vec3 v) { return m.x * v.x + m.y * v.y + m.z * v.z; }
inline mat3 operator*(const mat3& m, const mat3& n) { return mat3{m * n.x, m * n.y, m * n.z}; }
inline mat3 transpose(const mat3& m) {
    return mat3{vec3{m.x.x, m.y.x, m.z.x}, vec3{m.x.y, m.y.y, m.z.y}, vec3{m.x.z, m.y.z, m.z.z}};
}
inline f32 determinant(const mat3& m) { return dot(m.x, cross(m.y, m.z)); }
// A singular input returns the identity.
inline mat3 inverse(const mat3& m) {
    vec3 a = cross(m.y, m.z), b = cross(m.z, m.x), c = cross(m.x, m.y);
    f32 det = dot(m.x, a);
    if (det == 0.0f) return mat3{};
    f32 id = 1.0f / det;
    return transpose(mat3{a * id, b * id, c * id});
}
inline bool operator==(const mat3& m, const mat3& n) { return m.x == n.x && m.y == n.y && m.z == n.z; }
inline bool nearly(const mat3& m, const mat3& n, f32 eps = 1e-5f) { return nearly(m.x, n.x, eps) && nearly(m.y, n.y, eps) && nearly(m.z, n.z, eps); }

// ---- mat4 ------------------------------------------------------------------
inline mat4 mat4_identity() { return mat4{}; }
inline mat4 mat4_translate(vec3 t) { mat4 m; m.w = vec4{t.x, t.y, t.z, 1.0f}; return m; }
inline mat4 mat4_from_mat3(const mat3& r, vec3 t = vec3{}) {
    return mat4{vec4_of(r.x, 0.0f), vec4_of(r.y, 0.0f), vec4_of(r.z, 0.0f), vec4{t.x, t.y, t.z, 1.0f}};
}
inline mat3 mat3_of(const mat4& m) { return mat3{xyz(m.x), xyz(m.y), xyz(m.z)}; }

inline vec4 operator*(const mat4& m, vec4 v) { return m.x * v.x + m.y * v.y + m.z * v.z + m.w * v.w; }
inline mat4 operator*(const mat4& m, const mat4& n) { return mat4{m * n.x, m * n.y, m * n.z, m * n.w}; }
// The affine part only: no divide by w. For a projection, use m * vec4_of(p) and divide.
inline point3 transform_point(const mat4& m, point3 p) { return as_point(xyz(m * vec4_of(p))); }
inline vec3   transform_vec(const mat4& m, vec3 v)     { return xyz(m * vec4_of(v, 0.0f)); }

inline mat4 transpose(const mat4& m) {
    return mat4{vec4{m.x.x, m.y.x, m.z.x, m.w.x}, vec4{m.x.y, m.y.y, m.z.y, m.w.y},
                vec4{m.x.z, m.y.z, m.z.z, m.w.z}, vec4{m.x.w, m.y.w, m.z.w, m.w.w}};
}
f32  determinant(const mat4& m);
mat4 inverse(const mat4& m); // general; a singular input returns the identity

inline bool operator==(const mat4& m, const mat4& n) { return m.x == n.x && m.y == n.y && m.z == n.z && m.w == n.w; }
inline bool nearly(const mat4& m, const mat4& n, f32 eps = 1e-5f) {
    return nearly(m.x, n.x, eps) && nearly(m.y, n.y, eps) && nearly(m.z, n.z, eps) && nearly(m.w, n.w, eps);
}

// ---- projections and views -------------------------------------------------
// A right-handed view space looks down -z with +y up. The projections map it to clip space
// with reverse-Z: depth 1 at the near plane, 0 at the far one.

// Perspective by the vertical field of view (radians) and width / height. far <= 0 (or
// infinite) puts the far plane at infinity: depth is near / distance, which a float depth
// buffer keeps precise all the way out.
mat4 mat4_perspective(f32 fov_y, f32 aspect, f32 near_z, f32 far_z = 0.0f);
// Orthographic by the view's height in world units and width / height; near and far are
// distances in front of the camera.
mat4 mat4_ortho(f32 height, f32 aspect, f32 near_z, f32 far_z);
// The view matrix (world to view) of an eye at `eye` looking at `target`, `up` as near
// +y as it can be. Degenerate input (target at the eye, up along the view) gives a view
// that still has three orthonormal axes.
mat4 mat4_look_at(point3 eye, point3 target, vec3 up = vec3_y());

} // namespace kv
