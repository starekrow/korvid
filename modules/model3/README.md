# model3

Models cooked by goldberg (a `.mok` and its `.ktex` textures, `modules/mok`) made into
render3's textures, materials and meshes, and placed: as instances for a program that drives
render3 itself, or as rows of a ktable for scene3 to compose and mesh3 to draw. It knows nothing
of glTF; the cook does.

## How it works

**The build.** `model3_build` takes a `.mok`'s bytes (16-aligned) and a function that reads a
texture's cooked bytes by asset path. The reader (`mok_read`) checks every bound first; then
each texture is made once by path (sRGB or linear as the cook wrote it, every level), each
material from the file's (a `.mok` texture's filters, wraps, uv set and KHR_texture_transform
become a `TextureMap3`), and each primitive a mesh in render3's quantized format: a `.mok`'s
vertices are render's `Vertex3Q`, byte for byte, with the primitive's box to decode them. With
no renderer the handles are null and the rest is built, which is how the tests run.

A texture that will not read is left out and its map draws white, with a warning. A material
that blends is handed to render3 as `AlphaMode3::Blend`: sorted and blended where the backend
blends (Vulkan, Metal and the CPU renderer, 3D slice 5), a mask at 0.5 where it does not
yet (D3D12), said once by name.

**The nodes.** Each keeps its name, its parent, its local placement and its glTF extras as JSON
text. `model3_instances` composes them (parents first, whatever the file's order) to each
primitive's world placement; `Model3::box` is the model's bounds at the origin.
`model3_node_find` finds a node by name.

**Skins and clips** (3D slice 4) are read as records and nothing is made of them here: a
skin's joints (node indices) and inverse binds (`Model3::skins`, `skin_joints`,
`inverse_binds`), the skin a node's mesh is drawn by (`Model3Node::skin`), and the clips'
tracks and keys (`Model3::clips`, `tracks`, `key_times`, `key_values`; `model3_clip_find`
by name). [anim3](../anim3/README.md) samples them. The joints are nodes, so a spawned
skinned model has a row for each, which nothing moves: a pose is anim3's. A skinned
primitive's mesh carries its skin stream to render3, and its spawned row gets a `Skin3`
naming the root row and its node when the ktable has the column: an `Animator3` on the root
then poses it.

**Spawned**, `model3_spawn` writes rows into a ktable with `Transform3`, `Local3`, `Parent` and
`Mesh3`: a root at the given placement, a row per node under its parent (or the root), and a
row per primitive under its node with an identity `Local3` and its mesh and material. A
skinned primitive's row hangs from the root instead: glTF's rule is that a skinned mesh's
node does not move it (its vertices, and the palette that poses them, are in the model's
space), which matters when the node sits under a scaled armature (Mixamo's, at a
hundredth). Moving the root moves the model; scene3 composes the rest. Given an array of a
handle a node, `model3_spawn` fills it with each node's row, and `model3_node(m, rows,
name)` finds one by name: for what a game parents to a node that is not a joint (a joint's
row is not moved by the pose; anim3's `Socket3` hangs a row at a joint).

**The asset layer.** `model3_load` reads the `.mok` as a blob (`korvid/asset/blob.h`), then its
textures as blobs beside it, and builds on the main thread (`model3.load`, phase Frame) once
all are in: `AssetReady`, or `AssetFailed` with the reason logged. When any of those files is
read again from a change, the model is built again and `AssetReloaded` sent, its `generation`
one higher. The old meshes are gone then: rows spawned from them draw nothing until spawned
again.

## Using it

```cpp
// In a system: once the model is ready, spawn it.
Handle model = model3_load(e, "samples3/MetalRoughSpheres/MetalRoughSpheres.mok");
...
const Model3Asset* a = model3_asset(e, model);
if (a && a->state == Model3State::Ready && root.is_null())
    root = model3_spawn(*props, a->model, placement3_at(point3{0, 0, -4}));
```

The ktable: `{.name = ".props", .components = "Transform3, Local3, Parent, Mesh3", .capacity = 4096}`.
Add `"model3"` to the module's `deps`, and the module whose `assets/` holds the cooked models
(`samples3` for the samples).

## Quick reference

Header `korvid/model3/model3.h`:

| name | kind | what |
|---|---|---|
| `Model3` | record | `nodes`, `primitives`, `roots`, `colliders` (and the arrays they point into), what it made (`meshes`, `materials`, `textures`), `box`, `ok` |
| `Model3Node` | record | `name`, `parent`, `first_primitive`, `primitive_count`, `local`, `extras`, `skin` |
| `Model3Skin`, `Model3Clip`, `Model3Track`, `Model3Channel` | records, enum | a skin's joints; a clip's tracks; a track's node, channel, step or linear, keys |
| `model3_node_find(m, name)`, `model3_clip_find(m, name)` | functions | a node, a clip by name; none (`0xFFFFFFFF`) when there is none |
| `Model3Primitive` | record | `mesh`, `material` (render3 handles), `box` in its node's space (a skinned one's in the model's), `skinned` |
| `Model3Collider`, `Model3ColliderShape` | record, enum | a collider the cook found: `name`, `node`, `shape`, `layer`, `surface`, `a`, `b`, `rotation`, `half`, `radius`, `hull`, `points`, `indices` |
| `model3_node_placements(m, at, out)` | function | each node's world placement |
| `model3_collider_convex(c, node, out)` | function | a hull, box, sphere or capsule collider as a `convex3` under its node; false for a mesh |
| `model3_build(r, mok, size, read, user, out, why)` | function | the model from its bytes; false with `why` when the file is refused |
| `model3_free(r, m)` | function | destroys what it made |
| `model3_instances(m, at, out)` | function | each primitive's mesh, material and world placement |
| `model3_spawn(table, m, at, nodes)` | function | its rows; the root's handle; each node's row into `nodes` if given |
| `model3_node(m, nodes, name)` | function | a node's row by name, from the rows `model3_spawn` gave |
| `model3_load(e, path)` | function | the model as an asset; the same path, the same handle |
| `model3_asset(e, h)` | function | its `Model3Asset`: `state`, `model`, `generation` |

Header `korvid/model3/module.h`: `model3_module`. What it registers: the asset kind
`model3.model`; system `model3.load` (Frame, main thread).

## Behaviour worth knowing

- **One texture per path per model**: two materials naming one `.ktex` share it; two models
  naming one each make their own (the cook writes a copy per model, too).
- **Colliders are records, and nothing is made of them.** `Model3::colliders` is what the
  cook found by convention (`*_col` nodes, `collider` properties;
  [goldberg](../../tools/goldberg/README.md#converters)), each in its node's space. No row
  gets a `Collider3` by spawning a model: a game turns the records into rows or static
  collision. A node's scale is not applied to a collider (`model3_collider_convex`).
- **The build runs on the main thread**, and makes every mesh and texture in one go: a large
  model costs that frame.

## Not in this module

The cook (`tools/goldberg`, `modules/mok`), lights (`light3`), playing clips ([anim3](../anim3/README.md)), skinning (render3),
collision ([collision3](../collision3/README.md): a model's colliders are handed on, not
installed).

## Seen in

`examples/gallery` (`models3_*`, through `model3_build` and `model3_instances`), `model3`'s
tests.

## See also

`modules/mok/README.md`, `modules/mesh3/README.md`, `modules/scene3/README.md`,
`docs/PRDs/3D-Slice-2-PRD.md`.
