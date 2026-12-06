# 3D Slice 2 — Models

Dec 2, 2026 · @starekrow · done on Linux, on Windows with D3D12 and on macOS with Metal, Dec 5 (see Status)

## Goal and exit criteria

Slice 2 brings in art made elsewhere and lights it. glTF, from Blender first, is cooked by
goldberg into the engine's model format (`.mok`); textures get mipmaps; materials become
glTF's metal/roughness PBR, with an unlit variant; ambient, directional and point lights,
distance fog and a sky light and frame the world; the world target gains MSAA; a model viewer
shows a model, live, as it is cooked. It is done on Vulkan and the CPU renderer, with D3D12
and Metal written in the slice and run on their own machines before it closes. The roadmap
(`3D-Roadmap.md`) says what each piece grows into; slice 1 (`3D-Slice-1-PRD.md`) is what this
stands on.

The slice proves the content path. If a model saved in Blender cannot reach a running game
without a hand step, if a second cook of nothing changed does anything, if lit materials
shift how slice 1's unlit content looks, or if the CPU renderer cannot follow the lighting
closely enough for the perceptual measure, this is where it shows, before levels, skins and
effects are built on top.

It is done when:

- A model saved in Blender (`.blend` under an asset root) appears in the model viewer and in
  `examples/orbit`, lit and fogged, with no step between the save and the picture but the
  cook; the viewer shows it again within a few seconds of the next save.
- The glTF sample models about materials (below) look right against the Khronos sample viewer,
  by eye, with each difference explained in the notes.
- A second `goldberg cook` of an unchanged tree runs no step, and two cooks of the same
  sources on Linux, Windows and macOS give `.mok` files with the same bytes.
- Every slice 1 gallery scene is what it was: the 2D ones byte for byte on every backend, the
  3D ones (unlit, under a view with no lights) within the perceptual measure of their
  references, and exact on the CPU renderer. `tools/render-gate.sh` passes on Linux (Vulkan,
  CPU), Windows (D3D12) and macOS (Metal).
- The gallery's new scenes draw on every backend: Vulkan and the CPU renderer within the
  perceptual measure of each other at the CPU's Good setting, each exact against its own
  references where the backend is deterministic.
- orbit with `--bench 10000` and 32 point lights moving costs the CPU what it cost in slice 1
  plus the lights' upload: nothing per instance per frame on the CPU for lighting.
- Numbers, in the notes: a `.mok`'s size against its glTF's; the cook's time for the sample
  models cold and warm; the frame's GPU passes and the CPU's zones with PBR, four point lights
  an object and MSAA, against slice 1's unlit frame; the CPU renderer's frame at Fast and Good.

## Before the slice

Slice 1 is closed by its milestone 5 (D3D12 and Metal, on their machines) and its loose ends:
the profiler's GPU spans for the 3D passes, a `--check-sort` for the draw groups, a scene with
the composite inside the post pass's target. They are slice 1's; this slice's milestones
assume them done and add to each backend what this slice adds.

## What the code has

- **The 3D path** (`docs/design/renderer.md`, "The 3D path"): render's 3D world (`world3.h`),
  render3's interface, each backend's 3D half compiled alone behind one hook. One vertex
  format (`Vertex3`: position, normal, uv, color, 48 bytes), unlit materials in 128-byte rows
  with room reserved for PBR, instances as rows, groups culled and drawn indirect, the world
  target (RGBA16F, D32F reverse-Z), three tonemaps and the composite.
- **Textures** are RGBA8, sRGB or not, one level, uploaded whole or by rectangle; samplers are
  nearest and linear, repeat. The CPU renderer samples them the same two ways.
- **goldberg** cooks a tree by `.berg` rules: types, converters (`builtin` in process,
  `exec`, `shell`), outputs hashed, a second cook of nothing changed runs nothing, a watch
  cooks what changes and tells programs that run from the output tree (`asset_live`).
- **The asset modules** load a file by path into a handle (`asset_load_material`, ...),
  through the I/O queue, in scopes, live-reloadable.
- **The CPU renderer** draws the world in float light, binned into tiles, with the composite
  as a span function; its quality setting chooses the world's size and filter.

## The shape

### Where things are

| Module | Holds | Depends on |
|---|---|---|
| `render` (types and world) | `Vertex3Q` (the quantized format) beside `Vertex3`; material rows with PBR; the lights' types and table; fog and sky in `View3` | as now |
| `render3` | meshes of either format, mipmapped textures through render, PBR materials, lights by delta, its shaders | as now |
| `model3` (new) | the `.mok` reader, `Model3Asset` (meshes, materials, textures, nodes), `model3_spawn` into ktables | `core`, `math`, `asset`, `asset_render`, `render3`, `scene3`, `mesh3` |
| `light3` (new) | the `Light3` component and its extract into render3's light deltas | `core`, `math`, `scene3`, `render3` |
| `mok` (new, cook side) | the model format's writer and reader as plain functions over bytes, shared by goldberg and `model3` | `core`, `math` |
| goldberg | the `gltf` converter (built in), the `blend` converter (Blender, run), the texture cook (mipmaps) | `mok`, vendored cgltf, meshoptimizer, MikkTSpace |
| `tools/viewer3` (new) | the model viewer | `model3`, `light3`, `camera3`, `debug3`, `krome` |

`model3` knows nothing of glTF: it reads `.mok` only. `light3` needs no models. `mok` is a
library both sides link, as `kim`/`kimb` are for Krome's markup.

### The model format, `.mok`

A file a program reads in place: a header, a table of sections, each section aligned to 16
bytes, little-endian, versioned, no pointers.

- **Meshes**: per primitive, its vertex count, its index count and width (16-bit where they
  fit), its bounds (a box and a sphere), its material index, and its streams: position (three
  16-bit normalized, with the mesh's offset and scale), normal and tangent (octahedral, 2 x 16
  bits, the tangent's sign in the last bit of its second), up to two uv sets (2 x 16-bit float,
  or normalized with a range where the values allow), color (4 x 8 bits, linear, optional).
  Vertices and indices in meshoptimizer's cache, overdraw and fetch order. Room for LOD: a
  primitive may carry several index ranges.
- **Materials**: glTF's metal/roughness fields (below) and their textures by asset path, each
  with its sampler (filter, wrap) and uv set.
- **Textures** are not inside: they are the texture cook's outputs (below), named by path, so
  two models sharing a texture share one file and one upload.
- **Nodes**: a tree of names, local placements (TRS, decomposed from a matrix where glTF gave
  one) and a mesh or none; the scene's roots. glTF `extras` per node, kept as JSON text, for
  the game and for slice 3 (colliders, spawns).
- **Reserved**: skins and clips (slice 4), lights from `KHR_lights_punctual` (kept now, read
  by `model3` into `Light3` rows when a game asks).

The writer and reader are `mok`'s; the reader checks the header, the version and every
section's bounds before a program trusts the file.

### The cook

goldberg gains three converters, all deterministic (same bytes in, same bytes out, on every
platform: no times, no unordered maps in what is written, the engine's math for any float the
cook computes):

- **`gltf`** (built in, `.gltf` and `.glb` to `.mok`): cgltf to read (MIT, vendored);
  MikkTSpace for tangents where a material has a normal map and the mesh none (zlib,
  vendored); meshoptimizer for the vertex cache, overdraw and fetch orders and the
  quantization (MIT, vendored); the `mok` writer. Embedded and referenced images become the
  texture cook's sources, with a slot (color or data) taken from the material that binds them:
  the importer never guesses from pixels. What it cannot express (a sparse accessor, morph
  targets, a skin until slice 4, KHR extensions it does not know) is reported once per file,
  the rest cooked.
- **`blend`** (Blender, run as a process: `blender -b {in} --python export.py -- {work}`):
  the glTF exporter with fixed settings, custom properties as `extras`. One Blender a run,
  batched across files where goldberg can (a start takes seconds). Blender's backups
  (`.blend1`) and temporary saves are ignored by a convention rule, with a `settle` time.
  Blender is GPL and only run, never linked.
- **`texture`** (built in, `.png` with a slot): mipmaps made in linear light for color,
  directly for data, with a box filter of the engine's own (deterministic), into a texture
  file of the engine's (`.ktex`: RGBA8 levels, sRGB or not). Compressed formats (BCn on the
  desktop, ASTC on mobile) through KTX-Software are P1: a level is then a compressed block
  image, and the CPU renderer decodes it at upload.

The sample models (below) live under `examples/samples3/assets/` with their licenses; a test
cooks them twice and compares every output's hash.

### Textures and samplers

- **Levels**: a texture may have mip levels, uploaded with it; a texture made at runtime can
  ask for its levels to be made on upload (the same box filter).
- **Samplers**: nearest, linear and trilinear, repeat, clamp or mirror, anisotropic up to 8x
  where the device has it. A 3D material names its sampler per texture; sprites keep theirs.
- **The CPU renderer** picks a level per 2 x 2 pixel quad from the uv derivatives, as a GPU
  does, and filters within it (Good: trilinear; Fast: the nearest level, nearest texel). No
  anisotropy on the CPU: said once in the log.

### Materials

glTF's metal/roughness, in the material row slice 1 reserved:

- base color (factor, texture: sRGB), metallic and roughness (factors, a texture: linear,
  B metallic, G roughness), normal (texture, scale), occlusion (texture: R, strength),
  emissive (factor, texture: sRGB, with `KHR_materials_emissive_strength`);
- alpha mode opaque or mask, double-sided, unlit (`KHR_materials_unlit`) or lit;
- a texture transform per texture (`KHR_texture_transform`): offset, rotation, scale.

**Blend** materials are drawn as mask with a cutoff of 0.5 in this slice, logged once by name;
sorted blending is slice 5's. A lit material in a view with no lights is drawn by its ambient
and emissive alone, so slice 1's scenes (unlit materials, no lights) draw as they did.

### Lights

- **Per view**: an ambient color, or a hemisphere (sky and ground colors, an up direction);
  up to four directional lights (color, intensity in lux, direction).
- **Point lights** are rows, written by deltas as instances are (`Light3Delta`: Set, Remove,
  Tick; previous and current position, interpolated by alpha), with a color, an intensity in
  candela and a range; glTF's `KHR_lights_punctual` falloff, windowed to zero at the range.
  Spot lights' cone is P1.
- **Four point lights an object.** The roadmap had the CPU choose each instance's lights and
  write them into its row. This draft moves the choice into the cull: for each visible
  instance the cull scores every light whose range reaches its bounding sphere (intensity over
  distance squared) and keeps the best four in the per-view scratch table, beside its matrix.
  The CPU then visits no instance for lighting, which is what TD7 asks; a scene with
  thousands of lights is the clustered list's, later. The CPU renderer does the same in C++.
- **The BRDF**: Lambert diffuse, GGX specular with the height-correlated Smith visibility and
  Schlick's Fresnel, as glTF's reference and Filament have it; energy from the roughness
  remapping glTF defines. Linear light throughout, into the world target.
- **No shadows**: slice 5 brings blob shadows with decals; shadow maps come after the roadmap.

### Fog and sky

- **Fog** per view: none, linear (start, end), exponential or exponential squared (density),
  a color; by distance from the camera, applied in the material shader in linear light before
  the world target, so the sky and (later) blended surfaces fog alike.
- **The sky** per view, drawn where nothing else was (depth still 0, reverse-Z): none (the
  clear, as in slice 1), a gradient (zenith, horizon and ground colors, a sharpness), or a
  cubemap (six images, or an equirectangular image the texture cook turns into six). Unlit,
  fogged at the horizon if the view asks.

### MSAA

The world target and its depth get 4x samples by default (`View3::samples`: 1, 2, 4, 8 where
the device has them), resolved before the tonemap: the composite reads the resolved image.
Mask materials use alpha to coverage under MSAA. Debug lines test against the resolved depth
(the samples' nearest). The CPU renderer at Good takes four coverage samples a pixel with one
shading (the same pattern as the GPU's standard 4x positions), resolved in its float image; at
Fast, one.

### The model viewer

`tools/viewer3`, like the gallery a program of its own: give it a source (`.blend`, `.gltf`,
`.glb`) or a `.mok`; it runs goldberg's watch on the source's root (or uses the one running)
and shows the cooked model, live. Around it, in Krome: an orbit camera that frames the model's
bounds, the free camera, the lights (an ambient, a directional, a few points to drag), the fog,
the sky, the tonemap and exposure, MSAA on and off; the node tree; each material's fields; the
debug views (below); the model's statistics (meshes, vertices, triangles, materials, texture
memory). A screenshot key, and a `--shot` mode that renders a model under fixed settings for
the notes and the gate.

**Debug views**, for the viewer and any program in a dev build (`View3::debug`): base color,
normals (world), roughness, metallic, occlusion, emissive, lights per instance, mip level,
overdraw. They replace the shading, not the passes.

### The gallery and orbit

**Gallery scenes**: `pbr3` (spheres over metallic by roughness, under a directional light and
an ambient), `lights3` (point lights of each color and range over a plane and boxes, with the
four-a-object cap shown by a fifth light that loses), `normal3` (a normal-mapped plane and box
at grazing light), `fog3` (each fog mode down a row of pillars), `sky3` (the gradient and a
cubemap), `mips3` (a checker plane to the horizon, trilinear and anisotropic against linear),
`msaa3` (thin geometry and a mask fence at 1x and 4x), `models3` (the sample models below,
cooked). References per backend; the CPU's at both settings.

**The sample models**: from Khronos's glTF-Sample-Assets, the ones about materials and their
licenses allow: MetalRoughSpheres, NormalTangentTest, NormalTangentMirrorTest,
TextureSettingsTest, TextureCoordinateTest, AlphaBlendModeTest, EmissiveStrengthTest,
TextureTransformTest, UnlitTest, OrientationTest, BoxTextured, and one whole model
(DamagedHelmet or SciFiHelmet). Each license is kept beside it.

**orbit** gains a model made in Blender (the player, or a prop) cooked from its `.blend`, a
directional light, the moon as a point light, torches as point lights along the walls, and
fog; `--bench` gains `--lights N`.

### The CPU renderer

Everything above, in its own way: the quantized vertex format decoded at setup; mip selection
and trilinear filtering; the PBR shading per pixel in float with the same functions as the
shader (written once in a header both read where they can, as the tonemaps are not yet);
the four lights chosen in its cull; fog; the sky where the depth is clear; four coverage
samples at Good. The tile cache: lights moving redraw the world as instances moving do.

### The perceptual measure, again

Lit scenes will differ more between Vulkan and the CPU than slice 1's did (`pow`, `exp` and
the GPU's own `sqrt` in the BRDF; specular highlights on a few pixels). The limits are found
again by measuring and written in the notes; if a scene needs looser limits than the others,
it gets them by name in the gate, and the notes say why.

## Out of scope

Skins and clips (slice 4); sorted blending, billboards, particles, decals and blob shadows,
several views (slice 5); 3D collision and levels (slice 3); shadow maps, image-based lighting
and prefiltered environment maps, geometric LOD, lightmaps (after the roadmap); game surface
shaders (TD30: P1 here, below); the Blender monitor (slice 6); spot lights' cone (P1); clustered
lights.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| TM1 | The `.mok` format: meshes (quantized streams, 16-bit indices where they fit, bounds), materials, nodes with `extras`; a reader that checks every bound; versioned | P0 |
| TM2 | goldberg's `gltf` converter: cgltf, MikkTSpace, meshoptimizer, deterministic; what it skips reported | P0 |
| TM3 | goldberg's `blend` converter through Blender's glTF exporter, batched, its backups ignored | P0 |
| TM4 | The texture cook: mipmaps in linear light for color, `.ktex`; a texture's slot from its material | P0 |
| TM5 | Compressed textures (BCn, ASTC) through KTX-Software; the CPU decodes at upload | P1 |
| TM6 | `model3`: a `.mok` as an asset, spawned into ktables as `Transform3`, `Local3`, `Parent`, `Mesh3` rows; live-reloaded | P0 |
| TM7 | The quantized vertex format beside slice 1's, on every backend | P0 |
| TM8 | Mip levels, trilinear and anisotropic sampling, clamp and mirror, on every backend; mip selection on the CPU | P0 |
| TM9 | glTF's metal/roughness materials with normal, occlusion and emissive maps, texture transforms, unlit, mask; blend drawn as mask and logged | P0 |
| TM10 | Ambient (color or hemisphere), four directional lights a view, point lights by delta with a range; four point lights an object, chosen in the cull | P0 |
| TM11 | Spot lights | P1 |
| TM12 | Distance fog per view (linear, exponential, exponential squared), in linear light | P0 |
| TM13 | A sky per view: a gradient or a cubemap | P0 |
| TM14 | MSAA on the world target, 4x by default, resolved before the tonemap; alpha to coverage for mask | P0 |
| TM15 | The CPU renderer draws all of it; antialiasing at Good; its approximations logged once | P0 |
| TM16 | Slice 1's scenes unchanged: unlit materials under no lights draw as they did | P0 |
| TM17 | The model viewer, live as the source is saved, with the debug views | P0 |
| TM18 | Debug views for any program in a dev build | P1 |
| TM19 | The gallery's eight scenes and the sample models, with references per backend | P0 |
| TM20 | orbit with a Blender model, lights and fog; `--lights N` | P0 |
| TM21 | D3D12 and Metal: all of the above, through the render gate on their machines | P0 |
| TM22 | Game surface shaders on the GPU backends (the CPU draws the engine's PBR and says so) | P1 |
| TM23 | READMEs for the new modules and tools; numbers in `docs/design/render3-notes.md`; the roadmap corrected where this slice proved it wrong | P1 |

## Milestones

Each leaves the tree building and every example running.

1. **The format and the cook** (TM1 to TM4). `mok`, the `gltf` and `texture` converters, the
   `blend` converter; the sample models cooked, twice, with the same hashes; `.mok` read back
   and checked against its glTF in a test.
2. **Models on Vulkan, unlit** (TM6 to TM8, TM16). `model3`, the quantized format, mip levels
   and the new samplers on Vulkan; the sample models drawn unlit; `mips3`; slice 1's scenes
   checked unchanged.
3. **Light on Vulkan** (TM9, TM10, TM12, TM13). PBR, the lights and their choice in the cull,
   `light3`, fog, the sky; `pbr3`, `lights3`, `normal3`, `fog3`, `sky3`, `models3`.
4. **MSAA** (TM14). On Vulkan, alpha to coverage; `msaa3`.
5. **The CPU renderer** (TM15). All of it at both settings, the references, the limits found.
6. **The viewer and orbit** (TM17, TM18, TM20). The viewer live on a `.blend`; the debug views;
   orbit's model, lights and fog; the sample models reviewed against the Khronos viewer.
7. **D3D12 and Metal** (TM21). Written here, run on their machines.
8. **Close** (TM23, and TM5, TM11, TM22 if they came). The numbers, the docs, the roadmap.

## For review

Choices the draft made that the slice can still turn:

1. **Module names and boundaries**: `mok` (shared format library), `model3`, `light3`,
   `tools/viewer3`.
2. **The point lights are chosen in the cull**, not by the CPU per instance as the roadmap
   said: it keeps lighting off the CPU's per-instance path (TD7). The cost is a loop over the
   lights per visible instance on the GPU; with hundreds of lights that wants the clustered
   list.
3. **Textures stay outside the `.mok`**, cooked once by path and shared between models.
4. **Mipmaps by a box filter of our own**, KTX-Software only for compression: a cook with no
   host tool for the common case, and the same bytes everywhere.
5. **Blend materials drawn as mask** until slice 5.
6. **A lit material under no lights is ambient and emissive alone**, and slice 1's views have
   no lights and no ambient by default, so their pictures do not move.
7. **MSAA 4x by default**, resolved before the tonemap (simple, and what the roadmap says);
   resolving after the tonemap looks better at bright edges and is a later choice.
8. **The CPU's antialiasing at Good is four coverage samples with one shading.**
9. **Intensities in physical units** (lux, candela) as glTF has them, with exposure 1 meaning
   what it did in slice 1.
10. **The viewer runs goldberg's watch itself** when none is running for the root.

## Open

- [ ] Whether the box filter's mipmaps are good enough against a Kaiser filter on the sample
      textures; KTX-Software's are the comparison.
- [x] The vertex quantization's error budget: 16-bit positions against the meshes' sizes in
      the sample models, and whether any needs 32-bit floats (the format keeps a flag for it).
      At most half a step of a primitive's own box: 0.18 mm on a 24 m primitive, under 0.1 mm
      on the rest; none needs floats (`docs/design/render3-notes.md`, "Models and the cook").
- [ ] How the Khronos viewer comparison is recorded: screenshots of both under a neutral
      light, side by side in the notes.

## Status

Started ahead of slice 1's milestone 5 (D3D12 and Metal), by choice: the ports follow.

Milestone 1 done on Linux:

- `mok` (the formats and their checked readers), and the vendored cgltf 1.14, meshoptimizer
  0.22 and MikkTSpace as modules of their own; MikkTSpace's `acos` and `cos` go through kv's
  math, and meshoptimizer's float math is `sqrtf` and `fabsf`, so the cook gives the same bytes
  everywhere.
- goldberg's `gltf`, `blend` and `ktex` converters (built in), every output read back by its
  own reader before it is written; the files a `.gltf` names are edges of its step (kim's
  discovered edges, opened to the model cook); `?pattern` outputs, which a step may write none
  of.
- The sample models (`examples/samples3/assets`, a module of their own so any program links
  them: the materials set, without DamagedHelmet,
  whose license is partly non-commercial, and BoxTextured, whose texture is a trademark;
  SciFiHelmet fetched by a pinned script, 29 MB) cook twice, on one thread and on every core,
  to the same 37 files, held to Linux's hashes by `tools/model-cook-check.sh`. A `.blend` made
  by script (`tools/goldberg/tests/blend`) cooks through Blender 5.3 to the same bytes twice,
  its custom property in the node's extras.

Found on the way:

- **Textures are cooked by each model**, not once by path: goldberg's steps take one source,
  and a texture's slot is known only from the model that binds it. Two models naming one image
  each get a copy. Sharing needs a step whose inputs are the image and its slot, from whichever
  models name it; left for when a project shares textures between models.
- **JPEG**: glTF's images are often JPEG; stb_image's reader (no SIMD) decodes them in the cook.
- **`blend` is a built-in**, not a shell converter: a shell converter's script must sit beside
  a `.berg` under an asset root, and Blender's exporter belongs to goldberg.
- **Uncompressed textures are large**: the samples cook to 240 MB, most of it SciFiHelmet's
  four 2048 x 2048 maps with their levels. Compression (TM5) matters sooner than the P1 said.

Milestone 2 done on Linux (Vulkan; the CPU renderer draws all of it at level 0):

- `model3`: `model3_build` makes a `.mok`'s textures, materials and meshes with no engine (the
  gallery's path), `model3_instances` places them, `model3_spawn` makes the rows (a root, a row
  per node, a row per primitive under its node) for scene3 and mesh3; `model3_load` is the
  asset layer, the `.mok` and its `.ktex` files read as blobs and built again when any of them
  changes. A rebuilt model's rows draw nothing until spawned again: the game decides (by
  `Model3Asset::generation`), until the viewer shows whether rebuilding in place is wanted.
- The quantized vertex (a `.mok`'s own 28 bytes, as the GPU reads them) beside slice 1's, in
  pipelines of its own; mip levels (`renderer_texture_upload_levels`), and render3's 54
  immutable samplers (the filters, the wraps, anisotropy up to 8x where the device has it);
  KHR_texture_transform per map, on Vulkan and on the CPU.
- The gallery's `mips3` and seven `models3_*` pictures (the sample models that test textures
  and their settings, unlit); slice 1's seventeen pictures byte-identical on Vulkan, the CPU
  and the CPU's fast setting.

Found on the way:

- **KHR_texture_transform's rotation** turns the uvs the other way from a plain rotation
  matrix (its `R` is `[cos, sin; -sin, cos]`); TextureTransformTest's arrows showed it.
- **Mip selection on the CPU waits for milestone 5**: until then the CPU's `mips3` and
  `models3_alpha` are exact against its own references and held out of the comparison with
  Vulkan's in the render gate, which says so.

Milestone 3 done on Linux (Vulkan; the CPU draws every material unlit, with no sky, until
milestone 5):

- glTF's metal/roughness in `mesh3.slang`, every map; the ambient (a color or a hemisphere, its
  specular by Karis's fit of the split sum), four directional lights a view in lux, and point
  lights in candela by `Light3Delta`, interpolated into a table each frame, four an instance
  chosen in the cull; fog in three modes; the sky (a gradient, or a cubemap as six textures, in
  a pass of its own where the depth is still clear). The view's light, fog and sky are one
  record, `Environment3`, which camera3 carries.
- `light3`: the `Light3` component and its extract, mesh3's rules.
- The gallery's `pbr3`, `lights3`, `normal3`, `fog3_*`, `sky3_*`, and the sample models lit
  (`models3_*`, with NormalTangentTest, NormalTangentMirrorTest and EmissiveStrengthTest
  added); slice 1's pictures, `mips3` and the unlit model byte-identical.

Found on the way:

- **The cook's generated tangents had the wrong handedness**: MikkTSpace's bitangent follows
  +v and glTF's v runs down the image. NormalTangentTest (tangents made by the cook) showed it
  where NormalTangentMirrorTest (tangents in the file) did not; the `gltf` cook is version 2.
- **A cubemap needs no new texture kind**: six 2D textures and the face chosen in the shader,
  clamped, look the same at these sizes, and every backend already has the bindless array.
- **Fog is one mode a view**, so `fog3` is three pictures, not one.
- **Four lights an instance shows its seams** on anything large: the floor in `lights3` is
  tiles, and still shows where neighbouring tiles chose differently. The clustered list the
  PRD leaves for later is what removes it.

Milestone 4 done on Linux (Vulkan):

- `View3::samples` (and `Camera3::samples`), 4 by default: the world target and its depth
  multisampled and resolved by dynamic rendering as the pass ends (color by average, depth by
  its nearest sample where the device can), so the composite and debug3 read single-sampled
  images as before. Mask materials take coverage from alpha in the shader (`SV_Coverage`),
  not the hardware's alpha to coverage, which would write fractional alpha into the target the
  composite reads as coverage.
- The gallery's `msaa3_1x` and `msaa3_4x`. Slice 1's scenes are drawn at one sample, so their
  pictures stay byte-identical (and within the CPU's limits until the CPU antialiases);
  slice 2's take the default.

Found on the way:

- **The sprites' push block was pushed once a frame**, at the sort, and the world pass binds
  pipelines of another layout, which leaves push constants undefined; at one sample it held by
  luck, and RADV's depth resolve took it away (the sprites under the world vanished). The world
  pass now marks the block stale, as the composite did.

Milestone 5 done on Linux (the CPU renderer, both settings):

- The CPU's 3D path is now visibility, then shading: `raster3.cc` writes each sample's depth
  and triangle (one sample at the pixel's centre, or four at the standard 4x positions at Good
  when the view asks for MSAA; a mask tested at the centre, its coverage from alpha by finite
  differences as a GPU's `fwidth`), and renderer-cpu shades each distinct triangle once a
  pixel with the engine's math: mesh3.slang's BRDF and maps, the view's light, each visible
  instance's four point lights chosen in C++ as cull3.slang chooses them, mip levels and
  anisotropy (up to 8 trilinear probes along the footprint) from analytic derivatives, fog,
  the sky behind; the samples averaged. At Fast: half size, one sample, nearest.
- Slice 1's CPU pictures are byte-identical at both settings (the unlit path is the same
  arithmetic, and a mask at one sample is tested as before).

The limits found, CPU against Vulkan by the perceptual measure (the render gate's tiers):

| Tier | Scenes | Limits (mean, p99, p99.9) |
|---|---|---|
| default | slice 1's 3D, `lights3`, `msaa3_*`, `sky3_cube`, the sample models but those below (18) | 0.005, 0.08, 0.15 |
| gradients | `fog3_*`, `pbr3`, `sky3_gradient` | 0.008, 0.08, 0.15 |
| filtering | `mips3`, `normal3`, `models3_alpha`, `_mirror`, `_emissive` | 0.025, 0.16, 0.25 |

Found on the way:

- **Smooth light differs by a level here and there**, where the GPU's `pow`, `exp` and
  `normalize` round differently from the engine's; FLIP's mean is just past its default limit
  on a whole sky of it, which no eye sees.
- **Aliasing cannot match between rasterizers**: `mips3`'s nearest and level-0 strips are
  meant to alias, and a uv a few bits apart moves which texel lands; the same holds at a
  texture's hard edges (the domes in `normal3`, the marble's veins in `models3_alpha`).
- **A clear on the edge of an sRGB level** (0.05 linear encodes to 33.5) rounds either way by
  backend; FLIP weighs one level heavily in dark tones. `msaa3`'s clear moved off the edge.
- **Rounding the CPU's world to half floats, as the GPU's target, did not bring them closer**,
  so it does not.

Milestone 6 done on Linux (the viewer, the debug views, orbit), but for the review against the
Khronos sample viewer:

- **`tools/viewer3`**: a `.blend`, `.gltf` or `.glb` cooked by a `goldberg watch` the viewer
  starts on the source's folder into a work tree of its own, mounted at `/assets/view`; the
  `.mok` and its textures looked at four times a second through the I/O queue and reloaded
  when the cook writes them, the model built and spawned again. Saving orbit's brazier in
  Blender 5.3 put it on screen again 0.63 s after the save ended. A `.mok` is shown where it
  is; `--asset` shows one in the viewer's tree. The panel (Krome) has the light, fog, sky,
  tonemap, exposure, MSAA and the debug view, the statistics, the node tree and the
  materials; F12 a screenshot, `--shot` one picture and out.
- **Debug views** (`View3::debug`, `Debug3View`): base color, normals, roughness, metallic,
  occlusion, emissive, the lights each instance chose, the base map's mip level, in
  mesh3.slang and the CPU's shading alike; exposure 1, no tonemap and no fog while one is on.
  camera3's F7 cycles them in any program with camera3 in a dev build. Seven gallery scenes
  (`debug3_*`) hold them; six against Vulkan's at the default limits, the mip level to the
  CPU's own references alone, since its bands' edges are where each backend's derivatives
  round (a 2 x 2 quad's on the GPU, the pixel's own on the CPU).
- **orbit** lit as a night: a moonlit directional light, a sky-and-ground ambient, Exp2 fog in
  the backdrop's color, the moon a point light, and eight braziers along the walls, a model
  made in Blender (`assets/brazier.blend`, by `make_brazier.py`) with a torch light at its
  "Flame" node. `--lights N` adds N point lights wandering the arena. Its determinism hash is
  unchanged (`ced437a2798c100d` at tick 600): the braziers and their lights are cosmetic rows,
  spawned when the model arrives, and the lights' camera state is not hashed.

Decided on the way:

- **orbit's Blender model is committed exported** (`brazier.glb` beside `brazier.blend`, by
  `tools/blend-export.sh`, goldberg's own export script and settings) and the `.blend` is not
  cooked, so no build needs Blender, the D3D12 and Metal machines included. The viewer is how
  the `.blend` is worked on live; exporting again is a step of its own.
- **Overdraw is not a debug view yet**: it needs a pass of its own (additive, no depth test),
  where the views replace the shading in the passes there are.

Left from the milestone: the sample models side by side with the Khronos sample viewer under a
neutral light (TM17's review, and Open's last question).

Slice 1's milestone 5 Metal half merged in (`renderer-metal/src/render3.mm`, written against
slice 1's world on macOS and iOS). It does not build here yet: slice 2 changed what it calls
(`rw3_material_row` takes the five maps' slots, `rw3_view_block` the light count) and what the
shaders bind (eight pipelines, the quantized vertices, the light table and the cull's picks,
the 54 samplers, the sky pass, MSAA). Bringing it up to slice 2 is milestone 7's Metal half,
done on the Mac from this branch; until then Metal builds and draws from `3dcore`, not here.

Milestone 8 (the close) done on Linux, but for D3D12 and Metal (milestone 7) and the review
against the Khronos viewer:

- **The numbers** (`docs/design/render3-notes.md`, "3D slice 2"), slice 1's orbit measured again
  beside slice 2's. On Vulkan the lit frame is 0.50 ms of GPU time at one sample and 1.06 ms
  at four, against slice 1's 0.27 ms: MSAA is most of it at this laptop's 2560 x 1440. 32
  moving point lights over 10,000 moving instances cost the GPU 0.01 ms and the CPU nothing
  but their upload, which is the exit criterion. The CPU renderer draws orbit lit at 19.8 ms
  (Good) and 7.0 ms (Fast), against slice 1's 4.3 and 2.9: the shading is 80% of it. The
  sample models' 15 MB of geometry cook to 13 MB of `.mok`, and their 33 MB of images to
  313 MB of uncompressed `.ktex`; the cook is 1.5 s cold and 6 ms warm.
- **One change for speed**: the CPU renderer skips a point light at or past its range before
  its BRDF (it added exactly zero there): Good from 30.4 ms to 19.8 ms, the pictures the same
  bytes.
- `orbit --samples N`, for the MSAA numbers.
- **The docs**: the 3D path in `docs/design/renderer.md`, the task index's 3D entries, the
  project README's orbit, the roadmap corrected ("Found in slice 2").

Found at the close:

- **The CPU's zones follow the GPU's load** on a machine whose CPU and GPU share memory and
  power: `mesh3.extract`, the same code in both slices, takes 0.8 ms beside slice 1's frame
  and 1.5 ms beside slice 2's at 4x. Comparisons of the CPU's share run under vsync.
- **The CPU renderer's lit shading wants SIMD**: scalar, at about 1,000 cycles a pixel, it is
  the frame. Eight pixels at once, as the 2D kernels draw, is a project of its own.
- **Textures want compression** (TM5) sooner than its P1 said: 9.6 times their images.

The slice does not close until milestone 7 is done on Windows and macOS.

Milestone 7's D3D12 half done on Windows (Dec 4): models, the five maps with their mip levels
and the 54 samplers, light, fog, the sky, MSAA with alpha to coverage and the debug views, on
`renderer-d3d12` (`docs/design/renderer-d3d12.md`, "3D"; what the gate and the cook check said
is in `3D-Slice-1-PRD.md`, "On Windows"). Every sample model, the fetched helmet with them
(checked later the same day), cooks to Linux's bytes there, and `viewer3` shows a `.glb` through its own goldberg watch. Metal's half remains.

Milestone 7 on macOS (Dec 5; `docs/design/renderer-metal.md`, "3D slices 2 to 4"): Metal's half,
models in both vertex formats, the five maps with their mip levels, the 54 samplers (an argument
buffer of their own on Metal), light, fog, the sky, MSAA and the debug views. The render gate on
the M3 Max: the 31 new scenes within the GPU limits of Vulkan's but `models3_alpha`, whose blend
panel is slice 5's, and `debug3_mips`, whose bands' edges each GPU rounds its own way (now held to
the backend's own references); the 48 pictures committed as Metal's. orbit and warren run under
Metal's API and shader validation with no message. The sample models but the helmet (not fetched)
cook to Linux's bytes, on one thread and every core.
