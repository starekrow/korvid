// Korvid collision3: the broadphase's pair finding, apart from the system that feeds it,
// so a test can hold it against a brute-force pass.
#pragma once
#include "korvid/collision3/module.h"
#include "korvid/core/array.h"
#include "korvid/core/handle.h"
#include "korvid/lok/static3.h"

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

// ---- the module's state, for its files ------------------------------------------------------

// An installed block: where it is, whose it is. Changed on the main thread outside the tick
// only, so the queries read the list from any system without a declaration.
struct Static3World {
    u32         id = 0;
    Static3View view;
    point3      position;
    quat        rotation;
    bool        placed = false; // not at the origin unturned: asked in its own space
    Handle      owner;
};

// What the resolve met this tick, kept for the debug drawing.
struct Contact3 { point3 point; vec3 normal; };

enum class Draw3 : u8 { Off, Bodies, Static, Contacts };

struct Collision3State {
    Array<Coll3Pair>    prev; // sorted, from the last tick
    Array<Coll3Pair>    now;
    Array<Static3World> statics; // in the order added
    u32                 next_static = 1;
    Collision3Stats     stats;
    Array<Contact3>     contacts; // dev builds, while they are drawn
    Draw3               draw = Draw3::Off;
    bool                warned_kinematic = false, warned_pushable = false;
};

bool collision3_owner_alive(Engine& e, Handle owner);
// A shape and a direction of the world in a block's own space, and its answer back.
convex3 collision3_into(const Static3World& w, const convex3& s);
vec3    collision3_into(const Static3World& w, vec3 v);
Hit3    collision3_out_of(const Static3World& w, const Static3Hit& h);

// resolve.cc: the systems that move bodies, and what they register.
void collision3_resolve(TickContext& ctx);
void collision3_clear(TickContext& ctx);
// draw.cc: the debug drawing and its command.
void collision3_draw(TickContext& ctx);
void collision3_draw_command(struct CliContext& ctx, Span<const char* const> args);

} // namespace kv
