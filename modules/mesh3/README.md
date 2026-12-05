# mesh3

Meshes drawn the way sprites are. A row of any ktable with a `Transform3` (scene3) and a
`Mesh3` is an instance of a render3 mesh with a render3 material; once a frame the extract
turns what changed into render3's `Mesh3Delta`s and hands them to the renderer. The shape
builders make meshes in code: box, plane, sphere, cylinder, cone, capsule.

## How it works

**A skinned primitive** (3D slice 4) has a `Skin3 { owner, node }` beside its `Mesh3`: the
entity whose palette poses it (the one with the model's `Animator3`, anim3) and the model
node it belongs to. The extract hands them to render3 with the row; a ktable without the
column draws as before. `model3_spawn` writes it on a skinned model's rows when the column
is there.

**Blended meshes** (3D slice 5) sort by their centers, far to near; a `SortBias3 { meters }`
beside a `Mesh3` moves that point toward the camera, for the cases the sort gets wrong (a
candle in a glass case: render3's "Behaviour worth knowing"). A component of its own, so a
game that never sets it hashes as before.

**Decals** (3D slice 5, decal3) land on every mesh unless a `NoDecals3 { on }` beside its
`Mesh3` says not: a body standing in its blob shadow. Render3 keeps such a mesh out of the
decals by a stencil bit beside the depth; on a device without one, every mesh takes them.

**The component.** `Mesh3 { mesh, material, view_mask }`: handles from
`renderer3_mesh_create` and `renderer3_material_create`. A null or stale material draws
with render3's default; a null or stale mesh draws nothing.

**The extract.** `mesh3.extract` runs in the Frame cycle on the main thread. It keeps, per
ktable, what the renderer was last told of each row (its handle, its `Mesh3`, its
`Transform3`) and compares the columns against it, with the sprite extract's rules:

- a Tick marker when ticks ran since the last frame;
- a Remove for a row whose entity died or was replaced, past the ktable's rows too;
- a Set for a row that is new, moved or changed; a move whose previous copy already equals
  the new placement is a teleport (`snap`), not interpolated;
- with several ticks in one frame, where each row was as the last tick began goes first, as
  a snap, so only the last tick's motion is interpolated.

A frame in which nothing moved sends a Tick (or nothing) and visits no row twice; the
renderer then uploads nothing. With no renderer (a headless test) the deltas are kept for
`mesh3_deltas` and not applied.

**The shapes** are plain data (`MeshData`: vertices, 32-bit indices, `desc()` for
`renderer3_mesh_create`). Every triangle is wound to face the way its vertices' normals do,
so each shape is counter-clockwise from outside by construction.

## Using it

```cpp
MeshData m;
Handle box = renderer3_mesh_create(r, shape3_box(m, vec3{1, 1, 1}).desc());
m.free();
Material3Desc d;
d.base_color = color_rgba(0.8f, 0.1f, 0.1f);
Handle red = renderer3_material_create(r, d);

constinit const KTableDesc k_ktables[] = {{.name = ".crate", .components = "Transform3, Mesh3", .capacity = 1024}};
crates->spawn(transform3_at(point3{0, 0.5f, 0}), mesh3_of(box, red));
```

Add `"mesh3"` to the module's `deps`.

## Quick reference

Header `korvid/mesh3/mesh3.h`:

| name | kind | what |
|---|---|---|
| `Mesh3` | component | `mesh`, `material` (render3 handles), `view_mask` |
| `Skin3` | component | `owner`, `node`: a skinned primitive's pose (3D slice 4) |
| `SortBias3` | component | `meters`: a blended mesh's sort point moved toward the camera (3D slice 5) |
| `NoDecals3` | component | `on`: the mesh takes no decals while not 0 (3D slice 5) |
| `mesh3_of(mesh, material, view_mask)` | function | a constructor |

Header `korvid/mesh3/shapes.h`:

| name | kind | what |
|---|---|---|
| `MeshData` | record | `vertices`, `indices`, `name`; `desc()`, `free()` |
| `shape3_box`, `shape3_plane`, `shape3_sphere`, `shape3_cylinder`, `shape3_cone`, `shape3_capsule` | functions | fill a `MeshData`, centered on the origin |

Header `korvid/mesh3/module.h`:

| name | kind | what |
|---|---|---|
| `mesh3_module` | record | the module |
| `mesh3_deltas(engine)` | function | the last extract's deltas |

What the module registers with the engine: components `Mesh3`, `Skin3`, `SortBias3`,
`NoDecals3`; system `mesh3.extract` (Frame, main thread; reads `*[Mesh3].Transform3`,
`*[Mesh3].Mesh3`, `*[Skin3].Skin3`, `*[SortBias3].SortBias3`, `*[NoDecals3].NoDecals3`).

## Behaviour worth knowing

- **Interpolation is the renderer's**: the instance's previous and current placement are
  lerped (rotation by nlerp) by the frame's alpha, exactly as sprites are.
- **The extract never runs in a tick**: the sim does not see what was drawn.

## Not in this module

Models from files (`model3`), lights (`light3`), the camera (`camera3`), debug drawing (`debug3`).

## Seen in

`examples/gallery` (the shapes), `mesh3`'s tests.

## See also

`modules/render3/README.md`, `modules/scene3/README.md`, `modules/sprite/README.md` (the
extract this mirrors), `docs/PRDs/3D-Slice-1-PRD.md`.
