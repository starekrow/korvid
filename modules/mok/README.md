# mok

The engine's cooked 3D formats as plain functions over bytes: the model format, `.mok`, the
texture format, `.ktex`, and the effect format, `.eok`. goldberg writes them (its `gltf`, `blend`,
`ktex` and `efk` converters); `model3` and `asset_render` read the first two (3D slice 2),
`particle3` the third (3D slice 5). No engine state and no I/O, as `kim` and
`kimb` are for Krome's markup.

## How it works

**A `.mok`** is a header, a table of sections (strings, meshes, primitives, vertices, indices,
materials, nodes, roots, the colliders with their points, planes, edges and indices, and
the skins and clips with their joints, inverse binds, skin vertices, tracks and keys),
each 16-aligned, little-endian, no pointers: a program reads it in
place. `mok_read` checks the header, the version, every section's size and every reference
(each index below its primitive's vertex count, each material, mesh, parent and string inside
its table, the node tree acyclic, each collider's node, shape and ranges, each skin's joints
and each skinned vertex's weights, each clip's tracks and keys) before anything trusts the
file.

**Vertices** are quantized, 28 bytes (`MokVertex`): position as three 16-bit fractions of the
primitive's box; normal and tangent octahedral in two signed 16-bit numbers each, the tangent's
handedness beside the position; two uv sets as half floats; a linear color in four bytes.
Indices are 16-bit where a primitive's vertices allow. Materials are glTF's metal/roughness
fields and their textures by asset path, each with its sampler, uv set and texture transform.
Nodes keep their names, placements and glTF `extras` (JSON text).

**Colliders** (version 2, 3D slice 3) are what the cook found by convention, a
`MokCollider` each: the node it belongs to and whose space it is in, a layer and a surface
word, and its shape: a hull with its planes and edges baked (`MokView::hull` gives the
`hull3`), a triangle mesh, or a box, sphere or capsule. Plain floats, not quantized. A
reader makes nothing of them; `model3` hands them on as records.

**Skins and clips** (version 3, 3D slice 4). A `MokSkin` is its joints (node indices, at
most `kMokMaxJoints`, 240) and an inverse bind each (`affine3`); a node that draws a skinned
mesh names its skin (`MokNode::skin`). A skinned primitive (`kMokHasSkin`) has a second
stream beside its vertices, a `MokSkinVertex` each (8 bytes: four joints into its node's
skin, four weights that sum to exactly 255), so the 28-byte vertex is what it was. A
`MokClip` is a name, a length and `MokTrack`s; a track moves one node's translation,
rotation or scale (`MokChannel`) by keys, step or linear (`MokInterp`), and names its node
by index and by name, so a file of clips and a skeleton with no mesh can be bound to
another model by names. Rotation keys are unit quaternions (x, y, z, w), each in the
hemisphere of the one before, so sampling takes the short way without a test. The skin and
clip sections are written only when a model has them: a model with neither has the
sections it had at version 2, with the same bytes but for each node's `skin` (none).

**A `.ktex`** is RGBA8, sRGB or linear, with its mip levels largest first. `ktex_make` makes
them by a 2 x 2 box, a color image in linear light (decoded and encoded with kv's math), a
data image byte by byte; the same bytes on every platform.

**An `.eok`** (3D slice 5) is an effect: a header, a fixed-size `EokEmitter` record an emitter
(particle3's `Emitter3Desc` as plain data: its timing, spawn shape, start ranges, motion, curves
over life of eight keys at most, its look, its parent and flags, a ribbon's taper and a ring's
shape), then a table of strings (the effect's and emitters' names, textures' asset paths). Units
are the engine's: seconds, meters, radians, linear colors. `eok_read` checks the header, the
version, the sizes, every curve's keys and every string's bounds; `EokBuilder` and `eok_write`
make one. The record grows at its end as the converter learns more, and the cook's version (not
the format's) makes old files again.

## Using it

```cpp
MokView m;
const char* why;
if (!mok_read(bytes, size, &m, &why)) KV_ERROR("game", "bad model: %s", why);
for (const MokPrimitive& p : m.primitives) { /* m.vertices[p.first_vertex ...], m.indices + p.index_offset */ }

Array<u8> out;
ktex_make(rgba, w, h, KtexFormat::RGBA8_SRGB, true, out);
```

## Quick reference

Header `korvid/mok/mok.h`:

| name | kind | what |
|---|---|---|
| `MokHeader`, `MokSectionEntry`, `MokSection` | records, enum | the file's frame |
| `MokVertex`, `MokPrimitive`, `MokMesh`, `MokMaterial`, `MokTexture`, `MokNode`, `MokAlpha` | records, enum | the sections' items |
| `MokSkin`, `MokSkinVertex`, `MokClip`, `MokTrack`, `MokChannel`, `MokInterp`, `kMokMaxJoints` | records, enums, constant | skins (`first_joint`, `joint_count`, `skeleton`), the skin stream (`joints`, `weights`), clips (`name`, `duration`, tracks) and tracks (`node`, `node_name`, `channel`, `interp`, keys and values) |
| `MokCollider`, `MokColliderShape` | record, enum | a collider: `node`, `name`, `shape` (`Hull`, `Mesh`, `Box`, `Sphere`, `Capsule`), `layer`, `surface`, `a`, `b`, `rotation`, `half`, `radius`, its ranges |
| `MokPrimitiveFlags`, `MokMaterialFlags`, `kMokMagic`, `kMokVersion`, `kMokNone` | constants | |
| `MokView`, `mok_read(data, size, &view, &why)` | record, function | a checked file in place; `data` 16-aligned |
| `MokWriter` | record | the sections built up, `write` appends the file |
| `mok_half`, `mok_half_to_float`, `mok_oct_encode`, `mok_oct_decode` | functions | the packing |

Header `korvid/mok/ktex.h`:

| name | kind | what |
|---|---|---|
| `KtexHeader`, `KtexLevel`, `KtexFormat`, `kKtexMagic`, `kKtexVersion`, `kKtexMaxLevels` | records, constants | the file's frame |
| `KtexView`, `ktex_read` | record, function | a checked file in place |
| `ktex_make(rgba, w, h, format, mips, out)` | function | a `.ktex`, with its levels if asked |

Header `korvid/mok/eok.h`:

| name | kind | what |
|---|---|---|
| `EokHeader`, `EokEmitter`, `EokCurve`, `kEokMagic`, `kEokVersion`, `kEokNone` | records, constants | the file's frame, an emitter, a curve over life |
| `kEokFollowParent`, `kEokTurnWithParent`, `kEokDieWithParent`, `kEokHidden`, `kEokRibbon`, `kEokRibbonFacing` | constants | `EokEmitter::flags` |
| `EokView`, `eok_read(data, size, &view, &why)` | record, function | a checked file in place; `view.str(offset)` a string |
| `EokBuilder`, `eok_write(builder, name, out)` | record, function | an `.eok` built: strings, then the file |

## Behaviour worth knowing

- **The formats are versioned**, and a reader refuses another version: a cook of the new
  version makes them again (goldberg's converters carry their versions in their steps' keys).
- **No compressed textures yet**: BCn and ASTC are 3D slice 2's P1 (TM5).

## Not in this module

Reading files (the asset modules), glTF (goldberg, through cgltf), drawing (`render3`).

## Seen in

goldberg's model cook (`tools/goldberg/src/model_cook.cc`) and efk cook (`efk_cook.cc`);
`particle3`; `mok`'s tests.

## See also

`docs/PRDs/3D-Slice-2-PRD.md`, `docs/PRDs/3D-Slice-4-PRD.md`, `docs/PRDs/3D-Slice-5-PRD.md`,
`tools/goldberg/README.md` ("The model cook"), `modules/particle3/README.md`.
