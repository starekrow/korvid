# collision3

Colliders in 3D: overlaps delivered as events, and rays, casts and overlap queries against
them. Give a ktable a `Collider3` next to its `Transform3` and it takes part, as a sphere,
a capsule or a box, and as one of two bodies:

- a **sensor** (the default) reports when it starts and stops overlapping things, and
  blocks nothing: triggers, pickups, a door's reach;
- a **solid** is in the way: what a ray, a cast or a moving body stops at.

It is `collision`'s model in 3D, a milestone at a time
([3D slice 3](../../docs/PRDs/3D-Slice-3-PRD.md)): sensors, solids, overlaps, the static
world and the queries are here; bodies that move by intent and the character controller
are not built yet. It knows nothing of levels, models or rendering: the static world is
handed to it as bytes.

## How it works

Every tick, in phase `Sim`, **`collision3.broadphase`** runs after every system that writes
a `Transform3` or a `Collider3` of a ktable with a collider. It turns each collider into
its shape in the world (`collider3_shape`), finds every pair that overlaps, and diffs the
list against last tick's: a new pair is an `Overlap3Begin`, a pair that is gone an
`Overlap3End`. Their consumers run after it, in Sim or a later phase.

Colliders are grouped by their (layer, mask) first, as in 2D: each group has a grid of
cubes sized to its own largest member, a group is paired with itself only if it meets
itself and with another only if their masks meet, and across two groups the smaller is
walked over the larger's grid. A pair that cannot meet is never looked at
(`src/pairs.cc`).

**The shapes' tests are `math`'s** (`korvid/math/collide3.h`): every collider is a
`convex3`, a core with a radius around it, and one distance function between two of them
answers overlaps, and casts by stepping. The same inputs take the same path on every
platform ([principle 1](../../docs/principles.md#1-deterministic-behavior)).

**The static world** is what never moves: triangle meshes and convex hulls baked by the
cook into a block with a BVH ([lok](../lok/README.md)'s `static3`), each shape with a layer
and a surface word of the game's. `collision3_static_add` installs a block's bytes, read in
place, at a placement (a rotation and a position); several may be live, and one given an
owner stops answering when that entity dies. It is content, not state: not hashed, not
saved.

**Queries** run over the static world and the colliders as they stand when called, sensors
and solids alike, picked by layer: `collision3_ray` the nearest thing a ray enters,
`collision3_ray_all` every one in order, `collision3_cast` the first a moving shape meets
and how far it got, `collision3_overlap` the colliders a shape touches and
`collision3_static_overlaps` whether it touches the static world. A hit says which it met
(`Hit3::world`, `entity`) and, for the static world, the surface word there.

## Using it

**Declare the dependency.** In your `module.lua`:

```lua
module "mygame" {
  deps = { "core", "math", "scene3", "collision3", ... },
}
```

**Give a ktable a collider.** `Collider3` goes next to `Transform3` in the ktable's
component list, and the spawn passes one. From the module's tests:

```cpp
constexpr u32 L_ACTOR = 0x1, L_WALL = 0x2, L_ZONE = 0x4; // layers are bits you choose

{.name = ".actor", .components = "Transform3, Collider3", .capacity = 64},

// A capsule 1.8 m tall, a solid: on ACTOR, meets walls and zones.
actors->spawn(transform3_at(point3{0, 1, 0}),
              collider3_body(collider3_capsule(0.4f, 1.8f, L_ACTOR, L_WALL | L_ZONE), Body3::Solid));
// A trigger: a box 2 m across that hears actors.
zones->spawn(transform3_at(point3{5, 1, 0}), collider3_box(vec3{1, 1, 1}, L_ZONE, L_ACTOR));
```

**Subscribe to the events.** A handler with `KV_ON`, listed in the module's table, as for
`collision`'s `OverlapBegin` ([collision](../collision/README.md#using-it) shows how to
tell which ktables met by the handles' kinds):

```cpp
void on_begin(TickContext& ctx, Span<const Overlap3Begin> overlaps);

constinit const HandlerDesc k_handlers[] = {
    {.name = ".on_begin", KV_ON(Overlap3Begin, on_begin), .phase = Phase::PostSim},
};
```

**Ask what is there.** From a system that reads the colliders
(`.reads = "*[Collider3].Transform3, *[Collider3].Collider3"`):

```cpp
Hit3 hit = collision3_ray(ctx, ray3{eye, dir}, 100.0f, L_ACTOR | L_WALL);
if (hit.hit) { /* hit.entity, hit.point, hit.normal; hit.t in multiples of dir */ }

convex3 ball = convex3_of(sphere3{from, 0.5f});
Hit3 stop = collision3_cast(ctx, ball, vec3{20, 0, 0}, L_WALL); // stop.t: the fraction it moved

Array<Handle> near = array_in<Handle>(mem_scratch());
collision3_overlap(ctx, convex3_of(aabb3{lo, hi}), L_ACTOR, near);
```

**Install static collision.** A baked block's bytes (a level's, once levels are built; a
`Static3Writer`'s in a test), from the main thread outside the tick:

```cpp
u32 id = collision3_static_add(e, bytes, size, placement3_at(point3{100, 2, 0}), level_root);
// ... it answers the queries until level_root dies, or:
collision3_static_remove(e, id);
```

**Pick what is under the pointer.** `camera3` writes the pointer as a world ray each tick
([camera3](../camera3/README.md)); a Sim system that reads it casts it:

```cpp
const Pointer3* p = ctx.resource<const Pointer3>("camera3.pointer");
Hit3 hit = collision3_ray(ctx, p->ray, 200.0f, L_PROP | L_GROUND);
if (hit.hit && hit.world) { /* the ground at hit.point, of surface hit.surface */ }
```

**Draw a collider** in a dev build: `debug3_convex(ctx, collider3_shape(collider, transform))`
([debug3](../debug3/README.md)).

## Quick reference

Header `korvid/collision3/collider3.h`:

| name | kind | what |
|---|---|---|
| `Collider3` | component | `half` (box), `radius`, `half_height` and `axis` (capsule), `offset`, `layer`, `mask`, `shape`, `body` |
| `Collider3Shape`, `Body3` | enums | `Sphere`, `Capsule`, `Box`; `Sensor`, `Solid` |
| `collider3_sphere(radius, layer, mask)`, `collider3_capsule(radius, height, layer, mask)`, `collider3_box(half, layer, mask)` | functions | sensors; the capsule upright, `height` tall in all |
| `collider3_body(collider, body, offset)` | function | the same collider as a body, off its position |
| `collider3_shape(collider, transform)` | function | the collider in the world, as a `convex3` |
| `Overlap3Begin{a, b}` | event | the pair started overlapping this tick; `a` has the lower handle bits |
| `Overlap3End{a, b}` | event | the pair stopped overlapping this tick |

Header `korvid/collision3/module.h`:

| name | kind | what |
|---|---|---|
| `collision3_module` | `ModuleDesc` | the module record; kormake puts it in the list for you |
| `collision3_pair_count(Engine&)` | function | pairs overlapping after the last broadphase |
| `Collision3Stats`, `collision3_stats(Engine&)` | record, function | the last broadphase: `colliders`, `tested` candidate pairs, (layer, mask) `groups` |
| `collision3_static_add(e, bytes, size, at, owner)`, `collision3_static_remove(e, id)`, `collision3_static_count(e)` | functions | installs a baked block (its id; 0 when refused); removes one; how many answer |
| `Hit3` | record | `entity`, `t`, `point`, `normal`, `surface`, `hit`, `world` |
| `collision3_ray(ctx, ray, max_t, layers, ignore)`, `collision3_ray_all(ctx, ray, max_t, layers, out)` | functions | the nearest thing a ray enters; every collider and each block's nearest hit, nearest first |
| `collision3_cast(ctx, shape, delta, layers, ignore)` | function | the first thing a moving shape meets, and the fraction of the move before it |
| `collision3_overlap(ctx, shape, layers, out)`, `collision3_static_overlaps(ctx, shape, layers)` | functions | the colliders a shape overlaps; whether it overlaps the static world |

What the module registers with the engine:

| name | kind | notes |
|---|---|---|
| `Collider3` | component | sim state (hashed, saved) |
| `Overlap3Begin`, `Overlap3End` | event types | schemas on both; stale handles drop the event |
| `collision3.broadphase` | system, phase Sim | reads `*[Collider3].Transform3`, `*[Collider3].Collider3`; emits both events |
| `collision3.on_sim_reset` | handler, phase Sim | on `SimReset`, before the broadphase: forgets the pairs |

## Behaviour worth knowing

- **Rotation turns a box and nothing else.** A capsule stays along its world `axis`
  (upright by default) however its entity faces; a box turns with the transform, and so
  does its `offset`. A sphere's and a capsule's `offset` is in the world's axes.
- **Scale is ignored.** A collider's sizes are meters, whatever the transform's scale.
- **Round shapes that touch do not overlap; boxes that touch do.** Between two spheres or
  capsules the test is `distance < ra + rb`. A box against a box has no radius to be
  under: sharing a face is sharing points. Leave a gap between a trigger and a wall that
  should not hear each other, or keep them off each other's masks.
- **A cast stops short.** `collision3_cast` reports the mover 0.1 mm from the surface
  (`k_cast3_tolerance`), never past it. A mover that starts touching or inside something
  hits it at `t = 0` only if the move goes deeper; a move out, or along, is free.
- **A ray that starts inside hits at 0**, with the normal against its direction.
- **The static world comes first at a tie.** Of a block and a collider hit at the same
  `t`, the block is the answer; of two blocks, the one added first.
- **A block's bytes are read in place.** They must outlive the installation: a level's
  asset holds them. A block the reader refuses is not installed, and the log says why.
- **A block's placement has no scale**, and a placed block costs each query a turn into
  its space; one at the origin, unturned, costs nothing.
- **A dead owner's block stops answering at once**; its slot in the list is reclaimed at
  the next add or remove.
- **`collision3_ray_all` gives one hit a block**, its nearest: a ray through a mesh would
  otherwise list every triangle behind the first.
- **Queries ask by layer alone.** `layers` picks colliders by the layers they are on; no
  mask is consulted, since the caller is not a collider.
- **Queries walk every collider.** Each is a box test and then the shape's; a few
  thousand colliders a query is fine, a query a bullet for ten thousand bullets is not.
- **A child's collider is where the last compose put it.** `scene3.compose` runs in
  PostSim, so a collider on a child (`Parent`, `Local3`) is tested a tick behind a parent
  that moved this tick.
- **One event per transition.** An overlap that persists for a hundred ticks is one
  `Overlap3Begin` and, when it ends, one `Overlap3End`. An end for an entity that died
  meanwhile is dropped.
- **A fresh sim forgets the pairs.** On `SimReset` the last tick's pairs go: every overlap
  of the new run begins.
- **Determinism.** Pairs are found in slot order and sorted, and the shapes' tests take
  the same path on every platform, so the same world gives the same events and the same
  hits on any thread count. `tests/pairs_test.cc` holds forty random scenes of mixed
  shapes, sizes and masks against a test of every pair.

## Not in this module

Bodies that move by intent (`Move3`), the character controller, carriers and pushes; hull
colliders as rows; debug drawing by command; the level cook that bakes a level's colliders
into a block: all planned in [3D slice 3](../../docs/PRDs/3D-Slice-3-PRD.md), not built.
The block's format and its BVH are [lok](../lok/README.md)'s.
Rigid bodies, anything with mass, picking by a model's drawn triangles: not planned. 2D
colliders are [collision](../collision/README.md)'s. The shapes and the tests between them
are [math](../math/README.md#quick-reference)'s (`korvid/math/collide3.h`).

## Seen in

- [gallery](../../examples/gallery/README.md): its `collide3` scene draws the shapes a
  collider can be, a capsule cast at each and a ray onto each, from `math`'s tests.

## See also

- [collision](../collision/README.md): the 2D module this follows.
- [lok](../lok/README.md): the baked static collision a block is.
- [camera3](../camera3/README.md): the pointer as a world ray, for a pick.
- [scene3](../scene3/README.md): `Transform3` and the hierarchy.
- [debug3](../debug3/README.md): `debug3_convex` draws a collider's shape.
- [math](../math/README.md): `convex3` and the tests in `korvid/math/collide3.h`.
