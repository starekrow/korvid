// The 3D math that is too long to inline: the 4x4 inverse, the projections, quaternion
// conversions, slerp, decomposition, and the shapes' tests. Everything goes through kv's
// scalar functions, so a composition in the sim gives the same bits on every platform.
#include "korvid/math/shapes3.h"

namespace kv {

// ---- mat4 ---------------------------------------------------------------------------

namespace {

// The cofactor expansion on the 16 floats (column-major; the formula is the same either
// way, since the inverse of the transpose is the transpose of the inverse). inv gets the
// adjugate; the return is the determinant.
f32 adjugate(const mat4& mm, f32 inv[16]) {
    const f32 m[16] = {mm.x.x, mm.x.y, mm.x.z, mm.x.w, mm.y.x, mm.y.y, mm.y.z, mm.y.w,
                       mm.z.x, mm.z.y, mm.z.z, mm.z.w, mm.w.x, mm.w.y, mm.w.z, mm.w.w};
    inv[0]  =  m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4]  = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8]  =  m[4] * m[9]  * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9]  * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1]  = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5]  =  m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9]  = -m[0] * m[9]  * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] =  m[0] * m[9]  * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2]  =  m[1] * m[6]  * m[15] - m[1] * m[7]  * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7]  - m[13] * m[3] * m[6];
    inv[6]  = -m[0] * m[6]  * m[15] + m[0] * m[7]  * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7]  + m[12] * m[3] * m[6];
    inv[10] =  m[0] * m[5]  * m[15] - m[0] * m[7]  * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7]  - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5]  * m[14] + m[0] * m[6]  * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6]  + m[12] * m[2] * m[5];
    inv[3]  = -m[1] * m[6]  * m[11] + m[1] * m[7]  * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9]  * m[2] * m[7]  + m[9]  * m[3] * m[6];
    inv[7]  =  m[0] * m[6]  * m[11] - m[0] * m[7]  * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8]  * m[2] * m[7]  - m[8]  * m[3] * m[6];
    inv[11] = -m[0] * m[5]  * m[11] + m[0] * m[7]  * m[9]  + m[4] * m[1] * m[11] - m[4] * m[3] * m[9]  - m[8]  * m[1] * m[7]  + m[8]  * m[3] * m[5];
    inv[15] =  m[0] * m[5]  * m[10] - m[0] * m[6]  * m[9]  - m[4] * m[1] * m[10] + m[4] * m[2] * m[9]  + m[8]  * m[1] * m[6]  - m[8]  * m[2] * m[5];
    return m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
}

} // namespace

f32 determinant(const mat4& m) {
    f32 inv[16];
    return adjugate(m, inv);
}

mat4 inverse(const mat4& m) {
    f32 a[16];
    f32 det = adjugate(m, a);
    if (det == 0.0f) return mat4{};
    f32 id = 1.0f / det;
    for (f32& v : a) v *= id;
    return mat4{vec4{a[0], a[1], a[2], a[3]}, vec4{a[4], a[5], a[6], a[7]}, vec4{a[8], a[9], a[10], a[11]}, vec4{a[12], a[13], a[14], a[15]}};
}

// ---- projections --------------------------------------------------------------------

mat4 mat4_perspective(f32 fov_y, f32 aspect, f32 near_z, f32 far_z) {
    f32 f = 1.0f / tan(fov_y * 0.5f);
    mat4 m;
    m.x = vec4{f / aspect, 0.0f, 0.0f, 0.0f};
    m.y = vec4{0.0f, -f, 0.0f, 0.0f}; // clip y points down
    // depth = (a * z + b) / -z: 1 at z = -near, 0 at z = -far (or as z goes to -infinity).
    f32 a = 0.0f, b = near_z;
    if (far_z > near_z && isfinite(far_z)) {
        a = near_z / (far_z - near_z);
        b = near_z * far_z / (far_z - near_z);
    }
    m.z = vec4{0.0f, 0.0f, a, -1.0f};
    m.w = vec4{0.0f, 0.0f, b, 0.0f};
    return m;
}

mat4 mat4_ortho(f32 height, f32 aspect, f32 near_z, f32 far_z) {
    mat4 m;
    m.x = vec4{2.0f / (height * aspect), 0.0f, 0.0f, 0.0f};
    m.y = vec4{0.0f, -2.0f / height, 0.0f, 0.0f};
    // depth = a * z + b: 1 at z = -near, 0 at z = -far.
    f32 a = 1.0f / (far_z - near_z);
    m.z = vec4{0.0f, 0.0f, a, 0.0f};
    m.w = vec4{0.0f, 0.0f, far_z * a, 1.0f};
    return m;
}

namespace {

// The orthonormal basis of something looking along `forward`: x right, y up, z backward.
mat3 look_basis(vec3 forward, vec3 up) {
    vec3 z = -normalize(forward);
    if (length_sq(z) == 0.0f) return mat3{};
    vec3 x = cross(up, z);
    if (!(length_sq(x) > 1e-12f)) x = cross(fabs(z.y) < 0.9f ? vec3_y() : vec3_x(), z); // up along the view
    x = normalize(x);
    return mat3{x, cross(z, x), z};
}

} // namespace

mat4 mat4_look_at(point3 eye, point3 target, vec3 up) {
    mat3 r = transpose(look_basis(target - eye, up)); // the inverse of a rotation
    return mat4_from_mat3(r, -(r * as_vec(eye)));
}

// ---- quaternions --------------------------------------------------------------------

quat quat_axis_angle(vec3 axis, f32 radians) {
    f32 l = length(axis);
    if (!(l > 0.0f)) return quat{};
    f32 s = sin(radians * 0.5f) / l;
    return quat{axis.x * s, axis.y * s, axis.z * s, cos(radians * 0.5f)};
}

quat quat_from_euler(euler3 e) {
    f32 sy = sin(e.yaw * 0.5f), cy = cos(e.yaw * 0.5f);
    f32 sp = sin(e.pitch * 0.5f), cp = cos(e.pitch * 0.5f);
    f32 sr = sin(e.roll * 0.5f), cr = cos(e.roll * 0.5f);
    quat qy{0.0f, sy, 0.0f, cy}, qx{sp, 0.0f, 0.0f, cp}, qz{0.0f, 0.0f, sr, cr};
    return qy * qx * qz;
}

euler3 quat_to_euler(quat q) {
    // R = Ry(yaw) Rx(pitch) Rz(roll): R[1][2] = -sin(pitch), and the rest follow.
    mat3 m = quat_to_mat3(q);
    euler3 e;
    f32 sp = clampf(-m.z.y, -1.0f, 1.0f);
    e.pitch = asin(sp);
    if (fabs(sp) < 0.99999f) {
        e.yaw  = atan2(m.z.x, m.z.z);
        e.roll = atan2(m.x.y, m.y.y);
    } else { // looking straight up or down: roll folds into yaw
        e.yaw  = atan2(-m.x.z, m.x.x);
        e.roll = 0.0f;
    }
    return e;
}

mat3 quat_to_mat3(quat q) {
    f32 xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    f32 xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    f32 wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    return mat3{vec3{1.0f - 2.0f * (yy + zz), 2.0f * (xy + wz), 2.0f * (xz - wy)},
                vec3{2.0f * (xy - wz), 1.0f - 2.0f * (xx + zz), 2.0f * (yz + wx)},
                vec3{2.0f * (xz + wy), 2.0f * (yz - wx), 1.0f - 2.0f * (xx + yy)}};
}

quat quat_from_mat3(const mat3& m) {
    // Shepperd's method: from the largest of w, x, y, z, so the square root is of the
    // biggest number available. R[row][col] is m.col.row.
    f32 tr = m.x.x + m.y.y + m.z.z;
    quat q;
    if (tr > 0.0f) {
        f32 s = sqrt(tr + 1.0f) * 2.0f;
        q = quat{(m.y.z - m.z.y) / s, (m.z.x - m.x.z) / s, (m.x.y - m.y.x) / s, 0.25f * s};
    } else if (m.x.x > m.y.y && m.x.x > m.z.z) {
        f32 s = sqrt(1.0f + m.x.x - m.y.y - m.z.z) * 2.0f;
        q = quat{0.25f * s, (m.y.x + m.x.y) / s, (m.z.x + m.x.z) / s, (m.y.z - m.z.y) / s};
    } else if (m.y.y > m.z.z) {
        f32 s = sqrt(1.0f + m.y.y - m.x.x - m.z.z) * 2.0f;
        q = quat{(m.y.x + m.x.y) / s, 0.25f * s, (m.z.y + m.y.z) / s, (m.z.x - m.x.z) / s};
    } else {
        f32 s = sqrt(1.0f + m.z.z - m.x.x - m.y.y) * 2.0f;
        q = quat{(m.z.x + m.x.z) / s, (m.z.y + m.y.z) / s, 0.25f * s, (m.x.y - m.y.x) / s};
    }
    return normalize(q);
}

quat quat_slerp(quat a, quat b, f32 t) {
    f32 d = dot(a, b);
    if (d < 0.0f) { b = -b; d = -d; }
    if (d > 0.9995f) return quat_nlerp(a, b, t); // nearly parallel: sin(theta) vanishes
    f32 theta = acos(d);
    f32 s = sin(theta);
    f32 wa = sin((1.0f - t) * theta) / s, wb = sin(t * theta) / s;
    return normalize(quat{a.x * wa + b.x * wb, a.y * wa + b.y * wb, a.z * wa + b.z * wb, a.w * wa + b.w * wb});
}

quat quat_look_rotation(vec3 forward, vec3 up) {
    if (!(length_sq(forward) > 0.0f)) return quat{};
    return quat_from_mat3(look_basis(forward, up));
}

Placement3 placement3_decompose(const mat4& m) {
    Placement3 p;
    p.position = as_point(xyz(m.w));
    mat3 r = mat3_of(m);
    vec3 s{length(r.x), length(r.y), length(r.z)};
    if (determinant(r) < 0.0f) s.x = -s.x;
    p.scale = s;
    mat3 u{s.x != 0.0f ? r.x / s.x : vec3_x(), s.y != 0.0f ? r.y / s.y : vec3_y(), s.z != 0.0f ? r.z / s.z : vec3_z()};
    p.rotation = quat_from_mat3(u);
    return p;
}

// ---- shapes -------------------------------------------------------------------------

bool ray3_plane(const ray3& r, const plane3& pl, f32* t) {
    f32 denom = dot(pl.n, r.dir);
    if (denom == 0.0f) return false;
    f32 v = -plane3_distance(pl, r.origin) / denom;
    if (!(v >= 0.0f)) return false;
    *t = v;
    return true;
}

bool ray3_aabb(const ray3& r, const aabb3& b, f32* t) {
    f32 lo = 0.0f, hi = KV_INF;
    const f32 o[3] = {r.origin.x, r.origin.y, r.origin.z};
    const f32 d[3] = {r.dir.x, r.dir.y, r.dir.z};
    const f32 mn[3] = {b.min.x, b.min.y, b.min.z};
    const f32 mx[3] = {b.max.x, b.max.y, b.max.z};
    for (u32 i = 0; i < 3; ++i) {
        if (d[i] == 0.0f) {
            if (o[i] < mn[i] || o[i] > mx[i]) return false;
            continue;
        }
        f32 inv = 1.0f / d[i];
        f32 t0 = (mn[i] - o[i]) * inv, t1 = (mx[i] - o[i]) * inv;
        if (t0 > t1) { f32 s = t0; t0 = t1; t1 = s; }
        if (t0 > lo) lo = t0;
        if (t1 < hi) hi = t1;
        if (lo > hi) return false;
    }
    *t = lo;
    return true;
}

aabb3 aabb3_transform(const affine3& m, const aabb3& b) {
    point3 c = m * aabb3_center(b);
    vec3 e = aabb3_extents(b);
    mat3 a{vabs(m.m.x), vabs(m.m.y), vabs(m.m.z)};
    vec3 r = a * e;
    return aabb3{c - r, c + r};
}

sphere3 sphere3_transform(const affine3& m, const sphere3& s) {
    f32 sx = length_sq(m.m.x), sy = length_sq(m.m.y), sz = length_sq(m.m.z);
    f32 big = sx > sy ? sx : sy;
    if (sz > big) big = sz;
    return sphere3{m * s.center, s.radius * sqrt(big)};
}

frustum3 frustum3_of(const mat4& vp) {
    // Row i of the matrix: what clip coordinate i is, as a plane over the source space.
    vec4 r0{vp.x.x, vp.y.x, vp.z.x, vp.w.x};
    vec4 r1{vp.x.y, vp.y.y, vp.z.y, vp.w.y};
    vec4 r2{vp.x.z, vp.y.z, vp.z.z, vp.w.z};
    vec4 r3{vp.x.w, vp.y.w, vp.z.w, vp.w.w};
    const vec4 rows[6] = {r3 + r0, r3 - r0, r3 + r1, r3 - r1, r3 - r2, r2};
    frustum3 f;
    for (u32 i = 0; i < 6; ++i) {
        plane3 p{xyz(rows[i]), rows[i].w};
        f32 l = length(p.n);
        if (l > 0.0f) { p.n = p.n / l; p.d = p.d / l; }
        f.planes[i] = p;
    }
    return f;
}

bool frustum3_sphere(const frustum3& f, const sphere3& s) {
    for (const plane3& p : f.planes)
        if (plane3_distance(p, s.center) < -s.radius) return false;
    return true;
}

bool frustum3_aabb(const frustum3& f, const aabb3& b) {
    for (const plane3& p : f.planes) {
        point3 v{p.n.x >= 0.0f ? b.max.x : b.min.x, p.n.y >= 0.0f ? b.max.y : b.min.y, p.n.z >= 0.0f ? b.max.z : b.min.z};
        if (plane3_distance(p, v) < 0.0f) return false;
    }
    return true;
}

} // namespace kv
