// The shape builders (korvid/mesh3/shapes.h). Every triangle goes through tri(), which turns it
// to face the way its vertices' normals do, so each shape is counter-clockwise from outside by
// construction rather than by care with each loop's order.
#include "korvid/mesh3/shapes.h"
#include "korvid/core/memory.h"
#include "korvid/math/math3.h"

namespace kv {

namespace {

void begin(MeshData& m, const char* name) {
    if (!m.vertices.alloc) m.vertices.alloc = mem_general();
    if (!m.indices.alloc) m.indices.alloc = mem_general();
    m.vertices.clear();
    m.indices.clear();
    m.name = name;
}

u32 vert(MeshData& m, vec3 p, vec3 n, vec2 uv, color c) {
    Vertex3 v{{p.x, p.y, p.z}, {n.x, n.y, n.z}, {uv.x, uv.y}, {c.r, c.g, c.b, c.a}};
    m.vertices.push(v);
    return m.vertices.len - 1;
}

vec3 pos_of(const MeshData& m, u32 i) { const f32* p = m.vertices[i].position; return vec3{p[0], p[1], p[2]}; }
vec3 nrm_of(const MeshData& m, u32 i) { const f32* n = m.vertices[i].normal; return vec3{n[0], n[1], n[2]}; }

// A triangle, wound to face its normals' way. A degenerate one (a pole) is kept as given.
void tri(MeshData& m, u32 a, u32 b, u32 c) {
    vec3 face = cross(pos_of(m, b) - pos_of(m, a), pos_of(m, c) - pos_of(m, a));
    vec3 n = nrm_of(m, a) + nrm_of(m, b) + nrm_of(m, c);
    if (dot(face, n) < 0.0f) { u32 t = b; b = c; c = t; }
    m.indices.push(a);
    m.indices.push(b);
    m.indices.push(c);
}

void quad(MeshData& m, u32 a, u32 b, u32 c, u32 d) {
    tri(m, a, b, c);
    tri(m, a, c, d);
}

// Rows of `segments + 1` vertices (the seam doubled for its uvs), joined row to row.
void join_rows(MeshData& m, u32 first, u32 rows, u32 segments) {
    u32 w = segments + 1;
    for (u32 i = 0; i + 1 < rows; ++i)
        for (u32 j = 0; j < segments; ++j)
            quad(m, first + i * w + j, first + (i + 1) * w + j, first + (i + 1) * w + j + 1, first + i * w + j + 1);
}

// A disc at height y facing `up` (+1 or -1).
void cap(MeshData& m, f32 radius, f32 y, f32 up, u32 segments, color c) {
    vec3 n{0.0f, up, 0.0f};
    u32 center = vert(m, vec3{0.0f, y, 0.0f}, n, vec2{0.5f, 0.5f}, c);
    u32 first = m.vertices.len;
    for (u32 j = 0; j <= segments; ++j) {
        f32 a = 2.0f * KV_PI * (f32)j / (f32)segments;
        f32 x = cos(a), z = sin(a);
        vert(m, vec3{x * radius, y, z * radius}, n, vec2{0.5f + 0.5f * x, 0.5f - 0.5f * z}, c);
    }
    for (u32 j = 0; j < segments; ++j) tri(m, center, first + j, first + j + 1);
}

} // namespace

MeshData& shape3_box(MeshData& m, vec3 size, color c) {
    begin(m, "box");
    vec3 h = size * 0.5f;
    // Each face: its normal, and two axes whose cross is it.
    const vec3 faces[6][3] = {
        {vec3{1, 0, 0}, vec3{0, 0, -1}, vec3{0, 1, 0}}, {vec3{-1, 0, 0}, vec3{0, 0, 1}, vec3{0, 1, 0}},
        {vec3{0, 1, 0}, vec3{1, 0, 0}, vec3{0, 0, -1}}, {vec3{0, -1, 0}, vec3{1, 0, 0}, vec3{0, 0, 1}},
        {vec3{0, 0, 1}, vec3{1, 0, 0}, vec3{0, 1, 0}},  {vec3{0, 0, -1}, vec3{-1, 0, 0}, vec3{0, 1, 0}},
    };
    const f32 corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    for (const auto& f : faces) {
        u32 first = m.vertices.len;
        for (const auto& k : corners) {
            vec3 p = (f[0] + f[1] * k[0] + f[2] * k[1]) * h; // the axes are unit axes: h scales each
            vert(m, p, f[0], vec2{(k[0] + 1.0f) * 0.5f, (1.0f - k[1]) * 0.5f}, c);
        }
        quad(m, first, first + 1, first + 2, first + 3);
    }
    return m;
}

MeshData& shape3_plane(MeshData& m, vec2 size, u32 tiles, color c) {
    begin(m, "plane");
    f32 hx = size.x * 0.5f, hz = size.y * 0.5f, t = (f32)(tiles ? tiles : 1);
    vec3 n{0, 1, 0};
    u32 a = vert(m, vec3{-hx, 0, hz}, n, vec2{0, t}, c);
    u32 b = vert(m, vec3{hx, 0, hz}, n, vec2{t, t}, c);
    u32 d = vert(m, vec3{hx, 0, -hz}, n, vec2{t, 0}, c);
    u32 e = vert(m, vec3{-hx, 0, -hz}, n, vec2{0, 0}, c);
    quad(m, a, b, d, e);
    return m;
}

MeshData& shape3_sphere(MeshData& m, f32 radius, u32 segments, u32 rings, color c) {
    begin(m, "sphere");
    if (segments < 3) segments = 3;
    if (rings < 2) rings = 2;
    for (u32 i = 0; i <= rings; ++i) {
        f32 th = KV_PI * (f32)i / (f32)rings;
        f32 st = sin(th), ct = cos(th);
        for (u32 j = 0; j <= segments; ++j) {
            f32 ph = 2.0f * KV_PI * (f32)j / (f32)segments;
            vec3 n{st * cos(ph), ct, st * sin(ph)};
            vert(m, n * radius, n, vec2{(f32)j / (f32)segments, (f32)i / (f32)rings}, c);
        }
    }
    join_rows(m, 0, rings + 1, segments);
    return m;
}

MeshData& shape3_cylinder(MeshData& m, f32 radius, f32 height, u32 segments, color c) {
    begin(m, "cylinder");
    if (segments < 3) segments = 3;
    f32 h = height * 0.5f;
    for (u32 i = 0; i < 2; ++i) {
        f32 y = i == 0 ? h : -h;
        for (u32 j = 0; j <= segments; ++j) {
            f32 a = 2.0f * KV_PI * (f32)j / (f32)segments;
            vec3 n{cos(a), 0.0f, sin(a)};
            vert(m, vec3{n.x * radius, y, n.z * radius}, n, vec2{(f32)j / (f32)segments, (f32)i}, c);
        }
    }
    join_rows(m, 0, 2, segments);
    cap(m, radius, h, 1.0f, segments, c);
    cap(m, radius, -h, -1.0f, segments, c);
    return m;
}

MeshData& shape3_cone(MeshData& m, f32 radius, f32 height, u32 segments, color c) {
    begin(m, "cone");
    if (segments < 3) segments = 3;
    f32 h = height * 0.5f;
    f32 len = sqrt(radius * radius + height * height);
    f32 ny = radius / len, nr = height / len; // the side's normal: outward and up
    u32 first = m.vertices.len;
    for (u32 j = 0; j <= segments; ++j) {
        f32 a = 2.0f * KV_PI * ((f32)j + 0.5f) / (f32)segments; // the apex's normal: halfway round its face
        vert(m, vec3{0.0f, h, 0.0f}, vec3{cos(a) * nr, ny, sin(a) * nr}, vec2{((f32)j + 0.5f) / (f32)segments, 0.0f}, c);
    }
    u32 ring = m.vertices.len;
    for (u32 j = 0; j <= segments; ++j) {
        f32 a = 2.0f * KV_PI * (f32)j / (f32)segments;
        vert(m, vec3{cos(a) * radius, -h, sin(a) * radius}, vec3{cos(a) * nr, ny, sin(a) * nr}, vec2{(f32)j / (f32)segments, 1.0f}, c);
    }
    for (u32 j = 0; j < segments; ++j) tri(m, first + j, ring + j, ring + j + 1);
    cap(m, radius, -h, -1.0f, segments, c);
    return m;
}

MeshData& shape3_capsule(MeshData& m, f32 radius, f32 height, u32 segments, u32 rings, color c) {
    begin(m, "capsule");
    if (segments < 3) segments = 3;
    if (rings < 1) rings = 1;
    f32 half = height * 0.5f - radius;
    if (half < 0.0f) half = 0.0f;
    u32 rows = 2 * (rings + 1);
    for (u32 row = 0; row < rows; ++row) {
        bool top = row <= rings;
        u32 k = top ? row : row - (rings + 1);
        f32 th = top ? 0.5f * KV_PI * (f32)k / (f32)rings : 0.5f * KV_PI + 0.5f * KV_PI * (f32)k / (f32)rings;
        f32 st = sin(th), ct = cos(th);
        f32 y = top ? half : -half;
        for (u32 j = 0; j <= segments; ++j) {
            f32 ph = 2.0f * KV_PI * (f32)j / (f32)segments;
            vec3 n{st * cos(ph), ct, st * sin(ph)};
            vert(m, vec3{n.x * radius, n.y * radius + y, n.z * radius}, n, vec2{(f32)j / (f32)segments, (f32)row / (f32)(rows - 1)}, c);
        }
    }
    join_rows(m, 0, rows, segments);
    return m;
}

} // namespace kv
