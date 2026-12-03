// The baked static collision (korvid/lok/static3.h): the writer and its BVH, the checked
// reader, and the walks.
#include "korvid/lok/static3.h"
#include <string.h>

namespace kv {

namespace {

const char* fail(const char** why, const char* text) { if (why) *why = text; return nullptr; }

usize align16(usize n) { return (n + 15) & ~(usize)15; }

// Where each array starts, from the header's counts: one layout for the writer and the reader.
struct Layout {
    usize vertices, triangles, hulls, hull_points, hull_planes, hull_edges, nodes, items, size;
};
// False when the counts do not fit in `limit` bytes (the reader's guard against a header
// that says anything).
bool layout_of(const Static3Header& h, usize limit, Layout* out) {
    usize at = align16(sizeof(Static3Header));
    auto take = [&](u64 count, usize item, usize* where) {
        *where = at;
        u64 bytes = count * item;
        if (bytes > limit || at > limit - (usize)bytes) return false;
        at = align16(at + (usize)bytes);
        return true;
    };
    bool ok = take(h.vertex_count, sizeof(point3), &out->vertices) && take(h.triangle_count, sizeof(Static3Triangle), &out->triangles) &&
              take(h.hull_count, sizeof(Static3Hull), &out->hulls) && take(h.hull_point_count, sizeof(point3), &out->hull_points) &&
              take(h.hull_plane_count, sizeof(plane3), &out->hull_planes) && take((u64)h.hull_edge_count * 2, 1, &out->hull_edges) &&
              take(h.node_count, sizeof(Static3Node), &out->nodes) && take(h.item_count, sizeof(u32), &out->items);
    out->size = at;
    return ok;
}

bool finite3(const f32 v[3]) { return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]); }
bool finite3(point3 p) { return isfinite(p.x) && isfinite(p.y) && isfinite(p.z); }

} // namespace

// ---- reading ----------------------------------------------------------------------------------

bool static3_read(const u8* data, usize size, Static3View* out, const char** why) {
    *out = Static3View{};
    if (!data || ((usize)data & 15) != 0) return fail(why, "the bytes are not 16-aligned"), false;
    if (size < sizeof(Static3Header)) return fail(why, "too short for a header"), false;
    Static3Header h;
    memcpy(&h, data, sizeof h);
    if (h.magic != kStatic3Magic) return fail(why, "not static collision"), false;
    if (h.version != kStatic3Version) return fail(why, "static collision of another version"), false;
    if (h.size != size) return fail(why, "its size is not the header's"), false;
    Layout l;
    if (!layout_of(h, size, &l) || l.size != size) return fail(why, "its arrays do not fit its size"), false;
    if ((u64)h.triangle_count + h.hull_count > kStatic3MaxItems) return fail(why, "more items than a block holds"), false;
    if (!finite3(h.box_min) || !finite3(h.box_max)) return fail(why, "its box is not finite"), false;
    Static3View v;
    v.vertices = Span<const point3>((const point3*)(data + l.vertices), h.vertex_count);
    v.triangles = Span<const Static3Triangle>((const Static3Triangle*)(data + l.triangles), h.triangle_count);
    v.hulls = Span<const Static3Hull>((const Static3Hull*)(data + l.hulls), h.hull_count);
    v.hull_points = Span<const point3>((const point3*)(data + l.hull_points), h.hull_point_count);
    v.hull_planes = Span<const plane3>((const plane3*)(data + l.hull_planes), h.hull_plane_count);
    v.hull_edges = data + l.hull_edges;
    v.nodes = Span<const Static3Node>((const Static3Node*)(data + l.nodes), h.node_count);
    v.items = Span<const u32>((const u32*)(data + l.items), h.item_count);
    v.box = aabb3{point3{h.box_min[0], h.box_min[1], h.box_min[2]}, point3{h.box_max[0], h.box_max[1], h.box_max[2]}};

    for (const point3& p : v.vertices)
        if (!finite3(p)) return fail(why, "a vertex is not finite"), false;
    for (const Static3Triangle& t : v.triangles)
        if (t.v[0] >= h.vertex_count || t.v[1] >= h.vertex_count || t.v[2] >= h.vertex_count) return fail(why, "a triangle's vertex"), false;
    for (const point3& p : v.hull_points)
        if (!finite3(p)) return fail(why, "a hull's point is not finite"), false;
    for (const plane3& p : v.hull_planes)
        if (!isfinite(p.n.x) || !isfinite(p.n.y) || !isfinite(p.n.z) || !isfinite(p.d)) return fail(why, "a hull's plane is not finite"), false;
    for (const Static3Hull& hl : v.hulls) {
        if (hl.point_count < 4 || hl.point_count > k_hull3_max_points || hl.first_point > h.hull_point_count || hl.point_count > h.hull_point_count - hl.first_point)
            return fail(why, "a hull's points"), false;
        if (hl.plane_count < 4 || hl.plane_count > k_hull3_max_planes || hl.first_plane > h.hull_plane_count || hl.plane_count > h.hull_plane_count - hl.first_plane)
            return fail(why, "a hull's planes"), false;
        if (hl.edge_count > k_hull3_max_edges || hl.first_edge > h.hull_edge_count || hl.edge_count > h.hull_edge_count - hl.first_edge) return fail(why, "a hull's edges"), false;
        for (u32 e = 0; e < hl.edge_count * 2; ++e)
            if (v.hull_edges[(usize)hl.first_edge * 2 + e] >= hl.point_count) return fail(why, "a hull's edge names no corner of it"), false;
        if (!finite3(hl.box_min) || !finite3(hl.box_max)) return fail(why, "a hull's box is not finite"), false;
    }
    for (u32 it : v.items) {
        if (it & kStatic3Hull) { if ((it & ~kStatic3Hull) >= h.hull_count) return fail(why, "an item names no hull"), false; }
        else if (it >= h.triangle_count) return fail(why, "an item names no triangle"), false;
    }
    if (h.item_count != h.triangle_count + h.hull_count) return fail(why, "its items are not its triangles and hulls"), false;
    if ((h.item_count != 0) != (h.node_count != 0)) return fail(why, "items without a tree, or a tree without items"), false;
    for (u32 n = 0; n < h.node_count; ++n) {
        const Static3Node& nd = v.nodes[n];
        for (u32 c = 0; c < 4; ++c) {
            u32 ch = nd.child[c];
            if (ch == kStatic3Empty) continue;
            if (!finite3(nd.min[c]) || !finite3(nd.max[c])) return fail(why, "a node's box is not finite"), false;
            if (ch & kStatic3Leaf) {
                u32 count = (ch >> 24) & 0x7Fu, first = ch & 0xFFFFFFu;
                if (count == 0 || count > kStatic3LeafItems || first > h.item_count || count > h.item_count - first) return fail(why, "a leaf's items"), false;
            } else if (ch <= n || ch >= h.node_count) {
                return fail(why, "a node's child is not a later node"), false;
            }
        }
    }
    *out = v;
    return true;
}

// ---- writing ----------------------------------------------------------------------------------

void Static3Writer::init(Allocator* a) {
    vertices.alloc = a; triangles.alloc = a; hulls.alloc = a; hull_points.alloc = a; hull_planes.alloc = a; hull_edges.alloc = a;
}

void Static3Writer::free() {
    vertices.free(); triangles.free(); hulls.free(); hull_points.free(); hull_planes.free(); hull_edges.free();
}

u32 Static3Writer::add_vertex(point3 p) {
    vertices.push(p);
    return vertices.len - 1;
}

bool Static3Writer::add_triangle(u32 a, u32 b, u32 c, u32 layer, u32 surface) {
    if (a >= vertices.len || b >= vertices.len || c >= vertices.len || triangles.len + hulls.len >= kStatic3MaxItems) return false;
    if (!(length_sq(cross(vertices[b] - vertices[a], vertices[c] - vertices[a])) > 0.0f)) return false;
    triangles.push(Static3Triangle{{a, b, c}, layer, surface});
    return true;
}

bool Static3Writer::add_hull(const hull3& h, const Placement3& at, u32 layer, u32 surface) {
    if (h.point_count < 4 || h.plane_count < 4 || triangles.len + hulls.len >= kStatic3MaxItems) return false;
    Static3Hull out{};
    out.first_point = hull_points.len; out.point_count = h.point_count;
    out.first_plane = hull_planes.len; out.plane_count = h.plane_count;
    out.first_edge = hull_edges.len / 2; out.edge_count = h.edge_count;
    out.layer = layer; out.surface = surface;
    aabb3 box = aabb3_empty();
    for (u32 i = 0; i < h.point_count; ++i) {
        point3 p = at.position + rotate(at.rotation, as_vec(h.points[i]));
        hull_points.push(p);
        box = aabb3_grow(box, p);
    }
    for (u32 i = 0; i < h.plane_count; ++i) {
        vec3 n = rotate(at.rotation, h.planes[i].n);
        hull_planes.push(plane3{n, h.planes[i].d - dot(n, as_vec(at.position))});
    }
    for (u32 i = 0; i < h.edge_count * 2; ++i) hull_edges.push(h.edges[i]);
    out.box_min[0] = box.min.x; out.box_min[1] = box.min.y; out.box_min[2] = box.min.z;
    out.box_max[0] = box.max.x; out.box_max[1] = box.max.y; out.box_max[2] = box.max.z;
    hulls.push(out);
    return true;
}

namespace {

// The BVH's build: a binary tree over the items by binned surface area, then every node
// with its grandchildren pulled up until it has four children.
struct BuildItem { aabb3 box; point3 mid; u32 item; };
struct BinNode {
    aabb3 box;
    u32   left = kStatic3Empty, right = kStatic3Empty; // both, or neither: a leaf
    u32   first = 0, count = 0;                        // a leaf's items
};

f32 half_area(const aabb3& b) {
    vec3 d = b.max - b.min;
    return d.x * d.y + d.y * d.z + d.z * d.x;
}
aabb3 merged(const aabb3& a, const aabb3& b) { return aabb3{pmin(a.min, b.min), pmax(a.max, b.max)}; }
f32 axis_of(point3 p, u32 a) { return a == 0 ? p.x : a == 1 ? p.y : p.z; }

constexpr u32 kBins = 16;

// Past this depth a node is cut in halves as its items stand, which ends within 24 more
// levels for the most items a block holds: the walk's stack counts on the tree's depth.
constexpr u32 kAreaDepth = 20;

u32 build_binary(Array<BuildItem>& items, Array<BuildItem>& scratch, Array<BinNode>& nodes, u32 first, u32 count, u32 depth) {
    u32 at = nodes.len;
    nodes.push(BinNode{});
    aabb3 box = aabb3_empty(), mids = aabb3_empty();
    for (u32 i = first; i < first + count; ++i) { box = merged(box, items[i].box); mids = aabb3_grow(mids, items[i].mid); }
    nodes[at].box = box;
    if (count <= kStatic3LeafItems) {
        nodes[at].first = first;
        nodes[at].count = count;
        return at;
    }
    // The cheapest of fifteen cuts on each axis; of equals the first tried.
    f32 best_cost = KV_INF;
    u32 best_axis = 0, best_cut = 0;
    for (u32 a = 0; a < 3 && depth < kAreaDepth; ++a) {
        f32 lo = axis_of(mids.min, a), extent = axis_of(mids.max, a) - lo;
        if (!(extent > 0.0f)) continue;
        aabb3 bin_box[kBins];
        u32 bin_count[kBins] = {};
        for (aabb3& b : bin_box) b = aabb3_empty();
        for (u32 i = first; i < first + count; ++i) {
            u32 b = (u32)((axis_of(items[i].mid, a) - lo) / extent * (f32)kBins);
            if (b >= kBins) b = kBins - 1;
            bin_box[b] = merged(bin_box[b], items[i].box);
            ++bin_count[b];
        }
        f32 right_area[kBins] = {};
        aabb3 acc = aabb3_empty();
        u32 n = 0;
        u32 right_count[kBins] = {};
        for (u32 b = kBins - 1; b > 0; --b) {
            acc = merged(acc, bin_box[b]);
            n += bin_count[b];
            right_area[b] = n ? half_area(acc) : 0.0f;
            right_count[b] = n;
        }
        acc = aabb3_empty();
        n = 0;
        for (u32 cut = 1; cut < kBins; ++cut) { // bins below `cut` go left
            acc = merged(acc, bin_box[cut - 1]);
            n += bin_count[cut - 1];
            if (!n || !right_count[cut]) continue;
            f32 cost = half_area(acc) * (f32)n + right_area[cut] * (f32)right_count[cut];
            if (cost < best_cost) { best_cost = cost; best_axis = a; best_cut = cut; }
        }
    }
    u32 left_count = 0;
    if (best_cost < KV_INF) {
        // A stable partition through the scratch array: the order within each side is kept.
        f32 lo = axis_of(mids.min, best_axis), extent = axis_of(mids.max, best_axis) - lo;
        u32 r = 0;
        for (u32 i = first; i < first + count; ++i) {
            u32 b = (u32)((axis_of(items[i].mid, best_axis) - lo) / extent * (f32)kBins);
            if (b >= kBins) b = kBins - 1;
            if (b < best_cut) items[first + left_count++] = items[i];
            else scratch[r++] = items[i];
        }
        for (u32 i = 0; i < r; ++i) items[first + left_count + i] = scratch[i];
    }
    if (left_count == 0 || left_count == count) left_count = count / 2; // every middle in one place: halves, as they stand
    u32 l = build_binary(items, scratch, nodes, first, left_count, depth + 1);
    u32 rr = build_binary(items, scratch, nodes, first + left_count, count - left_count, depth + 1);
    nodes[at].left = l;
    nodes[at].right = rr;
    return at;
}

u32 emit_node(const Array<BinNode>& bin, u32 from, Array<Static3Node>& out) {
    // This node's children: its two, then the largest that is not a leaf opened into its
    // two, until there are four or only leaves.
    u32 kids[4] = {bin[from].left, bin[from].right, kStatic3Empty, kStatic3Empty};
    u32 n = 2;
    while (n < 4) {
        u32 pick = kStatic3Empty;
        f32 area = -1.0f;
        for (u32 i = 0; i < n; ++i)
            if (bin[kids[i]].left != kStatic3Empty && half_area(bin[kids[i]].box) > area) { area = half_area(bin[kids[i]].box); pick = i; }
        if (pick == kStatic3Empty) break;
        u32 opened = kids[pick];
        // In place, the rest moved up one: the children stay in the binary tree's order.
        for (u32 i = n; i > pick + 1; --i) kids[i] = kids[i - 1];
        kids[pick] = bin[opened].left;
        kids[pick + 1] = bin[opened].right;
        ++n;
    }
    u32 at = out.len;
    out.push(Static3Node{});
    for (u32 c = 0; c < 4; ++c) {
        u32 ref = kStatic3Empty;
        aabb3 box{point3{}, point3{}};
        if (c < n) {
            const BinNode& k = bin[kids[c]];
            box = k.box;
            ref = k.left == kStatic3Empty ? (kStatic3Leaf | (k.count << 24) | k.first) : emit_node(bin, kids[c], out);
        }
        Static3Node& nd = out[at]; // after the recursion: the array may have moved
        nd.child[c] = ref;
        nd.min[c][0] = box.min.x; nd.min[c][1] = box.min.y; nd.min[c][2] = box.min.z;
        nd.max[c][0] = box.max.x; nd.max[c][1] = box.max.y; nd.max[c][2] = box.max.z;
    }
    return at;
}

} // namespace

void Static3Writer::write(Array<u8>& out) const {
    Allocator* a = vertices.alloc;
    Array<BuildItem> items = array_in<BuildItem>(a), scratch = array_in<BuildItem>(a);
    for (u32 i = 0; i < triangles.len; ++i) {
        const Static3Triangle& t = triangles[i];
        aabb3 b = aabb3_grow(aabb3_grow(aabb3_grow(aabb3_empty(), vertices[t.v[0]]), vertices[t.v[1]]), vertices[t.v[2]]);
        items.push(BuildItem{b, aabb3_center(b), i});
    }
    for (u32 i = 0; i < hulls.len; ++i) {
        const Static3Hull& h = hulls[i];
        aabb3 b{point3{h.box_min[0], h.box_min[1], h.box_min[2]}, point3{h.box_max[0], h.box_max[1], h.box_max[2]}};
        items.push(BuildItem{b, aabb3_center(b), kStatic3Hull | i});
    }
    scratch.resize_fill(items.len, BuildItem{});
    Array<BinNode> bin = array_in<BinNode>(a);
    Array<Static3Node> nodes = array_in<Static3Node>(a);
    aabb3 all{point3{}, point3{}};
    if (items.len) {
        build_binary(items, scratch, bin, 0, items.len, 0);
        all = bin[0].box;
        if (bin[0].left == kStatic3Empty) {
            // A handful of items: a root with the one leaf.
            Static3Node root{};
            for (u32 c = 0; c < 4; ++c) root.child[c] = kStatic3Empty;
            root.child[0] = kStatic3Leaf | (bin[0].count << 24) | bin[0].first;
            root.min[0][0] = all.min.x; root.min[0][1] = all.min.y; root.min[0][2] = all.min.z;
            root.max[0][0] = all.max.x; root.max[0][1] = all.max.y; root.max[0][2] = all.max.z;
            nodes.push(root);
        } else {
            emit_node(bin, 0, nodes);
        }
    }

    Static3Header h{};
    h.magic = kStatic3Magic; h.version = kStatic3Version;
    h.vertex_count = vertices.len; h.triangle_count = triangles.len;
    h.hull_count = hulls.len; h.hull_point_count = hull_points.len; h.hull_plane_count = hull_planes.len; h.hull_edge_count = hull_edges.len / 2;
    h.node_count = nodes.len; h.item_count = items.len;
    h.box_min[0] = all.min.x; h.box_min[1] = all.min.y; h.box_min[2] = all.min.z;
    h.box_max[0] = all.max.x; h.box_max[1] = all.max.y; h.box_max[2] = all.max.z;
    Layout l;
    layout_of(h, ~(usize)0 >> 1, &l);
    h.size = l.size;
    usize old = out.len, start = align16(old);
    out.push_n((u32)(start - old + l.size));
    memset(out.data + old, 0, start - old + l.size);
    u8* dst = out.data + start;
    memcpy(dst, &h, sizeof h);
    if (vertices.len) memcpy(dst + l.vertices, vertices.data, (usize)vertices.len * sizeof(point3));
    if (triangles.len) memcpy(dst + l.triangles, triangles.data, (usize)triangles.len * sizeof(Static3Triangle));
    if (hulls.len) memcpy(dst + l.hulls, hulls.data, (usize)hulls.len * sizeof(Static3Hull));
    if (hull_points.len) memcpy(dst + l.hull_points, hull_points.data, (usize)hull_points.len * sizeof(point3));
    if (hull_planes.len) memcpy(dst + l.hull_planes, hull_planes.data, (usize)hull_planes.len * sizeof(plane3));
    if (hull_edges.len) memcpy(dst + l.hull_edges, hull_edges.data, hull_edges.len);
    if (nodes.len) memcpy(dst + l.nodes, nodes.data, (usize)nodes.len * sizeof(Static3Node));
    u32* item_out = (u32*)(dst + l.items);
    for (u32 i = 0; i < items.len; ++i) item_out[i] = items[i].item;
    items.free(); scratch.free(); bin.free(); nodes.free();
}

// ---- asking -------------------------------------------------------------------------------------

namespace {

aabb3 child_box(const Static3Node& n, u32 c) {
    return aabb3{point3{n.min[c][0], n.min[c][1], n.min[c][2]}, point3{n.max[c][0], n.max[c][1], n.max[c][2]}};
}

// The item as a shape, on `layers` or not at all.
bool item_of(const Static3View& v, u32 it, u32 layers, hull3* hull_store, Static3Item* out) {
    out->item = it;
    if (it & kStatic3Hull) {
        const Static3Hull& h = v.hulls[it & ~kStatic3Hull];
        if (!(h.layer & layers)) return false;
        *hull_store = v.hull(it & ~kStatic3Hull);
        out->shape = convex3_of(hull_store, point3{});
        out->layer = h.layer;
        out->surface = h.surface;
        return true;
    }
    const Static3Triangle& t = v.triangles[it];
    if (!(t.layer & layers)) return false;
    out->shape = convex3_of(v.triangle(it));
    out->layer = t.layer;
    out->surface = t.surface;
    return true;
}

// The walk: fn(item index) for the items of every leaf whose box passes `keep`, depth
// first, children in their order; false as soon as fn is. The writer's tree is at most 44
// deep (kAreaDepth, then halves) and each level leaves at most three nodes waiting, so the
// stack holds any block it wrote. A block from elsewhere that is deeper passes the reader
// and is walked short here: shapes missed, nothing read out of bounds.
template <class Keep, class Fn>
bool walk(const Static3View& v, Keep keep, Fn fn) {
    if (!v.nodes.len) return true;
    constexpr u32 kStack = 160;
    u32 stack[kStack];
    u32 top = 0;
    stack[top++] = 0;
    while (top) {
        const Static3Node& n = v.nodes[stack[--top]];
        // Pushed last to first, so the first child is walked first.
        u32 nodes_here[4];
        u32 nn = 0;
        for (u32 c = 0; c < 4; ++c) {
            u32 ch = n.child[c];
            if (ch == kStatic3Empty || !keep(child_box(n, c))) continue;
            if (ch & kStatic3Leaf) {
                u32 count = (ch >> 24) & 0x7Fu, first = ch & 0xFFFFFFu;
                for (u32 i = 0; i < count; ++i)
                    if (!fn(v.items[first + i])) return false;
            } else {
                nodes_here[nn++] = ch;
            }
        }
        for (u32 i = nn; i > 0; --i)
            if (top < kStack) stack[top++] = nodes_here[i - 1];
    }
    return true;
}

} // namespace

bool static3_ray(const Static3View& v, const ray3& ray, f32 max_t, u32 layers, Static3Hit* out) {
    *out = Static3Hit{};
    f32 best = max_t;
    walk(v,
         [&](const aabb3& box) { f32 t = 0.0f; return ray3_aabb(ray, box, &t) && t <= best; },
         [&](u32 it) {
             hull3 store;
             Static3Item item;
             if (!item_of(v, it, layers, &store, &item)) return true;
             f32 t = 0.0f;
             vec3 n;
             if (!ray3_convex(ray, best, item.shape, &t, &n) || (out->hit && t >= best)) return true;
             best = t;
             out->hit = true; out->t = t; out->point = ray3_at(ray, t); out->normal = n;
             out->item = it; out->layer = item.layer; out->surface = item.surface;
             return true;
         });
    if (!out->hit) out->t = max_t;
    return out->hit;
}

bool static3_cast(const Static3View& v, const convex3& mover, vec3 delta, u32 layers, Static3Hit* out) {
    *out = Static3Hit{};
    out->t = 1.0f;
    aabb3 from = convex3_bounds(mover);
    vec3 slack{k_cast3_tolerance, k_cast3_tolerance, k_cast3_tolerance};
    // Everywhere the mover goes before the best hit so far, and the tolerance beyond it.
    aabb3 swept{pmin(from.min, from.min + delta) - slack, pmax(from.max, from.max + delta) + slack};
    walk(v,
         [&](const aabb3& box) { return aabb3_overlaps(swept, box); },
         [&](u32 it) {
             hull3 store;
             Static3Item item;
             if (!item_of(v, it, layers, &store, &item)) return true;
             if (!aabb3_overlaps(swept, convex3_bounds(item.shape))) return true;
             Cast3 c;
             if (!convex3_cast(mover, delta, item.shape, &c) || (out->hit && c.t >= out->t)) return true;
             out->hit = true; out->t = c.t; out->point = c.point; out->normal = c.normal;
             out->item = it; out->layer = item.layer; out->surface = item.surface;
             vec3 part = delta * c.t;
             swept = aabb3{pmin(from.min, from.min + part) - slack, pmax(from.max, from.max + part) + slack};
             return true;
         });
    return out->hit;
}

bool static3_each(const Static3View& v, const aabb3& box, u32 layers, Static3Visit visit, void* user) {
    return walk(v,
                [&](const aabb3& b) { return aabb3_overlaps(box, b); },
                [&](u32 it) {
                    hull3 store;
                    Static3Item item;
                    if (!item_of(v, it, layers, &store, &item) || !aabb3_overlaps(box, convex3_bounds(item.shape))) return true;
                    return visit(user, item);
                });
}

bool static3_overlaps(const Static3View& v, const convex3& shape, u32 layers) {
    aabb3 box = convex3_bounds(shape);
    return !walk(v,
                 [&](const aabb3& b) { return aabb3_overlaps(box, b); },
                 [&](u32 it) {
                     hull3 store;
                     Static3Item item;
                     if (!item_of(v, it, layers, &store, &item)) return true;
                     return !convex3_overlaps(shape, item.shape); // stop at the first
                 });
}

} // namespace kv
