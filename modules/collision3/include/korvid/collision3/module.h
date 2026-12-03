// Korvid collision3: the module record and the queries.
//
// What the module declares, in the engine's terms:
//
//   component  Collider3
//   events     Overlap3Begin, Overlap3End  with schemas, so a stale handle drops the event
//   system     collision3.broadphase       Sim; reads the Transform3 and Collider3 of every
//                                          ktable with a collider
//
// The scheduler runs the broadphase after every Sim system that writes a Transform3 or a
// Collider3 of a ktable with a collider, so an overlap arrives the tick of the move that
// made it.
//
// To use it: add "collision3" to your module's deps, give a ktable "Collider3" next to
// "Transform3", and subscribe a handler to Overlap3Begin or Overlap3End. See the module's
// README.
#pragma once
#include "korvid/core/module.h"
#include "korvid/collision3/collider3.h"
#include "korvid/core/array.h"

namespace kv {

struct Engine;
struct TickContext;

KV_MODULE_DECLARE(collision3_module);

// How many pairs were overlapping after the last broadphase. For reports and tests; a game
// that wants the pairs themselves listens to the events.
u32 collision3_pair_count(Engine& e);

// The last broadphase, for reports and tests: every collider, the candidate pairs it
// looked at (pairs whose layers and masks meet, in neighbouring cells of a group's grid),
// and how many (layer, mask) groups the colliders fell into.
struct Collision3Stats {
    u32 colliders = 0;
    u32 tested    = 0;
    u32 groups    = 0;
};
const Collision3Stats* collision3_stats(Engine& e);

// What a ray or a cast met.
struct Hit3 {
    Handle entity;       // null on a miss
    f32    t = 0.0f;     // a ray: in multiples of its dir; a cast: the fraction of the delta
    point3 point;        // on the collider's surface
    vec3   normal;       // unit, facing the ray or the mover; zero for a cast that started
                         // with its core inside the collider's (convex3_cast)
    bool   hit = false;
};

// Queries over every collider as it stands when called: sensors and solids alike, picked
// by `layers` (a collider is asked when it is on any of them; its mask is not consulted).
// Read the columns through the context: a system that calls them declares
// "*[Collider3].Transform3, *[Collider3].Collider3" in its reads.
//   collision3_ray      the nearest collider the ray enters within `max_t` (not `ignore`);
//                       ties go to the first in ktable and slot order. One the ray starts
//                       inside is hit at t = 0
//   collision3_ray_all  every collider it enters, appended to `out` nearest first, ties in
//                       ktable and slot order; returns how many
//   collision3_cast     the first collider `shape` meets when moved along `delta` without
//                       turning (not `ignore`), with convex3_cast's rules: the mover stops
//                       k_cast3_tolerance short, and one it starts inside is a hit only if
//                       the move goes deeper. On a miss t is 1
//   collision3_overlap  the colliders `shape` overlaps, appended to `out` in ktable and
//                       slot order; returns how many
Hit3 collision3_ray(TickContext& ctx, const ray3& ray, f32 max_t, u32 layers, Handle ignore = Handle{});
u32  collision3_ray_all(TickContext& ctx, const ray3& ray, f32 max_t, u32 layers, Array<Hit3>& out);
Hit3 collision3_cast(TickContext& ctx, const convex3& shape, vec3 delta, u32 layers, Handle ignore = Handle{});
u32  collision3_overlap(TickContext& ctx, const convex3& shape, u32 layers, Array<Handle>& out);

} // namespace kv
