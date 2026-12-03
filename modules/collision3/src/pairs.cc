// Korvid collision3: the overlap pairs, by groups, as collision's are in 2D
// (modules/collision/src/pairs.cc says what the grouping is for), in a grid of cubes.
#include "collision3_internal.h"
#include "korvid/core/arena.h"
#include "korvid/core/map.h"
#include "korvid/core/sort.h"
#include "korvid/math/scalar.h"

namespace kv {

namespace {

constexpr u32 kNone = 0xFFFFFFFFu;

// 21 bits a coordinate. Cells two million apart share a key; the shapes' own test throws
// out what that pairs wrongly, and a pair it finds twice is dropped after the sort.
u64 grid_key(i32 cx, i32 cy, i32 cz) { return ((u64)((u32)cx & 0x1FFFFFu) << 42) | ((u64)((u32)cy & 0x1FFFFFu) << 21) | (u64)((u32)cz & 0x1FFFFFu); }

struct Group {
    u32           layer, mask;
    f32           max_r;
    f32           cell;
    Array<u32>    members; // item indices, ascending
    Map<u64, u32> heads;   // cell -> first item in it (the rest by `next`)
};

int order_pairs(const void* x, const void* y) {
    const Coll3Pair& a = *(const Coll3Pair*)x;
    const Coll3Pair& b = *(const Coll3Pair*)y;
    if (a.a != b.a) return a.a < b.a ? -1 : 1;
    return a.b < b.b ? -1 : a.b > b.b ? 1 : 0;
}

inline i32 cell_of(f32 v, f32 cell) { return (i32)kv::floor(v / cell); }

} // namespace

Coll3Item collision3_item(Handle h, const convex3& shape, u32 layer, u32 mask) {
    Coll3Item it;
    it.h = h;
    it.shape = shape;
    sphere3 around = sphere3_of(convex3_bounds(shape));
    it.center = around.center;
    it.r = around.radius;
    it.layer = layer;
    it.mask = mask;
    return it;
}

void collision3_find_pairs(Span<const Coll3Item> items, Array<Coll3Pair>& out, Coll3PairStats* stats) {
    out.clear();
    Coll3PairStats st;
    // The groups and grids in scratch, under the caller's scope: a scope here would release
    // `out` too, were it in scratch and grown here.
    Allocator* scratch = mem_scratch();

    // Groups by signature, in the order their first member comes: a handful in any game.
    Array<Group> groups = array_in<Group>(scratch);
    for (u32 i = 0; i < items.len; ++i) {
        const Coll3Item& it = items[i];
        u32 g = 0;
        while (g < groups.len && !(groups[g].layer == it.layer && groups[g].mask == it.mask)) ++g;
        if (g == groups.len) {
            Group ng{};
            ng.layer = it.layer;
            ng.mask = it.mask;
            ng.members = array_in<u32>(scratch);
            ng.heads.init(scratch);
            groups.push(ng);
        }
        Group& grp = groups[g];
        grp.members.push(i);
        if (it.r > grp.max_r) grp.max_r = it.r;
    }
    st.groups = groups.len;

    // Each group's grid: a cell its largest member's diameter, members filed by their
    // center, so two members that overlap sit in neighbouring cells.
    Array<u32> next = array_in<u32>(scratch);
    next.resize_fill(items.len, kNone);
    for (Group& grp : groups) {
        grp.cell = 2.0f * (grp.max_r > 0.05f ? grp.max_r : 0.05f);
        for (u32 i : grp.members) {
            const point3& p = items[i].center;
            u32* head = grp.heads.get_or_insert(grid_key(cell_of(p.x, grp.cell), cell_of(p.y, grp.cell), cell_of(p.z, grp.cell)), kNone);
            next[i] = *head;
            *head = i;
        }
    }

    auto consider = [&](u32 i, u32 j) {
        ++st.tested;
        const Coll3Item& a = items[i];
        const Coll3Item& b = items[j];
        f32 reach = a.r + b.r;
        if (length_sq(a.center - b.center) > reach * reach) return; // the spheres around them are apart
        if (!convex3_overlaps(a.shape, b.shape)) return;
        Coll3Pair p{a.h.bits, b.h.bits};
        if (p.a > p.b) { u64 t = p.a; p.a = p.b; p.b = t; }
        out.push(p);
    };

    for (u32 ga = 0; ga < groups.len; ++ga) {
        for (u32 gb = ga; gb < groups.len; ++gb) {
            Group& A = groups[ga];
            Group& B = groups[gb];
            if (!collision3_meets(A.layer, A.mask, B.layer, B.mask)) continue;
            if (ga == gb) {
                // Within a group that meets itself: neighbouring cells, each pair once.
                for (u32 i : A.members) {
                    const point3& p = items[i].center;
                    i32 cx = cell_of(p.x, A.cell), cy = cell_of(p.y, A.cell), cz = cell_of(p.z, A.cell);
                    for (i32 dz = -1; dz <= 1; ++dz)
                        for (i32 dy = -1; dy <= 1; ++dy)
                            for (i32 dx = -1; dx <= 1; ++dx) {
                                u32* head = A.heads.find(grid_key(cx + dx, cy + dy, cz + dz));
                                for (u32 j = head ? *head : kNone; j != kNone; j = next[j])
                                    if (j > i) consider(i, j);
                            }
                }
                continue;
            }
            // Across two groups: the smaller walked over the larger's grid, each of its items
            // looking at the cells its reach covers (or at every member, when that is fewer).
            Group& S = A.members.len <= B.members.len ? A : B;
            Group& L = &S == &A ? B : A;
            for (u32 i : S.members) {
                const Coll3Item& a = items[i];
                f32 reach = a.r + L.max_r;
                i32 x0 = cell_of(a.center.x - reach, L.cell), x1 = cell_of(a.center.x + reach, L.cell);
                i32 y0 = cell_of(a.center.y - reach, L.cell), y1 = cell_of(a.center.y + reach, L.cell);
                i32 z0 = cell_of(a.center.z - reach, L.cell), z1 = cell_of(a.center.z + reach, L.cell);
                u64 cells = (u64)(x1 - x0 + 1) * (u64)(y1 - y0 + 1) * (u64)(z1 - z0 + 1);
                if (cells > L.members.len) {
                    for (u32 j : L.members) consider(i, j);
                    continue;
                }
                for (i32 cz = z0; cz <= z1; ++cz)
                    for (i32 cy = y0; cy <= y1; ++cy)
                        for (i32 cx = x0; cx <= x1; ++cx) {
                            u32* head = L.heads.find(grid_key(cx, cy, cz));
                            for (u32 j = head ? *head : kNone; j != kNone; j = next[j]) consider(i, j);
                        }
            }
        }
    }
    if (out.len > 1) {
        kv::sort(out.data, out.len, sizeof(Coll3Pair), order_pairs);
        u32 kept = 1;
        for (u32 i = 1; i < out.len; ++i)
            if (out[i].a != out[kept - 1].a || out[i].b != out[kept - 1].b) out[kept++] = out[i];
        out.len = kept;
    }
    if (stats) *stats = st;
}

} // namespace kv
