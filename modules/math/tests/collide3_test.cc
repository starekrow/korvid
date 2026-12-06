// The collision shapes against brute force: closest points against sampled ones, every
// pair of cores against the proof that convex shapes allow (the two points are in their
// shapes, and a plane between them has each shape wholly on its side) and against sampled
// points, rays against a march along them, casts against the same move in small steps;
// the hull builder on a cube and on clouds; and one hash of many answers, which every
// platform must match (the constant was taken on Linux).
#include "korvid/math/math3.h"
#include "korvid/core/format.h"
#include "korvid/core/random.h"
#include "korvid/core/test.h"

namespace {

using namespace kv;

constexpr f32 k_eps = 1e-3f; // a millimeter: what a float GJK gives among shapes a few meters across

vec3 rand_vec(Rng& r, f32 s) { return vec3{r.range(-s, s), r.range(-s, s), r.range(-s, s)}; }
point3 rand_point(Rng& r, f32 s) { return as_point(rand_vec(r, s)); }
// The draws are sequenced by statements, never as the operands of one call or operator, whose
// order the compiler chooses (gcc and cl take them right to left, clang left to right): every
// compiler draws the same numbers. The order is the one gcc chose, which the hash below has.
quat rand_quat(Rng& r) {
    f32  angle = r.range(-3.0f, 3.0f);
    vec3 axis  = rand_vec(r, 1.0f) + vec3{0.01f, 0.0f, 0.0f};
    return quat_axis_angle(axis, angle);
}

// Three hulls for the run: a few corners, more, and many.
constinit Hull3Storage g_hulls[3] = {};
constinit hull3 g_hull_views[3] = {};

void make_hulls(TestCtx& c) {
    Rng r = Rng::seeded(0x4011, 3);
    const u32 counts[3] = {8, 20, 48};
    for (u32 h = 0; h < 3; ++h) {
        point3 pts[48];
        for (u32 i = 0; i < counts[h]; ++i) {
            // On a squashed sphere, so most of them are corners.
            vec3 v = normalize(rand_vec(r, 1.0f) + vec3{0.001f, 0.0f, 0.0f});
            pts[i] = point3{v.x * 0.9f, v.y * 0.6f, v.z * 0.75f};
        }
        KV_CHECK(c, hull3_build(pts, counts[h], &g_hulls[h]));
        g_hull_views[h] = hull3_of(g_hulls[h]);
    }
}

// A random core of `kind`, somewhere within a few meters of the origin.
convex3 rand_core(Rng& r, Convex3Kind kind) {
    point3 at = rand_point(r, 2.5f);
    switch (kind) {
    case Convex3Kind::Point: return convex3_of(at);
    case Convex3Kind::Segment: return convex3_of(segment3{at, at + rand_vec(r, 1.5f)});
    case Convex3Kind::Triangle: return convex3_of(triangle3{at, at + rand_vec(r, 1.5f), at + rand_vec(r, 1.5f)});
    case Convex3Kind::Box: return convex3_of(obb3{at, rand_quat(r), vec3{r.range(0.1f, 1.2f), r.range(0.1f, 1.2f), r.range(0.1f, 1.2f)}});
    case Convex3Kind::Hull: {
        quat rot = rand_quat(r);
        return convex3_of(&g_hull_views[r.below(3)], at, rot);
    }
    }
    return convex3_of(at);
}

vec3 local_of(const convex3& s, point3 p) { vec3 d = p - s.p[0]; return vec3{dot(s.rot.x, d), dot(s.rot.y, d), dot(s.rot.z, d)}; }

// Whether p is in the core, give or take eps.
bool core_has(const convex3& s, point3 p, f32 eps) {
    switch (s.kind) {
    case Convex3Kind::Point: return distance(s.p[0], p) <= eps;
    case Convex3Kind::Segment: return distance(closest_on_segment(segment3{s.p[0], s.p[1]}, p), p) <= eps;
    case Convex3Kind::Triangle: return distance(closest_on_triangle(triangle3{s.p[0], s.p[1], s.p[2]}, p), p) <= eps;
    case Convex3Kind::Box: {
        vec3 l = vabs(local_of(s, p));
        return l.x <= s.half.x + eps && l.y <= s.half.y + eps && l.z <= s.half.z + eps;
    }
    case Convex3Kind::Hull: {
        point3 l = as_point(local_of(s, p));
        for (u32 i = 0; i < s.hull->plane_count; ++i)
            if (plane3_distance(s.hull->planes[i], l) > eps) return false;
        return true;
    }
    }
    return false;
}

// A random point of the core.
point3 rand_in(Rng& r, const convex3& s) {
    switch (s.kind) {
    case Convex3Kind::Point: return s.p[0];
    case Convex3Kind::Segment: return lerp(s.p[0], s.p[1], r.unit());
    case Convex3Kind::Triangle: {
        f32 u = r.unit(), v = r.unit();
        if (u + v > 1.0f) { u = 1.0f - u; v = 1.0f - v; }
        return s.p[0] + (s.p[1] - s.p[0]) * u + (s.p[2] - s.p[0]) * v;
    }
    case Convex3Kind::Box:
    {
        f32 z = r.range(-s.half.z, s.half.z), y = r.range(-s.half.y, s.half.y), x = r.range(-s.half.x, s.half.x);
        return s.p[0] + s.rot.x * x + s.rot.y * y + s.rot.z * z;
    }
    case Convex3Kind::Hull: {
        vec3 sum{};
        f32 total = 0.0f;
        for (u32 i = 0; i < 4; ++i) {
            f32 w = r.unit() + 0.01f;
            sum += as_vec(s.hull->points[r.below(s.hull->point_count)]) * w;
            total += w;
        }
        return s.p[0] + s.rot * (sum / total);
    }
    }
    return s.p[0];
}

constexpr Convex3Kind k_kinds[] = {Convex3Kind::Point, Convex3Kind::Segment, Convex3Kind::Triangle, Convex3Kind::Box, Convex3Kind::Hull};

// ---- the closed forms against sampled points -------------------------------------------

void test_closest(TestCtx& c) {
    c.begin("collide3 closest");
    Rng r = Rng::seeded(0xc105e, 1);
    bool on_shape = true, none_nearer = true, near_enough = true;
    for (u32 n = 0; n < 300; ++n) {
        segment3 a{rand_point(r, 2), rand_point(r, 2)}, b{rand_point(r, 2), rand_point(r, 2)};
        if (n % 7 == 0) b.b = b.a + (a.b - a.a) * r.range(-1.5f, 1.5f); // parallel
        if (n % 11 == 0) b.b = b.a;                                    // a point
        triangle3 t{rand_point(r, 2), rand_point(r, 2), rand_point(r, 2)};
        point3 p = rand_point(r, 3);

        // Segment and segment.
        point3 pa, pb;
        f32 d = sqrt(closest_segments(a, b, &pa, &pb));
        on_shape = on_shape && nearly(distance(pa, pb), d, 1e-4f) && distance(closest_on_segment(a, pa), pa) < 1e-4f && distance(closest_on_segment(b, pb), pb) < 1e-4f;
        f32 brute = KV_INF;
        const u32 steps = 64;
        for (u32 i = 0; i <= steps; ++i)
            for (u32 j = 0; j <= steps; ++j) {
                f32 x = distance(lerp(a.a, a.b, (f32)i / steps), lerp(b.a, b.b, (f32)j / steps));
                if (x < brute) brute = x;
            }
        none_nearer = none_nearer && brute >= d - 1e-4f;
        near_enough = near_enough && brute <= d + (distance(a.a, a.b) + distance(b.a, b.b)) / steps;

        // Point and triangle, segment and triangle: the triangle sampled on a grid.
        point3 q = closest_on_triangle(t, p);
        point3 qs, qt;
        f32 dst = sqrt(closest_segment_triangle(a, t, &qs, &qt));
        on_shape = on_shape && distance(closest_on_triangle(t, q), q) < 1e-4f && nearly(distance(qs, qt), dst, 1e-4f) &&
                   distance(closest_on_segment(a, qs), qs) < 1e-4f && distance(closest_on_triangle(t, qt), qt) < 1e-4f;
        f32 brute_p = KV_INF, brute_s = KV_INF;
        const u32 grid = 40;
        for (u32 i = 0; i <= grid; ++i)
            for (u32 j = 0; i + j <= grid; ++j) {
                point3 x = t.a + (t.b - t.a) * ((f32)i / grid) + (t.c - t.a) * ((f32)j / grid);
                f32 dp = distance(x, p);
                if (dp < brute_p) brute_p = dp;
                f32 ds = distance(closest_on_segment(a, x), x); // exact from each sample to the segment
                if (ds < brute_s) brute_s = ds;
            }
        f32 cell = (distance(t.a, t.b) + distance(t.a, t.c)) / grid;
        none_nearer = none_nearer && brute_p >= distance(p, q) - 1e-4f && brute_s >= dst - 1e-4f;
        near_enough = near_enough && brute_p <= distance(p, q) + cell && brute_s <= dst + cell;

        // Point and box: the answer is in the box, and no point of the box is nearer.
        convex3 box = rand_core(r, Convex3Kind::Box);
        obb3 ob{box.p[0], quat_from_mat3(box.rot), box.half};
        point3 qb = closest_on_obb(ob, p);
        on_shape = on_shape && core_has(box, qb, 1e-4f);
        for (u32 i = 0; i < 200; ++i) none_nearer = none_nearer && distance(rand_in(r, box), p) >= distance(qb, p) - 1e-4f;
        point3 inside = rand_in(r, box);
        on_shape = on_shape && distance(closest_on_obb(ob, inside), inside) < 1e-4f; // a point inside is its own
    }
    KV_CHECK(c, on_shape);
    KV_CHECK(c, none_nearer);
    KV_CHECK(c, near_enough);

    // A segment through a triangle is distance 0, at the crossing.
    triangle3 flat{point3{-1, 0, -1}, point3{1, 0, -1}, point3{0, 0, 1}};
    point3 x, y;
    KV_CHECK(c, closest_segment_triangle(segment3{point3{0, 1, 0}, point3{0, -1, 0}}, flat, &x, &y) == 0.0f && nearly(x, point3{0, 0, 0}) && x == y);
    KV_CHECK(c, nearly(sqrt(closest_segment_triangle(segment3{point3{0, 2, 0}, point3{0, 0.5f, 0}}, flat, &x, &y)), 0.5f));
}

// ---- every pair of cores ----------------------------------------------------------------

void test_distance(TestCtx& c) {
    c.begin("collide3 distance");
    Rng r = Rng::seeded(0xd157, 2);
    bool in_shapes = true, is_distance = true, separated = true, none_nearer = true, shared = true, symmetric = true;
    u32 apart = 0, touching = 0;
    for (Convex3Kind ka : k_kinds)
        for (Convex3Kind kb : k_kinds)
            for (u32 n = 0; n < 80; ++n) {
                convex3 a = rand_core(r, ka), b = rand_core(r, kb);
                point3 pa, pb;
                f32 d = convex3_distance(a, b, &pa, &pb);
                in_shapes = in_shapes && core_has(a, pa, k_eps) && core_has(b, pb, k_eps);
                is_distance = is_distance && fabs(distance(pa, pb) - d) <= (d > 0.0f ? k_eps : 1e-2f);
                point3 qa, qb;
                symmetric = symmetric && fabs(convex3_distance(b, a, &qb, &qa) - d) <= k_eps;
                if (d > k_eps) {
                    ++apart;
                    // The plane across the line between the points has each shape on its side.
                    vec3 nrm = (pa - pb) / d;
                    separated = separated && dot(convex3_support(a, -nrm) - pa, nrm) >= -k_eps && dot(convex3_support(b, nrm) - pb, nrm) <= k_eps;
                } else if (d == 0.0f) {
                    ++touching;
                    shared = shared && core_has(a, pb, 1e-2f) && core_has(b, pa, 1e-2f);
                }
                for (u32 i = 0; i < 16; ++i) {
                    point3 xa = rand_in(r, a);
                    for (u32 j = 0; j < 16; ++j) none_nearer = none_nearer && distance(xa, rand_in(r, b)) >= d - k_eps;
                }
            }
    KV_CHECK(c, in_shapes);
    KV_CHECK(c, is_distance);
    KV_CHECK(c, separated);
    KV_CHECK(c, none_nearer);
    KV_CHECK(c, shared);
    KV_CHECK(c, symmetric);
    KV_CHECK(c, apart > 1000 && touching > 50); // both kinds of case were met

    // Overlap: by the radii for round shapes, and touching is not overlapping.
    convex3 s1 = convex3_of(sphere3{point3{0, 0, 0}, 1.0f}), s2 = convex3_of(sphere3{point3{2, 0, 0}, 1.0f});
    KV_CHECK(c, !convex3_overlaps(s1, s2));
    KV_CHECK(c, convex3_overlaps(s1, convex3_of(sphere3{point3{1.999f, 0, 0}, 1.0f})));
    convex3 crate = convex3_of(aabb3{point3{-1, -1, -1}, point3{1, 1, 1}});
    KV_CHECK(c, convex3_overlaps(crate, convex3_of(sphere3{point3{0.2f, 0.1f, 0}, 0.1f})));  // inside it
    KV_CHECK(c, convex3_overlaps(crate, convex3_of(sphere3{point3{1.4f, 0, 0}, 0.5f})));
    KV_CHECK(c, !convex3_overlaps(crate, convex3_of(sphere3{point3{1.6f, 0, 0}, 0.5f})));
    KV_CHECK(c, convex3_overlaps(crate, convex3_of(obb3{point3{1.5f, 1.5f, 0}, quat_axis_angle(vec3_z(), KV_PI * 0.25f), vec3{1, 1, 1}})));
    KV_CHECK(c, !convex3_overlaps(crate, convex3_of(obb3{point3{2.5f, 2.5f, 0}, quat_axis_angle(vec3_z(), KV_PI * 0.25f), vec3{1, 1, 1}})));
    KV_CHECK(c, convex3_overlaps(convex3_of(capsule3{point3{0, 3, 0}, point3{0, 1.2f, 0}, 0.3f}), crate));
    KV_CHECK(c, !convex3_overlaps(convex3_of(capsule3{point3{0, 3, 0}, point3{0, 1.4f, 0}, 0.3f}), crate));
    // Placed: a box turned and moved is where its corners went, and so is what it meets.
    convex3 placed = convex3_placed(crate, point3{10, 0, 0}, quat_axis_angle(vec3_y(), KV_PI * 0.25f));
    KV_CHECK(c, nearly(convex3_support(placed, vec3{1, 0, 0}).x, 10.0f + sqrt(2.0f), 1e-4f));
    KV_CHECK(c, convex3_overlaps(placed, convex3_of(sphere3{point3{11.3f, 0, 0}, 0.05f})) && !convex3_overlaps(placed, convex3_of(sphere3{point3{11.3f, 0, 1.0f}, 0.05f})));
    aabb3 bounds = convex3_bounds(convex3_of(capsule3{point3{0, 0, 0}, point3{1, 2, 0}, 0.5f}));
    KV_CHECK(c, nearly(bounds.min, point3{-0.5f, -0.5f, -0.5f}) && nearly(bounds.max, point3{1.5f, 2.5f, 0.5f}));
}

// ---- rays against a march ----------------------------------------------------------------

void test_rays(TestCtx& c) {
    c.begin("collide3 rays");
    Rng r = Rng::seeded(0x4a75, 3);
    bool found = true, on_surface = true, first = true, faces = true, supports = true;
    u32 hits = 0, misses = 0;
    for (Convex3Kind k : k_kinds)
        for (u32 rounded = 0; rounded < 2; ++rounded)
            for (u32 n = 0; n < 150; ++n) {
                convex3 s = rand_core(r, k);
                if (rounded || k == Convex3Kind::Point || k == Convex3Kind::Segment) s.radius = r.range(0.1f, 0.8f);
                ray3 ray{rand_point(r, 5), vec3{}};
                // Mostly at the shape, so that most rays have something to say.
                f32 speed = r.range(0.5f, 2.0f);
                point3 aim;
                if (n % 4) {
                    vec3 off = rand_vec(r, 0.6f);
                    aim = rand_in(r, s) + off;
                } else {
                    aim = rand_point(r, 5);
                }
                ray.dir = normalize(aim - ray.origin) * speed;
                const f32 max_t = 12.0f / length(ray.dir);
                f32 t = -1.0f;
                vec3 nrm{};
                bool hit = ray3_convex(ray, max_t, s, &t, &nrm);
                // The march: the first step well inside (a triangle has no inside: the step
                // that crosses its plane within it instead).
                const u32 steps = 3000;
                i32 inside_at = -1, crossed_at = -1;
                bool is_flat = k == Convex3Kind::Triangle && s.radius == 0.0f;
                f32 prev_side = 0.0f;
                vec3 tn = is_flat ? normalize(cross(s.p[1] - s.p[0], s.p[2] - s.p[0])) : vec3{};
                for (u32 i = 0; i <= steps && inside_at < 0 && crossed_at < 0; ++i) {
                    point3 p = ray3_at(ray, max_t * (f32)i / steps);
                    if (is_flat) {
                        f32 side = dot(tn, p - s.p[0]);
                        // Well within it: every barycentric weight of the crossing over 0.05.
                        vec3 v0 = s.p[1] - s.p[0], v1 = s.p[2] - s.p[0], v2 = (p - tn * side) - s.p[0];
                        f32 d00 = dot(v0, v0), d01 = dot(v0, v1), d11 = dot(v1, v1), d20 = dot(v2, v0), d21 = dot(v2, v1);
                        f32 den = d00 * d11 - d01 * d01;
                        f32 bv = den > 0.0f ? (d11 * d20 - d01 * d21) / den : -1.0f, bw = den > 0.0f ? (d00 * d21 - d01 * d20) / den : -1.0f;
                        if (i && side * prev_side < 0.0f && bv > 0.05f && bw > 0.05f && bv + bw < 0.95f)
                            crossed_at = (i32)i;
                        prev_side = side;
                    } else if (convex3_distance(convex3_of(p), s) <= (s.radius > 0.0f ? s.radius - 2.0f * k_eps : 0.0f)) {
                        inside_at = (i32)i;
                    }
                }
                i32 brute = is_flat ? crossed_at : inside_at;
                if (brute >= 0) found = found && hit;
                if (!hit) { ++misses; continue; }
                ++hits;
                point3 at = ray3_at(ray, t);
                on_surface = on_surface && fabs(convex3_distance(convex3_of(at), s) - s.radius) <= (t > 0.0f ? k_eps : KV_INF);
                if (brute >= 0) first = first && t <= max_t * ((f32)brute + 1.0f) / steps;
                faces = faces && nearly(length(nrm), 1.0f, 1e-3f) && dot(nrm, ray.dir) <= 1e-3f * length(ray.dir);
                // The shape is behind the plane at the hit.
                if (t > 0.0f) supports = supports && dot(convex3_support(s, nrm) - at, nrm) + s.radius <= 2.0f * k_eps;
            }
    KV_CHECK(c, found);
    KV_CHECK(c, on_surface);
    KV_CHECK(c, first);
    KV_CHECK(c, faces);
    KV_CHECK(c, supports);
    KV_CHECK(c, hits > 400 && misses > 100);

    // By hand: each shape head on, from inside, and past it.
    f32 t = 0.0f;
    vec3 n;
    ray3 along{point3{-5, 0, 0}, vec3{1, 0, 0}};
    KV_CHECK(c, ray3_sphere(along, sphere3{point3{0, 0, 0}, 1}, &t, &n) && nearly(t, 4.0f) && nearly(n, vec3{-1, 0, 0}));
    KV_CHECK(c, ray3_sphere(ray3{point3{0.5f, 0, 0}, vec3{1, 0, 0}}, sphere3{point3{0, 0, 0}, 1}, &t, &n) && t == 0.0f && nearly(n, vec3{-1, 0, 0}));
    KV_CHECK(c, !ray3_sphere(ray3{point3{5, 0, 0}, vec3{1, 0, 0}}, sphere3{point3{0, 0, 0}, 1}, &t, &n));
    KV_CHECK(c, ray3_capsule(along, capsule3{point3{0, -1, 0}, point3{0, 1, 0}, 0.5f}, &t, &n) && nearly(t, 4.5f) && nearly(n, vec3{-1, 0, 0}));
    KV_CHECK(c, ray3_capsule(ray3{point3{0, 5, 0}, vec3{0, -1, 0}}, capsule3{point3{0, -1, 0}, point3{0, 1, 0}, 0.5f}, &t, &n) && nearly(t, 3.5f) && nearly(n, vec3{0, 1, 0}));
    obb3 turned{point3{0, 0, 0}, quat_axis_angle(vec3_y(), KV_PI * 0.25f), vec3{1, 1, 1}};
    KV_CHECK(c, ray3_obb(along, turned, &t, &n) && nearly(t, 5.0f - sqrt(2.0f), 1e-4f));
    KV_CHECK(c, ray3_obb(ray3{point3{0, 5, 0}, vec3{0, -2, 0}}, turned, &t, &n) && nearly(t, 2.0f) && nearly(n, vec3{0, 1, 0}));
    triangle3 wall{point3{0, -1, -1}, point3{0, 1, -1}, point3{0, 0, 1}};
    KV_CHECK(c, ray3_triangle(along, wall, &t, &n) && nearly(t, 5.0f) && nearly(n, vec3{-1, 0, 0}));
    KV_CHECK(c, ray3_triangle(ray3{point3{5, 0, 0}, vec3{-1, 0, 0}}, wall, &t, &n) && nearly(n, vec3{1, 0, 0})); // the other side
    KV_CHECK(c, !ray3_triangle(ray3{point3{-5, 3, 0}, vec3{1, 0, 0}}, wall, &t, &n));
    KV_CHECK(c, !ray3_convex(along, 3.0f, convex3_of(sphere3{point3{0, 0, 0}, 1}), &t, &n)); // past max_t
}

// ---- casts against the same move in small steps --------------------------------------------

void test_casts(TestCtx& c) {
    c.begin("collide3 casts");
    Rng r = Rng::seeded(0xca57, 4);
    bool found = true, not_past = true, at_surface = true, faces = true, grazes = true, started = true;
    u32 hits = 0, misses = 0, ran_out = 0, total = 0;
    for (Convex3Kind k : k_kinds)
        for (u32 n = 0; n < 240; ++n) {
            convex3 target = rand_core(r, k);
            if (n % 2 || k == Convex3Kind::Point) target.radius = r.range(0.05f, 0.6f);
            point3 from = rand_point(r, 5);
            convex3 mover = n % 3 ? convex3_of(capsule3{from, from + rand_vec(r, 0.8f), r.range(0.1f, 0.5f)}) : convex3_of(sphere3{from, r.range(0.1f, 0.5f)});
            point3 aim;
            if (n % 5) {
                vec3 off = rand_vec(r, 0.8f);
                aim = rand_in(r, target) + off;
            } else {
                aim = rand_point(r, 5);
            }
            vec3 delta = aim - from;
            delta = delta * r.range(0.6f, 1.6f);
            f32 len = length(delta);
            if (!(len > 0.1f)) continue;
            ++total;
            Cast3 got;
            bool hit = convex3_cast(mover, delta, target, &got);
            const u32 steps = 3000;
            i32 brute = -1;
            for (u32 i = 0; i <= steps && brute < 0; ++i)
                if (convex3_overlaps(convex3_moved(mover, delta * ((f32)i / steps)), target)) brute = (i32)i;
            auto gap_at = [&](f32 t) { return convex3_distance(convex3_moved(mover, delta * t), target) - mover.radius - target.radius; };
            if (brute == 0) { // it started inside: a hit is at the start, or it was moving out
                started = started && (!hit || got.t == 0.0f);
                continue;
            }
            if (brute > 0) found = found && hit;
            if (!hit) { ++misses; continue; }
            ++hits;
            f32 gap = gap_at(got.t);
            bool out_of_steps = gap > 1.5f * k_cast3_tolerance;
            ran_out += out_of_steps;
            // Short of the surface, never past it; and no later than the steps found it.
            at_surface = at_surface && gap >= 0.25f * k_cast3_tolerance - 2e-5f;
            if (brute > 0) not_past = not_past && got.t <= ((f32)brute + 1.0f) / steps;
            else grazes = grazes && (gap <= 1.5f * k_cast3_tolerance || out_of_steps); // a pass within the tolerance
            faces = faces && nearly(length(got.normal), 1.0f, 1e-3f) && dot(got.normal, delta) < 0.0f;
            if (!out_of_steps) faces = faces && fabs(convex3_distance(convex3_of(got.point), target) - target.radius) <= k_eps;
        }
    KV_CHECK(c, found);
    KV_CHECK(c, not_past);
    KV_CHECK(c, at_surface);
    KV_CHECK(c, faces);
    KV_CHECK(c, grazes);
    KV_CHECK(c, started);
    KV_CHECK(c, hits > 400 && misses > 100);
    KV_CHECK(c, ran_out * 50 <= total); // the cap is met by a graze now and then, not as a rule

    // A capsule dropped on a floor stops the tolerance above it, the floor's normal up.
    convex3 floor = convex3_of(aabb3{point3{-10, -1, -10}, point3{10, 0, 10}});
    convex3 man = convex3_of(capsule3{point3{0, 2.5f, 0}, point3{0, 3.5f, 0}, 0.5f}); // its feet at y = 2
    Cast3 hit;
    KV_CHECK(c, convex3_cast(man, vec3{0, -5, 0}, floor, &hit));
    KV_CHECK(c, hit.t * 5.0f <= 2.0f - 0.25f * k_cast3_tolerance && hit.t * 5.0f >= 2.0f - 1.5f * k_cast3_tolerance);
    KV_CHECK(c, nearly(hit.normal, vec3{0, 1, 0}) && nearly(hit.point, point3{0, 0, 0}, 1e-3f));
    // Along the floor a millimeter above it, and across the seam between two floors: no hit.
    convex3 low = convex3_moved(man, vec3{0, -1.999f, 0});
    KV_CHECK(c, !convex3_cast(low, vec3{8, 0, 3}, floor, &hit));
    convex3 left = convex3_of(aabb3{point3{-10, -1, -10}, point3{0, 0, 10}}), right = convex3_of(aabb3{point3{0, -1, -10}, point3{10, 0, 10}});
    KV_CHECK(c, !convex3_cast(convex3_moved(low, vec3{-2, 0, 0}), vec3{4, 0, 0}, left, &hit) && !convex3_cast(convex3_moved(low, vec3{-2, 0, 0}), vec3{4, 0, 0}, right, &hit));
    // Touching and going in is a hit at the start; touching and going out is none.
    convex3 touching = convex3_moved(man, vec3{0, -2.0f, 0});
    KV_CHECK(c, convex3_cast(touching, vec3{0, -1, 0}, floor, &hit) && hit.t == 0.0f);
    KV_CHECK(c, !convex3_cast(touching, vec3{0, 1, 0}, floor, &hit));
    // Sunk in to its core: a hit at the start with no normal, whichever way it goes.
    KV_CHECK(c, convex3_cast(convex3_moved(man, vec3{0, -3.0f, 0}), vec3{0, 1, 0}, floor, &hit) && hit.t == 0.0f && hit.normal == vec3{});
}

// ---- the hull builder ----------------------------------------------------------------------

void test_hull(TestCtx& c) {
    c.begin("collide3 hull");
    // A cube's corners, with its center, its faces' centers and a corner twice: 8, 6, 12.
    point3 pts[32];
    u32 n = 0;
    for (u32 i = 0; i < 8; ++i) pts[n++] = point3{i & 1 ? 1.0f : -1.0f, i & 2 ? 1.0f : -1.0f, i & 4 ? 1.0f : -1.0f};
    pts[n++] = point3{0, 0, 0};
    pts[n++] = point3{1, 0, 0}; pts[n++] = point3{0, -1, 0}; pts[n++] = point3{0, 0, 1};
    pts[n++] = point3{1, 1, 1};
    pts[n++] = point3{1, 0.5f, 1}; // on an edge
    Hull3Storage cube;
    KV_CHECK(c, hull3_build(pts, n, &cube));
    KV_CHECK(c, cube.point_count == 8 && cube.plane_count == 6 && cube.edge_count == 12);
    bool axis = true;
    for (u32 i = 0; i < cube.plane_count; ++i) axis = axis && nearly(cube.planes[i].d, -1.0f) && nearly(fabs(cube.planes[i].n.x) + fabs(cube.planes[i].n.y) + fabs(cube.planes[i].n.z), 1.0f);
    KV_CHECK(c, axis);

    // Refused: too few, flat.
    Hull3Storage none;
    KV_CHECK(c, !hull3_build(pts, 3, &none) && none.point_count == 0);
    point3 flat[5] = {point3{0, 0, 0}, point3{1, 0, 0}, point3{0, 0, 1}, point3{1, 0, 1}, point3{0.5f, 0, 0.5f}};
    KV_CHECK(c, !hull3_build(flat, 5, &none));

    // The test's own hulls, and clouds with most points inside: every point is behind every
    // plane, and corners, edges and faces count as Euler says a solid's do.
    Rng r = Rng::seeded(0x4011, 9);
    bool behind = true, euler = true;
    for (u32 h = 0; h < 3; ++h) euler = euler && g_hulls[h].point_count + g_hulls[h].plane_count == g_hulls[h].edge_count + 2;
    for (u32 cloud = 0; cloud < 20; ++cloud) {
        point3 cp[200];
        u32 count = 20 + r.below(180);
        for (u32 i = 0; i < count; ++i) cp[i] = rand_point(r, 1.0f);
        Hull3Storage hs;
        if (!hull3_build(cp, count, &hs)) { euler = false; continue; }
        for (u32 i = 0; i < count; ++i)
            for (u32 p = 0; p < hs.plane_count; ++p) behind = behind && plane3_distance(hs.planes[p], cp[i]) <= 1e-4f;
        euler = euler && hs.point_count + hs.plane_count == hs.edge_count + 2;
    }
    KV_CHECK(c, behind);
    KV_CHECK(c, euler);
    // More corners than a hull holds: refused.
    point3 ball[100];
    for (u32 i = 0; i < 100; ++i) ball[i] = as_point(normalize(rand_vec(r, 1.0f) + vec3{0.001f, 0, 0}));
    KV_CHECK(c, !hull3_build(ball, 100, &none) && none.plane_count == 0);
}

// ---- one hash of many answers ----------------------------------------------------------------

void test_collide_hash(TestCtx& c) {
    c.begin("collide3 hash");
    u64 h = 0xcbf29ce484222325ull;
    auto mix = [&h](f32 v) {
        u32 b = __builtin_bit_cast(u32, v);
        for (i32 i = 0; i < 4; i++) { h ^= (b >> (8 * i)) & 0xff; h *= 0x100000001b3ull; }
    };
    Rng r = Rng::seeded(0x4a54, 5);
    for (u32 n = 0; n < 4000; ++n) {
        convex3 a = rand_core(r, k_kinds[n % 5]), b = rand_core(r, k_kinds[(n / 5) % 5]);
        a.radius = n % 3 ? 0.25f : 0.0f;
        point3 pa, pb;
        mix(convex3_distance(a, b, &pa, &pb));
        mix(pa.x); mix(pa.y); mix(pa.z); mix(pb.x); mix(pb.y); mix(pb.z);
        Cast3 hit;
        convex3_cast(a, as_vec(b.p[0]) - as_vec(a.p[0]), b, &hit);
        mix(hit.t); mix(hit.normal.x); mix(hit.normal.y); mix(hit.normal.z); mix(hit.point.x);
        f32 t = 0.0f;
        vec3 nrm{};
        if (ray3_convex(ray3{a.p[0], b.p[0] - a.p[0]}, 2.0f, b, &t, &nrm)) { mix(t); mix(nrm.x); mix(nrm.y); mix(nrm.z); }
    }
    for (const Hull3Storage& hs : g_hulls) {
        mix((f32)hs.point_count); mix((f32)hs.plane_count); mix((f32)hs.edge_count);
        for (u32 i = 0; i < hs.plane_count; ++i) { mix(hs.planes[i].n.x); mix(hs.planes[i].n.y); mix(hs.planes[i].n.z); mix(hs.planes[i].d); }
    }
    const u64 want = 0xb6df983e2c77a05cull;
    if (h != want) print_err("math: the collision answers hash to 0x%016llxull, not 0x%016llxull\n", (unsigned long long)h, (unsigned long long)want);
    KV_CHECK(c, h == want);
}

} // namespace

void test_collide3(kv::TestCtx& c) {
    make_hulls(c);
    test_closest(c);
    test_distance(c);
    test_rays(c);
    test_casts(c);
    test_hull(c);
    test_collide_hash(c);
}
