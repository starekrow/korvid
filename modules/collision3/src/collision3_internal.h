// Korvid collision3: the broadphase's pair finding, apart from the system that feeds it,
// so a test can hold it against a brute-force pass.
#pragma once
#include "korvid/collision3/collider3.h"
#include "korvid/core/array.h"
#include "korvid/core/handle.h"

namespace kv {

// A collider as the broadphase sees it: its shape in the world, a sphere around it, and
// who it meets.
struct Coll3Item {
    Handle h;
    convex3 shape;
    point3 center;
    f32    r;
    u32    layer, mask;
};
struct Coll3Pair { u64 a, b; }; // canonical: the lower handle bits first

struct Coll3PairStats {
    u32 tested = 0; // candidate pairs looked at
    u32 groups = 0; // (layer, mask) signatures among the items
};

inline bool collision3_meets(u32 la, u32 ma, u32 lb, u32 mb) { return (la & mb) && (lb & ma); }

// The item for a shape: its bounding sphere filled in.
Coll3Item collision3_item(Handle h, const convex3& shape, u32 layer, u32 mask);

// Every overlapping pair among `items` whose layers and masks meet, canonical and sorted,
// into `out` (cleared first). Items are grouped by their (layer, mask); each group has a
// grid of its own, in three dimensions, sized to its largest member; a group is tested
// against itself only if it meets itself and against another only if their masks meet,
// and across two groups the smaller is walked over the larger's grid. A pair that cannot
// meet is never looked at. Its working arrays are in the thread's scratch: call it inside
// a MemScope.
void collision3_find_pairs(Span<const Coll3Item> items, Array<Coll3Pair>& out, Coll3PairStats* stats);

} // namespace kv
