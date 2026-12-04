# nav3

Navigation: a level's navmesh as an asset, and paths on it. The level's cook bakes one
navmesh with each level (a `.nok` beside the `.lok`, for the level's agent), and a game
asks it for the nearest walkable point, a path as corners to walk to, and how far a
straight walk gets. It is Detour, vendored, under the engine's math
([3D slice 3](../../docs/PRDs/3D-Slice-3-PRD.md)). It knows nothing of collision: a path is
points, and what walks it is the game's.

## How it works

**The bake** is the cook's ([goldberg](../../tools/goldberg/README.md#converters), through
[navbake](../navbake/README.md)): Recast over the level's static collision, every triangle
and every hull's faces, for the agent the level's rules name (a radius, a height, a step
height, a slope limit: the character's own numbers), into one Detour navmesh tile. A
surface named `nowalk` is in the way and never ground.

**Loading.** `nav3_load(e, path, scope)` makes the `.nok` an asset. `nav3.load` (Frame, main
thread) checks it (`nok_read`), copies its bytes, and makes Detour's mesh and one query
object over them, with a fixed pool of 2,048 search nodes. A file read again from a changed
level is made again.

**Asking.** `nav3_nearest`, `nav3_path` and `nav3_ray` take the tick's context. They share
the mesh's one query object, so a system that asks declares `.writes = "nav3.query"`, and
the schedule keeps two askers apart. A query allocates nothing. `nav3_path` finds the
polygons from end to end (A*, within the node pool), then the straight path through them:
the corners where the way turns, which is what a walker heads for in turn. `nav3_follow`
turns a path and a speed into this tick's move.

**The same answer everywhere.** Recast's and Detour's math goes through the engine's, and
their sorting through the engine's sort (`modules/detour/src/prelude.h`), so a bake is the
same bytes and a path the same corners on every platform
([principle 1](../../docs/principles.md#1-deterministic-behavior)): the sim reads paths. The
tests hold a baked level's bytes and a set of paths to one hash in debug, dev and ship.

## Using it

**Declare the dependency** (`"nav3"`), and load the level's navmesh with the level. From
`examples/warren`:

```cpp
// A LevelLoading handler: into the level's scope, so `level` waits for it and it goes with the level.
void on_loading(TickContext& ctx, Span<const LevelLoading> loads) {
    for (const LevelLoading& l : loads) g.nav = nav3_load(*ctx.engine, "warren/maps/hall.nok", l.scope);
}
```

**Ask for a path and walk it**, in a Sim system that writes `nav3.query`:

```cpp
Array<point3> corners = array_in<point3>(mem_scratch());
u32 n = nav3_path(ctx, g.nav, feet, hit.point, corners);   // the corners to walk to, in turn
...
// each tick: this tick's move toward the next corner, as a Move3 intent for collision3
vec3 step = nav3_follow(Span<const point3>(route.corners, route.count), &route.next, feet, kSpeed, dt);
```

**Walk to a click.** The click is a ray in the world ([camera3](../camera3/README.md)'s
pointer); cast it against the colliders ([collision3](../collision3/README.md)'s
`collision3_ray`), and the point it hits on the ground is where the path goes.

**See it** in a dev build, from the CLI: `nav3 draw mesh` (the polygons' edges),
`nav3 draw path` (the last path asked), `nav3 draw off`.

## Quick reference

Header `korvid/nav3/nav3.h`:

| name | kind | what |
|---|---|---|
| `Nav3Asset` | record | `state`, `generation`, `header` (the `.nok`'s: its agent, box and counts) |
| `nav3_load(e, path, scope)`, `nav3_asset(e, nav)` | functions | the navmesh as an asset; its record |
| `nav3_nearest(ctx, nav, p, reach, out)` | function | the mesh's nearest point to a point |
| `nav3_path(ctx, nav, from, to, out, reached)` | function | a path's corners, appended; how many |
| `nav3_ray(ctx, nav, from, to, stop)` | function | the fraction of a straight walk before the mesh's edge |
| `nav3_follow(path, next, at, speed, dt, arrive)` | function | this tick's move along a path |
| `k_nav3_max_corners` | constant | the most corners a path has (256) |

Header `korvid/nav3/module.h`: `nav3_module`.

What the module registers with the engine:

| name | kind | notes |
|---|---|---|
| `nav3.query` | resource | the query objects: an asker declares the write |
| `nav3.meshes` | resource | the records, for the load system's write |
| `nav3.mesh` | asset kind | a `.nok` and Detour's mesh over it |
| `nav3.load` | system, phase Frame | main thread, `Always`: navmeshes whose files are in, made Ready |
| `nav3.draw` | system, phase PostSim | dev and debug builds; appends `debug3.shapes` |
| `nav3 draw` | command | dev and debug builds: `[mesh\\|path\\|off]` |

## Behaviour worth knowing

- **One mesh a level, one agent size.** The mesh is baked for the agent the level's rules
  name; a wider creature walks it as if it were that size.
- **The mesh is inset.** Its edge is the agent's radius from every wall, so a corner of a
  path is where the agent's middle goes, and the mesh's height is a grid cell (0.1 m) off
  the floor at most.
- **An end is taken to the mesh.** `from` and `to` are moved to the mesh's nearest point
  within 2 m across and 4 m up or down; an end farther off than that has no path. A point
  under a platform is nearer the platform's top than the floor if the top is within reach:
  give the height you mean.
- **A path that cannot arrive still goes.** To an island, or past the node pool's reach,
  the path ends at the nearest point it can get to, and `reached` says it fell short.
- **A path is a snapshot.** Nothing follows a door that shuts or a crate in the way: no
  obstacles are cut into the mesh at runtime. The walker's own collision stops it, and the
  game asks again.
- **Corners hug the mesh's edge.** Through a doorway a path turns at its two corners; a
  walk between them runs along the mesh's own edge.
- **`nav3_follow` is level.** Its move has no height: the ground is the character
  controller's, which takes stairs and ramps as it comes to them.
- **"No walk" bars a place by being in the way.** Where a `nowalk` surface lies within a
  step's height of walkable ground, Recast lets the ground win: bar a place with something
  taller than a step.

## Not in this module

Navmesh tiles, obstacles cut at runtime, crowds and avoidance, off-mesh links (jumps,
ladders), several agent sizes: not built, and not planned in this slice. The bake
([navbake](../navbake/README.md), in the cook). Moving a body along a path
([collision3](../collision3/README.md)'s `Move3`). 2D paths on a tile map
([tilemap](../tilemap/README.md)'s `tilemap_path`).

## Seen in

- [warren](../../examples/warren/README.md): a click walks the player there, the demo
  walks a round by paths, and `--bench N` wanders N walkers from place to place.

## See also

- [level3](../level3/README.md): the level the navmesh is baked with.
- [collision3](../collision3/README.md): what walks a path, and the ray a click is.
- [lok](../lok/README.md): the `.nok` file.
- [detour](../detour/README.md): the library under it.
