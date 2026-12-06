# 3D Slice 1 — Space

Dec 2, 2026 · @starekrow · built on Linux; milestone 5 on D3D12 and Metal (see Status)

## Goal and exit criteria

Slice 1 lays the ground every later 3D slice stands on: the math, 3D transforms and their
hierarchy, a camera, a depth buffer, the world target with the color pipeline, unlit meshes
made in code and drawn the way sprites are, debug drawing and a free camera. It is done on
Vulkan and on the CPU renderer, with D3D12 and Metal written in the slice and run on their
own machines before it closes. The roadmap (`3D-Roadmap.md`) says what each piece grows
into; this says what is built now, in what order, and how we know it worked.

The slice proves the frame. If the world cannot sit among the sprite layers without
changing how a 2D game looks, if the color pipeline cannot be right with nothing lit yet,
if mesh instances cannot be persistent rows a still frame doesn't touch, or if a 2D game
cannot leave all of it out, this is where it shows, before models, lights and skins are
built on top.

It is done when:

- `examples/orbit` shows a small Diablo-like scene made in C++: a ground plane, walls and
  pillars of boxes, a player (a capsule-ish stack of shapes) moved by the keyboard in the
  sim, a camera following it from a fixed angle, a moon on a parented chain circling it,
  a sprite background below the world and a sprite HUD above it. At any frame rate the
  player and the moon move smoothly, interpolated between ticks.
- In a dev build, a key detaches the camera and flies it: right-drag to look, WASD and Q/E
  to move, the wheel for speed. The same key puts it back on the player.
- Debug drawing shows the player's bounds, the moon's chain as axes, and a grid, from both
  sim and frame systems; a ship build draws none of it and contains none of it.
- The gallery's 3D scenes draw on every backend: on Vulkan and the CPU renderer within the
  perceptual measure of each other, and each exact against its own references where the
  backend is deterministic (the CPU renderer on every ISA path). Every existing gallery
  scene is byte for byte what it was, on every backend. `tools/render-gate.sh` passes on
  Linux (Vulkan, CPU), Windows (D3D12) and macOS (Metal).
- A 2D example's program has no 3D code in it (the seam, below, says how this is measured),
  and its frame costs what it did before the slice.
- With 10,000 moving instances, the CPU's share of a frame is the extract and the upload
  of what moved; with nothing moving, a frame uploads nothing and the CPU visits no
  instance.
- The math's tests pass, and `tools/determinism-check.sh` gets the same hashes from a
  replay of `orbit` on Linux, Windows and macOS.
- Numbers, in the notes: the frame's GPU passes and the CPU's zones for 10,000 instances
  on the Linux laptop; the CPU renderer's frame at its fast and good settings at
  1280 x 720; a 2D program's size before and after.

## What the code has

- **Math** (`modules/math`): `vec2`, `point2`, `rect2`, `affine2`, `color`, scalars, on the
  engine's own transcendentals. Nothing in three dimensions.
- **Transforms** (`sprite`, `scene`): `Transform2` is `Placement2`, which lives in `render`
  (`korvid/render/sprite.h`); the engine keeps a previous-tick copy of it for
  interpolation. `scene` makes children with `Parent` and `Local2`, composed in
  `scene.compose` at the end of each tick.
- **The sprite path** (`docs/design/renderer.md`): the extract turns ktables' changes into
  `SpriteDelta`s (Set, Remove, Tick); `renderer_apply` writes persistent rows; a frame
  uploads dirty runs, sorts and culls on the GPU and draws indirect runs of buckets. The
  vertex shader interpolates rows set this tick by the view's alpha. `core`'s tick gives
  the alpha to any Frame-cycle system.
- **The camera** is `Camera2`, a resource the frame loop resolves at the frame's alpha
  into a `RenderView`.
- **The core and the backends** (`docs/design/renderer.md`, "The core and the backends"):
  a linked half (`rw_`), a compiled-in half (`rc_`) and per-backend functions (`rb_`); no
  virtual functions and no tables of function pointers; `dispatch.cc` switches over the
  backends the build binds.
- **The color path today**: textures are `RGBA8_SRGB` or `RGBA8_UNORM`; shaders decode to
  linear; the swapchain encodes in hardware where `RenderCaps::srgb_output` says so. The
  CPU renderer draws in 16-bit linear light.
- **The gallery and the gate** (`examples/gallery`, `tools/render-gate.sh`): fixed scenes
  compared with `kvimagetool compare` (threshold, fraction and channel limits) against
  references per backend; the CPU renderer exact, the GPUs within tolerance of Vulkan's.

## The shape

### Where things are

The roadmap's rule: the 3D modules don't assume each other, unless leaving a dependency out
would cost speed.

| Module | Holds | Depends on |
|---|---|---|
| `math` | 3D vectors, quaternions, matrices, shapes, projections, `Placement3` | `core` |
| `scene3` (new) | `Transform3`, `Local3`, `scene3.compose` | `core`, `math`, `scene` (for `Parent`) |
| `render3` (new) | The 3D render interface: meshes, unlit materials, instances by delta, the view, the world target; its linked half; its shaders | `core`, `math`, `render` |
| `renderer-vulkan`, `renderer-cpu`, `renderer-d3d12`, `renderer-metal` | Their 3D halves, kept out of a 2D program (the seam) | as now |
| `mesh3` (new) | The `Mesh3` component, its extract, shape builders | `core`, `math`, `scene3`, `render3` |
| `camera3` (new) | The `Camera3` resource, following and orbiting, the free camera | `core`, `math`, `scene3`, `render3`, `platform_hid` |
| `debug3` (new) | Debug drawing | `core`, `math`, `render3` |

`render3` knows nothing of ktables: it takes deltas and placements, as `render` does.
`scene3` knows nothing of rendering: collision will use it in slice 3 with no renderer.
`debug3` needs no transforms. `scene3` depends on `scene` only for `Parent`; every game
links `scene` already, through `frameloop`.

### The math

In `math`, in the style of the 2D types (lowercase records, free functions, no operators
that allocate or hide a cost):

- `vec3`, `vec4`, `point3`; `quat`; `mat3`, `mat4` (column-major, as the shaders read
  them); `affine3` (a 3 x 4 matrix: rotation and scale, then translation).
- `Placement3`: position, rotation (`quat`), scale (`vec3`), the 3D `Placement2`, so
  `scene3` and `render3` share it without depending on each other.
- **`Placement2` moves into `math`** beside it (`korvid/math/placement2.h`), with its
  `lerp` and comparisons. `korvid/render/sprite.h` includes it, so nothing that names it
  changes; a tool that wants placements no longer needs the renderer, and the two
  placements live in one place.
- Shapes: `plane3`, `ray3`, `aabb3`, `sphere3`, `frustum3` (six planes), with the tests
  the slice needs (a sphere against a frustum, a ray against a plane and a box) and room for
  slice 3's.
- Quaternions: from axis and angle, from Euler angles (yaw, pitch, roll, named), to and
  from `mat3`, multiply, rotate a vector, conjugate, normalize, `quat_slerp` and
  `quat_nlerp`, `quat_look_rotation`.
- Projections: perspective (vertical field of view, aspect, near, an optional far; reverse-Z
  with clip depth 0 to 1, an infinite far plane when none is given) and orthographic
  (height, aspect, near, far; reverse-Z). `mat4_look_at`. Decomposing a matrix into a
  `Placement3` (for slice 2's importer).

Everything goes through the engine's transcendentals and is compiled as the rest of `math`
is, so a composition in the sim gives the same bits everywhere. `math`'s tests check
values, identities (a rotation and its inverse, slerp's ends and midpoint, a projection's
corners land on the clip cube's), and the hash of a long chain of compositions against a
constant, which the determinism check runs on every platform.

### Transforms and the hierarchy

`scene3` holds `Transform3` (a `Placement3`) and `Local3`. As with `Transform2`, the engine
keeps a previous-tick copy of `Transform3` for interpolation, and a system teleports by
writing the previous copy too. A ktable with `Transform3`, `Local3` and `Parent` is a 3D
child: `scene3.compose` (phase PostSim, on paused ticks too, after `scene.compose`) writes
its `Transform3` as the parent's composed with its `Local3`, in depth order, with
`Parent`'s orphan policies. A 3D child's parent must have a `Transform3`; one that has only
a `Transform2` is an orphan, logged once by name.

Scale composes per axis, which shears under a rotated non-uniform parent; as in glTF, the
child's `Transform3` keeps the parent's scale applied along the child's own axes, and the
module's README says so. Composition is sim state and hashed.

### The camera and the view

`camera3` publishes `Camera3` as the resource `"camera3.camera"`:

- a placement (position and rotation), and a projection: perspective (vertical field of
  view, near, optional far) or orthographic (height, near, far);
- `follow` (an entity with a `Transform3`) with an `offset` placement in the followed
  entity's frame or in the world's, which is the Diablo-like camera: a fixed pitch and
  distance behind and above the player;
- `camera3_orbit(target, yaw, pitch, distance)`, a placement looking at a point, for the
  viewer and for games.

A Frame-cycle system resolves the camera at the frame's alpha (the followed entity's
interpolated placement, as `Camera2` does) and hands `render3` a `View3`: the camera's
placement and projection, the world layer, the clear, the exposure and the tonemap. There
is one view in this slice; `View3` is a record so slice 5 can draw several.

**The free camera** is `camera3`'s, in dev and debug builds: F8 detaches the view from
`Camera3` and flies it at render rate (right-drag to look, WASD and Q/E to move, Shift for
speed, the wheel to change it); F8 again gives the view back. The sim never sees it.
Right-drag stands in for mouse look, which waits for relative mouse mode.

### Meshes, materials and instances

**A mesh** is a vertex buffer and an index buffer, made from plain data:
`renderer3_mesh_create(r, MeshDesc)`. This slice's vertex is position (3 floats), normal
(3 floats; unused until lighting, carried so slice 2 changes no format), uv (2 floats) and
color (4 floats, linear). Indices are 16-bit or 32-bit. The mesh's bounds (a box and a
sphere) are computed when it is made. Destruction is deferred past the frames in flight.
Slice 2 adds quantized formats from `.mok`; this format stays for meshes made in code.

**A 3D material** is a row of its own, not a sprite material: `Material3Desc` with a base
color factor (linear), a base color texture (sRGB) and its filter, an alpha mode (opaque,
or mask with a cutoff), double-sided or not, and unlit. The row is sized for slice 2's PBR
fields, which arrive without moving the ones here. Row 0 is the default: white, opaque.

**An instance** is a row, written by deltas as sprites are: `Mesh3Delta` Set (slot, mesh,
material, placement, view mask, snap), Remove, and Tick. A row holds the previous and
current placement and its tick stamp, exactly as a sprite row does, so a Tick costs no
copy and only rows that were set upload.

**The frame, for instances.** The CPU keeps a count per draw group (a mesh and a material),
as it keeps counts per bucket. Compute passes over the instance table, per view:

1. **cull**: interpolate each live row's placement by the view's alpha (lerp for position
   and scale, nlerp for rotation: cosmetic, and close to slerp over one tick), test its
   bounding sphere against the frustum, write the visible row's world matrix into a
   per-view scratch table, and count it in its group;
2. **scan**: turn the groups' counts into starts, and write one indexed indirect draw per
   group (the mesh's index range, the visible count, the group's start);
3. **scatter**: place each visible row's index at its group's start plus its rank.

Then one multi-draw-indirect over the groups, ordered by pipeline (opaque, then mask) and
material; without multi-draw, one indirect draw per non-empty group. The vertex shader
reads the instance's matrix from the scratch table. The sort's machinery and its checks
(`--check-sort`) are the sprites', with groups in place of buckets.

### The frame

```
 sprite layers below L ──► output
 opaque 3D, mask 3D ──► world target (RGBA16F) + depth (D32F, reverse-Z)
 world target ──► tonemap, exposure ──► composited over the output (premultiplied)
 debug3 lines ──► output, tested against the world's depth
 sprite layers L and above, UI, post ──► output, as today
```

`View3::layer` (default 0) is the **world layer**: sprite layers below it draw first, the
world is composited before layer `L`'s buckets, and layers from `L` up draw over it. The
world target is cleared to the view's clear color, or to transparent so the sprite layers
below show through where nothing was drawn. The composite writes the tonemapped linear
color into the output, which is encoded once, by the swapchain (or the CPU renderer's
encode), as everything else is. `renderer_post_layer` still splits the frame at any layer:
the composite lands in whichever target layer `L` draws into.

The targets are made on the first frame with a 3D view and again when the window's size
moves, retired through the garbage queue, as the post pass's target is. A frame with no
3D view makes none of them and records none of the passes.

### The color pipeline

What slice 1 settles so no later slice changes how content looks:

- **Textures say what they hold**: a color texture is `RGBA8_SRGB` and decoded by the
  sampler; a data texture is `RGBA8_UNORM` and read as it is. The material slot decides;
  a texture made for a color slot in the wrong format is logged once by name.
- **Factors and vertex colors are linear.** `color_from_srgb` and friends are there for
  people who think in hex.
- **The world is linear, in RGBA16F**, until the tonemap.
- **One tonemap and exposure**, per view: `None` (clamp to 1), `Neutral` (Khronos PBR
  Neutral, the default) and `Filmic` (an ACES fit). Neutral leaves colors below about 0.8
  as they are, so unlit content in this slice looks as authored and lit content in slice 2
  doesn't shift in hue. Exposure is a multiplier, 1 by default.
- **One encode**, the output's, shared with the 2D path.

The gallery's `tonemap` scene draws a ramp of linear values from 0 to 16 through each
curve, which pins all three on every backend.

### The seam: 3D out of a 2D program

A 2D game links no 3D module, and must get no 3D code and no change in its frame. The
backends' 3D halves need the backends' types, so they are written in each backend's
source tree, but a 2D program must not pull them in. The render core's seam rules (no
virtual functions, no function-pointer tables, a direct call per backend) were made for
backends, not for an optional pass.

Milestone 1 settles the mechanism with kormake, by measurement, and records it in a design
record. The candidates:

1. **One hook, registered by `render3`.** The core's frame calls the 3D pass through a
   single pointer per backend that `render3` sets when it starts; with no `render3`, the
   pointer is null and the 3D sources are never referenced, so the linker leaves them out.
   One indirect call a frame. It bends the core's rule 1, so the record says why.
2. **Binding per program.** kormake binds `render3` the way it binds backends, and the core
   sees `KV_BIND_RENDER3` when the program links it. A direct call, nothing to bend; it
   needs the core's 3D call site in an object built per program, as `dispatch.cc` is.
3. **Always in.** The 3D halves compiled into every backend and skipped at runtime. The
   size of a 2D program grows by whatever they come to; the frame pays one branch.

The record compares a 2D program's size and frame time under each, and the slice takes the
first that keeps the 2D program unchanged without slowing a 3D one. The draft's guess is 2.

### The Vulkan backend

The world target and depth as images of the window's size; the cull, scan and scatter as
compute; the opaque and mask pipelines (mask by discard in this slice; alpha to coverage
arrives with MSAA in slice 2); the composite as a full-screen triangle into the output. The
instance table, the material rows and the scratch tables are buffers in set 0 beside the
sprites', grown by doubling as the sprite table is. Debug names and labels for every new
object and pass, and the profiler's GPU spans gain `cull3`, `world3` and `composite3`.

### The CPU renderer

It draws everything above, in its own way:

- **Triangles** set up and binned into its 64-pixel tiles, rasterized with fixed-point edge
  functions (8 bits of subpixel precision) and a top-left fill rule, so every ISA path
  draws the same bytes; perspective-correct interpolation; back-face culling unless
  double-sided; a 32-bit float depth buffer per tile, reverse-Z.
- **The cull and the groups** are the compute passes' steps in C++, as the sprite sort's
  are.
- **The world target** in its 16-bit linear light; the tonemap and exposure through tables;
  the composite into its frame.
- **The tile cache**: a tile the world covers is drawn again whenever the world's view or
  any instance changed; a still 3D frame draws no tile.

**The quality setting** (`RendererDesc::cpu_quality`, `--cpu-quality fast|good`,
`KV_CPU_QUALITY`): *good* draws the world at the window's resolution (after `cpu_scale`)
with the material's filter; *fast* draws it at half that in each direction, scaled up in
the composite, with nearest filtering. Later slices add antialiasing, mip selection and
lighting detail to the same setting. The default is *good*; the gate draws both.

There are no game shaders for 3D in this slice, on any backend.

### D3D12 and Metal

Written in the slice from the Vulkan backend's shape, through the same core: a compute
cull, `ExecuteIndirect` on D3D12 and an indirect-command loop on Metal, as their sprite
draws do. Each is run through the render gate on its own machine before the slice closes;
a backend that can't be checked in time is recorded as not verified, as Krome's slices
did.

### Debug drawing

`debug3` draws lines, boxes (by `aabb3` or by placement and extents), spheres, capsules,
axes (a placement, as three colored lines), arrows, a grid, and a frustum, in a color, a
pixel width, and either tested against the world's depth or on top.

- **From the sim**, a shape lasts until the end of the next tick, so it shows on every
  frame between; **from a Frame system**, it lasts one frame. Neither is hashed or
  recorded.
- **Drawn after the composite** into the output, tested against the world's depth (scaled
  when the world is drawn at a lower resolution), so its colors are exactly what was asked
  and not tonemapped.
- Lines are drawn as quads in the vertex shader, so widths work on every backend.
- **In ship builds** every `debug3_` call compiles to nothing and the module has no
  sources linked (`docs/principles.md`, 7: checks cost in dev, never in ship).

### The `mesh3` module

`Mesh3` is a component (`mesh`, `material`, `view_mask`) beside `Transform3`. The extract,
once a frame, turns what changed in every ktable that has both into `Mesh3Delta`s, with
the same rules as the sprite extract: a Tick marker when ticks ran, a Remove for what is
gone, a Set for what is new or changed, teleports by the previous copy, and several ticks
in one frame showing only the last tick's motion. It reuses the sprite extract's
bookkeeping where it can.

Shape builders make `MeshDesc`s as plain data: box, plane, UV sphere, cylinder, cone,
capsule, each with normals and uvs. They are also what the gallery and `orbit` are made
of.

### The perceptual measure

`kvimagetool compare` gains `--perceptual`: the LDR form of NVIDIA's FLIP measure,
implemented here from the paper (no dependency), reporting the mean error and the error
at the 99th and 99.9th percentiles, with limits for each, and writing an error map beside
the images when asked. The gate compares 3D scenes this way, between backends and between
GPUs; the 2D scenes keep their exact and per-channel comparisons. The limits are set by
what Vulkan against CPU, and Vulkan on two GPUs where we have them, actually show, and the
notes record them.

### The gallery and `orbit`

**Gallery scenes**: `cubes3` (every shape builder, colored, textured with nearest and
linear filters, a mask material, a parented chain, under a fixed perspective camera, with a
sprite layer under the world and one over it), `ortho3` (the same under an orthographic
camera), `depth3` (intersecting meshes, and meshes near the near plane and very far away,
to show reverse-Z's precision), `tonemap3` (the ramps) and `debug3` (each shape, depth
tested and on top). References per backend; the CPU's at both quality settings.

**`examples/orbit`**: the scene in the exit criteria, with `--demo` to run a scripted path
for captures and tests, and `--bench N` to spawn N moving instances for the numbers.

## Out of scope

Lighting, PBR, normal maps, fog, sky (slice 2). Models, glTF, `.mok`, goldberg's
converters, the model viewer (slice 2). Mipmaps, anisotropy, compressed textures, MSAA,
alpha to coverage (slice 2). Collision, queries, levels, navigation, positional audio
(slice 3). Skins (slice 4). Blending, billboards, particles, decals, more than one view
(slice 5). Games' 3D shaders. Mouse look and relative mouse mode. A depth prepass.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| TS1 | 3D math in `math`: vectors, quaternions, matrices, `affine3`, shapes, reverse-Z projections; on the engine's transcendentals; tested, and hashed in the determinism check | P0 |
| TS2 | `Placement3` in `math`, and `Placement2` moved there from `render`; `scene3` with `Transform3`, `Local3`, previous copies and `scene3.compose` over `Parent`; sim state | P0 |
| TS3 | `render3`'s interface and linked half: meshes, 3D material rows, instance rows by `Mesh3Delta`, `View3`; tested without a GPU | P0 |
| TS4 | The seam: a 2D program contains no 3D code and its frame costs what it did; the mechanism measured and recorded | P0 |
| TS5 | Instances culled, grouped and drawn indirect on the GPU; interpolated by alpha; a still frame uploads nothing and visits no instance on the CPU | P0 |
| TS6 | The world target (RGBA16F), depth (D32F, reverse-Z), the world layer, the clear or transparent, the composite | P0 |
| TS7 | The color pipeline: sRGB and linear textures by slot, linear factors, tonemaps None, Neutral and Filmic with exposure, one encode | P0 |
| TS8 | Every existing gallery scene byte for byte unchanged on every backend | P0 |
| TS9 | The Vulkan backend's 3D half, with debug names, labels and GPU spans | P0 |
| TS10 | The CPU renderer's 3D half, the same bytes on every ISA path, with `cpu_quality` fast and good | P0 |
| TS11 | The D3D12 and Metal backends' 3D halves, through the render gate on their machines | P0 |
| TS12 | The `mesh3` module: `Mesh3`, its extract, the shape builders | P0 |
| TS13 | `camera3`: `Camera3`, perspective and orthographic, follow with offset, orbit; resolved at the frame's alpha | P0 |
| TS14 | The free camera in dev and debug builds | P0 |
| TS15 | `debug3`: its shapes, depth tested or on top, sim and frame lifetimes, untonemapped, nothing in ship | P0 |
| TS16 | `kvimagetool compare --perceptual`, and the gate using it for 3D scenes | P0 |
| TS17 | The gallery's five 3D scenes, with references per backend | P0 |
| TS18 | `examples/orbit` with `--demo` and `--bench` | P0 |
| TS19 | READMEs for the new modules; `docs/design/renderer.md` gains the 3D path; numbers in `docs/design/render3-notes.md`; the roadmap corrected where this slice proved it wrong | P1 |

## Milestones

Each leaves the tree building and every example running.

1. **The math and the seam** (TS1, TS2, TS4). The math and its tests, `Placement3`,
   `Placement2` moved into `math`, `scene3`; the seam tried three ways in a throwaway branch, measured, and recorded; the
   chosen one in place with an empty 3D pass.
2. **Meshes on Vulkan** (TS3, TS5 to TS9, TS12). `render3`, the instance path, the world
   target, the tonemaps and the composite on Vulkan; the `mesh3` module; `cubes3`,
   `ortho3`, `depth3` and `tonemap3` with their Vulkan references; the 2D references
   checked unchanged.
3. **Cameras and debug drawing** (TS13 to TS15, TS18). `camera3`, the free camera,
   `debug3`, the `debug3` scene, and `orbit`.
4. **The CPU renderer** (TS10, TS16, TS17). The CPU's 3D half at both settings, the
   perceptual measure, the gate comparing the 3D scenes across Vulkan and CPU, and the
   limits found.
5. **D3D12 and Metal** (TS11). Written here, run on their machines.
6. **Close** (TS19). The numbers, the docs, the roadmap.

## For review

Choices the draft made that the slice can still turn:

1. **Module names and boundaries**: `scene3`, `render3`, `mesh3`, `camera3`, `debug3`.
2. **The seam**: per-program binding as the guess, decided by measurement in milestone 1.
3. **The default tonemap is Khronos PBR Neutral**, so unlit colors look as authored.
4. **Rotation interpolates by nlerp** on the render side (cosmetic) and by slerp where the
   sim asks.
5. **An infinite far plane** when the camera gives none.
6. **F8 for the free camera**, and right-drag to look until mouse look exists.
7. **FLIP** as the perceptual measure, written here from the paper.
8. **The CPU's fast setting** draws the world at half resolution with nearest filtering.
9. **Debug drawing after the composite**, untonemapped, against the world's depth.

## Status

Milestones 1 to 4 and 6 done on Linux; milestone 5's Metal half done on macOS and iOS, and its
D3D12 half on Windows (Dec 4, with slices 2 and 4's: `docs/design/renderer-d3d12.md`, "3D").
On Windows `tools/determinism-check.sh` passes, orbit's tick-600 hash Linux's; the gallery's
3D scenes are within the gate's limits of Vulkan's and committed as D3D12's references; orbit
runs under the debug layer with no message. What `tools/render-gate.sh` says there is under
"On Windows", at this section's end.

Milestone 1: the 3D math (`korvid/math/math3.h`, tested, the chain hash the same in debug,
dev and ship), `Placement2` moved to `korvid/math/placement2.h`, `scene3`, and the seam: the
first candidate, one hook per backend set by `render3`, with the 3D halves and the 3D math
compiled alone, out of their modules' unity files. The second needed kormake to write
per-program code, since `dispatch.cc` is not built per program as this draft assumed.
`docs/design/render3-seam.md` has the reasons and the measurements.

Milestone 2: `render3` (its types and GPU-free world are `render`'s, so the backends see them:
the seam record says why), the instance path on Vulkan (cull, scan and scatter in compute,
multi-draw-indirect per pipeline), the world target and its reverse-Z depth, the three
tonemaps and the composite, `mesh3` with its extract and the shape builders, and the gallery's
`cubes3`, `ortho3`, `depth3` and `tonemap3_none`, `_neutral`, `_filmic` with Vulkan
references. The render gate passes on Linux for Vulkan (the 2D pictures byte for byte as
before) and the CPU renderer, whose 3D half draws no view yet (the gallery skips the 3D
scenes where `renderer3_supported` is false). Clean under Vulkan's validation and its
synchronization checks. Not yet done from milestone 2: the profiler's GPU spans for
`cull3`, `world3` and `composite3` (the passes have debug labels); a `--check-sort` for the
groups; the composite inside the post pass's target, which is written but not drawn by any
scene. Windows and macOS have not built any of it.

Milestone 3: `camera3` (the `Camera3` resource, perspective and orthographic, follow with an
offset in the world's axes or the entity's, `camera3_orbit`, resolved at the frame's alpha;
the free camera on F8 in dev and debug builds), `debug3` (every shape, depth tested or on top,
tick and frame lifetimes through an append resource, drawn after the composite; a ship build
holds only its module record, so a game's `appends` still resolves), the gallery's `debug3`
scene with its Vulkan reference, and `examples/orbit` with `--demo` and `--bench N`. Orbit's
demo is in `tools/determinism-check.sh`: the same hashes on 1 and 16 threads, debug and ship,
Vulkan and the CPU renderer, and its tick-600 hash pinned to Linux's for the other platforms.
Clean under Vulkan's validation. The free camera was written and its keys read, not flown by
hand in this session.

Milestone 4: the CPU renderer's 3D half (`renderer-cpu/src/render3.cc`, the triangle kernel
`renderer-cpu-raster/src/raster3.cc`) at `cpu_quality` Good and Fast (`RendererDesc`,
`--cpu-quality`, `KV_CPU_QUALITY`), with debug lines and the tile cache (a still 3D frame
draws no tile); `kvimagetool compare --perceptual` (FLIP's LDR form, from the paper, not
checked against NVIDIA's implementation); the CPU's references at both settings; the gallery's
test exact on every kernel path at both; the render gate comparing the 3D scenes with Vulkan's
by FLIP. Its limits come from Vulkan against the CPU at Good: the worst scene's mean 0.0014,
99th percentile 0.040, 99.9th 0.061, set at 0.005, 0.08 and 0.15. One GPU only was at hand.
The world image is `f32`, not the 16-bit the draft named, and the tonemaps run per pixel:
`docs/design/renderer-cpu.md`, "3D slice 1", has why.

Milestone 5, Metal (on the M3 Max, macOS 27.2): the 3D half in `renderer-metal/src/render3.mm`
(`docs/design/renderer-metal.md`, "3D"), with `mesh3.slang` declaring the sprites' argument
buffer for Metal. The gallery's 3D scenes are run to run identical and committed as Metal's
references; against Vulkan's, every pixel is within one unit but a few edge pixels, which is
Apple's sRGB encode rounding values near a half the other way. Over the gallery's wide yellow
floors that puts FLIP's mean at 0.015, so the gate holds a GPU backend other than Vulkan to a
mean of 0.02 (the percentiles keep 0.08 and 0.15; the worst is 0.054 and 0.10). Metal's
`gallery_ui` reference was stale since Krome slice 8 changed the scene; taken again, it is
within one unit of Vulkan's. `orbit` runs clean under `MTL_DEBUG_LAYER` and
`MTL_SHADER_VALIDATION`, and `tools/determinism-check.sh` passes on macOS with orbit's
tick-600 hash Linux's. The seam holds: `rocks` and `stones` (ship) have no 3D symbol. On iOS
both configurations build; the Simulator draws `orbit` with the CPU renderer, its GPU being
too old for this one, and an iPhone 15 Pro Max (A17 Pro) draws it with Metal's 3D half at
60 fps (2796x1290), with no error in a 30-second demo run.

Milestone 6: the numbers (`docs/design/render3-notes.md`: Vulkan and the CPU renderer at both
settings with 10,000 moving instances, the perceptual measures, a 2D program's size), the 3D
path in `docs/design/renderer.md`, the module READMEs, the task index, and the roadmap
corrected ("Found in slice 1"). Not done: the profiler's GPU spans for the 3D passes, a
`--check-sort` for the draw groups, a scene with the composite inside the post pass's target.

On Windows (Dec 4, milestone 5's D3D12 half, with slice 2's milestone 7, slice 3's milestone 8
and slice 4's milestone 7, all at once): `renderer-d3d12/src/render3.cc` draws everything
Vulkan's half does, the 3D modules, `orbit`, `warren` and `viewer3` are in the Windows root with
their tests, and the numbers are in `docs/design/render3-notes.md` ("On Windows").

- `tools/determinism-check.sh`: ok. rocks, arcfire's two recordings, orbit (tick 600 hashes to
  `ced437a2798c100d`, Linux's) and warren's recording, made on Linux, in all eight of its
  configurations.
- `tools/render-gate.sh windows d3d12` and `windows cpu`: every picture check passes. D3D12's 48
  pictures are exact against its references (the 38 3D ones new, `gallery_ui` taken again),
  its 3D scenes within the limits of Vulkan's (the filtering tier added for GPU backends);
  the CPU renderer's 48 are byte for byte Linux's, and its 38 at Fast. The sort checks and
  arcfire under the debug layer pass, and the 2D bench is where its baseline was.
- Two of the gate's steps fail, neither by the 3D work. **The tests**: `cli`'s `print /assets`
  check and `platform`'s watched archive (a rename onto a file the mount holds open, which
  Windows refuses) fail in tests engine slices 15 and 16 added, which Windows had never built: its
  build broke at engine slice 14's D-Bus code. Every 3D module's tests pass. **The compiled shaders against the
  baseline**: every `.dxil.zip` differs from the copy kept on Nov 26, the ones no slice
  touched too, while no shader source main has differs from main's: main's shaders and its
  shader rule moved a few hours after the local baseline was kept (Krome slices 7 and 8). It
  is to be taken again at main, which does not build on Windows without this branch's fixes.
  The two tests were fixed the same day (a18253f7: the cli test mounts nothing of its own, and
  `os_rename` renames with POSIX semantics onto a file held open; `windows-port-notes.md`).
  Three full runs of the suite since then each failed one timing check on a loaded machine,
  a different one each time and each passing alone: goldberg's streaming converter, goldberg's
  watch with a small share (its 60 s limit; the build before a18253f7 failed it too), and
  platform_hid's window scale (20 frames for a resize to land). The shader baseline was not
  stale but unstable: the gate summed whole `.dxil.zip` files, which change at every compile.
  It now sums their DXIL, and the baseline is main's, compiled alone (`windows-port-notes.md`,
  "Tests and the machine").
- `tools/model-cook-check.sh`: the cook's 36 files of every sample but the helmet are the
  bytes Linux made, on one thread and on every core, Recast's navmesh (`Cellar.nok`) and the
  rig's skin and clips among them. The helmet was not fetched: its script could not write
  from Git Bash under a path with a quote in it (fixed: it hands curl a native path), and
  its five files wait for a run. Run later on Dec 4: the fixed script fetched it under that path,
  each file its pinned hash, and the check passed with all 41 files Linux's bytes, the helmet's
  five among them, on one thread and on every core. With Blender 5.3 installed after (`BLENDER`
  set to it; it is not on PATH), the `.blend` converter's check passed too: the scripted
  `.blend` cooks to the same 3 files twice.
- A 2D program links none of it: ship `rocks` and `stones` hold none of the 3D half's strings.
- Found bringing it over, and fixed: `docs/design/windows-port-notes.md` ("The build").
  Windows had also not built engine slices 14 to 18: what stopped the build is fixed here
  (the D-Bus code's byte swaps, a few narrowing conversions, tests' gcc builtins); kormake's
  `bootstrap.bat` still fails at `kvbinlink.c` (POSIX calls), after it has rebuilt
  `kormake.exe`. Fixed in a18253f7: the shim builds and runs on Windows
  (`Kormake-Link-Tools-PRD.md`, milestone 3, in part). Each engine slice's PRD has an "On
  Windows" paragraph at its status's end: what ran there, and what still wants a person at the
  desktop.
