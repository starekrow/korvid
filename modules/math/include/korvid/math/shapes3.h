// Korvid math: 3D shapes and the tests between them that the renderer's cull and the
// picking need: planes, rays, boxes, spheres and frustums. Collision (3D slice 3) adds its
// own tests beside these.
#pragma once
#include "korvid/math/affine3.h"

namespace kv {

// The points p with dot(n, p) + d == 0; dot(n, p) + d > 0 is in front. n is unit length
// for the distances to be distances.
struct plane3 {
    vec3 n{0.0f, 1.0f, 0.0f};
    f32  d = 0.0f;
};

struct ray3 {
    point3 origin;
    vec3   dir{0.0f, 0.0f, -1.0f}; // need not be unit; t is in multiples of it
};

struct aabb3 {
    point3 min, max;
};

struct sphere3 {
    point3 center;
    f32    radius = 0.0f;
};

// Six planes facing in: left, right, bottom, top, near, far. A far plane at infinity has a
// zero normal and a positive d: everything is in front of it.
struct frustum3 {
    plane3 planes[6];
};

// ---- planes and rays ------------------------------------------------------------
inline plane3 plane3_from_point(vec3 n, point3 p) {
    vec3 u = normalize(n);
    return plane3{u, -dot(u, as_vec(p))};
}
inline f32    plane3_distance(const plane3& pl, point3 p) { return dot(pl.n, as_vec(p)) + pl.d; }
inline point3 ray3_at(const ray3& r, f32 t) { return r.origin + r.dir * t; }

// Where the ray meets the plane, as t >= 0 in *t. False if parallel or behind the origin.
bool ray3_plane(const ray3& r, const plane3& pl, f32* t);
// Where the ray enters the box, as t >= 0 in *t (0 when it starts inside). False if it
// misses.
bool ray3_aabb(const ray3& r, const aabb3& b, f32* t);

// ---- boxes and spheres -----------------------------------------------------------
inline aabb3  aabb3_empty() { return aabb3{point3{KV_INF, KV_INF, KV_INF}, point3{-KV_INF, -KV_INF, -KV_INF}}; }
inline aabb3  aabb3_grow(const aabb3& b, point3 p) { return aabb3{pmin(b.min, p), pmax(b.max, p)}; }
inline point3 aabb3_center(const aabb3& b) { return lerp(b.min, b.max, 0.5f); }
inline vec3   aabb3_extents(const aabb3& b) { return (b.max - b.min) * 0.5f; } // half sizes
inline bool   aabb3_valid(const aabb3& b) { return b.min.x <= b.max.x && b.min.y <= b.max.y && b.min.z <= b.max.z; }
inline bool   aabb3_contains(const aabb3& b, point3 p) {
    return p.x >= b.min.x && p.y >= b.min.y && p.z >= b.min.z && p.x <= b.max.x && p.y <= b.max.y && p.z <= b.max.z;
}
inline bool aabb3_overlaps(const aabb3& a, const aabb3& b) {
    return a.min.x <= b.max.x && b.min.x <= a.max.x && a.min.y <= b.max.y && b.min.y <= a.max.y &&
           a.min.z <= b.max.z && b.min.z <= a.max.z;
}
// The box around the transformed box (Arvo's method: exact for the corners).
aabb3 aabb3_transform(const affine3& m, const aabb3& b);

// The sphere around the box: its center, out to the corners.
inline sphere3 sphere3_of(const aabb3& b) { return sphere3{aabb3_center(b), length(aabb3_extents(b))}; }
// The sphere around the transformed sphere: the largest axis scale stretches it.
sphere3 sphere3_transform(const affine3& m, const sphere3& s);

// ---- frustums --------------------------------------------------------------------
// The frustum of a view-projection matrix (projection * view) in this module's clip space:
// x and y in [-w, w], depth in [0, w] (reverse-Z: near at w, far at 0). The planes are
// in the space the matrix maps from (world, for projection * view), normalized.
frustum3 frustum3_of(const mat4& view_proj);
// False only when the sphere is wholly outside one plane: a conservative cull.
bool frustum3_sphere(const frustum3& f, const sphere3& s);
bool frustum3_aabb(const frustum3& f, const aabb3& b);

} // namespace kv
