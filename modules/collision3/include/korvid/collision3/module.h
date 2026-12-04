// Korvid collision3: the module record, the static world and the queries.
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
    // The last resolve: solid and kinematic bodies, intents that were not zero, the casts it
    // made, the times a body met something and turned along it, and bodies pushed.
    u32 bodies = 0;
    u32 moves  = 0;
    u32 casts  = 0;
    u32 slides = 0;
    u32 pushes = 0;
};
const Collision3Stats* collision3_stats(Engine& e);

// The static world: what never moves, baked by the cook into blocks (korvid/lok/static3.h:
// triangles and convex hulls, each with a layer and a surface word, under a BVH) and
// installed here. Several may be live: a level, and a thing dropped into it. The queries
// below ask them with the colliders. Content, not state: nothing of it is hashed or saved.
//
// collision3_static_add installs the block in `bytes` (16-aligned, checked by static3_read;
// they are read in place and must outlive the installation) placed by `at`: its rotation
// and position; its scale is not applied. With an `owner`, the block stops answering when
// that entity dies, and its slot is reclaimed at the next add or remove. Main thread,
// outside the tick.
// Returns: the installation's id, or 0 with a logged reason when the block is refused.
u32  collision3_static_add(Engine& e, const u8* bytes, usize size, const Placement3& at = Placement3{}, Handle owner = Handle{});
// Removes an installation; an id that is not one is ignored. Main thread, outside the tick.
void collision3_static_remove(Engine& e, u32 id);
// How many blocks are installed and answering.
u32  collision3_static_count(Engine& e);

// What a ray or a cast met.
struct Hit3 {
    Handle entity;       // the collider's entity; null on a miss, and for the static world
    f32    t = 0.0f;     // a ray: in multiples of its dir; a cast: the fraction of the delta
    point3 point;        // on the surface it met
    vec3   normal;       // unit, facing the ray or the mover; zero for a cast that started
                         // with its core inside what it met (convex3_cast)
    u32    surface = 0;  // the static world's surface word there; 0 for a collider
    bool   hit = false;
    bool   world = false; // it met the static world
};

// Queries over the static world and every collider as it stands when called: sensors and
// solids alike, picked by `layers` (a collider or a static shape is asked when it is on any
// of them; no mask is consulted). Read the columns through the context: a system that
// calls them declares "*[Collider3].Transform3, *[Collider3].Collider3" in its reads.
//   collision3_ray      the nearest thing the ray enters within `max_t` (not `ignore`); of
//                       two at one t, the static world before a collider, then ktable and
//                       slot order. Something the ray starts inside is hit at t = 0
//   collision3_ray_all  every collider it enters and the nearest hit of each static block,
//                       appended to `out` nearest first, ties as above; returns how many
//   collision3_cast     the first thing `shape` meets when moved along `delta` without
//                       turning (not `ignore`), with convex3_cast's rules: the mover stops
//                       k_cast3_tolerance short, and something it starts inside is a hit
//                       only if the move goes deeper. On a miss t is 1
//   collision3_overlap  the colliders `shape` overlaps, appended to `out` in ktable and
//                       slot order; returns how many. The static world has no handles:
//   collision3_static_overlaps  whether `shape` overlaps the static world
Hit3 collision3_ray(TickContext& ctx, const ray3& ray, f32 max_t, u32 layers, Handle ignore = Handle{});
u32  collision3_ray_all(TickContext& ctx, const ray3& ray, f32 max_t, u32 layers, Array<Hit3>& out);
Hit3 collision3_cast(TickContext& ctx, const convex3& shape, vec3 delta, u32 layers, Handle ignore = Handle{});
u32  collision3_overlap(TickContext& ctx, const convex3& shape, u32 layers, Array<Handle>& out);
bool collision3_static_overlaps(TickContext& ctx, const convex3& shape, u32 layers);

} // namespace kv
