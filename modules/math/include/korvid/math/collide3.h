// Korvid math: the collision shapes and the tests between them (3D slice 3): segments,
// triangles, capsules, oriented boxes and convex hulls; closest points and distance, rays
// with the normal at the hit, casts of a shape moved along a delta, and overlaps.
//
// Every shape here is convex, and every one is a core with a radius around it: a sphere is
// a point and a radius, a capsule a segment and a radius, and a box, a triangle or a hull
// has radius 0 (or more, for a rounded one). `convex3` is that, tagged, and the general
// tests take two of them:
//
//   convex3_distance   the distance between the cores and the closest points on them
//   convex3_overlaps   whether the shapes share a point
//   convex3_cast       how far one goes along a delta before it meets the other
//   ray3_convex        where a ray enters one
//
// The distance is exact (a closed form) where a core is a point or a segment and the other
// a point, a segment or a triangle, and a point against a box; every other pair is GJK
// over the cores' support points, with a fixed cap on its iterations and a fixed order
// over the simplex, so the same inputs take the same path on every platform. A cast is
// conservative advancement over that distance: it steps by what cannot yet touch, so it
// stops short of the surface and never past it. Everything goes through kv's scalar
// functions (docs/principles.md, 1: deterministic behavior). No state, no allocation.
//
// Meters, as everywhere in 3D. `collision3` builds its colliders on these.
#pragma once
#include "korvid/math/shapes3.h"

namespace kv {

// The points from a to b.
struct segment3 {
    point3 a, b;
};

// One side is the front: a, b, c counter-clockwise seen from it, as a mesh winds.
struct triangle3 {
    point3 a, b, c;
};

// Every point within `radius` of the segment from a to b: the centers of its end spheres.
struct capsule3 {
    point3 a, b;
    f32    radius = 0.0f;
};

// A box of `half` sizes around `center`, turned by `rotation`.
struct obb3 {
    point3 center;
    quat   rotation;
    vec3   half;
};

// A convex hull in its own space: its corners, its faces' planes facing out, and its edges
// as pairs of corner indices. hull3_build makes one from points; the cook bakes them.
constexpr u32 k_hull3_max_points = 64;
constexpr u32 k_hull3_max_planes = 2 * k_hull3_max_points - 4; // Euler's bound, all faces triangles
constexpr u32 k_hull3_max_edges  = 3 * k_hull3_max_points - 6;
struct hull3 {
    const point3* points = nullptr;
    const plane3* planes = nullptr;
    const u8*     edges  = nullptr; // two corner indices an edge
    u32           point_count = 0, plane_count = 0, edge_count = 0;
};

// Room for the largest hull, and the hull3 over it.
struct Hull3Storage {
    point3 points[k_hull3_max_points];
    plane3 planes[k_hull3_max_planes];
    u8     edges[k_hull3_max_edges * 2];
    u32    point_count = 0, plane_count = 0, edge_count = 0;
};
inline hull3 hull3_of(const Hull3Storage& s) {
    return hull3{s.points, s.planes, s.edges, s.point_count, s.plane_count, s.edge_count};
}

// The convex hull of `count` points into `out`: the points on it in the order given (those
// inside dropped), one plane a face (coplanar triangles are one face), the edges between
// two faces. Brute force over triples, for the cook and for tests, not for a tick: 64
// points take a few milliseconds.
// Returns: false, with `out` empty, for fewer than 4 points, points all in one plane, or a
// hull of more than k_hull3_max_points corners.
bool hull3_build(const point3* points, u32 count, Hull3Storage* out);

// ---- convex3 ---------------------------------------------------------------------------

enum class Convex3Kind : u8 {
    Point,    // p[0]
    Segment,  // p[0] to p[1]
    Triangle, // p[0], p[1], p[2]
    Box,      // `half` sizes along `rot`'s columns around p[0]
    Hull,     // `hull`, turned by `rot` and moved to p[0]
};

// A convex shape as the tests take it: a core and a radius around it. Make one with
// convex3_of; a hull's points must outlive it.
struct convex3 {
    point3       p[3];
    mat3         rot;            // Box, Hull: unit columns
    vec3         half;           // Box
    const hull3* hull = nullptr; // Hull
    f32          radius = 0.0f;
    Convex3Kind   kind = Convex3Kind::Point;
};

convex3 convex3_of(point3 p);
convex3 convex3_of(const sphere3& s);
convex3 convex3_of(const segment3& s);
convex3 convex3_of(const capsule3& c);
convex3 convex3_of(const triangle3& t);
convex3 convex3_of(const obb3& b);
convex3 convex3_of(const aabb3& b);
// The hull turned by `rotation` and then moved to `position`. It keeps the pointer.
convex3 convex3_of(const hull3* hull, point3 position, quat rotation = quat{});

// The shape moved by v.
convex3 convex3_moved(const convex3& s, vec3 v);
// The shape turned by `rotation` about the origin and then moved to `position`: from a
// frame's own space into the space the frame is placed in.
convex3 convex3_placed(const convex3& s, point3 position, quat rotation);
// A box around the shape, radius included.
aabb3 convex3_bounds(const convex3& s);
// The core's point farthest along `dir` (the lowest corner index of a tie).
point3 convex3_support(const convex3& s, vec3 dir);

// ---- closest points ---------------------------------------------------------------------

// The point of the segment nearest p; *t, when asked, is where along it (0 at a, 1 at b).
point3 closest_on_segment(const segment3& s, point3 p, f32* t = nullptr);
// The points of two segments nearest each other, into *on_a and *on_b.
// Returns: the distance between them, squared.
f32 closest_segments(const segment3& a, const segment3& b, point3* on_a, point3* on_b);
// The point of the triangle (its inside and its edges) nearest p.
point3 closest_on_triangle(const triangle3& t, point3 p);
// The points of a segment and a triangle nearest each other; the same point twice where
// the segment passes through.
// Returns: the distance between them, squared.
f32 closest_segment_triangle(const segment3& s, const triangle3& t, point3* on_s, point3* on_t);
// The point of the box nearest p: p itself when it is inside.
point3 closest_on_obb(const obb3& b, point3 p);

// The distance between two shapes' cores, with the closest points on the cores in *on_a
// and *on_b when asked. 0 when the cores touch or pass through each other, and then the
// points are a point they share (or near one). The shapes' radii are not counted: the
// rounded shapes are `convex3_distance(a, b) - a.radius - b.radius` apart, and overlap when
// that is negative.
f32 convex3_distance(const convex3& a, const convex3& b, point3* on_a = nullptr, point3* on_b = nullptr);

// Whether two shapes share a point. Round shapes that touch do not overlap (the distance
// between the cores must be under the radii's sum); two cores that touch do, since a core
// through a core and a core against one are both distance 0.
bool convex3_overlaps(const convex3& a, const convex3& b);

// ---- rays -------------------------------------------------------------------------------
// Each gives the first t >= 0 at which the ray is in the shape, in multiples of `dir`, and
// the shape's unit normal there, facing the ray. A ray that starts inside hits at t = 0
// with the normal against its direction. A triangle is hit from either side.

bool ray3_sphere(const ray3& r, const sphere3& s, f32* t, vec3* normal = nullptr);
bool ray3_capsule(const ray3& r, const capsule3& c, f32* t, vec3* normal = nullptr);
bool ray3_obb(const ray3& r, const obb3& b, f32* t, vec3* normal = nullptr);
bool ray3_triangle(const ray3& r, const triangle3& tri, f32* t, vec3* normal = nullptr);
// The ray in the hull's own space.
bool ray3_hull(const ray3& r, const hull3& h, f32* t, vec3* normal = nullptr);
// Any shape, up to `max_t`. A rounded triangle, box or hull has no closed form: it is a
// point cast (convex3_cast), with a cast's tolerance.
bool ray3_convex(const ray3& r, f32 max_t, const convex3& s, f32* t, vec3* normal = nullptr);

// ---- casts ------------------------------------------------------------------------------

// A cast stops this far from the surface, or up to half of it nearer: 0.1 mm.
constexpr f32 k_cast3_tolerance = 1e-4f;
// The cap on a cast's steps. Flat faces take two or three; a graze along a curve takes most.
constexpr u32 k_cast3_max_steps = 32;

struct Cast3 {
    f32    t = 1.0f;  // the fraction of the delta it moved before the hit
    point3 point;     // on the target's surface
    vec3   normal;    // unit, from the target toward the mover; zero when it started with
                      // its core inside the target's
    bool   hit = false;
};

// `mover` moved along `delta` without turning, against `target`, which stays. A hit is
// where the two come within k_cast3_tolerance; the mover is then still that far, or half
// of it, outside. A mover that starts touching or inside hits at t = 0 only if `delta`
// takes it deeper: moving out, or along, is no hit. A cast that runs out of steps
// (k_cast3_max_steps) reports a hit where it got to: short of the surface, never past it.
// Returns: out->hit.
bool convex3_cast(const convex3& mover, vec3 delta, const convex3& target, Cast3* out);

} // namespace kv
