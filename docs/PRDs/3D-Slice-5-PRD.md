# 3D Slice 5 — Effects

Dec 4, 2026 · @starekrow · closed on Linux and Metal Dec 5; D3D12 to come, milestone 7 (see Open)

## Goal and exit criteria

Slice 5 draws what is not solid, and draws the world more than once a frame. Blended
surfaces are drawn far to near after the opaque, with the cases that still go wrong written
down; sprites stand in the world as billboards; particles are emitted, simulated at the
frame's rate and drawn as billboards, authored in Effekseer and cooked by goldberg; decals
are projected onto the opaque world, blob shadows among them; and a frame draws up to four
views, each into a rectangle of the window with its own camera. The roadmap (`3D-Roadmap.md`,
"Transparency", "Billboards and sprites in 3D", "Particles", "Decals", "Cameras and views")
says what each piece grows into; slices 1 to 4 (`3D-Slice-1-PRD.md` to `3D-Slice-4-PRD.md`)
are what this stands on.

**It is developed on Linux, on Vulkan and the CPU renderer, and the ports catch up.** As
slice 4 did, it adds to every backend's 3D half: a sort, a pipeline, a pass for decals,
views. D3D12 is brought along inside the slice, since slice 4 showed its half is Vulkan's
file with other calls; Metal joins its earlier debts.

The slice proves that the world can look busy without the sim paying for it. If an effect
cannot reach a game from Effekseer without a hand step, if blended things flicker or swap
as the camera moves, if ten thousand sparks cost the CPU more than their upload, if a
particle or a decal can change the state hash, or if a second view costs more than its
triangles, this is where it shows, before the Blender monitor makes content change under a
running game.

It is done when:

- warren's torches burn with flame and smoke, the hero's firebolt throws sparks and leaves a
  scorch mark where it lands, glass lanterns and a glass case are seen through, ferns and
  roots grow in the deep, and the hero and the walkers stand on blob shadows: the roadmap's
  scene, without visible sorting errors outside the cases the docs name.
- `warren --two` is split screen, a second hero on a gamepad or the keyboard, with a minimap
  over both halves that shows the level from above and each hero as an icon.
- An effect saved in Effekseer (`.efkefc`) under an asset root is drawn in warren with no
  step between but the cook; what of it the engine leaves out is said once, by name, at the
  cook.
- warren's recording (`round.kvr`, made again for the firebolt) replays to the same hash
  every tick with effects on and with them off (`--no-fx`): on 1 and 16 threads, in debug
  and ship, on Vulkan and the CPU renderer (`tools/determinism-check.sh`). Nothing this
  slice draws is in the hash.
- The gallery gains `blend3`, `billboard3`, `particles3`, `decals3` and `views3`, with
  references on Vulkan and the CPU at both settings, inside the perceptual measure of each
  other.
- Every earlier gallery scene is what it was, byte for byte where it was exact, but
  `models3_alpha`, whose blended half is now blended instead of cut out (its references are
  made again, and the change looked at against the Khronos viewer); orbit's hash at tick
  600 is unchanged.
- A second `goldberg cook` of an effect runs no step, and two cooks give the same bytes, on
  one thread and on every core.
- Numbers, in the notes: the blended sort for 1,000, 10,000 and 65,536 items; particles'
  CPU cost a frame for 1,000, 10,000 and 100,000 live; warren's busiest room with every
  emitter `Each`, every one `Group` and `Auto`; decals' GPU cost by screen coverage;
  each extra view's cost against the first; all on Vulkan and the CPU renderer.

## Before the slice

Slice 2's milestone 7 is done on Windows (D3D12) and on Metal (Dec 5); slices 3 and 4 likewise
(their milestones 8 and 7: Windows done Dec 4, macOS Dec 5). They stay theirs. This
slice's GPU work is written in Slang for Vulkan first, so D3D12 and Metal get the same
shader source; D3D12's side is milestone 7, Metal's milestone 8.

Taken here because effects need them, and nothing else is:

- **The world's depth gains a stencil** (D32F to D32F with S8 beside it) for decals' mask
  (below). Every backend's world target changes once; no picture should.
- **`View3` becomes one of several.** `renderer3_view` stays, as the first view; a game
  that draws one view changes nothing.
- **`camera3`'s one camera becomes up to four.** `camera3_camera(e)` stays, as the first.

## What the code has

- **Materials** (`types3.h`): `AlphaMode3` is `Opaque` and `Mask`. `.mok` keeps glTF's
  blend (`MokAlpha::Blend`), and `model3` turns it into a mask at a cutoff of 0.5, logged
  once by name: slice 2 left sorted blending to this slice. `kR3Pipelines` is 8 (opaque,
  opaque two-sided, mask, mask two-sided; each for `Vertex3` and `Vertex3Q`); a skinned
  instance is the quantized pipeline's with a flag.
- **The draw order** is by group (a mesh and a material), groups by pipeline then material:
  one multi-draw-indirect a pipeline, made again only when a group empties or fills. Nothing
  is ordered by distance.
- **One view a frame** (`renderer3_view`, a `View3`): its camera, projection, world layer,
  clear, exposure, tonemap, view mask, samples, environment and debug view. The cull, scan
  and scatter run against it; their scratch tables are "per view" in name, one in fact.
  Slice 1 made `View3` a record so this slice could draw several.
- **`camera3`** publishes one `Camera3` (`camera3.camera`) and resolves it into the view
  each frame; `Pointer3` is the ray under the mouse through "the main window's view".
- **The sprite renderer** sorts within a layer by a key (`SpriteSort`: `Row`, `Key`,
  `Feet`) in a fifth compute pass of up to 2,048 rows a bucket. Sprite materials
  (`MaterialDesc`) are a texture, a blend (`Opaque`, `Alpha`, `Additive`), a tint, a filter
  and a game fragment shader. `anim` plays clips on `Sprite` (uv, tint) and `Transform2`.
  A sprite has no place in 3D.
- **The CPU renderer's world** is a visibility pass (four samples a pixel at Good) and a
  shading of each pixel once, into a float image; blending has no place in it.
- **Cosmetic state**: a cosmetic ktable or component is never hashed, and a sim system that
  reads one fails `engine_init`. arcfire's sparks are cosmetic rows stepped on the tick and
  drawn interpolated; its slice 5 asked whether particles want the render's rate and left
  the engine's answer open.
- **Nothing in the repository reads Effekseer**, and the roadmap's open question (which of
  its nodes, curves and renderers the engine draws) is unanswered.

## The shape

### Where things are

| Module | Holds | Depends on |
|---|---|---|
| `render` (`types3.h`, `world3.h`) | `AlphaMode3::Blend`; the views; billboard, particle and decal rows and their GPU records | as now |
| `render3` and its shaders | the blended list, its sort and its one draw; billboards and particles as quads; the decal pass; several views | as now |
| `renderer-vulkan`, `renderer-d3d12`, `renderer-metal` | the stencil, the blended pipeline, the decal pass, a cull per view | as now |
| `renderer-cpu` | the same: blended fragments in order, quads, decals, views | as now |
| `camera3` | up to four cameras, each a view with a rectangle; the pointer names its view | as now |
| `mesh3` | `Mesh3::decals`, whether decals land on it; `Mesh3::sort_bias`, a blended instance's sort point moved toward the camera | as now |
| `billboard3` (new) | `Billboard3`: a row with `Transform3` and `Sprite` drawn standing in the world | `core`, `scene3`, `sprite`, `render3` |
| `particle3` (new) | effects (`.eok`), `Effect3` emitters, one-shots, the simulation, at the frame's rate, cosmetic | `core`, `math`, `scene3`, `asset`, `render3` |
| `decal3` (new) | `Decal3`, spawned decals with a cap, `BlobShadow3` | `core`, `scene3`, `render3` |
| goldberg | the `efk` converter: Effekseer's subset into `.eok` | `particle3`'s format |
| `tools/viewer3` | an effect played, looped and stepped | as now, `particle3` |
| `examples/warren` | flame, smoke, the firebolt and its sparks and scorch, glass, foliage, blob shadows, `--two`, the minimap | as now, the three new modules |

The three new modules don't assume each other (the roadmap's rule): a game links
`billboard3` without particles, `decal3` without either. `particle3` draws through
`render3`'s particle list, not through `billboard3`'s rows, so ten thousand sparks are not
ten thousand rows (see "For review"). The effect format lives in `particle3`, as `.mok` lives
in `mok`, until a second reader wants it in a library of its own.

### Several views

A frame draws up to four views (`kR3MaxViews`), in order. `renderer3_views(r, span)` sets
them; `renderer3_view(r, v)` stays and means one. `View3` gains:

- **`rect`**: where in the window, as fractions of its size (x, y, width, height; the
  whole window by default). The aspect is the rectangle's.
- **`over_previous`**: drawn into the view before it, in the same rectangle, its depth
  cleared and its color kept, and composited with it: the first-person weapon's case,
  which no game uses yet. Its near and far are its own: TD22's depth range.

Each view has its own camera, projection, view mask, environment, tonemap, exposure and
world layer; each is culled, scanned and scattered on its own, so instances, lights and the
blended list are chosen per view, but rows are uploaded once a frame whatever the views.
The world target is one, the window's size; each view draws into its rectangle and is
composited over its rectangle at its layer, views on one layer in their order. Sprite
layers above the world are drawn once over the whole window, as now: a HUD a half is the
game's screen sprites. Debug lines are drawn in every view, against that view's depth.

`camera3` holds four `Camera3`s (`camera3.cameras`; `camera3.camera` stays the first) with
an `enabled` and a `rect` each, and resolves the enabled ones into views. The free camera
(F8) takes the view under the mouse. `Pointer3` gains `view`, the index of the view under
the pointer (its ray through that view), so a click in a half is a click in that half's
world; a recording carries it with the ray.

### Blended surfaces

`AlphaMode3::Blend` is drawn, and `model3` hands glTF's blend through instead of cutting it
out. Everything blended a view sees is one list: blended instances, blended billboards and
particles, each an **item**. Per view:

1. **The cull** writes each visible item's key: its distance from the camera along the
   view's forward axis (an instance's sphere center, a billboard's or a particle's
   position), as an order-preserving u32, far first. Items are written at the place the
   scan gives them, not by an atomic, so the list's order before sorting is the same every
   frame and on every backend: instances, then billboards, then particles.
2. **A radix sort** of (key, item) on the GPU, stable, so equal keys keep that order: four
   passes of eight bits. At most `kR3MaxBlended` (65,536) items a view; what the cull would
   write past it is dropped (particles first, since they come last), counted and logged
   once a second.
3. **One draw**: a single pipeline draws the whole list in order, by one multi-draw-indirect
   with a count from the GPU, an entry per mesh item and an entry per run of quads. The
   pipeline pulls its vertices and indices itself (as the skin stream is read now), so a
   mesh of either format, skinned or not, and a quad all go through it; it culls no faces
   and discards back faces in the shader for single-sided materials; it tests depth and
   writes none.

**Blending is premultiplied**, one blend state for everything in the list: alpha and
additive differ only in what the shader writes (additive writes an alpha of 0), so an
additive spark and an alpha smoke puff sort together without a pipeline change. Fog is
applied in the shader as for opaque surfaces; an additive surface fades to nothing in fog
rather than to the fog's color.

**Under MSAA** blended surfaces are drawn into the multisampled target, a fragment a pixel,
and resolved with the rest. Blended surfaces are lit as opaque ones are (four point lights
each, chosen in the cull).

**What still goes wrong**, written in `render3`'s "Behaviour worth knowing" with a picture
of each in `blend3`: two blended meshes that intersect; a large blended mesh around a small
one (a glass case around a candle: the case's center may be nearer); blended triangles
within one mesh, drawn in index order; a particle passing through a blended mesh; an alpha
emitter sorted as a group, whose puffs go in front of or behind a pane all at once. The
workarounds: split the mesh, cut it out (`Mask`), or move the inner thing's sort point
(`Mesh3::sort_bias`, meters toward the camera).

### Billboards

A row with `Transform3`, `Sprite` and `Billboard3` is a sprite standing in the world.
`billboard3.extract` (Frame) writes `Billboard3Delta`s, as `mesh3`'s extract writes
instances; the renderer keeps them as rows, interpolated as instances are, culled per view,
and drawn as quads.

- **`Billboard3`**: the facing (`Camera`: spherical, toward the camera's plane; `Axis`:
  cylindrical, turned about the row's up; `Fixed`: as the row is placed, a sprite lying on
  a wall), whether it is lit, its pivot (where in the quad the row's position is, the
  bottom middle for a tree), and the view mask.
- **From `Sprite`**: the material, the uv rect, the size (now in meters), the tint. `anim`'s
  uv and tint channels play on it as on any sprite, so a sheet's clip animates a billboard;
  its position channels write `Transform2`, which a billboard has none of.
- **The material is the sprite's.** Its texture, filter and tint are read from the sprite
  material table, which the 3D half binds; `Alpha` and `Additive` join the blended list,
  `Opaque` is drawn with the cutouts (a mask at 0.5, alpha to coverage under MSAA, depth
  written), so a forest of cylindrical trees needs no sort. A sprite material's game
  fragment shader is not run on a billboard; it draws with the engine's, logged once.
- **Lit** billboards take the ambient, the suns and their four point lights with a normal
  toward the camera (or the row's forward, for `Fixed`); unlit ones are their texel times
  their tint. Both are fogged.

The `layer` of a `Sprite` means nothing to a billboard; `sprite`'s extract skips the row
(it has no `Transform2`), so nothing is drawn twice.

### Particles

`particle3` is the roadmap's particles: emitters with a rate or bursts and a shape,
particles with a lifetime, a velocity, gravity, drag, and size, color and rotation over
life, drawn as billboards or stretched along their velocity, soft where they meet the
opaque. Cosmetic throughout.

**An effect** (`.eok`, cooked) is one or more emitters, each:

| part | what |
|---|---|
| timing | a duration and loop, a delay; a rate a second and bursts (a count at a time) |
| shape | point, sphere, hemisphere, cone (angle), box; from the volume or its surface |
| start | lifetime, speed, size, rotation and its speed, color: each a constant or a range |
| motion | gravity (a vector, m/s²), drag, local or world space (whether live particles follow the emitter) |
| over life | size, color and alpha, rotation speed: curves of up to eight keys, piecewise linear |
| look | the texture, a flipbook (columns, rows, frames, by life or by rate), the blend (alpha or additive), the facing (camera, axis, velocity-stretched), lit or unlit, the soft distance |
| sort | `Each` (every particle an item in the blended list) or `Group` (the emitter's particles one item); `Auto` by default: `Group` for additive, `Each` for alpha |

**Running it.** `Effect3{ effect, playing, seed }` on a row with `Transform3` is a placed
emitter (a torch's flame). `particle3_play(ctx, effect, placement)` is a one-shot (sparks
where a bolt hit), a row in `particle3`'s cosmetic ktable that goes when its last particle
does. Live particles are kept by `particle3`, not as rows: a pool an emitter, packed.

**At the frame's rate.** `particle3.step` runs in the Frame cycle, after the frame's
ticks, by the frame's time, reading emitters' `Transform3` at the frame's alpha: a spark's
fade and flight are smooth at 144 Hz, which arcfire's question asked for. Emitters are
spread over the workers, each one's particles in order. Randomness is a counter-based hash
of the emitter's seed and the particle's index (PCG), never a shared generator, so the
same frame times give the same particles on any thread count. The gallery and `--screenshot`
fix the frame time, so their pictures repeat.

**Drawing.** Each frame `particle3` hands the renderer every live particle as a packed
record (`GpuParticle3`, 48 bytes: position, size, rotation, color, the flipbook frame, the
emitter's look), written whole into a buffer a frame in flight, as the palette is, an
emitter's particles together, with a record an emitter (its bounds, its sort, its run).
The cull puts each `Each` particle, and each `Group` emitter, in a view's blended list;
the vertex stage makes the quads. At most
`kR3MaxParticles` (262,144) a frame; past it, emitters are drawn in their order until it is
full, the rest counted and logged once a second. Soft particles fade by their depth against
the view's opaque depth, in meters.

**Sorted one by one, or as a group.** Each emitter says how its particles join the blended
list (the effect's `sort`, above):

- **`Each`**: every particle is an item with its own key, so a smoke puff sorts against a
  glass pane and against another emitter's puffs on its own. Right for alpha smoke near
  glass; it costs a key and a place in the sort a particle.
- **`Group`**: the emitter's live particles are one item, keyed at the center of their
  bounds, drawn as one run of quads in their pool's order (oldest first). The sort sees one
  item however many sparks there are. Right for additive sparks and flames, whose order
  among themselves does not show; an alpha group can sort wrongly against what it
  overlaps, as a large blended mesh can, and is documented with the failures below.
- **`Auto`** (the default) is `Group` for an additive emitter and `Each` for an alpha one.

**The game or the player overrides it.** `particle3_sort_override(e, mode)` (and the flag
`--particle-sort auto|each|group`, and the `particle3.sort` setting a game can put in its
options) forces every emitter to `Each` or `Group`, or gives each its own choice back
(`Auto`, the default: no override). A graphics option of "particle quality" on a weak GPU is
`Group`; a check of sorting errors in the gallery is `Each`. The override is cosmetic and
read by the frame's extract, so it changes no hash.

**Lit particles** take the ambient, the suns, and the four point lights the cull chose for
their emitter's bounds: smoke near a torch is lit by the torch.

**Never in the sim.** `Effect3` and the ktable are cosmetic, so a sim system that reads them
fails `engine_init`. A particle that hurts someone is a game entity. `--no-fx` (the
`particle3` and `decal3` modules' flag) draws and steps nothing, and the hash must not
notice.

### Effekseer

**What the slice cooks**: the subset of Effekseer's `.efkefc` that the table above can say.
An `.efkefc` is a container of chunks, among them the editor's project and the runtime's
compiled effect. The converter reads whichever turns out steadier across Effekseer versions
(the draft expects the project, which names every parameter), decided in milestone 4 by
trying both on files saved by the Effekseer at hand; the version is written in the notes.

Mapped, as the draft expects them to map:

| Effekseer | `.eok` |
|---|---|
| a node with a Sprite renderer under the root | an emitter |
| generation: count, time between, start delay, infinite | rate, bursts, loop |
| position, rotation, scale: fixed, random, PVA (position, velocity, acceleration) | shape and start, speed, gravity, drag |
| easing and f-curves on scale and color | curves of up to eight keys, sampled from them |
| all color: fixed, random, easing, f-curve | color and alpha over life |
| the sprite's texture, blend (alpha, add), billboard modes, UV: fixed or animation | the look |
| soft particle distance, lighting (lit or unlit) | the same |
| (nothing: Effekseer sorts per node) | `sort` is `Auto`; a node's user data or name suffix (`#each`, `#group`) sets it, decided with the subset |

**Left out**, said once a file by node name: Ring, Ribbon, Track and Model renderers;
distortion; child nodes below the first level that inherit from their parent beyond its
spawn place (one level of spawn-at-parent is kept: sparks that leave smoke); sounds; the
material editor's materials; per-node lights; blend modes past alpha and add. If the subset
turns out too small to make the slice's effects, the fallback the roadmap names is a tuner
in Krome over `.eok`'s own fields; the slice says which it was.

**goldberg's `efk` converter** is built in, as `gltf` is: one `.efkefc` in, one `.eok` and the
textures it names (through the texture cook, sRGB, with mipmaps) out; deterministic, the same
bytes on every platform. Effekseer is MIT; its runtime is not linked or vendored, only its
file read. The slice's effects are made in Effekseer and committed beside their textures;
if a sample of Effekseer's is used, its terms are checked and written beside it.

### Decals

`decal3`: a box in the world that projects a texture onto the opaque surfaces inside it.

- **`Decal3`** on a row with `Transform3`: the box is the row's placement (its scale the
  box's size, projecting down its -y), with the material (a texture and uv rect, a color, a
  blend: `Alpha` or `Multiply`), an angle fade (from the angle where it starts to fade to
  where it is gone, against the projection), lit or unlit, and the view mask.
- **Spawned decals**: `decal3_spawn(ctx, desc, placement, life)` puts one in `decal3`'s
  cosmetic ktable, of `decal3_cap` rows (256 by default, a flag); a spawn past the cap
  removes the oldest. A decal with a life fades over its last second.
- **`BlobShadow3{ radius, strength, height }`** beside a row's `Transform3`: a multiply
  decal under it each frame, a round soft texture of the engine's, looking straight down,
  fading as the row rises to `height` above what is under it. It is `Decal3` made for you;
  it carries a Diablo-like until shadow maps come.
- **Who receives them**: `Mesh3::decals` (true by default). An instance that says false
  writes a stencil bit in the opaque pass, and the decal pass leaves its pixels alone, so a
  blob shadow lands on the floor and not on the hero's boots. Blended things, billboards and
  particles never receive decals; they are drawn after.

**Drawing**: after the opaque and cutout, before the sky and the blended list (the
roadmap's frame). Each visible decal's box is drawn by its back faces with no depth test, so
a camera inside the box still draws it; each pixel reads the view's depth (sample 0 under
MSAA; see "For review"), makes the world position, drops it if it is outside the box, and
blends the texel in. Its normal for the angle fade and the light comes from the depth's
derivatives. `Alpha` decals are lit by the ambient and the suns (the roadmap's), and fogged;
`Multiply` decals are unlit and fade to white in fog. At most `kR3MaxDecals` (4,096) rows in
the renderer. Decals as a per-object list read in the material shader (TD16a) are later.

### The CPU renderer

Every piece is drawn, at both settings, within the perceptual measure of Vulkan:

- **Views**: each view's cull and tiles over its rectangle of the float image; the tile
  cache keys each tile on the views that cover it.
- **The blended list**: the same keys, sorted on the CPU by the same rule (stable, by key,
  ties by the cull's order), then each item's triangles or quads rasterized in order into
  each tile over the shaded opaque, a fragment a pixel, blended in float. At Good the opaque
  has four samples a pixel and the blended draws one, over the resolved color: an
  approximation, said in the log once.
- **Particles** come from the same `particle3` the GPU draws from; soft particles read the
  pixel's depth.
- **Decals** after the opaque shading, a pixel at a time, from the depth image; the stencil
  is a bit beside it.

### viewer3

An `.efkefc` or `.eok` is shown playing, on the ground under the viewer's light: a key
restarts it, another loops it, another steps a frame; the statistics show its emitters and
live particles, and what the cook left out. Live as the source is saved, as models are.

### The example

warren gains, in its three levels:

- **Fire**: each torch burns with a flame (additive, unlit) and a smoke (alpha, lit, soft)
  made in Effekseer (`assets/fx/torch.efkefc`).
- **The firebolt**: Q, or the gamepad's X, throws a bolt from the hand: a sim projectile (a
  sphere cast a tick against the level and the bodies, hashed), drawn as an effect; where it
  lands, sparks and smoke (`assets/fx/impact.efkefc`) and a scorch mark (a spawned decal,
  across the hit's normal). The recording is made again with bolts in it.
- **Glass**: lanterns of glass round the deep's torches and a glass case on the crypt's
  altar with a candle in it, made in Blender by script as the kit is: lit, blended. The case
  and the candle are the documented failure's example, and its workaround.
- **Foliage**: ferns as cutout cards and hanging roots in the deep, and grass tufts as
  cylindrical billboards with an `Opaque` sprite material: the cutout path and alpha to
  coverage in one place.
- **Blob shadows** under the hero, the second hero and every walker; their meshes take no
  decals.
- **`--two`**: a second hero, by a gamepad or I J K L with U to swing and O to throw, the
  window split down the middle, a camera each; the mouse clicks in whichever half it is
  over. **The minimap** (Tab): an orthographic view from above in a corner over both
  halves, its view mask leaving out the ceiling pieces and the effects and taking in a
  minimap-only bit, on which each hero is a billboard icon.

The demo (`--demo`) throws a bolt at each crate it picks, so the recording holds sparks,
scorches and smoke. `--no-fx` turns particles and decals off.

### The gallery

- `blend3`: Khronos's AlphaBlendModeTest; three panes of colored glass at angles,
  overlapping; a ring of blended spheres around the camera's axis; the four failures above
  and the workaround beside each.
- `billboard3`: each facing, lit and unlit, from two cameras; a sheet's frame by `anim`.
- `particles3`: a fixed effect at a fixed time and seed, alpha and additive, soft against a
  wall, lit by a point light; one frame and the same effect a second later; smoke behind a
  glass pane drawn `Each` and `Group`, side by side.
- `decals3`: alpha and multiply on a floor, a wall and a staircase (the angle fade on the
  risers), a blob shadow under a body whose mesh takes no decals, one under fog.
- `views3`: four views: two halves, a minimap in a corner, and a weapon drawn `over_previous`
  with its own field of view.

## Out of scope

Shadow maps (blob shadows stand in); order-independent transparency, refraction and
glTF's transmission; GPU particle simulation; collision of particles with the world (a
particle that must hit something is a game entity); ribbons, trails and mesh particles;
Effekseer's runtime; decals on blended surfaces, billboards or particles; decals as a
per-object list (TD16a, P2); particles' sorting within their emitter by any key but
distance; mouse look and a first-person weapon in a game (the shooter's); views into a
target other than the window (render to texture); a sprite material's game shader on a
billboard; anything in Metal's 3D half before the last milestone.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| TE1 | Up to four views a frame, each a rectangle of the window with its own camera, mask, environment and layer; `over_previous` with its own depth range; rows uploaded once | P0 |
| TE2 | `camera3`: up to four cameras with rectangles; the free camera and the pointer by the view under the mouse; `Pointer3::view` recorded | P0 |
| TE3 | `AlphaMode3::Blend` drawn: `model3` hands glTF's blend through | P0 |
| TE4 | The blended list per view: keys from the cull in a fixed order, a stable GPU radix sort, one pipeline and one counted multi-draw for meshes and quads; premultiplied blending for alpha and additive | P0 |
| TE5 | The cases that still fail, documented with pictures, and `Mesh3::sort_bias` | P0 |
| TE6 | `billboard3`: sprites in the world, camera-facing, axis-facing and fixed, with the sprite's material, uv, tint and `anim` clips; lit or unlit; fogged | P0 |
| TE7 | `particle3`: effects of emitters with rates, bursts, shapes, start ranges, gravity, drag, curves over life, flipbooks, facings, soft; at the frame's rate; cosmetic | P0 |
| TE7a | Each emitter sorted by particle or as a group, `Auto` by blend; an override for every emitter from the game, a flag and a setting; cosmetic | P0 |
| TE8 | Particles lit by the ambient, the suns and their emitter's four point lights | P1 |
| TE9 | goldberg's `efk` converter: Effekseer's subset into `.eok`, deterministic, what it leaves out said by name | P0 |
| TE10 | `decal3`: projected decals, alpha and multiply, angle fade, lit or unlit, fogged; spawned decals under a cap, oldest out | P0 |
| TE11 | `BlobShadow3`; `Mesh3::decals` by a stencil bit | P0 |
| TE12 | Vulkan: the stencil, the blended pipeline, quads, the decal pass, a cull per view | P0 |
| TE13 | The CPU renderer: every piece at both settings, within the perceptual measure of Vulkan | P0 |
| TE14 | `viewer3`: an effect played, looped and stepped, live | P1 |
| TE15 | warren: fire, the firebolt with sparks and scorch, glass, foliage, blob shadows, `--two` and the minimap; `--no-fx`; its recording made again | P0 |
| TE16 | The replay's hash the same with effects on and off, on every thread count, build and backend | P0 |
| TE17 | The gallery's five scenes; every earlier scene unchanged but `models3_alpha`; orbit's hash unchanged | P0 |
| TE18 | D3D12: everything Vulkan does; Windows: the build, the cooks' bytes, the replay's hash | P0 |
| TE19 | Metal: everything Vulkan does; macOS: likewise | P0 |
| TE20 | READMEs for the three new modules and what changed; numbers in a notes page; the task index; the roadmap corrected where this slice proved it wrong | P1 |

## Milestones

Each leaves the tree building and every example running. The first six are done on Linux.

1. **Views** (TE1, TE2). `View3`'s rectangle and `over_previous`; the cull, scan and
   scatter per view; four cameras and the pointer's view; Vulkan and the CPU renderer; the
   gallery's `views3`; each extra view's cost. (Done Dec 4; the stencil moved to milestone 5.)
2. **Blending** (TE3 to TE5). The blended list, its sort and its draw for meshes; `model3`'s
   blend; Vulkan and the CPU renderer; `blend3` and `models3_alpha` made again; the sort's
   numbers. (Done Dec 4.)
3. **Billboards** (TE6). `billboard3`, its rows, quads in the opaque-as-cutout path and in
   the blended list; `billboard3`. (Done Dec 4.)
4. **Particles and Effekseer** (TE7, TE7a, TE8, TE9, TE14). (Done Dec 5: the runtime Dec 4, the
   converter and viewer3's effects Dec 5; soft particles and point lights on particles moved to
   milestone 5, below.) The format first: which of the
   `.efkefc`'s chunks the converter reads, and the subset, from effects saved by the
   Effekseer at hand; then `particle3`, the converter, `viewer3`'s effects and
   `particles3`; the numbers for 1,000 to 100,000 particles.
5. **Decals** (TE10, TE11, and TE7's soft particles and TE8's point lights from milestone 4). The
   stencil beside the depth on every backend; `decal3`, the pass, the stencil mask, blob shadows;
   `decals3`; the cost by coverage. The world pass split around a read of the depth, which decals
   need, and with it soft particles and particles lit by their emitter's point lights.
6. **The example and the close, on Linux** (TE15 to TE17, TE20). warren's effects, the
   firebolt, the glass and foliage, `--two` and the minimap; the recording and the check
   with `--no-fx`; the notes, the docs, the roadmap. (Done Dec 5, in four parts: the blob
   shadows, `--no-fx`, `--two` and the minimap; the fire and the firebolt with Effekseer's
   samples standing in; the glass and the foliage; the close. warren's own effects, made in
   Effekseer, are open.)
7. **D3D12 and Windows** (TE18). From the same Slang source; the gallery against Vulkan's
   references; the cooks' bytes; the replay's hash.
8. **Metal and macOS** (TE19). With or after slices 2 to 4's Metal milestones, on its
   machines. (Metal's half done Dec 5, after slices 2 to 4's that day; see "Open".)

## For review

Choices the draft made that the slice can still turn:

1. **Names**: `billboard3`, `Billboard3`; `particle3`, `Effect3`, `particle3_play`, `.eok`;
   `decal3`, `Decal3`, `BlobShadow3`, `decal3_spawn`; `kR3MaxViews`, `kR3MaxBlended`,
   `kR3MaxParticles`, `kR3MaxDecals`; the `efk` converter; warren's `--two` and `--no-fx`;
   the gallery's five; the requirement prefix TE.
2. **Views first.** Everything after is per view (the blended list, decals' culling, soft
   particles' depth), so building it on one view and widening it later would touch each
   twice. The cost: the slice's first milestone shows nothing new on screen but a split.
3. **One blended list for meshes, billboards and particles, and particles sorted either
   way.** Each emitter sorts its particles one by one (`Each`) or as one item (`Group`),
   `Auto` choosing by blend, and the game or the player overrides it for every emitter. An
   alpha particle sorts against a glass pane on its own, where an emitter sorted as one item
   would put a whole smoke column in front of or behind the glass; additive sparks lose
   nothing as a group, and a weak GPU can group everything. The cost: two paths through the
   cull and the draw (a group is a run of quads, which the draw has anyway), and a sort of
   up to 65,536 items a view when everything is `Each`; the notes measure both.
4. **One pipeline for everything blended**, pulling its own vertices, with back faces
   dropped in the shader. The alternative, runs of pipelines known only to the GPU, needs a
   pipeline change the CPU cannot record without reading the sort back. The cost: no
   fixed-function face culling and no vertex cache for blended meshes, which are few.
5. **Premultiplied blending** makes alpha and additive one blend state. A sprite material's
   `Additive` keeps its look; what changes is only how the shader writes it.
6. **Billboards take sprite materials**, not `Material3`, so a 2D game's art and its `anim`
   clips stand in the world unchanged; `Opaque` means cutout. The cost: the 3D half binds the
   sprite material table, and lighting a billboard has fewer knobs than a lit mesh.
7. **Particles are `particle3`'s pools, not rows**: rows would make ten thousand sparks ten
   thousand deltas and table slots a frame. The cost: a particle is not a thing a game can
   look up; a game that wants one makes an entity.
8. **Particles at the frame's rate, simulated on the CPU.** Smooth at any refresh, the same
   on every backend, and the CPU renderer needs nothing of its own. The cost: the CPU steps
   every particle every frame; GPU simulation waits until the numbers ask for it.
9. **The Effekseer subset is decided by reading files**, not from its documentation: the
   draft's mapping is what it expects to find. The milestone's first step reads both of an
   `.efkefc`'s likely chunks and keeps the steadier.
10. **Decals read sample 0's depth under MSAA**: a decal's edge on a silhouette is one
    sample's, not four. Per-sample decals cost four times the pass; the gallery shows whether
    the edge is seen.
11. **The stencil for who takes decals**, a bit the opaque pass writes. A view mask bit would
    need no format change, but masks are the game's; the stencil is the renderer's.
12. **Blob shadows in `decal3`**, not a module of their own: a blob shadow is a decal placed
    each frame, and the roadmap retires it when shadow maps come.
13. **The firebolt is sim**, a projectile in the hash, so the recording holds hits; its
    effects are not. warren gains a way to attack at range that the Diablo-like wanted
    anyway.
14. **Views draw into the window only.** A minimap is a corner of the window, not a texture a
    game places; render to texture waits for a game that puts a view on a surface in the
    world.

## Open

Turned while it was built (milestone 1, Dec 4):

- **The stencil moved to milestone 5**, with the decals that need it. Changing every backend's
  depth format with nothing to read the stencil would have been a change no test could see.
- **The views share the cull's tables and run one after another**: in the World point, each
  view's cull, scan and scatter, then its pass over its rectangle, the next view's cull waiting
  on the last's draws. The Compute point does nothing now. Per view: a view block, a light
  table (its mask) and a descriptor set; the instance rows and the palette are the frame's.
- **The core's frame composites once a layer the views name**: the hook's Composite point
  composites the views at `*layer` and moves it to the next views' layer, or leaves it when
  there is none. D3D12 and Metal leave it, so they composite once, as before, and draw the
  first view alone over the whole window until milestones 7 and 8 (`renderer3_view` and
  `world.view` stay the first view, which they read).
- **`View3` gains `rect` and `over_previous`; `GpuView3` is unchanged.** A view's rectangle is
  the viewport and scissor of its pass and its composite; the sky's and the debug lines'
  clip-space math needed nothing new. `view3_pixels` makes the pixels, the same on every
  backend, so views that tile the window cover every pixel once.
- **An `over_previous` view takes the one before's rectangle, exposure, tonemap and layer**,
  set by `rw3_set_views`; under MSAA the view before keeps its samples for it (the only store
  of samples a frame).
- **One MSAA setting for every view**, the first's: one world target serves them all.
- **Several views clear the target once, whole**, by a pass with no draws, and each loads it,
  where a view clearing its rectangle cost a write of every pixel (0.3 to 0.5 ms of a 2560 x
  1440 frame). One view over the whole window clears as its pass begins, as before, so every
  earlier gallery picture is byte for byte what it was, on Vulkan, the CPU renderer at Good
  and at Fast.
- **The composite's descriptor set is written once a frame**, before any view's composite
  binds it. Written again for each view, the second write spoiled the command buffer: the
  debug build's validation layer reported 103 to 134 errors a run with several views, though
  the dev build drew the right picture. Clean under validation since, at one to four views.
- **The CPU renderer draws each view into its rectangle of the one world image**: its
  triangles projected into the rectangle, its tiles clipped to it, its background and sky by
  its own matrix; an `over_previous` view's background is what the view before drew. The
  composite quad carries its view's exposure and tonemap. The image is drawn again when any
  view moved.
- **The pointer's view is an input value of its own** (`"camera3.pointer_view"`, one float),
  so the seven-float `"camera3.pointer"` that recordings carry is unchanged and warren's
  recording replays as it did. A game that reads `Pointer3::view` records both.
- **The free camera takes the view under the mouse** when F8 goes down; the other cameras
  go on following the sim.
- **`camera3.cameras` holds the second to fourth cameras** (`Cameras3`), disabled until a
  game enables one; `camera3.camera` stays the first, so no game changed.
- **orbit gains `--views N`** for the numbers (`docs/design/render3-notes.md`, "3D slice 5"):
  a second view costs 0.7 ms at one sample and 0.4 ms at four on the laptop's Radeon, the
  third and fourth almost nothing more on orbit's few triangles.
- **The gallery's `views3`**: two halves, a weapon over the left one, a minimap in a corner over
  the HUD; Vulkan's and the CPU's pictures within the perceptual measure of each other (FLIP
  mean 0.0013).

Turned while it was built (milestone 2, Dec 4):

- **No scan for the keys' order: a fixed slot each.** The world keeps the blended list (the
  instances in blended groups, by slot, made again only when one joins or leaves), and the keys
  pass writes a pair for every slot of it, culled ones as kR3Culled; ties are broken by slot,
  so the order is the same every frame and on every backend without placing items by a scan.
- **A bitonic sort, not a radix sort**, over the list padded to a power of two, a dispatch a
  step. Simple and stable by its tie rule; at 65,536 slots it is 136 dispatches a view and most
  of the list's 1.95 ms (`docs/design/render3-notes.md`, "Blending"). A shared-memory first
  stage is the next step if a game needs it.
- **A draw a slot, no draw count from the GPU**: the CPU knows the list's length, a culled slot's
  draw draws nothing, and no device feature is needed for a count. The blended pipeline is
  non-indexed: its vertex stage reads the index and the vertex (either format, skinned or not;
  halves decoded by their bits, since `f16tof32` asked the device for 16-bit types).
- **`SortBias3` is a component of its own**, not a field of `Mesh3`: components are hashed field
  by field, and a new field would have changed every game's hash and warren's recording. orbit's
  hash at tick 600 is unchanged.
- **A backend that does not blend draws `Blend` as a mask at 0.5**, decided by the world
  (`blend_supported`), not by `model3` as before; D3D12 and Metal keep slice 2's picture until
  their milestones, and their shaders neither declare nor read the blended tables.
- **The CPU renderer blends a sample at a time**, over the opaque's resolved color: blending
  once a pixel with a coverage-scaled alpha blended a mesh three times where its triangles met
  inside a pixel. Answered, the open question below: one fragment a pixel does not hold the
  measure; one a covered sample does.
- **`blend3` keeps every blended surface out of another's plane**: the boxes first stood on the
  ground, and the GPU and the CPU settled the tie of depths differently.
- **Only `models3_alpha` changed**, on Vulkan and the CPU at both settings: its blended panel now
  fades. Every other gallery picture is byte for byte what it was.
- **orbit gains `--blended`** (the bench's boxes half transparent) for the numbers; its bench
  holds up to 65,536 boxes, from 16,384.

Turned while it was built (milestone 3, Dec 4):

- **A billboard is a render3 instance of a quad**, not a row of a table of its own. The cull
  turns it (`Camera`, `Axis`) by flags on its instance row, and its uv rect, tint and pivot are a
  row of their own at its instance's slot (`GpuBillboard3`), read by the vertex stage. So the
  opaque groups, the blended list, the lights, MSAA, every view and the CPU renderer serve
  billboards unchanged; billboard3 is an extract and a material cache.
- **The material is a render3 material made from the sprite material**, once, the first time a
  billboard names it, not the sprite material table bound in the 3D half: a sprite material
  changed after is seen at `billboard3_refresh`. Opaque is a mask at 0.5, Alpha a blend, and
  Additive a blend with the material's new `additive` (its alpha written as 0, so nothing behind
  is taken away), which particles will want too.
- **billboard3 sends no Tick**: render3's instance table has one tick count, which mesh3's
  extract moves, so billboard3 runs after it and depends on it.
- **The quad's bounds reach a meter each way**, by two vertices no triangle uses, so a quad
  pivoted at its corner stays inside the sphere the cull tests.
- **Billboard rows upload only once the world has a billboard.** Uploading them for every
  instance run moved `models3_alpha` and `models3_mirror` on Vulkan by a few hundred pixels (the
  frame ring filling sooner, as slice 4 found); every earlier picture is byte for byte what it was.
- **The gallery's `billboard3` builds what billboard3's extract would send** (it drives render3
  directly, as every gallery scene does); billboard3's extract is held by its own tests. warren
  uses the module itself in milestone 6.
- **The tint is linear**, as 3D colors are; on a 2D sprite it multiplies the encoded output.

Turned while it was built (milestone 4, its first part: the runtime, Dec 4):

- **Milestone 4 is two parts**: the runtime (particle3, the drawing, `particles3`, the numbers),
  built first; then goldberg's converter, which writes into the runtime's descriptions. Soft
  particles and point lights on particles wait for the end of the milestone: both want the world
  pass split around a read of the depth.
- **The `.efkefc` is read by its `BIN_` chunk**, found from Effekseer 1.80.8 (its editor for Linux
  and EffekseerForCpp, downloaded Dec 4 and only read, never run). An `.efkefc` is chunks after
  `EFKE` and a version: `INFO` (its textures), `EDIT` (the editor's project: zlib, then a packed
  tree of strings holding only the values that differ from the editor's defaults, which live in
  the editor's own code) and `BIN_` (the runtime's effect, `SKFE` and a binary version, every value
  written, its layout spelled out by EffekseerForCpp's loader, MIT). Of the editor's 38 samples
  (CC0; Effekseer asks for credit and does not require it), 37 are binary version 1500 and one
  1800: the converter reads both, as the loader's version tests do. Many samples are models,
  rings, ribbons or the material editor's materials, outside the subset.
- **particle3 is a library and a module.** The library (an effect made from a description, a
  simulation, its output) has no engine, so the gallery runs it at a fixed step and its picture
  repeats; the module keeps effects by handle, the placed emitters and the one-shots.
- **Particles are lists a frame, not rows**: `renderer3_particles` takes the frame's particles
  and a run an emitter, replacing the last frame's. Each particle (`Each`) or each run (`Group`)
  is an item of the view's blended list after the blended instances; the keys pass tests it
  against the view's mask and frustum, and the blended vertex stage makes its quad. No 48-byte
  `GpuParticle3` with the emitter's look: a 64-byte `Particle3` and a `GpuParticleRun3` a run.
- **A row's Effect3 is a cosmetic component, the one-shots a list**, not a cosmetic ktable: a
  one-shot is a simulation and a placement, nothing a game looks up.
- **The override is particle3's call, not a flag of the engine's**: `particle3_sort_override`;
  a game wires it to its own flag or setting (orbit's `--particle-sort`). Modules do not take
  command-line flags here; the game's `FrameLoopConfig` does.
- **An Each emitter past the blended list's room draws as many as fit**, not none; what is left
  out is logged once a second.
- **Lit particles take the view's ambient and suns**; a particle has no instance row, so no point
  lights (the shading skips them for a row of none).
- **Numbers** (`docs/design/render3-notes.md`, "Particles"): the simulation about 0.1 µs a
  particle a frame on the main thread; grouping 10,000 alpha particles saves 0.5 ms of the GPU's
  sort; the CPU renderer pays about 9 ms a thousand overlapping particles.

- [x] Which of an `.efkefc`'s chunks the converter reads: `BIN_`, binary versions 1500 and 1800
      (Effekseer 1.80.8's editor writes 1800); found Dec 4, above.
- [x] The subset's reach over Effekseer's 38 samples: 36 cook and play (Dec 5); a model's
      (Simple_Model_UV) and the material editor's (Simple_Turbulence_Particles) do not, and
      Simple_Distortion cooks with its distortion left out. What each leaves out is said by node.
- [x] Whether the subset makes the slice's three effects, or Krome's tuner is needed: the subset,
      with effects made in Effekseer and checked in viewer3 beside it (Dec 5, below). A tuner over
      `.eok`'s fields may come later, in viewer3.
- [x] What a 65,536-item sort a view costs on the laptop's integrated GPU with every emitter
      `Each`, against the same scene `Group`: about 2 ms of the GPU's frame (100,000 particles,
      65,536 of them drawn, 13.2 ms `Each` against 11.1 ms `Group`; 10,000, 0.5 ms; Dec 4,
      `docs/design/render3-notes.md`, "Particles"), so `Auto`'s split by blend stays the default.
- [x] Whether sample 0's depth is enough for decals' edges (above, 10): the resolved depth is (the
      samples' nearest where the device can), with the normal taken toward the nearer neighbour
      each way; the derivatives' normal was not, leaving a bright rim at silhouettes (Dec 5,
      `decals3`).
- [x] The CPU renderer's blended pass at one fragment a pixel over four samples: it does not
      hold the measure; blended a sample at a time over the resolved opaque, it does (Dec 4,
      milestone 2).

Turned while it was built (milestone 4, its second part: the converter, Dec 5):

- **The converter reads more than the draft's subset.** Ribbons, tracks and rings draw, and nodes
  nest to any depth: each node the engine draws is an emitter, and so is each of its ancestors
  (hidden when it draws nothing), a child emitter spawning from its parent's particles, following,
  turning with and dying with it as its binds say. The `.eok` grew to carry it: `parent`, flags,
  3D turns and their speeds, an aspect and a length curve, a pivot, an axis, circle spawns, ribbon
  tapers, and a ring's pieces, arc, fades and shape over life. particle3 grew the facings `Axis`
  (Effekseer's Y-axis billboard) and `Fixed` (a quad turned in 3D), ribbons (strips through a
  parent's particles, oldest to newest) and rings (a closed strip a particle). Left out: models,
  force fields, the material editor's materials, distortion, sounds, collisions, GPU particles,
  UV kinds but the flipbook, F-curve and NURBS motion; each said by node when a file uses it.
- **What the vertices' colors did becomes a texture**: a track's six colors and a ring's three, with
  its center and its own texture turned into it, are baked by the cook into a texture of the
  emitter's own, so neither renderer learned per-vertex colors.
- **No `#each` or `#group` suffix**: `Auto` sorts the converted effects well enough; the override
  is there for the rest.
- **Effekseer blends in gamma, render3 in linear light, and it stays so.** Effekseer adds colors
  as they are encoded; Laser02's (128, 128, 255) glows reach white in two or three overlaps there
  and stay a blue haze here, and a ring's soft edge reads broader. A throwaway test (each fragment
  encoded before it blends) matched Effekseer's picture. Neither way to match it (a view that
  blends encoded values, or a gamma-blended effects layer) is taken: effects are tuned for the
  engine in Effekseer, its editor beside viewer3, which cooks and plays the saved file live with
  a grid and axes as Effekseer's editor has them. viewer3 may become a tuner of `.eok`s someday.
- **Soft particles and point lights on particles move to milestone 5.** Both want the world pass
  split around a read of the depth, which decals want too; it is built once, there.

Turned while it was built (milestone 5, its first part: the depth read and soft particles, Dec 5):

- **Milestone 5 is parts**: the depth read and soft particles first, since they need no stencil;
  then the stencil, `decal3`, its pass and `decals3`, then point lights on particles.
- **The world pass is split only when something reads the depth.** A frame with a soft particle
  (`RenderWorld3::soft_runs`; decals next) draws each view's groups, makes the depth readable (its
  resolve, under MSAA), then the sky and the blended list, which test it and write none while their
  fragments read it; a frame with none draws one pass, as before, so every earlier picture and
  number stands. The blended fragment's depth binding names a blank texel of depth then, since a
  binding the shader declares must name an image in the layout it is read in. The split and the
  soft fade cost 0.08 ms of the frame at one sample, 0.14 ms at four (`docs/design/render3-notes.md`,
  "The depth read").
- **A soft particle fades by its gap along the view's forward axis** to the opaque at the pixel,
  over its run's soft distance (`ParticleRun3::soft`, `GpuParticleRun3::pivot.z`): the opaque's
  world position made from the pixel's depth by the view's inverse, as the sky makes its
  directions. Nothing behind (reverse-Z's 0) is no fade. A particle's row in the blended varyings is
  its run, marked kR3ItemParticle, where it was kR3Culled: the fragment finds its run, and later
  its run's point lights.
- **The CPU renderer reads the depth its tile has just shaded** (the samples' nearest, as a GPU's
  resolve has it) and needs no split. Vulkan's and its `particles3` are within the perceptual
  measure (FLIP mean 0.0020).
- **`particles3` gained a wall** high at the back with puffs rising into it, cut off hard at the
  left and soft at the right. Its references were stale before this part: milestone 4's later parts
  moved particle3's simulation (the smoke and the flipbook a few pixels) without making them again.
  They are made again here, on Vulkan and the CPU at both settings; every other picture is byte for
  byte what it was.
- **orbit gains `--soft M`**, the fountain's soft distance, for the numbers.

Turned while it was built (milestone 5, its second part: the stencil and decals, Dec 5):

- **`Mesh3::decals` is a component, `NoDecals3 { on }`**, as `Mesh3::sort_bias` became
  `SortBias3`: a game that never sets it hashes and saves what it did. It reaches render3 as
  `RenderMesh3State::decals`.
- **"Takes no decals" is a group's**, not an instance's: groups are keyed by it, and the groups
  that take decals are drawn first within each pipeline. Vulkan draws a pipeline's two ranges with
  a dynamic stencil reference of 0, then 1; the opaque and mask pipelines write it (bit 0), and the
  decal pipelines pass where it is 0. Every earlier picture is byte for byte what it was.
- **The stencil is D32F with S8 where the device draws into it and samples it**, else D32F alone
  (said once) and every mesh takes decals. The depth is sampled through a view of its depth
  alone; the combined layouts serve both. Under MSAA the stencil is not resolved where the device
  allows a resolve of none (else depth and stencil both take sample 0's).
- **The normal is not the depth's derivatives** (the draft's): at a silhouette a quad's pixels
  straddle two surfaces, and a blob shadow showed a bright dotted rim about the bodies standing
  in it. Each pixel takes the surface toward its nearer neighbour each way, four more loads of
  the depth. The CPU renderer takes the face of the triangle at the pixel, which is the same away
  from the edges; Vulkan's and its `decals3` are within the perceptual measure (FLIP mean 0.0039).
- **Spawned decals live in decal3's state, not a cosmetic ktable** (as particle3's one-shots): a
  spawn needs no row. `decal3_spawn` takes the engine, as `particle3_play` does.
- **A blob shadow reaches a little past upright** (its fade from 1.5 to 1.9 radians), so a body's
  side and a wall beside it darken too; it is otherwise the decal the draft says.
- **The cost by coverage** (`docs/design/render3-notes.md`, "Decals by coverage"): about 0.4 ms
  a layer over the floor of a 2560 x 1440 target at four samples on the laptop's Radeon 780M,
  past the first's 1 ms (the split and its layer). orbit gains `--decals N`.
- **Point lights on particles (TE8) are the third part.**

Turned while it was built (milestone 5, its third part: point lights on particles, Dec 5):

- **A run's four lights are chosen on the CPU**, not in the cull: the view's light table is made
  there already, a run's bounds are the world's, and the cull never sees particles. Before each
  view's cull the backend scores the table against each lit run's bounds as cull3 scores an
  instance's (`rw3_choose_lights`, `rw3_particle_lights`) and writes the four into the run's row,
  which keeps a place for each view (`GpuParticleRun3::lights`, 64 bytes more a run); the view
  block carries its index (`GpuView3::view_index`, its last word, unused before). A run of an
  unlit material is skipped. The cost is the runs times the view's lights, once a view.
- **The fragment finds them by its row**, which part 1 made its run's: the debug view of the
  lights counts them too. The CPU renderer gives each particle item its run's four.
- **`particles3` gained an orange point light** at the lit puff's left, with a small bulb; its
  references are made again on Vulkan and the CPU at both settings (FLIP mean 0.0020 between
  them). Every other picture is byte for byte what it was.
- **Milestone 5 is built.** What stays open for it is in "Open".

Turned while it was built (milestone 6, its first part: blob shadows, `--two` and the minimap, Dec 5):

- **Milestone 6 is parts**: first what needs no new art (the blob shadows, `--no-fx`, `--two`, the
  minimap); then the fire and the firebolt, which wait on `torch.efkefc` and `impact.efkefc` made in
  Effekseer's editor (a hand step: the editor is read here, never run); then the glass and the
  foliage from Blender; then the recording made again and the close.
- **A blob shadow is a row of its own** under each hero (`warren.shadow`: `Transform3`, `Local3`,
  `Parent`, `BlobShadow3`) at the feet, not a column of the hero's parts: a column is every row's,
  and the sword's rows would have cast one too. A walker's is a column of its one drawn row.
- **The second hero is a second row of `warren.player`**, spawned beside the first on the navmesh
  only with `--two`, so a game of one hashes what it did: `round.kvr` replays unchanged.
- **The actions' names are the same in both modes, their bindings not**: `move2` and `swing2` are
  always in the map (I J K L, U), so a recording names no action the map lacks; with `--two` the
  pad leaves the player for the second hero.
- **A click is the hero's whose half it is in** (`Pointer3::view` 1: the second's); alone, every
  view's is the player's, the minimap's too, and the pointer's view is not read.
- **A recording carries the second hero**: `move2`, `swing2` and `camera3.pointer_view` are named
  after what was there. A record names an action or a value by its place in the list, so
  `round.kvr` replays as it did (matched, every configuration of the check and `--no-fx`), and a
  recording of `--two` replays to its own hashes.
- **The minimap is the third camera** (`camera3.cameras`' second), made at each level's build from
  its static bounds; Tab is an action not recorded, read in PostSim, since a camera is no part of
  the state. Its icons are billboards on a bit (`kMaskMap`) the halves leave out.

Turned while it was built (milestone 6, its second part: the fire and the firebolt, Dec 5):

- **Effekseer's samples stand in** for `torch.efkefc` and `impact.efkefc` until effects are made
  for warren in the editor: `Simple_Sprite_BillBoard` (a glow) for the torch and the bolt in flight,
  `Simple_Sprite_Directional` (a burst of sparks) for where a bolt lands, copied unchanged with
  their texture (`assets/fx/SAMPLES.md`: CC0, Effekseer asks for credit). No sample is a flame or a
  smoke, so the torches glow and do not burn yet; the exit criterion's "made in Effekseer" is open.
- **The samples play once and are sized for Effekseer's view.** warren plays copies made from the
  loaded effects once they are in (`fitted`): sizes, speeds, pulls and shapes scaled (a row's scale
  scales where particles spawn, not how big they are), the torch's and the bolt's emitters looping,
  every emitter's view mask without the minimap's bit. A copy shares the sample's textures, so a
  save of a sample while warren runs leaves its copy drawing white squares until the next run.
  Effects made for warren need none of it.
- **A bolt is a row of `warren.bolt`** (`Bolt`: its velocity, the time it has left, who threw it):
  sim, hashed, flying straight, a sphere of 0.15 m cast along each tick's way against the level, the
  bodies, the props and the lift, not its thrower. It aims at what is under the pointer when the
  pointer is over the thrower's view, else the way the thrower faces, and the thrower turns to it.
  `throw` and `throw2` are recorded, after what was there.
- **What a landing draws is handed to the frame, not read back**: the sim keeps where bolts landed
  since the last frame in the game's state, and `warren.fx` (Frame) puts the sparks and the scorch
  there and forgets them. The bolt's glow is a cosmetic row under it (`warren.boltfx`), made by
  `warren.fx` the first frame the bolt is seen and gone with it; the torches' rows
  (`warren.fire`) are made at the level's build, their effect filled in once it is in.
- **The scorch is a texture warren makes** (a soft, ragged char, 64 pixels), an `Alpha` decal 1.3 m
  across, lit, for 30 seconds, turned about the surface's normal by the landing's count.
- **`round.kvr` is made again**: 3,600 ticks with 20 walkers, the demo throwing at each crate and
  urn it picks (eight bolts, the hall, the deep and the crypt). It matches on 1 and 16 threads, in
  debug, dev and ship, on the CPU renderer, and with `--no-fx`.
- **Twice, a replay stalled loading the crypt** (frames drawn, the level never built), both right
  after the cook rules changed and with effects on; ten replays since have not, and nothing was
  found holding it. Watched for in the check's runs.

Turned while it was built (milestone 6, its third part: the glass and the foliage, Dec 5):

- **One model of props**, made by script in Blender as the kit is (`assets/props/make_props.py`,
  exported to `props.glb`): `lantern`, `case`, `candle`, `flame`, `fern`, `roots`, a top-level node
  each, whose primitives the game places as rows of `warren.scenery` at each level's build. The
  fern's and the roots' textures are painted by the script and packed. Blender 5.3's glTF exporter
  writes `BLEND` for a material drawn blended with an alpha under 1, and `MASK` (cutoff 0.5) for an
  image's alpha through a greater-than node; `use_backface_culling` off is `doubleSided`.
- **The glass is double-sided**, so a pane seen through another is drawn: within one mesh the
  triangles go in index order (the documented failure); at warren's distance nothing wrong was
  seen in its pictures, which were not looked at close.
- **The candle's flame is a node of its own**, blended and emissive, so the sort bias is the
  flame's alone (`SortBias3` 0.6 m): the case and the candle are the failure's example in the game,
  drawn with its workaround.
- **Solid iron tops read as black squares** from warren's high camera; the lantern's top and the
  case's rim are frames, so the glass shows from above.
- **Grass tufts are billboards of a texture warren paints** (blades from the bottom, cut out), an
  `Opaque` sprite material facing `Axis`, lit, out of the minimap: the cutout path and alpha to
  coverage in one place, as the draft asked.
- **The deep only, for the foliage and the lanterns** (the draft's); the crypt has the case.

At the close on Linux (milestone 6, its fourth part, Dec 5; the numbers are in
`docs/design/render3-notes.md`, "warren's effects"):

- **The exit criteria**: met on Linux, on Vulkan and the CPU renderer, but one. warren's torches
  glow and do not burn, and its sparks are a sample's: no effect was made in Effekseer for warren,
  since the editor is read here and never run. Effekseer's samples go from an `.efkefc` under an
  asset root to the screen with no step but the cook, which is the criterion's path; the effects
  themselves are a hand step left open (below). D3D12 and Metal are milestones 7 and 8.
- **warren's sort modes cost the same**: Each, Group and Auto within 0.1 ms of each other on
  Vulkan's 5.7 ms frame in the hall (about 580 particles), and 221 to 224 ms on the CPU renderer.
  All of warren's effects together, particles and decals, are about 0.27 ms of the GPU's frame.
  A few hundred particles do not ask for the override; it stays for games of thousands.
- **A view of warren costs its triangles**: `--two` (two halves and the minimap) is 2.2 ms more
  on Vulkan, about 1.1 ms a view, where orbit's few triangles made a view's cost mostly fixed;
  on the CPU renderer 535 ms against 221, each view transforming the skinned crowd again.
- **warren gains `--particle-sort each|group`** for the numbers, as orbit has it: `particle3`'s
  override, from the game's flag, as decided in milestone 4.
- **The docs**: warren in particle3's, decal3's and billboard3's "Seen in"; the task index's 3D
  section gains Effekseer's effects and turning effects off or sorting them one way, and takes in
  the 3D tasks earlier slices left under "Not built yet"; the roadmap's particles, billboards and
  the Effekseer question corrected, and its "Found in slice 5".

Turned while it was built (milestone 8, Metal's half, Dec 5; `docs/design/renderer-metal.md`,
"3D slice 5"):

- **From the same Slang source, with three Metal branches**: `ddx_fine` is HLSL's, so the decals'
  pixel step is `ddx`/`ddy` on Metal; the blended pipeline's skinned vertex passes the skin
  stream's index with the mesh's offset, as Metal's `[[vertex_id]]` has it in the opaque path; and
  sky3 gains `fs_clear` for Metal alone. `KV_R3_BLEND` is everyone's but D3D12's.
- **Every buffer index a Metal stage has is used**: the slice's tables keep Vulkan's numbers, 17 to
  27, the bindless set takes 28, the decals 29, the vertex input 30. A table more wants an argument
  buffer of tables.
- **Metal has no render area**: a view with a clear of its own over a target the views share draws
  a triangle under its scissor, and those passes keep the samples, since a resolve writes the
  whole target. MSAA targets are private for it, not memoryless.
- **The stencil is always there** (Depth32Float_Stencil8 on every Apple GPU).
- **A draw a slot**: no multi-draw on Metal, so the blended list is one indirect draw per slot.
- **The gallery**: `billboard3`, `blend3`, `decals3`, `particles3` and `views3` within the GPU
  limits of Vulkan's, `models3_alpha`'s panel fading; every earlier Metal picture byte for byte
  what it was. Under Metal's API and shader validation, warren `--demo --two` and orbit at one
  sample and four, one view and two, with decals, soft particles and the blended bench, ran 75 s
  each with no message (the split's second pass at one sample samples the depth it tests, which
  validation allows). orbit's 65,536 blended boxes: 4.3 ms of the GPU's frame against 2.2 ms
  opaque, the sort included; the frame's recording about 0.2 ms more at 120 Hz.

- [ ] warren's own `torch.efkefc` (flame and smoke) and `impact.efkefc` (sparks and smoke), made
      in Effekseer's editor by hand, replacing the samples in `assets/fx` and the `fitted`
      copies in `game.cc` (effects made for warren want neither the scaling nor the looping).
- [ ] Why a replay twice stalled loading the crypt with effects on (milestone 6's second part):
      not seen since in any run of the check; nothing found holding it.
