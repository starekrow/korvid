# collision3

Bodies in 3D that move and stop in the same tick, a character controller, overlaps
delivered as events, and rays, casts and overlap queries. Give a ktable a `Collider3` next
to its `Transform3` and it takes part, as a sphere, a capsule or a box, and as one of three
bodies:

- a **sensor** (the default) reports when it starts and stops overlapping things, and
  blocks nothing: triggers, pickups, a door's reach;
- a **solid** blocks moving bodies and never moves on its own, unless it is pushable and
  something that pushes walks into it, or its game moves it: walls, crates, a lift;
- a **kinematic** body moves by its intent, is stopped by solids, other kinematic bodies and
  the static world, and stops other kinematic bodies: the player, a creature. It is a
  sphere or a capsule: only round bodies move.

It is `collision`'s model in 3D ([3D slice 3](../../docs/PRDs/3D-Slice-3-PRD.md)). There is
no velocity and no mass in it: the game owns those, and writes how far each body wants to
go this tick. It knows nothing of levels, models or rendering: the static world is handed
to it as bytes.

## How it works

Every tick, in phase `Sim`:

1. **Intents.** The game writes `Move3::delta` on its kinematic bodies: how far each wants
   to go this tick, gravity included. A body that may move (kinematic, or a pushable solid)
   has `Move3` in its ktable; a ktable that wants to know what happened has `MoveResult3`.
2. **`collision3.resolve`** runs after every system that writes a `Move3`, or the
   `Transform3` or `Collider3` of a body (the scheduler derives that from its sets). It
   takes the intents in a fixed order, carriers first, then ktables by name and then slots,
   and moves each body by **collide and slide**: it is cast along what is left of its
   delta against the static world and every solid and kinematic body *as it stands at that
   moment*, moved up to a skin's width (1 mm) short of what it met, and what is left is
   turned along that surface, at most four times. Two surfaces met give the crease between
   them; a third stops it; it never turns back against what was asked. A pusher that meets
   a pushable solid moves it at the solid's `pace`, as far as the pusher would go into it,
   against everything but the pusher, one deep. Then it writes `Transform3` (a child
   ktable's `Local3` by the same delta) and `MoveResult3`.
3. **The game reacts** in a Sim system that reads `MoveResult3` or `Character3`: the
   scheduler puts it after the resolve. Intent, resolve, react: one tick.
4. **`collision3.broadphase`** finds every pair of colliders that overlap where everything
   ended, and diffs the list against last tick's: a new pair is an `Overlap3Begin`, a pair
   that is gone an `Overlap3End`. Colliders are grouped by their (layer, mask) first, as in
   2D: each group has a grid of cubes sized to its own largest member, and a pair that
   cannot meet is never looked at (`src/pairs.cc`).

`collision3.clear` zeroes the intents in PostSim, so an intent lasts one tick.

**The character controller** is a `Character3` beside a kinematic capsule. The game sets
`step_height`, `slope_limit` and `snap`; the resolve moves it and writes back what it
stands on (`grounded`, `ground_normal`, `ground`, `ground_surface`). While it was on the
ground and its intent does not go up, it is moved as a step: up by the step height (as far
as a ceiling allows), along the horizontal intent with collide and slide, and down by what
it rose plus the snap (or its fall, if that is more). If that ends on ground it can stand
on, that is the move: it climbed a step, kept its speed up a ramp, or followed the ground
down. If not (a ledge, a slope too steep, a wall), the move is the plain slide of the whole
intent, and then it is on the ground if there is ground within two skins, or within the
snap of the ground it was on. A surface steeper than the limit is a wall to anything that
would lift the body, so it is neither walked up nor pushed up, and a body that lands on
one has no ground and slides down it by its own fall.

**Carriers.** A solid or kinematic body flagged `Collider3Carrier` takes along what stands
on it. Carriers that move by intent are resolved first; then every carrier's move this tick
is where it is against where the last tick left it (its `Transform3`'s previous copy),
which is also how a solid its game moves by writing `Transform3` carries; then each
character whose ground was that carrier is moved by the carrier's move before its own.

**The static world** is what never moves: triangle meshes and convex hulls baked by the
cook into a block with a BVH ([lok](../lok/README.md)'s `static3`), each shape with a layer
and a surface word of the game's. `collision3_static_add` installs a block's bytes, read in
place, at a placement (a rotation and a position); several may be live, and one given an
owner stops answering when that entity dies. It is content, not state: not hashed, not
saved.

**The shapes' tests are `math`'s** (`korvid/math/collide3.h`): every collider is a
`convex3`, a core with a radius around it, and one distance function between two of them
answers overlaps, and casts by stepping. A round body's cast is exact against triangles,
boxes and other round bodies, and GJK against hulls. The same inputs take the same path on
every platform ([principle 1](../../docs/principles.md#1-deterministic-behavior)).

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

**Make it a body.** A ktable that moves by intent has `Collider3, Move3, MoveResult3`; a
system writes the intent, another reads the result. From the module's tests:

```cpp
{.name = ".ball", .components = "Transform3, Collider3, Move3, MoveResult3", .capacity = 16},

balls->spawn(transform3_at(at), collider3_body(collider3_sphere(0.5f, L_BODY, L_BODY | L_WORLD), Body3::Kinematic),
             Move3{}, MoveResult3{});

// Sim, writes .ball.Move3: the intent
move[i].delta = velocity * (f32)ctx.dt;
// Sim, reads .ball.MoveResult3 (after the resolve, this tick): the reaction
if (res[i].hit && res[i].world) bounce(res[i].normal);
```

**Make it a character.** Add `Character3` to the ktable and spawn a kinematic capsule with
one. The game owns the velocity, gravity included, and stops falling when it is told it is
on the ground:

```cpp
{.name = ".man", .components = "Transform3, Collider3, Move3, MoveResult3, Character3", .capacity = 16},

// 1.8 m tall, 0.6 across; the position is his middle, his feet 0.9 under it.
men->spawn(transform3_at(feet + vec3{0, 0.9f, 0}),
           collider3_body(collider3_capsule(0.3f, 1.8f, L_BODY, L_BODY | L_WORLD), Body3::Kinematic),
           Move3{}, MoveResult3{}, character3_of(0.3f /* step */, 0.785f /* 45 degrees */, 0.2f /* snap */));

// Sim, each tick:
if (ch.grounded) fall = jump_pressed ? 4.0f : 0.0f; else fall -= 9.8f * dt;
move.delta = vec3{walk.x * dt, fall * dt, walk.z * dt};
```

**Make a lift.** A solid box flagged a carrier, moved by its game's own system writing its
`Transform3` in Sim; a character standing on it goes with it:

```cpp
blocks->spawn(transform3_at(at), collider3_body(collider3_box(vec3{1, 0.1f, 1}, L_BODY, L_BODY), Body3::Solid, vec3{}, Collider3Carrier));
// Sim, writes .block.Transform3:
lift.position += step;
```

**Push things.** A kinematic body with `Collider3Pusher` moves a round solid with
`Collider3Pushable` and `Move3` in its ktable, at the solid's `pace`.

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

**Install static collision.** `level3_spawn` does it for a level
([level3](../level3/README.md)). By hand, a baked block's bytes (a `Static3Writer`'s in a
test), from the main thread outside the tick:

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

**See it** in a dev build, from the CLI: `collision3 draw bodies` (colliders by body:
sensors blue, solids orange, kinematic bodies green), `collision3 draw static` (the static
world's shapes within 6 m of a kinematic body), `collision3 draw contacts` (the points this
tick's resolve met, with the normals there), `collision3 draw off`. Or draw one yourself:
`debug3_convex(ctx, collider3_shape(collider, transform))` ([debug3](../debug3/README.md)).

## Quick reference

Header `korvid/collision3/collider3.h`:

| name | kind | what |
|---|---|---|
| `Collider3` | component | `half` (box), `radius`, `half_height` and `axis` (capsule), `offset`, `layer`, `mask`, `pace` (a pushable's), `shape`, `body`, `flags` |
| `Collider3Shape`, `Body3`, `Collider3Flags` | enums | `Sphere`, `Capsule`, `Box`; `Sensor`, `Solid`, `Kinematic`; `Collider3Pushable`, `Collider3Pusher`, `Collider3Carrier` |
| `collider3_sphere(radius, layer, mask)`, `collider3_capsule(radius, height, layer, mask)`, `collider3_box(half, layer, mask)` | functions | sensors; the capsule upright, `height` tall in all |
| `collider3_body(collider, body, offset, flags)` | function | the same collider as a body, off its position |
| `collider3_shape(collider, transform)` | function | the collider in the world, as a `convex3` |
| `Move3` | component | `delta`: the intent, this tick |
| `MoveResult3` | component | `asked`, `moved`, `normal`, `blocker`, `pushed`, `pushed_by`, `surface`, `hit`, `world`, `displaced` |
| `Character3`, `character3_of(step_height, slope_limit, snap)` | component, function | the controller: the game's three numbers; `grounded`, `ground_normal`, `ground`, `ground_surface`, `ground_world` written back |
| `Overlap3Begin{a, b}` | event | the pair started overlapping this tick; `a` has the lower handle bits |
| `Overlap3End{a, b}` | event | the pair stopped overlapping this tick |

Header `korvid/collision3/module.h`:

| name | kind | what |
|---|---|---|
| `collision3_module` | `ModuleDesc` | the module record; kormake puts it in the list for you |
| `collision3_pair_count(Engine&)` | function | pairs overlapping after the last broadphase |
| `Collision3Stats`, `collision3_stats(Engine&)` | record, function | the last broadphase (`colliders`, `tested` candidate pairs, (layer, mask) `groups`) and resolve (`bodies`, `moves`, `casts`, `slides`, `pushes`) |
| `collision3_static_add(e, bytes, size, at, owner)`, `collision3_static_remove(e, id)`, `collision3_static_count(e)` | functions | installs a baked block (its id; 0 when refused); removes one; how many answer |
| `Hit3` | record | `entity`, `t`, `point`, `normal`, `surface`, `hit`, `world` |
| `collision3_ray(ctx, ray, max_t, layers, ignore)`, `collision3_ray_all(ctx, ray, max_t, layers, out)` | functions | the nearest thing a ray enters; every collider and each block's nearest hit, nearest first |
| `collision3_cast(ctx, shape, delta, layers, ignore)` | function | the first thing a moving shape meets, and the fraction of the move before it |
| `collision3_overlap(ctx, shape, layers, out)`, `collision3_static_overlaps(ctx, shape, layers)` | functions | the colliders a shape overlaps; whether it overlaps the static world |

What the module registers with the engine:

| name | kind | notes |
|---|---|---|
| `Collider3`, `Move3`, `MoveResult3`, `Character3` | components | sim state (hashed, saved) |
| `Overlap3Begin`, `Overlap3End` | event types | schemas on both; stale handles drop the event |
| `collision3.resolve` | system, phase Sim | reads `*[Collider3].Transform3`, `*[Collider3].Collider3`, `*[Move3].Move3`; writes `*[Move3].Transform3`, `*[Move3].Local3`, `*[MoveResult3].MoveResult3`, `*[Character3].Character3` |
| `collision3.broadphase` | system, phase Sim | after the resolve; reads `*[Collider3].Transform3`, `*[Collider3].Collider3`; emits both events |
| `collision3.clear` | system, phase PostSim | writes `*[Move3].Move3` |
| `collision3.draw` | system, phase PostSim | dev and debug builds; reads the colliders; appends `debug3.shapes` |
| `collision3.on_sim_reset` | handler, phase Sim | on `SimReset`, before the broadphase: forgets the pairs |
| `collision3 draw` | command | dev and debug builds: `[bodies\|static\|contacts\|off]` |

A ktable without `Move3` is only read, so a game that moves its own sensors or solids keeps
doing so, and the resolve and the broadphase see them where it put them.

## Behaviour worth knowing

- **Only round bodies move.** A kinematic body is a sphere or a capsule, and so is a
  pushable solid: the mover's math is the distance from a point or a segment, exact against
  triangles and boxes. A kinematic box stands as a solid and a pushable box is not pushed;
  the log names the ktable, once.
- **A body rests a millimeter off what stopped it** (the skin), and the next tick's cast
  starts from there. A thousand ticks pushed into a corner, or walked at a gap too narrow,
  leave it where the first left it (`tests/move_test.cc`).
- **Order decides.** Two bodies moving into each other resolve by order: the first takes
  the gap, the second stops at it. The order is the same in every run (carriers, then
  ktables by name, then slots), not symmetric.
- **From inside, out and never deeper.** A body that starts inside something may move away
  from it; a move that would take it deeper is stopped, and nothing pushes it out. A body
  sunk to its core in something (more than its radius deep) does not move at all.
- **The game owns the velocity.** The resolve moves an intent and reports. A character
  falls because its game adds gravity to the intent while `grounded` is 0, and a jump is an
  intent that goes up, which is also what lets go of the ground.
- **A step is judged by the surface, not the lip.** A round foot coming down on a step's
  edge meets it at a tilt; the controller asks what is just past the edge (a ray down a
  centimeter in) before it calls that ground. And an edge higher than the step height
  above where the foot started is no step, or the foot would perch on it and roll over.
- **A lip under about a third of the radius is rolled over** by the plain slide, whatever
  the step height: a round foot meets it at a slope gentle enough to walk.
- **A carrier carries characters**, by the ground the resolve gave them last tick. A plain
  kinematic ball on a lift is not carried. A solid moved into a character from the side is
  not a carrier's doing: the character is then inside it, and may leave.
- **A lift moves in Sim.** A carrier's move is its `Transform3` against the previous
  tick's copy, so its game writes it in a Sim system (before the resolve, by the schedule).
  A write outside the tick is a teleport: nothing rides it.
- **Read your position early.** A system that reads where a body is to decide its intent
  reads a column the resolve writes: mark the read `^` (see
  [collision](../collision/README.md#behaviour-worth-knowing)).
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
- **Determinism.** Moves are made in a fixed order, pairs are found in slot order and
  sorted, and the shapes' tests take the same path on every platform, so the same world
  gives the same positions, events and hits on any thread count. `tests/move_test.cc` runs
  its levels twice to the same bits and holds them to one hash in debug, dev and ship;
  `tests/pairs_test.cc` holds forty random scenes against a test of every pair.
- **Cost.** A character is three to four casts a tick; a thousand of them walking a level
  of 3,540 triangles is 3.9 ms a tick on one core
  ([the numbers](../../docs/design/collision3-notes.md)).

## Not in this module

Rigid bodies, ragdolls, anything with mass or a velocity of its own; kinematic boxes and
hulls; hull colliders as rows; a body turned while it is swept; chains of pushes and of
carriers; picking by a model's drawn triangles. Levels, which install their static world here, are
[level3](../level3/README.md)'s; the block's format and its BVH are [lok](../lok/README.md)'s. 2D colliders are
[collision](../collision/README.md)'s. The shapes and the tests between them are
[math](../math/README.md#quick-reference)'s (`korvid/math/collide3.h`).

## Seen in

- [warren](../../examples/warren/README.md): a character walking a level's static world.
- [gallery](../../examples/gallery/README.md): its `collide3` scene draws the shapes a
  collider can be, a capsule cast at each and a ray onto each, from `math`'s tests.

## See also

- [collision](../collision/README.md): the 2D module this follows.
- [lok](../lok/README.md): the baked static collision a block is.
- [camera3](../camera3/README.md): the pointer as a world ray, for a pick.
- [scene3](../scene3/README.md): `Transform3` and the hierarchy.
- [debug3](../debug3/README.md): `debug3_convex` draws a collider's shape.
- [math](../math/README.md): `convex3` and the tests in `korvid/math/collide3.h`.
