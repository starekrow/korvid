// Korvid math: unit quaternions for rotation. (q * r) rotates by r first, then q, as the
// matrices do. Angles are radians, counter-clockwise looking down the axis toward the
// origin (the right-hand rule).
#pragma once
#include "korvid/math/mat.h"

namespace kv {

struct quat {
    f32 x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f; // identity by default
};

// Named Euler angles, applied roll (about z), then pitch (about x), then yaw (about y):
// a Y-up camera's or character's heading, tilt and lean. Positive pitch looks up.
struct euler3 {
    f32 yaw = 0.0f, pitch = 0.0f, roll = 0.0f;
};

inline quat quat_identity() { return quat{}; }
inline bool operator==(quat a, quat b) { return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w; }
inline bool operator!=(quat a, quat b) { return !(a == b); }
inline f32  dot(quat a, quat b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
inline quat conjugate(quat q) { return quat{-q.x, -q.y, -q.z, q.w}; } // the inverse of a unit quaternion
inline quat operator-(quat q) { return quat{-q.x, -q.y, -q.z, -q.w}; } // the same rotation

// Hamilton product: a * b applies b first.
inline quat operator*(quat a, quat b) {
    return quat{a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

// A zero quaternion normalizes to the identity.
inline quat normalize(quat q) {
    f32 l = sqrt(dot(q, q));
    if (!(l > 0.0f)) return quat{};
    f32 il = 1.0f / l;
    return quat{q.x * il, q.y * il, q.z * il, q.w * il};
}

// `axis` need not be unit length; a zero axis gives the identity.
quat quat_axis_angle(vec3 axis, f32 radians);
quat quat_from_euler(euler3 e);
euler3 quat_to_euler(quat q);

// Rotates v by the unit quaternion q.
inline vec3 rotate(quat q, vec3 v) {
    vec3 u{q.x, q.y, q.z};
    vec3 t = cross(u, v) * 2.0f;
    return v + t * q.w + cross(u, t);
}

mat3 quat_to_mat3(quat q);
quat quat_from_mat3(const mat3& m); // m a rotation (orthonormal, determinant 1)

// Interpolation, both along the shorter way round. slerp turns at a constant rate; nlerp
// is a normalized lerp, cheaper and close to slerp over small angles (one tick's turn),
// what the renderer interpolates with.
quat quat_slerp(quat a, quat b, f32 t);
inline quat quat_nlerp(quat a, quat b, f32 t) {
    f32 s = dot(a, b) < 0.0f ? -1.0f : 1.0f;
    return normalize(quat{a.x + (b.x * s - a.x) * t, a.y + (b.y * s - a.y) * t, a.z + (b.z * s - a.z) * t,
                          a.w + (b.w * s - a.w) * t});
}

// The rotation that turns -z toward `forward` with +y as near `up` as it can be: how a
// camera, or anything that looks the way a camera does, faces a direction. A zero forward
// gives the identity; a forward along `up` picks another up.
quat quat_look_rotation(vec3 forward, vec3 up = vec3_y());

// The same rotation (q and -q are one rotation), within eps.
inline bool nearly(quat a, quat b, f32 eps = 1e-5f) {
    if (dot(a, b) < 0.0f) b = -b;
    return nearly(a.x, b.x, eps) && nearly(a.y, b.y, eps) && nearly(a.z, b.z, eps) && nearly(a.w, b.w, eps);
}

} // namespace kv
