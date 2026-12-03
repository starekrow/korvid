// Korvid lok: the baked static collision (docs/PRDs/3D-Slice-3-PRD.md, "The static world").
// What never moves, as one block of bytes a program reads in place: triangles and convex
// hulls, each with a layer (bits, as a Collider3's) and a surface word of the game's, and a
// BVH over them with four children a node. Little-endian, no pointers, 16-aligned arrays in
// a fixed order after the header.
//
// The cook fills a Static3Writer and writes it; the BVH is built there, binned by surface
// area, in a fixed order, so the same shapes in the same order give the same bytes on every
// platform. static3_read checks the header, the version and every bound and reference
// before a program trusts the block; Static3View then points into the bytes, and the
// queries walk it in the block's own space with no allocation:
//
//   static3_ray    the nearest shape a ray enters
//   static3_cast   the first a moving shape meets (convex3_cast's rules)
//   static3_each   every shape whose box touches a box, in the block's order
//
// The block is content, not state: nothing here is hashed or saved. collision3 installs
// blocks and places them in the world (`collision3_static_add`).
#pragma once
#include "korvid/core/array.h"
#include "korvid/math/math3.h"

namespace kv {

constexpr u32 kStatic3Magic   = 0x4354534Bu; // "KSTC"
constexpr u32 kStatic3Version = 1;
constexpr u32 kStatic3Empty   = 0xFFFFFFFFu; // a node's child that is not there
constexpr u32 kStatic3Leaf    = 0x80000000u; // a child that is items: count in bits 24 to 30, the first in bits 0 to 23
constexpr u32 kStatic3Hull    = 0x80000000u; // an item that is a hull; else a triangle
constexpr u32 kStatic3LeafItems = 4;         // the most items a leaf holds
constexpr u32 kStatic3MaxItems  = 1u << 24;  // triangles and hulls together

struct Static3Header {
    u32 magic, version;
    u32 vertex_count, triangle_count;
    u32 hull_count, hull_point_count, hull_plane_count, hull_edge_count;
    u32 node_count, item_count;
    f32 box_min[3], box_max[3]; // everything in it
    u64 size;                   // the whole block, bytes
};
static_assert(sizeof(Static3Header) == 72, "the block's header");

struct Static3Triangle {
    u32 v[3];    // into the vertices; counter-clockwise from the front, as the mesh wound it
    u32 layer;
    u32 surface;
};

struct Static3Hull {
    u32 first_point, point_count; // into the hulls' points
    u32 first_plane, plane_count; // into the hulls' planes
    u32 first_edge, edge_count;   // into the hulls' edges (two u8 an edge, indices of its own points)
    u32 layer;
    u32 surface;
    f32 box_min[3], box_max[3];
};

// Four children: each a box and what is in it. Children that are nodes come later in the
// array than their parent, which is what the reader checks to know a walk ends.
struct Static3Node {
    f32 min[4][3], max[4][3];
    u32 child[4]; // kStatic3Empty, a node's index, or kStatic3Leaf | count << 24 | first item
};

// A checked block, its arrays in place.
struct Static3View {
    Span<const point3>          vertices;
    Span<const Static3Triangle> triangles;
    Span<const Static3Hull>     hulls;
    Span<const point3>          hull_points;
    Span<const plane3>          hull_planes;
    const u8*                   hull_edges = nullptr;
    Span<const Static3Node>     nodes;  // nodes[0] is the root; none when the block is empty
    Span<const u32>             items;  // a triangle's index, or kStatic3Hull | a hull's
    aabb3                       box;

    triangle3 triangle(u32 i) const { const Static3Triangle& t = triangles[i]; return triangle3{vertices[t.v[0]], vertices[t.v[1]], vertices[t.v[2]]}; }
    hull3     hull(u32 i) const {
        const Static3Hull& h = hulls[i];
        return hull3{hull_points.data + h.first_point, hull_planes.data + h.first_plane, hull_edges + (usize)h.first_edge * 2, h.point_count, h.plane_count, h.edge_count};
    }
    u32 item_count() const { return triangles.len + hulls.len; }
};

// False, with why, unless every bound holds: the header, the version, the size, every
// triangle's vertices, every hull's ranges and its edges' corners, every node's children
// and every item. `data` must be 16-aligned.
bool static3_read(const u8* data, usize size, Static3View* out, const char** why);

// ---- writing (the cook) -----------------------------------------------------------------------

struct Static3Writer {
    Array<point3>          vertices;
    Array<Static3Triangle> triangles;
    Array<Static3Hull>     hulls;
    Array<point3>          hull_points;
    Array<plane3>          hull_planes;
    Array<u8>              hull_edges;

    void init(Allocator* a);
    void free();
    // A vertex's index, for add_triangle. Equal points are not merged.
    u32  add_vertex(point3 p);
    // False, and nothing added, for a triangle with no area or with the block full.
    bool add_triangle(u32 a, u32 b, u32 c, u32 layer, u32 surface);
    // The hull placed by `at` (a rotation and a move: its scale is not applied). False with
    // the block full.
    bool add_hull(const hull3& h, const Placement3& at, u32 layer, u32 surface);
    // The block, appended to `out` at a 16-aligned offset of it: the BVH is built here.
    void write(Array<u8>& out) const;
};

// ---- asking -------------------------------------------------------------------------------------

struct Static3Hit {
    f32    t = 0.0f;      // a ray: in multiples of its dir; a cast: the fraction of the delta
    point3 point;         // on the shape's surface
    vec3   normal;        // unit, facing the ray or the mover; zero for a cast that started
                          // with its core inside the shape (convex3_cast)
    u32    item = 0;      // which: a triangle's index, or kStatic3Hull | a hull's
    u32    layer = 0;
    u32    surface = 0;
    bool   hit = false;
};

// The nearest shape on any of `layers` the ray enters within `max_t`; of two at the same
// t, the one the walk meets first. A triangle is hit from either side.
// Returns: out->hit.
bool static3_ray(const Static3View& v, const ray3& ray, f32 max_t, u32 layers, Static3Hit* out);

// The first shape on any of `layers` that `mover` meets along `delta`, with convex3_cast's
// rules for the tolerance and for a mover that starts touching or inside.
// Returns: out->hit.
bool static3_cast(const Static3View& v, const convex3& mover, vec3 delta, u32 layers, Static3Hit* out);

// What static3_each hands its visitor: the item as a shape, and what it is. A hull's shape
// points at storage of the walk's: use it within the call, or copy what it points to.
struct Static3Item {
    convex3 shape;
    u32     item, layer, surface;
};
// Calls visit(user, item) for every shape on any of `layers` whose box touches `box`, in
// the walk's order, which is the same for the same block and box. The visitor returns false
// to stop the walk.
// Returns: false if a visitor stopped it.
typedef bool (*Static3Visit)(void* user, const Static3Item& item);
bool static3_each(const Static3View& v, const aabb3& box, u32 layers, Static3Visit visit, void* user);

// Whether `shape` overlaps anything on any of `layers`.
bool static3_overlaps(const Static3View& v, const convex3& shape, u32 layers);

} // namespace kv
