# 3D Slice 3 — World

Dec 3, 2026 · @starekrow · built on Linux; Windows Dec 4, macOS Dec 5 (see Open)

## Goal and exit criteria

Slice 3 makes the 3D world a place to walk in. Colliders in 3D that move by intent, stop and
report, as `collision` does in 2D; rays, shape casts and overlaps against them; a character
controller; levels laid out in Tiled from a kit made in Blender, or saved whole as a glTF
scene, cooked by goldberg into one level file; a navmesh baked with the level and paths on it;
sounds placed in the world. The roadmap (`3D-Roadmap.md`) says what each piece grows into;
slices 1 and 2 (`3D-Slice-1-PRD.md`, `3D-Slice-2-PRD.md`) are what this stands on.

**It is developed on Linux, and the ports catch up.** Metal took slice 1 with few surprises
(its milestone 5), so this slice does not wait for slice 2's milestone 7 (D3D12 and Metal).
It is also shaped so that it adds nothing to that debt: nothing here touches a backend's 3D
half. Everything drawn is slice 2's models and slice 1's debug lines. What the other machines
owe this slice is the build under their compilers, the cook's bytes, and the replay's hash,
none of which needs a GPU backend.

The slice proves the sim side of 3D. If collision in float cannot give the same tick on every
thread count and build, if a capsule catches on the seams between a kit's pieces, if a level
cannot go from a save in Tiled to a running game without a hand step, or if a vendored
navmesh cannot be made to answer the same on every platform, this is where it shows, before
skins and effects put characters and noise on top.

It is done when:

- A capsule walks a level laid out in Tiled from a Blender kit: it slides along walls,
  climbs stairs a step at a time, refuses a slope past its limit, follows the ground down
  stairs and ramps without leaving it, and rides a moving platform.
- A click on the ground walks it there around the walls by the navmesh; a click on a prop
  picks the prop, by a ray from the camera against the colliders.
- A map saved in Tiled, with `goldberg watch` running, is the level in the running game a
  few seconds later, with no step between but the cook.
- A recording of that walk replays to the same hash every tick: on 1 and 16 threads, in
  debug and ship, with early reads ordered and from snapshots, on Vulkan and the CPU
  renderer (`tools/determinism-check.sh`). On Linux for the slice's close; on Windows and
  macOS in the ports' milestone.
- A second `goldberg cook` of the level runs no step, and two cooks give the same bytes
  (level, navmesh, models), on one thread and on every core.
- Every earlier gallery scene is what it was, byte for byte where it was exact;
  orbit's hash at tick 600 is unchanged.
- Numbers, in the notes: the resolve's cost for 1, 100 and 1,000 moving capsules in the
  level; rays and capsule casts a millisecond against the static world; a path query's time
  and the bake's; the level file's size against its sources; the cook cold and warm; the
  level's load; save in Tiled to on screen.

## Before the slice

Slice 2 is closed on Linux and open elsewhere: its milestone 7 (D3D12 and Metal, with Metal's
3D half still written against slice 1's world) and the review against the Khronos viewer.
They stay slice 2's. This slice's example draws models, so on Windows and macOS it draws on
the CPU renderer until milestone 7 lands; its sim does not care.

Two things slice 2 found are deliberately not taken here, because each would add to what the
ports owe: compressed textures (TM5; "sooner than its P1 said") and the CPU renderer's lit
shading eight pixels at once (`docs/design/renderer-cpu.md`). The second decides whether a
lit level runs at 60 fps on the CPU renderer; the slice measures the example there and
writes the number down, and does not chase it.

## What the code has

- **`collision`** (2D) is the model: sensors, solids and kinematic bodies; `Move2` intents
  resolved in a fixed order (ktables by name, then slots) against the static world and the
  bodies as they stand; `MoveResult2`; overlaps diffed into `OverlapBegin` and `OverlapEnd`;
  colliders grouped by (layer, mask), a grid a group; queries over the colliders as they
  stand. The static world is one function another module installs (`collision_static`).
- **`math`** has `plane3`, `ray3`, `aabb3`, `sphere3`, `frustum3` and the tests the cull
  needs (`shapes3.h`, which says collision adds its own beside them); `quat`, `affine3`,
  `Placement3`, on the engine's transcendentals.
- **`scene3`** composes `Transform3` from `Local3` and `Parent` in PostSim, with no renderer.
- **`mok` and the model cook**: nodes keep their glTF `extras` as JSON text; Blender's custom
  properties arrive there. The file is sections with a version; the `gltf` cook is at
  version 2. goldberg's steps take one source, report the other files they read as edges,
  and what a converter makes is cooked in its turn.
- **`model3`** builds a `.mok` and spawns it as rows; a rebuilt model's rows draw nothing
  until spawned again.
- **`level`** runs the transition (fade, hold, load into a scope, build under a root, tear
  down); its map loader is the catalog's (`LevelConfig::load`), its root is a `Transform2`
  row. **`tilemap`** parses `.tmj` and `.tsj` at runtime, and its parser is callable from
  tools (`tilemap_parse_map`).
- **`audio`** voices have a volume, a pitch and a pan, set by command each tick
  (`audio_set`); fades ramp in the mixer.
- **`camera3`** resolves one view from a resource the sim moves; **`debug3`** draws lines,
  boxes, spheres and capsules from any system; **`viewer3`** shows a model live.
- **Recording and replay** (`--record`, `--replay`) carry the input and compare the hashes.

## The shape

### Where things are

| Module | Holds | Depends on |
|---|---|---|
| `math` | the collision shapes and the tests between them (`collide3.h`): segments, triangles, capsules, oriented boxes, convex hulls; closest points, distance, casts | as now |
| `collision3` (new) | `Collider3`, `Move3`, `MoveResult3`, `Character3`; the resolve, the overlaps, the queries; the static world | `core`, `math`, `scene3`, `lok`; `debug3` for its drawing |
| `lok` (new, cook side) | the level file (`.lok`) and the navmesh file (`.nok`): writers and checked readers as plain functions over bytes, and the baked static collision both the cook and `collision3` read | `core`, `math` |
| `level3` (new) | a `.lok` as an asset; its pieces spawned as rows, its static world installed, its entities handed to the game; `level`'s loader for 3D | `core`, `math`, `asset`, `level`, `scene3`, `mesh3`, `model3`, `light3`, `collision3`, `lok` |
| `nav3` (new) | a `.nok` as an asset; nearest point, path, straight path, a ray along the mesh | `core`, `math`, `asset`, `lok`, `detour`; `debug3` for its drawing |
| `recast`, `detour` (new, vendored) | Recast for the cook, Detour for the runtime, each under the engine's allocator and math | `core`, `math` |
| `audio3` (new) | the listener and sounds at a place: distance and direction into a voice's volume and pan | `core`, `math`, `scene3`, `audio` |
| `camera3` | the ray under a pixel (`camera3_ray`); the pointer as a world ray for the sim (`camera3.pointer`) | as now, `platform_hid` |
| `frameloop` | recorded values: resources of floats a recording carries beside the actions | as now |
| goldberg | colliders in the `gltf` cook; the `level` cook (from a glTF scene, from a Tiled map); the navmesh bake | `lok`, `mok`, `recast`, `tilemap`'s parser |
| `tools/viewer3` | a model's colliders drawn; a kit's tileset made (`--tileset`) | as now, `collision3` |
| `examples/warren` (new) | the slice's example: a level from Tiled, a capsule, click to move, a pick, sounds | all of the above |

`collision3` knows nothing of levels, models or rendering: it is handed a static world as
bytes. `nav3` knows nothing of collision: a path is points, and what walks it is the game's.
`audio3` needs no renderer and no collision. `audio`, `level`, `tilemap` and `collision` gain
nothing 3D (TD1).

### Shapes and tests

In `math`, beside `shapes3.h`, on the engine's math, with no state:

- **Shapes**: `segment3`, `triangle3`, `capsule3` (a segment and a radius), `obb3` (a center,
  a rotation, half sizes), and a convex hull as points, planes and edges (at most 64 points:
  what a brush or a decomposed prop needs).
- **Closest points and distance**: point and segment against segment, triangle, box and
  hull. Segment against hull by GJK, with a fixed cap on its iterations and a fixed order
  over the simplex, so the same inputs take the same path everywhere.
- **Rays** against sphere, capsule, box, triangle and hull, with the normal at the hit.
- **Casts**: a sphere or a capsule moved along a delta against each shape, by conservative
  advancement over the distance function (a cap on steps; a cast that runs out of steps
  stops where it is, which is short of the surface, never past it).
- **Overlap** of any two shapes, as a yes or no.

Every one has a test against a brute-force answer over random cases (sampled points for
distance, subdivided steps for casts), as `collision`'s pairs test has.

### Bodies

`Collider3` beside `Transform3`, as `Collider2` beside `Transform2`:

- **A shape**: sphere, capsule (upright along the row's Y, or along an axis), box, or a hull
  the static data holds. An offset from the row's position. The row's rotation turns a box
  and a hull; scale is ignored and said so.
- **A body**: sensor, solid or kinematic, with `layer`, `mask` and flags (pushable, pusher,
  carrier), meaning what they mean in 2D.
- **Only round bodies move.** A kinematic body is a sphere or a capsule: its core is a point
  or a segment, so moving it needs only the distance from that core to whatever is in the
  way, which is exact against triangles and boxes and cheap against hulls. Boxes and hulls
  are sensors, solids and the static world. A kinematic box is refused at init by name.

**Overlaps** are `Overlap3Begin` and `Overlap3End`, one a transition, pairs found in slot
order and sorted. The broadphase groups colliders by (layer, mask) as 2D does, each group in
a hashed grid of cells sized to its largest member.

### The static world

What never moves: triangle meshes and convex hulls, baked by the cook into one block (`lok`'s
static section): the triangles and hulls, each with a layer and a surface word of the game's
(from `extras`: a material to step on, "no walk"), and a BVH over them (binned by surface
area, built in the cook in a fixed order, four children a node), read in place.

`collision3_static_add(e, bytes, placement, owner)` installs one; a level installs its own,
and it goes when its owner does. Several may be live (a level and a thing dropped into it).
The static world is content, not state: it is not hashed or saved, and the bodies' state is.

### Moving

`Move3::delta` is the intent, this tick, as in 2D; `collision3.resolve` (Sim, after every
writer of a `Move3`, `Transform3` or `Collider3`) takes the intents in the fixed order and
moves each body, swept against the static world and every solid and kinematic body as it
stands at that moment:

- **Collide and slide**: cast along what is left of the delta; stop a skin's width (1 mm)
  short of the hit; take the part of the remainder along the surface; at most four times.
  Two surfaces met give the crease between them; three stop the body. A body that starts
  inside something may move out of it, not deeper, as in 2D.
- **`MoveResult3`**: what was asked, what moved, the first blocker and its normal, the
  surface word, what it pushed and what pushed it.
- **Carriers.** A kinematic body or pushable solid flagged a carrier moves before the
  others; a body standing on it (its ground, below) gets the carrier's delta added to its
  intent. One deep, as pushes are.

**The character controller** is `Character3` beside a capsule `Collider3` and a `Move3`:
`step_height`, `slope_limit` (an angle), `snap` (how far down it follows the ground), and
what the resolve writes back: `grounded`, the ground's normal, its entity or surface word.
The game owns the velocity: it writes the intent, gravity included, and reads `grounded` to
stop falling. With a `Character3` the resolve:

1. moves up by the step height (as far as the ceiling allows), along the horizontal intent
   with collide and slide, and down by the step height plus the snap; keeps the result if it
   ends on ground it can stand on, and the plain slide if not;
2. treats a surface steeper than the limit as a wall for the horizontal move, so the body
   neither climbs it nor is pushed up it, and slides down it when it lands there;
3. leaves the ground only when the intent goes up (a jump) or there is nothing within the
   snap.

Each of those is a test with a level of its own made in code: a staircase, a ramp at each
side of the limit, a step a hair too high, a seam between two floor pieces, a corridor
narrower than the capsule, a platform going up, down and sideways.

### Queries

Over the colliders as they stand when called, and the static world, with layers:

- `collision3_ray(ctx, ray, max_t, layers)`: the nearest hit: the entity or the static
  world, the point, the normal, the surface word. `_ray_all` for every hit, nearest first.
- `collision3_cast(ctx, shape, delta, layers, ignore)`: a sphere or capsule moved.
- `collision3_overlap(ctx, shape, layers, out)`: every collider a shape touches.

**Picking** is a ray in world space, and that is what is recorded. The pointer reaches the
sim as `camera3.pointer`, a resource holding a `ray3` and whether the pointer is over the
view: `camera3` writes it in the Input phase from the mouse and the view the last frame drew
(`camera3_ray(view, x, y)`: the interpolated camera, the window's size, the view's
rectangle), so the ray goes through what the player saw under the pointer. The sim never
sees a pixel or a window: a Sim system casts the ray when the click's action goes down. A
recording carries the ray beside the actions, and a replay writes it back, so it hashes the
same at any window size, on any renderer, or with none.

For that, a recording gains values: `FrameLoopConfig::recorded_values` names input values
(`platform_hid`'s, a few floats each; here `camera3.pointer`), written to the file on the
ticks they change, as an action's state is. `frameloop` learns nothing of 3D by it.

Picking by a model's drawn triangles is not built: what can be clicked has a collider.

### Colliders from Blender

In a `.blend` or a glTF, by convention, read by the `gltf` cook (version 3):

- A mesh node named `*_col` (or with the custom property `collider`) is a collider of its
  parent and is not drawn. Its property says the shape: `hull` (the default: the convex hull
  of its vertices, refused past 64 points with the node's name), `mesh` (its triangles, for
  the static world only), `box`, `sphere` or `capsule` (fitted to its bounds).
- `layer` and `surface` are custom properties, names the project's `.berg` maps to bits and
  words.
- A model with no collider nodes has none; nothing is guessed from the drawn mesh, but a
  node may say `collider = "visual"` to use its own triangles.

They land in a new section of the `.mok`. `model3` reads them into `Model3::colliders`
(plain records) and makes nothing of them; a game or `level3` turns them into rows or static
data. `viewer3` draws them over the model.

### The level file and its cook

A `.lok` is what a level is, cooked: read in place, sections, versioned, checked before it is
trusted, as a `.mok` is.

- **Models**: the `.mok` files it uses, by asset path.
- **Pieces**: a model, a node of it, a placement. Static, drawn, never simulated.
- **The static world**: every piece's colliders, placed and baked into one block.
- **Entities**: a name, a class, a placement, a size (a point or a box), and properties as
  typed values (string, int, float, bool, color), for the game: spawns, triggers, doors.
- **Lights**: point lights, as `light3` has them.
- **Settings**: the navmesh's agent, the map's own properties.

Two sources cook to it, both built into goldberg, both deterministic:

**A glTF scene** typed `level` by a rule (a `.glb`, or a `.blend` through the exporter). Its
drawn nodes become a `.mok` beside it and pieces of that; `*_col` nodes the static world;
nodes with a `class` property entities, their scalar custom properties the entity's
(anything nested is reported and dropped); `KHR_lights_punctual` points the lights. This is
the short way to a first level, and what the tests use.

**A Tiled map** (`.tmj`) typed `level3`, placing a kit's pieces on a grid:

- **A kit** is a glTF (a `.blend`, committed exported as slice 2 decided) whose top-level
  nodes are the pieces, each modeled around its cell's center on the floor. Its **tileset**
  is a `.tsj` with a tile a piece (properties `model` and `node`) and a picture of each from
  above. `viewer3 --tileset kit.glb` writes both, on the CPU renderer so the bytes are the
  same anywhere; they are committed beside the kit, and made again when a piece is added.
- **The map's `cell`** property is a tile's size in meters (2 by default). Map x is world
  +X, map y is world +Z, so north on the map is the way glTF faces.
- **A tile layer** is a floor: its pieces at their cells' centers at the layer's `y`
  (meters, 0 by default). Tiled's rotations turn a piece in quarter turns; a flip that
  mirrors is refused with the layer and the cell, since a mirrored piece is another piece.
- **An object layer** holds pieces placed freely (tile objects: any position, any turn about
  Y) and entities (points and rectangles with a class: a rectangle is a box as tall as its
  `height` property).
- The kits a map names are edges of its step: a kit saved cooks the level again.

The cook parses the map with `tilemap`'s parser, so goldberg and the 2D runtime read Tiled
alike.

### Levels at runtime

`level3_load` is a `LevelMapLoader`: `level` loads the `.lok` into the level's scope, and
`level3` loads its models there too, so `level` waits for all of it. In the game's
`LevelBuild` handler, `level3_spawn(ctx, build)`:

- makes a root of its own with a `Transform3`, owned by `level`'s root (which is 2D and
  cannot parent it) and destroyed with it;
- spawns the pieces as rows of a cosmetic, still ktable (`level3.piece`: `Transform3`,
  `Mesh3`), a row a primitive, written once: ten thousand pieces cost the extract nothing
  after their first frame;
- installs the static world, owned by the root;
- spawns the lights as cosmetic `Light3` rows;
- leaves the entities to the game: `level3_entities(e)` lists them, `level3_entity_find` by
  name, `level3_property` by key. A trigger becomes a `Collider3` sensor because the game
  spawns one.

**Live.** In a dev build, when `asset_live` says the `.lok` changed, `level3` asks for
`level_reload`: save in Tiled, see it in the game, with `LevelBuild::entry` saying
`"reload"` so the game can put the player back where it stood.

### Navigation

- **The bake** is part of the level cook: Recast over the static world's triangles (hulls
  triangulated; surfaces marked "no walk" left out), with the agent from the map's or the
  rule's settings (radius, height, step height, slope limit: the character's own numbers,
  said once), into one Detour navmesh, written as a `.nok` beside the `.lok`.
- **`nav3`** loads it as an asset and answers, with no allocation a query:
  `nav3_nearest(nav, point, reach)`, `nav3_path(nav, from, to, out)` (the corridor, then the
  straight path through it: the corners to walk to), `nav3_ray(nav, from, to)` (how far a
  straight walk gets). The game loads it in its `LevelLoading` handler and walks the
  corners by writing `Move3`; `nav3_follow` is a helper that turns a path and a speed into
  this tick's intent.
- **Deterministic**, because the sim reads paths: Detour's and Recast's math goes through
  the engine's (as MikkTSpace's does), their memory through the engine's allocators, and a
  test holds the baked bytes and a set of paths to Linux's hashes.
- **One mesh a level, one agent size.** No tiles, no obstacles cut at runtime, no crowds, no
  off-mesh links.

### Positional audio

`audio3` turns places into what `audio` already has. `Listener3` is a resource: a placement
the game sets, or an entity it follows (the camera's target, in a Diablo-like, not the
camera). `audio3_play(ctx, Sound3Play{sound, at or entity, min, max, rolloff, ...})` starts
a voice and keeps it in a table; `audio3.update` (PostSim, before `audio.extract`) sets each
one's volume (inverse distance, clamped at `min`, zero at `max`) and pan (the direction
along the listener's right) with `audio_set`. A stereo sound is played as its mix. A voice
on an entity follows it and stops when it dies, if asked.

No Doppler, no occlusion, no reverb, no HRTF. `audio` gains nothing.

### Debug drawing

In dev builds, through `debug3`, from the CLI: `collision3 draw [bodies|static|contacts|off]`
(colliders by body kind, the static world's triangles near the camera, this tick's hits and
normals), `nav3 draw [mesh|path|off]`. The example binds them to keys.

### The example

`examples/warren`: a small dungeon. A kit made in Blender by script (`make_kit.py`: floor,
wall, corner, door frame, stairs, ramp, pillar, with their colliders) and exported; its
tileset; two maps made in Tiled (two floors joined by stairs and a ramp, a lift, a room of
props) and a third saved from Blender as a glTF scene; slice 2's lights and fog. The player
is orbit's stack of shapes on a capsule: arrows walk, a click walks by the navmesh, a click
on a prop names it in the HUD; a door between the maps; torches that crackle and a lift that
hums, by `audio3`. `--demo` plays a recording; `--bench N` adds N capsules wandering by
paths. orbit stays as it is: its hash is slice 1's and 2's reference.

### The CPU renderer and the gate

Nothing new to draw. The gallery gains `level3` (a cooked level under slice 2's light: the
pieces as rows, on every backend through what they already do) and `collide3` (shapes,
their colliders and a cast's hit drawn by `debug3`); references on Vulkan and the CPU at
both settings, at the default limits.

## Out of scope

Rigid bodies, ragdolls, anything with mass (the roadmap's non-goals); kinematic boxes and
hulls; rotation swept (a body turns in place); chains of pushes and carriers; continuous
collision between two moving bodies beyond the order they resolve in; picking by drawn
triangles; TrenchBroom's maps and relative mouse mode (with the shooter); navmesh tiles,
runtime obstacles, crowds, off-mesh links, several agent sizes; streaming levels; Doppler,
occlusion, reverb; skins (slice 4, so the character is shapes); blended sorting and decals
(slice 5); the Blender monitor (slice 6); compressed textures and the CPU renderer's SIMD
shading (above); anything in a backend's 3D half.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| TW1 | Collision shapes in `math`: segment, triangle, capsule, oriented box, convex hull; distance, rays, casts of round shapes, overlaps; on the engine's math, each held to a brute-force test | P0 |
| TW2 | `collision3`: `Collider3` sensors, solids and kinematic bodies with layers and masks; `Overlap3Begin` and `Overlap3End`; deterministic on any thread count | P0 |
| TW3 | The static world: triangle meshes and hulls baked with a BVH by the cook, read in place, installed and removed with an owner | P0 |
| TW4 | `Move3` and `MoveResult3`: round bodies moved by intent, collide and slide, in a fixed order; pushes one deep | P0 |
| TW5 | `Character3`: step height, slope limit, ground snap, grounded and its normal; no catching on seams between pieces | P0 |
| TW6 | Carriers: a body standing on a moving platform moves with it | P0 |
| TW7 | Rays, round casts and overlaps against bodies and the static world, with layers | P0 |
| TW7a | The pointer as a world-space ray (`camera3_ray`, `camera3.pointer`), recorded and replayed as input; the sim sees no pixel | P0 |
| TW8 | Colliders from glTF and Blender by convention (`*_col`, custom properties), into the `.mok`; drawn in `viewer3` | P0 |
| TW9 | The `.lok` format and its checked reader; the `level` cook from a glTF scene; deterministic | P0 |
| TW10 | The `level3` cook from a Tiled map and a kit; the kit's tileset made by `viewer3 --tileset` | P0 |
| TW11 | `level3`: a `.lok` loaded by `level`, pieces as still rows, the static world, lights, entities for the game | P0 |
| TW12 | A map or kit saved under `goldberg watch` reloads the level in a running dev build | P0 |
| TW13 | Recast and Detour vendored under the engine's allocator and math; the navmesh baked in the level cook into a `.nok`, the same bytes every cook | P0 |
| TW14 | `nav3`: nearest point, path, straight path, a ray on the mesh; deterministic; `nav3_follow` | P0 |
| TW15 | `audio3`: a listener and sounds at a place or on an entity, by distance and direction, through `audio`'s voices | P1 |
| TW16 | Debug drawing of bodies, the static world, contacts, the navmesh and paths | P0 |
| TW17 | `examples/warren`: the level from Tiled, the walk, click to move, the pick; `--demo`, `--bench N` | P0 |
| TW18 | Its recording replayed to the same hash on every thread count, build and early-read mode on Linux, in `tools/determinism-check.sh` | P0 |
| TW19 | The gallery's `level3` and `collide3`; every earlier scene and orbit's hash unchanged | P0 |
| TW20 | Windows and macOS: the build, the cook's bytes, the replay's hash | P0 |
| TW21 | A kinematic box | P2 |
| TW22 | READMEs for the new modules; numbers in a notes page; the task index; the roadmap corrected where this slice proved it wrong | P1 |

## Milestones

Each leaves the tree building and every example running. All but the last are done on Linux.

1. **Shapes and bodies** (TW1, TW2, part of TW7). The shapes and their tests in `math`;
   `collision3` with sensors, solids, overlaps and the queries over bodies; `collide3`.
2. **The static world** (TW3, TW8, the rest of TW7). Colliders in the `gltf` cook and the
   `.mok`; the baked block and its BVH in `lok`; rays and casts against it; `viewer3` draws
   a model's colliders; `camera3_ray`, `camera3.pointer` and recorded values (TW7a).
3. **Moving** (TW4 to TW6, TW16's collision half). `Move3`, collide and slide, `Character3`,
   carriers; the staircase, ramp, seam and platform tests; the numbers for 1, 100 and 1,000
   capsules.
4. **Levels** (TW9 to TW12, TW19). `.lok`, the glTF-scene cook, `level3`; then the Tiled
   cook, the kit and its tileset; warren walks its level by the arrows; a save in Tiled
   reloads it; the gallery's `level3`.
5. **Navigation** (TW13, TW14, the rest of TW16). Recast and Detour vendored, the bake, the
   `.nok`, `nav3`; click to move and the pick in warren; `--bench N` by paths.
6. **Sound** (TW15). `audio3`; warren's torches and lift.
7. **Close, on Linux** (TW17, TW18, TW22). The recording and its place in the determinism
   check; the numbers; the docs; the roadmap.
8. **Windows and macOS** (TW20). The build under their warnings, the cook's bytes against
   Linux's hashes, the replay's hash; on their machines, with or after slice 2's
   milestone 7.

## For review

Choices the draft made that the slice can still turn:

1. **Names**: `collision3`, `level3`, `nav3`, `audio3`, `lok` (the shared format library),
   `.lok` (Korvid level) and `.nok` (Korvid navmesh) after `.mok`; `examples/warren`.
2. **A new example, not orbit grown**: orbit's hash and its bench numbers are what slices 1
   and 2 are measured against, and collision under its player would move both.
3. **Only round bodies move.** It keeps the mover's math to a distance from a point or a
   segment, exact against the world's triangles, and it is what a character is. A crate
   pushed across a floor is a capsule or a sphere until TW21.
4. **The game owns the velocity**, gravity included; the controller moves an intent and
   reports the ground. No velocity or mass enters `collision3`, as none is in `collision`.
5. **Picking is against colliders**, in the sim. A thing with no collider cannot be clicked.
   **The click is recorded in world space**, as a ray, not as a pixel (decided Dec 3): the
   ray is made from the view the player saw, and a recording gains values for it. The ray is
   recorded, not the point it hits, so the cast stays the sim's and a replay checks it.
6. **`level` stays 2D** and `level3` hangs a root of its own from its root's lifetime, so a
   2D game's `level` gains nothing.
7. **The glTF-scene level is P0 beside Tiled**, where the roadmap had levels at P1: it is
   the smaller cook, the tests need it, and the Tiled cook is the same file by another
   road.
8. **A kit's tileset is made by `viewer3` and committed**, as the exported `.glb` is: a
   step by hand when the kit gains a piece, none when a piece changes shape. The picture is
   then stale until made again, and nothing else is.
9. **Mirrored tiles are refused**, not drawn with a negative scale: winding, normals and
   colliders would each need the flip.
10. **The navmesh is a file of its own**, loaded by the game, so `nav3` and `level3` do not
    know each other. One line in the game's `LevelLoading` handler is the cost.
11. **`collision3` and `nav3` depend on `debug3`** for their drawing: `debug3` is nothing in
    a ship build, and the other way round (a module that knows both) is one more module for
    two commands.
12. **Compressed textures and the CPU's SIMD shading stay out**, so the ports owe this slice
    no renderer work. If warren's kit textures or its CPU frame hurt, they are the next
    thing, as a slice of their own.
13. **Positional audio is P1** (the roadmap's TD27) and the last feature milestone: the
    slice closes without it if it must.

## Open

Turned while it was built (milestone 4), where the text above still has the draft's words:

- The sources' types are `level3.scene` (a glTF scene) and `level3.map` (a Tiled map), not
  `level` and `level3`: a project's own type named `level` is likely (goldberg's tests have
  one), and a built-in converter from it would take its files. The built-in converters
  keep the names `level` and `level3`.
- A light in a Tiled map is an object of class `light` (`color`, `candela`, `range`, `y`).
- A kit piece's place in the kit's own scene is not used; its turn and its scale are.
- A sphere or a capsule collider on a level's piece is refused by name: the static world
  is triangles and hulls. A box becomes a hull.
- `viewer3 --tileset` shows its window while it works: a hidden window draws no frames.
  Under `viewer3` a kit's folder cooks on its own, so it has a `.berg` of its own for its
  layer names.
- warren's first map is written by a script as Tiled saves one, not drawn in Tiled.

Turned while it was built (milestone 5):

- The bake is a module of its own, `navbake`, over the vendored `recast` and `detour`; the
  cook links all three and a game only `detour`, through `nav3`. Recast and Detour are
  1.6.0, unchanged: their math and `qsort` are swapped for the engine's by a header
  compiled ahead of each file, not by edits.
- The navmesh is a file beside the level (`<stem>.nok`), which the game loads itself in its
  `LevelLoading` handler; `level3` does not load it.
- "No walk" is a surface name (`nowalk`), and it bars a place by being in the way: Recast
  lets walkable ground win over a "no walk" triangle within a step's height of it.
- A query writes the resource `nav3.query`: Detour's query object holds its search's
  state, so two systems that ask are kept apart by the schedule.
- A click in warren is an action bound to `mouse left` (a new binding in `platform_hid`),
  so it is recorded with the others.

Turned while it was built (milestone 6):

- `audio3.update` is in Sim, after every writer of a `Transform3`, not in PostSim: its
  sets are appends to `audio.commands`, applied at the boundary before `audio.extract`,
  so they reach the mixer in the same tick. From PostSim they would be a tick late.
- A sound is a row in audio3's own table, reached by audio3's own handle, not a ktable
  row: a play from a system is a request applied at the boundary, as audio's are.
- audio makes one start of a sound asked for twice in a tick, and gains nothing here, so
  audio3 starts loops of one asset a tick apart and plays the loudest of its one-shots.
- A stereo sound is not played as its mix: audio pans its two channels as they are.
  Positional sounds are mono files.
- The listener's position can follow an entity; its rotation is always the one set.
- warren has no lift yet, so only its torches sound.

At the close on Linux (milestone 7; the numbers are in `docs/design/world3-notes.md`):

- `--demo` does not play a recording: it plays through the input (the `click` action and
  the pointer's value, overridden), and the committed recording is one of it.
- warren had one map at the close; its second map and door, its lift, its third map from
  a glTF scene and its HUD came after (below).

Finishing warren (after milestone 7):

- A door is an entity of class `trigger` (`to` a level, `entry` a spawn point there) that
  the game makes a `Collider3` sensor; an `Overlap3Begin` with the player asks for the
  level. The way in is `LevelTransition::entry`, so a spawn point is named for where the
  player came from.
- The lift is an entity of class `lift`, its box the lift when it is up: a solid box flagged
  a carrier, moved by a Sim system writing its `Transform3`, as `collision3`'s README has
  it. It fills a shaft with no floor, so nothing is ever under it, and the navmesh has a
  hole there: a click on the lift walks to the hole's edge and straight on.
- The navmesh to load is the level's own (`<stem>.nok` beside the catalog's `.lok`).
- The third map, `crypt.glb`, is made by a script in Blender (`make_crypt.py`) and
  committed exported beside its `.blend`, as the kit is. Blender's exporter writes a point
  light's watts as candela at 683 lumens a watt over 4π: the Tiled maps' 60 cd torch is
  1.1 W in Blender. It writes no range.
- The HUD is a `sprite_text` label in screen space over the 3D view, cosmetic: the level's
  name and the prop last picked.
- The recording is 3,600 ticks: the demo's round of the hall, the deep (the lift up, the
  gallery, the crates), the crypt, the deep again and back into the hall.

Milestone 8 on Windows (Dec 4; `3D-Slice-1-PRD.md`, "On Windows", has the whole account): the
slice builds under cl's warnings (Recast's and Detour's prelude silences theirs the MSVC way),
its modules' tests pass, the level and navmesh cooks give Linux's bytes, and the recording made
on Linux matches in every configuration of `tools/determinism-check.sh`, on D3D12 and on the
CPU renderer. macOS remains.

Milestone 8 on macOS (Dec 5): the slice builds under Apple clang's warnings (two gcc-only
groups in Recast's and Detour's prelude guarded, and clang's `-Wnontrivial-memcall` silenced
there), its modules' tests pass, the level and navmesh cook gives Linux's bytes, and the
recording made on Linux matches in every configuration of `tools/determinism-check.sh`, on Metal
and on the CPU renderer. `math_tests`' collision hash differed under clang: the test drew its
random shapes as the operands of one call, whose order clang takes left to right and gcc and cl
right to left; drawn in statements, in gcc's order, it gives Linux's hash. The collision code
itself was never in question.


- [x] What the sim casts a pick from: a ray in world space, made at the frame and recorded
      as input (Dec 3; "Queries", above).
- [x] How a recording carries `camera3.pointer`: as an input value in `platform_hid`
      (Dec 3). As first drafted, `frameloop` would have read and written a resource whose
      name is the game's config and whose type is `camera3`'s, and a system's sets are
      declared at compile time and its resources reached by type. So values sit beside the
      actions instead (`korvid/platform_hid/values.h`, the resource `input.values`):
      `camera3` samples the ray through it each tick and keeps the value in effect in
      `camera3.pointer`, which is what the sim reads; `frameloop` records `input.values`
      by name (`recorded_values`) and a replay overrides them as it does actions.
- [ ] Recast's bake on three platforms: assumed to give the same bytes once its math is the
      engine's (Dec 3), and not looked into until milestone 8 compares the hashes. If it
      does not, that milestone finds it. On Windows it does (Dec 4): MSVC's build bakes
      `Cellar.nok` to Linux's bytes, and warren's recording, whose paths come from the
      navmeshes cooked there, matches. So does Apple clang's on macOS (Dec 5).
- [ ] Whether `audio_set` once a tick is smooth enough for a fast source, or the mixer needs
      to ramp between sets as it does for fades. By ear, at the 60 Hz tick.
- [x] The skin width (1 mm) and the cap on slides (four): both hold. A thousand ticks
      pushed into a corner, or walked at a corridor too narrow, leave the body where the
      first tick did, to a tenth of a millimeter (milestone 3;
      `docs/design/collision3-notes.md`).
- [x] The broadphase for bodies: a hashed grid, rebuilt a tick. 1,000 characters in a level
      of 3,540 triangles are 3.9 ms a tick, most of it casts against the static world
      (milestone 3).
- [x] The level cook reads a kit's colliders from its glTF (Dec 3): an edge to the source,
      as drafted. The kit is parsed twice, once by its own step and once by each map's, and
      a map's step waits on nothing. The cost found: the colliders' layer names are read
      from the map's metadata, not the kit's, so a project says them where both see them.
- [ ] How a level's entity classes reach Tiled: a Tiled "custom types" file generated from
      the game's list, as the roadmap has TrenchBroom's FGD.
