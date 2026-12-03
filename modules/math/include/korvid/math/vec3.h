// Korvid math: 3D vectors and points, and vec4. As in 2D, point - point = vec,
// point + vec = point, and point + point does not compile. Right-handed, Y up, meters
// (docs/PRDs/3D-Roadmap.md, the conventions). Plain structs, free functions, header-only.
#pragma once
#include "korvid/math/vec2.h"

namespace kv {

struct vec3 {
    f32 x = 0.0f, y = 0.0f, z = 0.0f;
};

struct point3 {
    f32 x = 0.0f, y = 0.0f, z = 0.0f;
};

struct vec4 {
    f32 x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f;
};

// ---- vec3 ------------------------------------------------------------------
inline vec3 operator+(vec3 a, vec3 b) { return vec3{a.x + b.x, a.y + b.y, a.z + b.z}; }
inline vec3 operator-(vec3 a, vec3 b) { return vec3{a.x - b.x, a.y - b.y, a.z - b.z}; }
inline vec3 operator-(vec3 a)         { return vec3{-a.x, -a.y, -a.z}; }
inline vec3 operator*(vec3 a, f32 s)  { return vec3{a.x * s, a.y * s, a.z * s}; }
inline vec3 operator*(f32 s, vec3 a)  { return vec3{a.x * s, a.y * s, a.z * s}; }
inline vec3 operator*(vec3 a, vec3 b) { return vec3{a.x * b.x, a.y * b.y, a.z * b.z}; } // component-wise
inline vec3 operator/(vec3 a, f32 s)  { return vec3{a.x / s, a.y / s, a.z / s}; }
inline vec3& operator+=(vec3& a, vec3 b) { a.x += b.x; a.y += b.y; a.z += b.z; return a; }
inline vec3& operator-=(vec3& a, vec3 b) { a.x -= b.x; a.y -= b.y; a.z -= b.z; return a; }
inline vec3& operator*=(vec3& a, f32 s)  { a.x *= s; a.y *= s; a.z *= s; return a; }
inline bool operator==(vec3 a, vec3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
inline bool operator!=(vec3 a, vec3 b) { return !(a == b); }

inline f32  dot(vec3 a, vec3 b)   { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline vec3 cross(vec3 a, vec3 b) { return vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline f32  length_sq(vec3 a)     { return dot(a, a); }
inline f32  length(vec3 a)        { return sqrt(length_sq(a)); }
inline vec3 normalize(vec3 a) {
    f32 l = length(a);
    return l > 0.0f ? a / l : vec3{};
}
inline vec3 lerp(vec3 a, vec3 b, f32 t) { return a + (b - a) * t; }
inline vec3 vmin(vec3 a, vec3 b) { return vec3{a.x < b.x ? a.x : b.x, a.y < b.y ? a.y : b.y, a.z < b.z ? a.z : b.z}; }
inline vec3 vmax(vec3 a, vec3 b) { return vec3{a.x > b.x ? a.x : b.x, a.y > b.y ? a.y : b.y, a.z > b.z ? a.z : b.z}; }
inline vec3 vabs(vec3 a)         { return vec3{fabs(a.x), fabs(a.y), fabs(a.z)}; }

inline vec3 vec3_x() { return vec3{1.0f, 0.0f, 0.0f}; }
inline vec3 vec3_y() { return vec3{0.0f, 1.0f, 0.0f}; } // up
inline vec3 vec3_z() { return vec3{0.0f, 0.0f, 1.0f}; } // toward the viewer; a camera looks down -z
inline vec3 vec3_one() { return vec3{1.0f, 1.0f, 1.0f}; }

// ---- point3 ----------------------------------------------------------------
inline point3 operator+(point3 p, vec3 v) { return point3{p.x + v.x, p.y + v.y, p.z + v.z}; }
inline point3 operator+(vec3 v, point3 p) { return point3{p.x + v.x, p.y + v.y, p.z + v.z}; }
inline point3 operator-(point3 p, vec3 v) { return point3{p.x - v.x, p.y - v.y, p.z - v.z}; }
inline vec3   operator-(point3 a, point3 b) { return vec3{a.x - b.x, a.y - b.y, a.z - b.z}; }
inline point3& operator+=(point3& p, vec3 v) { p.x += v.x; p.y += v.y; p.z += v.z; return p; }
inline point3& operator-=(point3& p, vec3 v) { p.x -= v.x; p.y -= v.y; p.z -= v.z; return p; }
inline bool operator==(point3 a, point3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
inline bool operator!=(point3 a, point3 b) { return !(a == b); }

inline f32    distance(point3 a, point3 b)    { return length(a - b); }
inline point3 lerp(point3 a, point3 b, f32 t) { return a + (b - a) * t; }
inline point3 pmin(point3 a, point3 b) { return point3{a.x < b.x ? a.x : b.x, a.y < b.y ? a.y : b.y, a.z < b.z ? a.z : b.z}; }
inline point3 pmax(point3 a, point3 b) { return point3{a.x > b.x ? a.x : b.x, a.y > b.y ? a.y : b.y, a.z > b.z ? a.z : b.z}; }

inline vec3   as_vec(point3 p) { return vec3{p.x, p.y, p.z}; }
inline point3 as_point(vec3 v) { return point3{v.x, v.y, v.z}; }

// ---- vec4 ------------------------------------------------------------------
inline vec4 operator+(vec4 a, vec4 b) { return vec4{a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; }
inline vec4 operator-(vec4 a, vec4 b) { return vec4{a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; }
inline vec4 operator*(vec4 a, f32 s)  { return vec4{a.x * s, a.y * s, a.z * s, a.w * s}; }
inline bool operator==(vec4 a, vec4 b) { return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w; }
inline bool operator!=(vec4 a, vec4 b) { return !(a == b); }
inline f32  dot(vec4 a, vec4 b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
inline vec4 lerp(vec4 a, vec4 b, f32 t) { return a + (b - a) * t; }

inline vec4 vec4_of(vec3 v, f32 w)   { return vec4{v.x, v.y, v.z, w}; }
inline vec4 vec4_of(point3 p)        { return vec4{p.x, p.y, p.z, 1.0f}; }
inline vec3 xyz(vec4 v)              { return vec3{v.x, v.y, v.z}; }

// ---- comparison ------------------------------------------------------------
inline bool nearly(vec3 a, vec3 b, f32 eps = 1e-5f) { return nearly(a.x, b.x, eps) && nearly(a.y, b.y, eps) && nearly(a.z, b.z, eps); }
inline bool nearly(point3 a, point3 b, f32 eps = 1e-5f) { return nearly(a.x, b.x, eps) && nearly(a.y, b.y, eps) && nearly(a.z, b.z, eps); }
inline bool nearly(vec4 a, vec4 b, f32 eps = 1e-5f) {
    return nearly(a.x, b.x, eps) && nearly(a.y, b.y, eps) && nearly(a.z, b.z, eps) && nearly(a.w, b.w, eps);
}

} // namespace kv
