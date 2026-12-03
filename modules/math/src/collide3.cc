// The collision shapes' tests (korvid/math/collide3.h): the closed forms, GJK for the
// pairs without one, rays, casts by conservative advancement, and the hull builder. Only
// +, -, *, / and kv::sqrt, in a fixed order with fixed caps, so the sim gets the same bits
// from the same shapes on every platform.
#include "korvid/math/collide3.h"

namespace kv {

namespace {

inline f32 clamp01(f32 v) { return v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v; }
inline f32 clampf(f32 v, f32 lo, f32 hi) { return v < lo ? lo : v > hi ? hi : v; }

// The world direction in the frame of `rot` (its inverse, for unit columns).
inline vec3 to_local(const mat3& rot, vec3 v) { return vec3{dot(rot.x, v), dot(rot.y, v), dot(rot.z, v)}; }

} // namespace

// ---- convex3 ---------------------------------------------------------------------------

convex3 convex3_of(point3 p) {
    convex3 s;
    s.p[0] = p;
    return s;
}
convex3 convex3_of(const sphere3& sp) {
    convex3 s;
    s.p[0] = sp.center;
    s.radius = sp.radius;
    return s;
}
convex3 convex3_of(const segment3& sg) {
    convex3 s;
    s.kind = Convex3Kind::Segment;
    s.p[0] = sg.a;
    s.p[1] = sg.b;
    return s;
}
convex3 convex3_of(const capsule3& c) {
    convex3 s;
    s.kind = Convex3Kind::Segment;
    s.p[0] = c.a;
    s.p[1] = c.b;
    s.radius = c.radius;
    return s;
}
convex3 convex3_of(const triangle3& t) {
    convex3 s;
    s.kind = Convex3Kind::Triangle;
    s.p[0] = t.a;
    s.p[1] = t.b;
    s.p[2] = t.c;
    return s;
}
convex3 convex3_of(const obb3& b) {
    convex3 s;
    s.kind = Convex3Kind::Box;
    s.p[0] = b.center;
    s.rot = quat_to_mat3(b.rotation);
    s.half = b.half;
    return s;
}
convex3 convex3_of(const aabb3& b) {
    convex3 s;
    s.kind = Convex3Kind::Box;
    s.p[0] = aabb3_center(b);
    s.half = aabb3_extents(b);
    return s;
}
convex3 convex3_of(const hull3* hull, point3 position, quat rotation) {
    convex3 s;
    s.kind = Convex3Kind::Hull;
    s.p[0] = position;
    s.rot = quat_to_mat3(rotation);
    s.hull = hull;
    return s;
}

convex3 convex3_moved(const convex3& s, vec3 v) {
    convex3 m = s;
    m.p[0] += v;
    m.p[1] += v;
    m.p[2] += v;
    return m;
}

convex3 convex3_placed(const convex3& s, point3 position, quat rotation) {
    convex3 m = s;
    for (point3& p : m.p) p = position + rotate(rotation, as_vec(p));
    m.rot = quat_to_mat3(rotation) * s.rot;
    return m;
}

aabb3 convex3_bounds(const convex3& s) {
    aabb3 b = aabb3_empty();
    switch (s.kind) {
    case Convex3Kind::Point: b = aabb3{s.p[0], s.p[0]}; break;
    case Convex3Kind::Segment: b = aabb3{pmin(s.p[0], s.p[1]), pmax(s.p[0], s.p[1])}; break;
    case Convex3Kind::Triangle: b = aabb3{pmin(pmin(s.p[0], s.p[1]), s.p[2]), pmax(pmax(s.p[0], s.p[1]), s.p[2])}; break;
    case Convex3Kind::Box: {
        vec3 e = vabs(s.rot.x) * s.half.x + vabs(s.rot.y) * s.half.y + vabs(s.rot.z) * s.half.z;
        b = aabb3{s.p[0] - e, s.p[0] + e};
        break;
    }
    case Convex3Kind::Hull:
        for (u32 i = 0; s.hull && i < s.hull->point_count; ++i) b = aabb3_grow(b, s.p[0] + s.rot * as_vec(s.hull->points[i]));
        if (!aabb3_valid(b)) b = aabb3{s.p[0], s.p[0]};
        break;
    }
    vec3 r{s.radius, s.radius, s.radius};
    return aabb3{b.min - r, b.max + r};
}

point3 convex3_support(const convex3& s, vec3 dir) {
    switch (s.kind) {
    case Convex3Kind::Point: return s.p[0];
    case Convex3Kind::Segment: return dot(s.p[1] - s.p[0], dir) > 0.0f ? s.p[1] : s.p[0];
    case Convex3Kind::Triangle: {
        f32 d0 = dot(as_vec(s.p[0]), dir), d1 = dot(as_vec(s.p[1]), dir), d2 = dot(as_vec(s.p[2]), dir);
        u32 best = 0;
        f32 bd = d0;
        if (d1 > bd) { bd = d1; best = 1; }
        if (d2 > bd) best = 2;
        return s.p[best];
    }
    case Convex3Kind::Box: {
        vec3 l = to_local(s.rot, dir);
        return s.p[0] + s.rot.x * (l.x >= 0.0f ? s.half.x : -s.half.x) + s.rot.y * (l.y >= 0.0f ? s.half.y : -s.half.y) +
               s.rot.z * (l.z >= 0.0f ? s.half.z : -s.half.z);
    }
    case Convex3Kind::Hull: {
        if (!s.hull || !s.hull->point_count) return s.p[0];
        vec3 l = to_local(s.rot, dir);
        u32 best = 0;
        f32 bd = dot(as_vec(s.hull->points[0]), l);
        for (u32 i = 1; i < s.hull->point_count; ++i) {
            f32 d = dot(as_vec(s.hull->points[i]), l);
            if (d > bd) { bd = d; best = i; }
        }
        return s.p[0] + s.rot * as_vec(s.hull->points[best]);
    }
    }
    return s.p[0];
}

// ---- closest points: the closed forms ---------------------------------------------------

point3 closest_on_segment(const segment3& s, point3 p, f32* t_out) {
    vec3 ab = s.b - s.a;
    f32 den = dot(ab, ab);
    f32 t = den > 0.0f ? clamp01(dot(p - s.a, ab) / den) : 0.0f;
    if (t_out) *t_out = t;
    return s.a + ab * t;
}

// Ericson, Real-Time Collision Detection, 5.1.9.
f32 closest_segments(const segment3& sa, const segment3& sb, point3* on_a, point3* on_b) {
    vec3 d1 = sa.b - sa.a, d2 = sb.b - sb.a, r = sa.a - sb.a;
    f32 a = dot(d1, d1), e = dot(d2, d2), f = dot(d2, r);
    f32 s = 0.0f, t = 0.0f;
    if (a > 0.0f && e > 0.0f) {
        f32 b = dot(d1, d2), c = dot(d1, r);
        f32 den = a * e - b * b;
        // Parallel (or as near as a float tells): any s does, and t follows from it.
        s = den > 1e-9f * a * e ? clamp01((b * f - c * e) / den) : 0.0f;
        t = (b * s + f) / e;
        if (t < 0.0f) { t = 0.0f; s = clamp01(-c / a); }
        else if (t > 1.0f) { t = 1.0f; s = clamp01((b - c) / a); }
    } else if (a > 0.0f) {
        s = clamp01(-dot(d1, r) / a);
    } else if (e > 0.0f) {
        t = clamp01(f / e);
    }
    point3 pa = sa.a + d1 * s, pb = sb.a + d2 * t;
    if (on_a) *on_a = pa;
    if (on_b) *on_b = pb;
    return length_sq(pa - pb);
}

// Ericson 5.1.5: the Voronoi region of the triangle that p is in.
point3 closest_on_triangle(const triangle3& t, point3 p) {
    vec3 ab = t.b - t.a, ac = t.c - t.a, ap = p - t.a;
    f32 d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) return t.a;
    vec3 bp = p - t.b;
    f32 d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) return t.b;
    f32 vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) return t.a + ab * (d1 / (d1 - d3));
    vec3 cp = p - t.c;
    f32 d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) return t.c;
    f32 vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) return t.a + ac * (d2 / (d2 - d6));
    f32 va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) return t.b + (t.c - t.b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    f32 sum = va + vb + vc;
    if (!(sum > 0.0f)) return t.a; // a triangle with no area: its first corner
    f32 den = 1.0f / sum;
    return t.a + ab * (vb * den) + ac * (vc * den);
}

f32 closest_segment_triangle(const segment3& s, const triangle3& t, point3* on_s, point3* on_t) {
    // Through the triangle: where the segment crosses its plane, if that is inside.
    vec3 n = cross(t.b - t.a, t.c - t.a);
    f32 dp = dot(n, s.a - t.a), dq = dot(n, s.b - t.a);
    if ((dp <= 0.0f && dq >= 0.0f && dp != dq) || (dp >= 0.0f && dq <= 0.0f && dp != dq)) {
        point3 x = s.a + (s.b - s.a) * (dp / (dp - dq));
        if (dot(cross(t.b - t.a, x - t.a), n) >= 0.0f && dot(cross(t.c - t.b, x - t.b), n) >= 0.0f &&
            dot(cross(t.a - t.c, x - t.c), n) >= 0.0f) {
            if (on_s) *on_s = x;
            if (on_t) *on_t = x;
            return 0.0f;
        }
    }
    // Apart: the nearest of the segment against each edge and each end against the face.
    point3 bs, bt, ps, pt;
    f32 best = closest_segments(s, segment3{t.a, t.b}, &bs, &bt);
    f32 d = closest_segments(s, segment3{t.b, t.c}, &ps, &pt);
    if (d < best) { best = d; bs = ps; bt = pt; }
    d = closest_segments(s, segment3{t.c, t.a}, &ps, &pt);
    if (d < best) { best = d; bs = ps; bt = pt; }
    pt = closest_on_triangle(t, s.a);
    d = length_sq(s.a - pt);
    if (d < best) { best = d; bs = s.a; bt = pt; }
    pt = closest_on_triangle(t, s.b);
    d = length_sq(s.b - pt);
    if (d < best) { best = d; bs = s.b; bt = pt; }
    if (on_s) *on_s = bs;
    if (on_t) *on_t = bt;
    return best;
}

namespace {

point3 closest_on_box(point3 center, const mat3& rot, vec3 half, point3 p) {
    vec3 l = to_local(rot, p - center);
    return center + rot.x * clampf(l.x, -half.x, half.x) + rot.y * clampf(l.y, -half.y, half.y) + rot.z * clampf(l.z, -half.z, half.z);
}

} // namespace

point3 closest_on_obb(const obb3& b, point3 p) { return closest_on_box(b.center, quat_to_mat3(b.rotation), b.half, p); }

// ---- GJK --------------------------------------------------------------------------------

namespace {

constexpr u32 k_gjk_max_iterations = 32;

// Up to four points of the Minkowski difference (w = a - b) with the points of each shape
// they came from, and the weights of the point nearest the origin.
struct Simplex {
    vec3 w[4], a[4], b[4];
    f32  l[4];
    u32  n = 0;
};

void simplex_keep(Simplex& s, u32 i0, f32 l0) {
    s.w[0] = s.w[i0]; s.a[0] = s.a[i0]; s.b[0] = s.b[i0];
    s.l[0] = l0;
    s.n = 1;
}
void simplex_keep(Simplex& s, u32 i0, u32 i1, f32 l0, f32 l1) { // i0 < i1
    s.w[0] = s.w[i0]; s.a[0] = s.a[i0]; s.b[0] = s.b[i0];
    s.w[1] = s.w[i1]; s.a[1] = s.a[i1]; s.b[1] = s.b[i1];
    s.l[0] = l0; s.l[1] = l1;
    s.n = 2;
}

// The point of the segment nearest the origin; the simplex cut down to what holds it.
vec3 nearest2(Simplex& s) {
    vec3 a = s.w[0], ab = s.w[1] - s.w[0];
    f32 t = -dot(a, ab), den = dot(ab, ab);
    if (t <= 0.0f || !(den > 0.0f)) { simplex_keep(s, 0, 1.0f); return s.w[0]; }
    if (t >= den) { simplex_keep(s, 1, 1.0f); return s.w[0]; }
    t /= den;
    s.l[0] = 1.0f - t; s.l[1] = t;
    return a + ab * t;
}

// The triangle's, by the origin's Voronoi region (closest_on_triangle, with p the origin).
vec3 nearest3(Simplex& s) {
    vec3 a = s.w[0], b = s.w[1], c = s.w[2];
    vec3 ab = b - a, ac = c - a;
    f32 d1 = -dot(ab, a), d2 = -dot(ac, a);
    if (d1 <= 0.0f && d2 <= 0.0f) { simplex_keep(s, 0, 1.0f); return a; }
    f32 d3 = -dot(ab, b), d4 = -dot(ac, b);
    if (d3 >= 0.0f && d4 <= d3) { simplex_keep(s, 1, 1.0f); return b; }
    f32 vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        f32 v = d1 / (d1 - d3);
        simplex_keep(s, 0, 1, 1.0f - v, v);
        return a + ab * v;
    }
    f32 d5 = -dot(ab, c), d6 = -dot(ac, c);
    if (d6 >= 0.0f && d5 <= d6) { simplex_keep(s, 2, 1.0f); return c; }
    f32 vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        f32 w = d2 / (d2 - d6);
        simplex_keep(s, 0, 2, 1.0f - w, w);
        return a + ac * w;
    }
    f32 va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        f32 w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        simplex_keep(s, 1, 2, 1.0f - w, w);
        return b + (c - b) * w;
    }
    f32 sum = va + vb + vc;
    if (!(sum > 0.0f)) { // no area: the longest way along it is an edge; take the first
        s.n = 2;
        return nearest2(s);
    }
    f32 den = 1.0f / sum;
    f32 v = vb * den, w = vc * den;
    s.l[0] = 1.0f - v - w; s.l[1] = v; s.l[2] = w;
    return a + ab * v + ac * w;
}

// The tetrahedron's: the origin inside it (*inside), or the nearest of its four faces, in a
// fixed order. Every face is tried, not only those the origin is in front of: on a thin
// tetrahedron rounding can get a side wrong, and the face skipped for it be the near one.
vec3 nearest4(Simplex& s, bool* inside) {
    constexpr u8 faces[4][4] = {{0, 1, 2, 3}, {0, 2, 3, 1}, {0, 3, 1, 2}, {1, 3, 2, 0}}; // a face, then the corner off it
    // Inside: behind every face, which is the side of it the fourth corner is on. That side
    // is the sign of the one volume for all four (the faces wind alike), taken once: a
    // flat tetrahedron's volume is rounding, and four signs of it taken apart can agree
    // with anything. Flat is not inside, whatever the signs say.
    vec3 e1 = s.w[1] - s.w[0], e2 = s.w[2] - s.w[0], e3 = s.w[3] - s.w[0];
    f32 volume = dot(e1, cross(e2, e3));
    bool within = volume * volume > 1e-10f * length_sq(e1) * length_sq(e2) * length_sq(e3);
    for (u32 f = 0; f < 4 && within; ++f) {
        vec3 a = s.w[faces[f][0]], b = s.w[faces[f][1]], c = s.w[faces[f][2]];
        within = -dot(a, cross(b - a, c - a)) * volume > 0.0f;
    }
    if (within) { *inside = true; return vec3{}; }
    Simplex best;
    vec3 best_v{};
    f32 best_d = KV_INF;
    for (u32 f = 0; f < 4; ++f) {
        Simplex sub;
        for (u32 i = 0; i < 3; ++i) { sub.w[i] = s.w[faces[f][i]]; sub.a[i] = s.a[faces[f][i]]; sub.b[i] = s.b[faces[f][i]]; }
        sub.n = 3;
        vec3 v = nearest3(sub);
        f32 dd = length_sq(v);
        if (dd < best_d) { best_d = dd; best = sub; best_v = v; }
    }
    s = best;
    return best_v;
}

// The distance between two cores by GJK, and the points. 0 when they share a point.
f32 gjk_distance(const convex3& A, const convex3& B, point3* on_a, point3* on_b) {
    Simplex s;
    vec3 v = A.p[0] - B.p[0];
    if (!(length_sq(v) > 0.0f)) v = vec3{1.0f, 0.0f, 0.0f};
    auto support = [&](vec3 dir, vec3* w, vec3* a, vec3* b) {
        *a = as_vec(convex3_support(A, dir));
        *b = as_vec(convex3_support(B, -dir));
        *w = *a - *b;
    };
    support(-v, &s.w[0], &s.a[0], &s.b[0]);
    s.l[0] = 1.0f;
    s.n = 1;
    v = s.w[0];
    f32 dist_sq = length_sq(v);
    bool touching = false;
    for (u32 it = 0; it < k_gjk_max_iterations; ++it) {
        if (dist_sq <= 1e-12f) { touching = true; break; }
        vec3 w, a, b;
        support(-v, &w, &a, &b);
        // No point of the difference is nearer the origin along v than v itself.
        if (dist_sq - dot(v, w) <= 1e-6f * dist_sq) break;
        bool seen = false;
        for (u32 i = 0; i < s.n; ++i) seen = seen || s.w[i] == w;
        if (seen) break;
        Simplex prev = s;
        s.w[s.n] = w; s.a[s.n] = a; s.b[s.n] = b;
        ++s.n;
        bool inside = false;
        vec3 nv = s.n == 2 ? nearest2(s) : s.n == 3 ? nearest3(s) : nearest4(s, &inside);
        if (inside) { touching = true; break; }
        f32 nd = length_sq(nv);
        if (!(nd < dist_sq)) { s = prev; break; } // rounding: the last simplex was the better
        v = nv;
        dist_sq = nd;
    }
    vec3 pa{}, pb{};
    if (s.n == 4) {
        // The origin is inside the tetrahedron: its weights there, by the four volumes it
        // cuts it into, give a point the two cores share.
        auto vol = [](vec3 p, vec3 q, vec3 r, vec3 t) { return dot(q - p, cross(r - p, t - p)); };
        vec3 o{};
        f32 all = vol(s.w[0], s.w[1], s.w[2], s.w[3]);
        f32 l[4] = {0.25f, 0.25f, 0.25f, 0.25f};
        if (all != 0.0f) {
            l[0] = vol(o, s.w[1], s.w[2], s.w[3]) / all;
            l[1] = vol(s.w[0], o, s.w[2], s.w[3]) / all;
            l[2] = vol(s.w[0], s.w[1], o, s.w[3]) / all;
            l[3] = vol(s.w[0], s.w[1], s.w[2], o) / all;
        }
        for (u32 i = 0; i < 4; ++i) { pa += s.a[i] * l[i]; pb += s.b[i] * l[i]; }
    } else {
        for (u32 i = 0; i < s.n; ++i) { pa += s.a[i] * s.l[i]; pb += s.b[i] * s.l[i]; }
    }
    if (on_a) *on_a = as_point(pa);
    if (on_b) *on_b = as_point(pb);
    return touching ? 0.0f : sqrt(dist_sq);
}

f32 core_distance(const convex3& a, const convex3& b, point3* on_a, point3* on_b) {
    point3 pa, pb;
    f32 d2 = -1.0f;
    switch (a.kind) {
    case Convex3Kind::Point:
        pa = a.p[0];
        switch (b.kind) {
        case Convex3Kind::Point: pb = b.p[0]; break;
        case Convex3Kind::Segment: pb = closest_on_segment(segment3{b.p[0], b.p[1]}, pa); break;
        case Convex3Kind::Triangle: pb = closest_on_triangle(triangle3{b.p[0], b.p[1], b.p[2]}, pa); break;
        case Convex3Kind::Box: pb = closest_on_box(b.p[0], b.rot, b.half, pa); break;
        case Convex3Kind::Hull: return gjk_distance(a, b, on_a, on_b);
        }
        d2 = length_sq(pa - pb);
        break;
    case Convex3Kind::Segment:
        if (b.kind == Convex3Kind::Segment) d2 = closest_segments(segment3{a.p[0], a.p[1]}, segment3{b.p[0], b.p[1]}, &pa, &pb);
        else if (b.kind == Convex3Kind::Triangle) d2 = closest_segment_triangle(segment3{a.p[0], a.p[1]}, triangle3{b.p[0], b.p[1], b.p[2]}, &pa, &pb);
        else return gjk_distance(a, b, on_a, on_b);
        break;
    default: return gjk_distance(a, b, on_a, on_b);
    }
    if (on_a) *on_a = pa;
    if (on_b) *on_b = pb;
    return sqrt(d2);
}

} // namespace

f32 convex3_distance(const convex3& a, const convex3& b, point3* on_a, point3* on_b) {
    // The closed forms are written once, for the simpler core first.
    if ((u8)a.kind > (u8)b.kind) return core_distance(b, a, on_b, on_a);
    return core_distance(a, b, on_a, on_b);
}

bool convex3_overlaps(const convex3& a, const convex3& b) {
    f32 d = convex3_distance(a, b);
    return d < a.radius + b.radius || d <= 0.0f;
}

// ---- rays -------------------------------------------------------------------------------

namespace {

// A ray that starts inside: t = 0, the normal against it.
bool ray_inside(const ray3& r, f32* t, vec3* normal) {
    *t = 0.0f;
    if (normal) *normal = -normalize(r.dir);
    return true;
}

bool ray_box(const ray3& r, point3 center, const mat3& rot, vec3 half, f32* t, vec3* normal) {
    vec3 lo = to_local(rot, r.origin - center), ld = to_local(rot, r.dir);
    const f32 o[3] = {lo.x, lo.y, lo.z}, d[3] = {ld.x, ld.y, ld.z}, h[3] = {half.x, half.y, half.z};
    f32 enter = 0.0f, leave = KV_INF;
    i32 axis = -1;
    f32 sign = 0.0f;
    for (i32 i = 0; i < 3; ++i) {
        if (d[i] == 0.0f) {
            if (o[i] < -h[i] || o[i] > h[i]) return false;
            continue;
        }
        f32 inv = 1.0f / d[i];
        f32 t0 = (-h[i] - o[i]) * inv, t1 = (h[i] - o[i]) * inv;
        f32 sg = -1.0f; // entering through the low face: its normal points down the axis
        if (t0 > t1) { f32 x = t0; t0 = t1; t1 = x; sg = 1.0f; }
        if (t0 > enter) { enter = t0; axis = i; sign = sg; }
        if (t1 < leave) leave = t1;
        if (enter > leave) return false;
    }
    if (axis < 0) return ray_inside(r, t, normal);
    *t = enter;
    if (normal) *normal = (axis == 0 ? rot.x : axis == 1 ? rot.y : rot.z) * sign;
    return true;
}

} // namespace

bool ray3_sphere(const ray3& r, const sphere3& s, f32* t, vec3* normal) {
    vec3 oc = r.origin - s.center;
    f32 c = dot(oc, oc) - s.radius * s.radius;
    if (c <= 0.0f) return ray_inside(r, t, normal);
    f32 a = dot(r.dir, r.dir), b = dot(oc, r.dir);
    if (b >= 0.0f || !(a > 0.0f)) return false; // going away
    f32 disc = b * b - a * c;
    if (disc < 0.0f) return false;
    f32 tt = (-b - sqrt(disc)) / a;
    if (tt < 0.0f) tt = 0.0f;
    *t = tt;
    if (normal) *normal = normalize(oc + r.dir * tt);
    return true;
}

bool ray3_capsule(const ray3& r, const capsule3& c, f32* t, vec3* normal) {
    vec3 u = c.b - c.a;
    f32 dd = dot(u, u);
    if (!(dd > 0.0f)) return ray3_sphere(r, sphere3{c.a, c.radius}, t, normal);
    if (length_sq(r.origin - closest_on_segment(segment3{c.a, c.b}, r.origin)) <= c.radius * c.radius) return ray_inside(r, t, normal);
    // The first of the side, between its ends, and the two end spheres. Each candidate is a
    // point of the capsule, and where the ray comes in is one of them: the least is it.
    bool hit = false;
    f32 best = KV_INF;
    vec3 best_n{};
    vec3 m = r.origin - c.a;
    f32 md = dot(m, u), nd = dot(r.dir, u), nn = dot(r.dir, r.dir), mn = dot(m, r.dir);
    f32 qa = dd * nn - nd * nd;
    f32 qc = dd * (dot(m, m) - c.radius * c.radius) - md * md;
    f32 qb = dd * mn - nd * md;
    if (qa > 0.0f) {
        f32 disc = qb * qb - qa * qc;
        if (disc >= 0.0f) {
            f32 tt = (-qb - sqrt(disc)) / qa;
            f32 along = md + tt * nd;
            if (tt >= 0.0f && along >= 0.0f && along <= dd) {
                hit = true;
                best = tt;
                best_n = normalize(m + r.dir * tt - u * (along / dd));
            }
        }
    }
    f32 ts = 0.0f;
    vec3 ns;
    if (ray3_sphere(r, sphere3{c.a, c.radius}, &ts, &ns) && ts < best) { hit = true; best = ts; best_n = ns; }
    if (ray3_sphere(r, sphere3{c.b, c.radius}, &ts, &ns) && ts < best) { hit = true; best = ts; best_n = ns; }
    if (!hit) return false;
    *t = best;
    if (normal) *normal = best_n;
    return true;
}

bool ray3_obb(const ray3& r, const obb3& b, f32* t, vec3* normal) { return ray_box(r, b.center, quat_to_mat3(b.rotation), b.half, t, normal); }

// Moeller and Trumbore, from either side.
bool ray3_triangle(const ray3& r, const triangle3& tri, f32* t, vec3* normal) {
    vec3 e1 = tri.b - tri.a, e2 = tri.c - tri.a;
    vec3 p = cross(r.dir, e2);
    f32 det = dot(e1, p);
    if (det == 0.0f) return false; // along the plane
    f32 inv = 1.0f / det;
    vec3 s = r.origin - tri.a;
    f32 u = dot(s, p) * inv;
    if (u < 0.0f || u > 1.0f) return false;
    vec3 q = cross(s, e1);
    f32 v = dot(r.dir, q) * inv;
    if (v < 0.0f || u + v > 1.0f) return false;
    f32 tt = dot(e2, q) * inv;
    if (!(tt >= 0.0f)) return false;
    *t = tt;
    if (normal) {
        vec3 n = normalize(cross(e1, e2));
        *normal = dot(n, r.dir) > 0.0f ? -n : n;
    }
    return true;
}

bool ray3_hull(const ray3& r, const hull3& h, f32* t, vec3* normal) {
    f32 enter = 0.0f, leave = KV_INF;
    i32 face = -1;
    for (u32 i = 0; i < h.plane_count; ++i) {
        f32 den = dot(h.planes[i].n, r.dir), dist = plane3_distance(h.planes[i], r.origin);
        if (den == 0.0f) {
            if (dist > 0.0f) return false;
            continue;
        }
        f32 tt = -dist / den;
        if (den < 0.0f) { if (tt > enter) { enter = tt; face = (i32)i; } }
        else if (tt < leave) leave = tt;
        if (enter > leave) return false;
    }
    if (!h.plane_count) return false;
    if (face < 0) return ray_inside(r, t, normal);
    *t = enter;
    if (normal) *normal = h.planes[face].n;
    return true;
}

bool ray3_convex(const ray3& r, f32 max_t, const convex3& s, f32* t, vec3* normal) {
    f32 tt = 0.0f;
    vec3 n{};
    bool hit = false;
    if (s.kind == Convex3Kind::Point) hit = ray3_sphere(r, sphere3{s.p[0], s.radius}, &tt, &n);
    else if (s.kind == Convex3Kind::Segment) hit = ray3_capsule(r, capsule3{s.p[0], s.p[1], s.radius}, &tt, &n);
    else if (s.radius > 0.0f) {
        // Rounded: a point moved along the ray, as far as it is asked to look. A cast lets
        // a mover that starts inside go out; a ray that starts inside has hit.
        f32 reach = isfinite(max_t) ? max_t : 1e6f;
        Cast3 c;
        if (convex3_distance(convex3_of(r.origin), s) <= s.radius) hit = ray_inside(r, &tt, &n);
        else if (convex3_cast(convex3_of(r.origin), r.dir * reach, s, &c)) {
            tt = c.t * reach;
            n = c.normal;
            hit = true;
        }
    }
    else if (s.kind == Convex3Kind::Triangle) hit = ray3_triangle(r, triangle3{s.p[0], s.p[1], s.p[2]}, &tt, &n);
    else if (s.kind == Convex3Kind::Box) hit = ray_box(r, s.p[0], s.rot, s.half, &tt, &n);
    else if (s.hull) {
        ray3 local{as_point(to_local(s.rot, r.origin - s.p[0])), to_local(s.rot, r.dir)};
        hit = ray3_hull(local, *s.hull, &tt, &n);
        if (hit) n = s.rot * n;
    }
    if (!hit || tt > max_t) return false;
    *t = tt;
    if (normal) *normal = n;
    return true;
}

// ---- casts ------------------------------------------------------------------------------

// Conservative advancement. The plane through the target's nearest point, across the line
// to the mover's, has all of the target behind it (both are convex), so the mover cannot
// touch before it has closed the gap along that line: step by exactly that, and look again.
bool convex3_cast(const convex3& mover, vec3 delta, const convex3& target, Cast3* out) {
    *out = Cast3{};
    f32 radii = mover.radius + target.radius;
    f32 t = 0.0f;
    for (u32 step = 0;; ++step) {
        point3 pm, pt;
        f32 core = convex3_distance(convex3_moved(mover, delta * t), target, &pm, &pt);
        if (core <= 0.0f) {
            // Core in core. Only where it started: a step never crosses the radii, let
            // alone the cores. Which way is out is not known, so any move is a hit.
            out->hit = true;
            out->t = t;
            out->point = pt;
            return true;
        }
        vec3 n = (pm - pt) / core;
        f32 gap = core - radii;
        f32 closing = -dot(delta, n);
        if (closing <= 0.0f) return false; // going along or away: from here it never meets
        if (gap <= k_cast3_tolerance || step + 1 == k_cast3_max_steps) {
            out->hit = true;
            out->t = t;
            out->normal = n;
            out->point = pt + n * target.radius;
            return true;
        }
        // Half the tolerance held back, so the step cannot round its way past the surface.
        t += (gap - 0.5f * k_cast3_tolerance) / closing;
        if (t >= 1.0f) return false;
    }
}

// ---- the hull builder -------------------------------------------------------------------

bool hull3_build(const point3* points, u32 count, Hull3Storage* out) {
    *out = Hull3Storage{};
    if (count < 4) return false;
    aabb3 box = aabb3_empty();
    for (u32 i = 0; i < count; ++i) box = aabb3_grow(box, points[i]);
    f32 size = length(box.max - box.min);
    if (!(size > 0.0f)) return false;
    f32 eps = size * 1e-5f; // how far off a plane still counts as on it

    // Faces: every plane through three points that has all the others on one side.
    for (u32 i = 0; i < count; ++i)
        for (u32 j = i + 1; j < count; ++j) {
            vec3 e1 = points[j] - points[i];
            f32 l1 = length_sq(e1);
            if (!(l1 > eps * eps)) continue;
            for (u32 k = j + 1; k < count; ++k) {
                vec3 e2 = points[k] - points[i];
                vec3 n = cross(e1, e2);
                f32 nn = length_sq(n);
                if (!(nn > 1e-6f * l1 * length_sq(e2))) continue; // in a line, or nearly
                n = n / sqrt(nn);
                f32 d = -dot(n, as_vec(points[i]));
                bool front = false, back = false;
                for (u32 m = 0; m < count && !(front && back); ++m) {
                    f32 side = dot(n, as_vec(points[m])) + d;
                    if (side > eps) front = true;
                    else if (side < -eps) back = true;
                }
                if (front == back) continue; // points on both sides, or every point on it
                if (front) { n = -n; d = -d; }
                bool known = false;
                for (u32 p = 0; p < out->plane_count && !known; ++p)
                    known = dot(out->planes[p].n, n) > 0.0f && fabs(plane3_distance(out->planes[p], points[i])) <= eps &&
                            fabs(plane3_distance(out->planes[p], points[j])) <= eps && fabs(plane3_distance(out->planes[p], points[k])) <= eps;
                if (known) continue;
                if (out->plane_count == k_hull3_max_planes) { *out = Hull3Storage{}; return false; }
                out->planes[out->plane_count++] = plane3{n, d};
            }
        }
    if (out->plane_count < 4) { *out = Hull3Storage{}; return false; }

    // Corners: the points on three faces or more, each place once.
    for (u32 i = 0; i < count; ++i) {
        u32 on = 0;
        for (u32 p = 0; p < out->plane_count; ++p) on += fabs(plane3_distance(out->planes[p], points[i])) <= eps;
        if (on < 3) continue;
        bool known = false;
        for (u32 c = 0; c < out->point_count && !known; ++c) known = length_sq(out->points[c] - points[i]) <= eps * eps;
        if (known) continue;
        if (out->point_count == k_hull3_max_points) { *out = Hull3Storage{}; return false; }
        out->points[out->point_count++] = points[i];
    }
    if (out->point_count < 4) { *out = Hull3Storage{}; return false; }

    // Edges: two corners that share two faces.
    for (u32 i = 0; i < out->point_count; ++i)
        for (u32 j = i + 1; j < out->point_count; ++j) {
            u32 shared = 0;
            for (u32 p = 0; p < out->plane_count; ++p)
                shared += fabs(plane3_distance(out->planes[p], out->points[i])) <= eps && fabs(plane3_distance(out->planes[p], out->points[j])) <= eps;
            if (shared < 2) continue;
            if (out->edge_count == k_hull3_max_edges) { *out = Hull3Storage{}; return false; }
            out->edges[out->edge_count * 2] = (u8)i;
            out->edges[out->edge_count * 2 + 1] = (u8)j;
            ++out->edge_count;
        }
    return true;
}

} // namespace kv
