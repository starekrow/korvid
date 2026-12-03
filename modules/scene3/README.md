# scene3

The 3D transform and its hierarchy. `Transform3` is an entity's placement in the world:
position, rotation (a unit quaternion) and scale, with a previous-tick copy the renderer
interpolates between. `Local3` and scene's `Parent` make an entity in any ktable the child
of any entity with a `Transform3`, as `Local2` does in 2D; one system, `scene3.compose`,
writes every child's world `Transform3` at the end of every tick. It knows nothing of
rendering: collision (3D slice 3) uses it with no renderer, and `render3` takes
placements, not transforms.

## How it works

**The components.** `Transform3` is `Placement3` (`korvid/math/affine3.h`), kept with a
previous copy (`CompPrev`) taken at the start of PreSim; a system that teleports an entity
writes the previous copy too, so nothing interpolates across the jump. `Local3` is a
placement relative to the parent. A ktable with `Transform3`, `Local3` and `Parent` is a 3D
child ktable; a row whose `parent` is null is a root this tick and its `Local3` is ignored.

**The system.** `scene3.compose` runs in PostSim on every tick, paused or not, after
`scene.compose`, exactly as that one does in 2D: orphans first (a parent that no longer
resolves, or that has no `Transform3`, under `Parent`'s policy: destroyed by default, or
detached), then each child's depth up its chain (a chain past `KV_SCENE_MAX_DEPTH` is a
cycle, skipped and logged once), then composition depth by depth, so a parent's world
placement is final before its children read it. A parent with only a `Transform2` is
logged once, naming the two ktables. Composition is sim state, hashed like any other.

**Composition** is glTF's: the local position is scaled, rotated and moved by the
parent's placement; rotations multiply; scales multiply per axis. Under a rotated parent
with a non-uniform scale, the true product shears, which a placement cannot hold: the
child keeps the parent's scale applied along the child's own axes, as glTF's runtimes do.
Scale parents uniformly where a child turns.

## Using it

```cpp
constinit const KTableDesc k_ktables[] = {
    {.name = ".pillar", .components = "Transform3, Mesh3", .capacity = 256},
    {.name = ".moon",   .components = "Transform3, Mesh3, Local3, Parent", .capacity = 4},
};

Handle planet = pillars->spawn(transform3_at(point3{0, 2, 0}), mesh);
moons->spawn(Transform3{}, mesh, local3_at(point3{3, 0, 0}), Parent{planet});
```

Pass a `Local3` when spawning a child: rows start zeroed, and a zero scale makes it
vanish. `scene3_attach` and `scene3_detach` do the same writes later. Add `"scene3"` to the
module's `deps`; the generated list puts it after `scene`.

## Quick reference

Header `korvid/scene3/transform3.h`:

| name | kind | what |
|---|---|---|
| `Transform3` | component | `Placement3`: `position` (point3), `rotation` (quat), `scale` (vec3); previous copy kept |
| `Local3` | component | the same three, relative to the parent |
| `transform3_at`, `local3_at` | functions | constructors (rotation the identity, scale 1 by default) |
| `transform3_compose(parent, local)` | function | the math on its own |

Header `korvid/scene3/module.h`:

| name | kind | what |
|---|---|---|
| `scene3_module` | record | the module |
| `scene3_attach(table, child, parent, local, orphan = Destroy)`, `scene3_detach(table, child)` | functions | the row writes; false for a stale handle or missing columns |
| `transform3_schema()` | function | the component's schema, for change detection |
| `scene3_stats(engine)`, `Scene3Stats` | function, record | last tick's counters: `composed`, `orphaned`, `cycles`, `max_depth` |

What the module registers with the engine: components `Transform3` (with `prev`) and
`Local3`; system `scene3.compose` (PostSim, `Always`, after `scene.compose`; reads
`*[Local3].Local3`, writes `*[Transform3].Transform3`, `*[Parent].Parent`).

## Behaviour worth knowing

- **A child's `Transform3` is written at the end of the tick.** A Sim system that reads it
  sees last tick's placement, as in 2D.
- **2D and 3D hierarchies don't mix.** A 3D child of a sprite is an orphan; a 2D child of a
  3D entity is scene's orphan likewise.
- **Rotations are renormalized** on every composition, so a long chain does not drift off
  unit length.

## Not in this module

Rendering (`render3`, `mesh3`), cameras (`camera3`), 3D collision (3D slice 3), skins
and their joints (3D slice 4).

## Seen in

`scene3`'s tests, for now; `examples/orbit` (3D slice 1, milestone 3).

## See also

`modules/scene/README.md`, the 2D hierarchy this mirrors; `modules/math/README.md`, for
`Placement3` and its composition; `docs/PRDs/3D-Slice-1-PRD.md`.
