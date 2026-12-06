# 3D — Roadmap

Dec 2, 2026 · @starekrow · draft, from a first planning pass; open questions answered the same day

## What it is

The path from today's 2D engine to a minimal 3D feature set: enough to build a Diablo-like
or a shooter, on every backend, without a Korvid editor. This is a roadmap, not a slice
PRD. It names the pieces, the order they come in and what is settled; each slice below
gets a PRD of its own when it starts.

Today there is no 3D anywhere. `math` has `vec2`, `affine2` and `rect2`; `Transform2` lives
in `sprite`; the renderer draws sprite rows, the UI primitive and a full-frame pass, sorted
by layer (`docs/design/renderer.md`); `collision` moves `Collider2` bodies against solids
and tile maps; `anim` plays sprite-sheet clips; `tilemap` reads Tiled maps. The renderer has
four backends, Vulkan, D3D12, Metal and the CPU renderer, and the CPU renderer draws
everything the others do.

**No editor, on purpose.** Authoring happens in existing tools (Blender, TrenchBroom,
Tiled and others, below), and goldberg turns what they save into what the engine loads.
Every slice is judged partly by how short that loop is: save in the tool, see it in the
game.

## Goals

- **A Diablo-like and a shooter are both buildable.** Models with materials and skeletal
  animation, a lit world with fog, collision a character can walk around in, things you
  can shoot or click on, particles, decals, transparency that mostly works.
- **The color pipeline is right from the first slice.** Linear lighting, sRGB where it
  belongs, a high-range target and one tonemap. Nothing is added later that changes how
  existing content looks.
- **Every backend, the CPU renderer included.** The CPU renderer draws the whole 3D set.
  It may skip games' own 3D shaders and approximate the color pipeline's precision, and
  says where it does.
- **The tools are the editor.** Every content type has an external tool that makes it and
  a goldberg converter that cooks it, with no hand-written intermediate files.
- **Deterministic where the sim reads it.** Collision, queries, character movement and
  any pose the sim reads come out the same on every platform, as the 2D modules do
  (`docs/principles.md`, 1: deterministic behavior).
- **A 2D game pays nothing.** A game that links no 3D module gets no 3D code, no 3D
  passes and no change in how it looks.

## Non-goals

For this roadmap, not forever:

- A Korvid editor, or play-in-editor.
- Rigid-body physics, ragdolls, IK, root motion, morph targets.
- Deferred shading, ray tracing, order-independent transparency.
- Baked lighting (lightmaps), SSAO, occlusion culling, portals.
- **Can wait, and planned for:** shadow mapping, geometric LOD, environment mapping. No
  slice may rule them out.

## Frame

- **Modules.** 3D lives in modules that a 2D game doesn't link (the engine requirements:
  "a 2D platformer links the core + one RHI backend + the 2D renderer, and no 3D"). The
  3D math types go in `math`, which is already the bottom of the stack. The rest are new,
  with names to settle in the slice PRDs: the 3D transform and camera, the model asset,
  the 3D render path, skinning, 3D collision, particles. How the backends keep their 3D
  code out of a 2D build is the first slice's to settle (Decided, below).
- **The 3D modules don't assume each other.** Transforms work without a renderer, the
  renderer draws meshes without knowing about ktables, collision needs no renderer, debug
  drawing needs no transforms. Where a dependency would buy only convenience, it is left
  out; where leaving it out would cost speed (an indirection per row, a copy per frame), it
  stays.
- **Conventions:** right-handed, Y up, meters, glTF's conventions throughout so no
  importer flips anything. Clip depth 0 to 1, reverse-Z with a float depth buffer.
  Quaternions for rotation.
- **glTF 2.0 is the interchange format.** It carries meshes, metal/roughness materials,
  skins, clips, scenes, lights (`KHR_lights_punctual`) and per-node `extras` for the game's
  own data. Other formats get into the engine by being turned into glTF first.
- **Cooked, never parsed at runtime.** goldberg bakes glTF into the engine's own model
  format, `.mok` (Korvid model); a shipped game reads no JSON and no glTF.
- **Built like the sprites.** Persistent GPU tables written as deltas, GPU-side culling and
  sorting, indirect draws (`docs/design/renderer.md`, "The CPU never visits a sprite to
  draw a frame"). A mesh instance is a row.

## The pieces

### Math

`Vec3`, `Vec4`, `Quat`, `Mat3`, `Mat4` and a rigid `Affine3` (rotation, translation,
uniform or per-axis scale), with planes, rays, AABBs, spheres, capsules and frusta, all on
the engine's own transcendentals so results agree across platforms. Slerp and nlerp,
look-at, perspective and orthographic projections (reverse-Z), decomposition of a matrix
into TRS for importers.

### Transforms and the hierarchy

`Transform3` and `Local3`, the 3D counterparts of `Transform2` and `Local2`, with the
scene module's parenting. A row keeps its previous and current placement as sprite rows
do; the renderer interpolates position and scale linearly and rotation by slerp at the
view's alpha. A Tick that moved nothing uploads nothing.

### Cameras and views

A camera is a transform with a projection: perspective (vertical field of view, near, far)
or orthographic. A view is a camera drawn into a rectangle of a target, with its own layer
mask and clear. **Multiple viewports** are several views in one frame: split screen, a
minimap, a picture in picture, a first-person weapon drawn with its own field of view and
depth range over the world.

Mouse look must not wait for a tick: a shooter's view has to turn with the mouse at the
display's rate. How a camera takes input at frame time while the sim sees the tick's value
is left for when the shooter comes; the Diablo-like comes first and doesn't need it.

### The frame

```
 opaque 3D ──► cutout 3D ──► decals ──► sky ──► blended 3D, particles ──► resolve
   (depth prepass where it pays)                    (sorted far to near)    (MSAA)
                                   │
                                   ▼
               HDR world target ──► tonemap, encode ──► sprites and UI above the world
                                     (+ game post)        (as today)
```

The 3D world is drawn into its own target, at one layer of the existing layer order: the
**world layer**. Sprite layers below it draw first as a background, layers above it draw
over the tonemapped result exactly as they do today, so a HUD, Krome and every existing 2D
game look the same. The full-frame pass (`renderer_post_layer`) still splits the frame at
any layer.

**MSAA** on the world target, 4x by default, resolved before tonemapping. Cutout materials
use alpha to coverage under MSAA.

### The color pipeline

Correct from the first slice, so no later slice changes how existing content looks.

- **Textures say what they hold.** Color (base color, emissive, sprite art) is sRGB and
  decoded by the sampler; data (normals, metal/roughness, occlusion, masks) is linear. The
  cook records which, from the material slot a texture is bound to; the importer never
  guesses from pixels.
- **Lighting is linear**, into a 16-bit float target. Vertex colors and material factors
  are linear, as glTF defines them.
- **One tonemap, one encode**, at the end of the world: exposure, a tonemap curve (Khronos
  PBR Neutral by default, so unlit colors look as authored; None and an ACES-fit Filmic as
  well; chosen per view) and the sRGB encode of the output. Fog and
  particles happen before it, in linear light.
- **2D above the world is unchanged.** Sprites drawn after the tonemap blend into the
  output as they do today.
- **The CPU renderer** follows the same steps and may approximate them. Slice 1 found it
  needs few approximations: a float world image (more precise than the GPU's, not less), the
  tonemap per pixel (Neutral looks at all three channels at once, so a table per channel
  cannot serve it), and at its Fast setting half the resolution and nearest sampling. Its
  output is checked against the GPU's with a perceptual measure (FLIP), not bit for bit.

**The CPU renderer has a quality setting**, from *fast enough* to *good enough*: the world's
resolution against the window's, antialiasing, the texture filter, and where the color
pipeline is approximated. Each slice says what its features do at each end.

### Meshes and models

A **model** is meshes, their materials, a node hierarchy, and optionally a skin and clips.
goldberg cooks glTF into the engine's model format: vertices quantized and reordered
(meshoptimizer), indices 16-bit where they fit, bounds per mesh, materials as material
rows. A mesh instance is a row in a persistent table, like a sprite: its transform, its
mesh, its material, its pose if skinned. Culling against each view's frustum and sorting by
pipeline and material run on the GPU as the sprite sort does; instances of one mesh draw
as one instanced draw.

Room is left for LOD: a mesh may carry several index ranges, and the cull may pick one by
projected size, when geometric LOD comes.

### Textures and mipmaps

**Mipmaps** for every 3D texture: cooked ahead (a box filter in linear light, goldberg's own,
so a cook needs no host tool and gives the same bytes everywhere; KTX-Software for the
compressed formats), generated on upload for textures made at runtime. Samplers gain trilinear filtering and anisotropy; pixel art keeps
nearest. Compressed formats per target (BCn on desktop, ASTC on mobile) come from the cook.
The CPU renderer picks a mip per pixel quad from the UV derivatives, as a GPU does, and
filters within it.

### Materials

**PBR, metal/roughness**, as glTF has it: base color, metallic and roughness, a normal
map, occlusion, emissive, each a factor and an optional texture. Alpha modes are glTF's:
opaque, mask (cutout, with a cutoff) and blend. Double-sided or not. An **unlit** variant
for things that should not be lit (effects, a stylized look, the sky). Tangents are
generated at cook time (MikkTSpace) where a normal map needs them.

**Game surface shaders** on the GPU, as sprites have game fragment shaders today: a header
that is the whole interface, the game writes the surface function, the engine keeps the
vertex shader, lighting, fog and the passes. The CPU renderer draws a game-shaded material
with the engine's PBR instead, and says so once in the log.

### Lighting and fog

- **Ambient**: a color, or a hemisphere (sky and ground colors). Spherical harmonics from
  an HDRI (cmgen) fit here later, with environment mapping.
- **Directional**: a few per view, always applied.
- **Point**: range-limited, with a smooth falloff to zero at the range.
- **A light cap per object**, four point lights to begin with and configurable later. The
  GPU's cull picks the most influential point lights for each visible instance (by its
  bounding sphere) and writes their indices beside its row, so lighting costs the CPU
  nothing per instance (slice 2 moved this off the CPU); the shader loops over at most that
  many. A clustered light
  list is the step after, if a game needs more.
- **Fog**: linear, exponential and exponential-squared by distance, per view, applied in
  the material shader in linear light, so blended surfaces fog correctly too. Height fog
  later.

### Transparency

"Mostly handled" means:

- **Opaque**, sorted near to far by pipeline and material.
- **Cutout**, drawn with the opaque, depth-writing, alpha to coverage under MSAA. Foliage,
  fences and hair cards go here and need no sorting.
- **Blended**, sorted far to near by each instance's center, drawing after the opaque and
  not writing depth. The sprite renderer's key sort already orders rows within a bucket by
  a key; distance to the camera is one more key.
- **What still goes wrong**, written down for users: intersecting blended meshes, a large
  blended mesh around a small one, and blended surfaces inside one mesh. The workarounds
  (split the mesh, use cutout, draw order by layer) go in the module's "Behaviour worth
  knowing".

### Billboards and sprites in 3D

A sprite row placed in world space: a position, a size in world units, and a facing,
either toward the camera (spherical) or around an up axis (cylindrical, for trees and
characters in a Diablo-like). It keeps everything a sprite has: materials, sheets, `anim`
clips, tint. It is depth-tested, lit or unlit by its material, and fogged. This is how a
2D game's art moves into 3D. (Particles are not billboard rows, slice 5 found: they are
`particle3`'s lists a frame, drawn as quads in the same blended list.)

### Particles

Emitters with a rate or a burst, a shape (point, sphere, cone, box), and particles with a
lifetime, velocity, gravity, drag, and size, color and rotation over life, drawn as
billboards (or stretched along their velocity; slice 5's converter added ribbons, rings and
particles turned in 3D). Particles are depth-tested and, as an
option, soft: faded where they meet the opaque depth. They sort with the other blended
things.

Particles are cosmetic: simulated from a seed, not hashed, never read by the sim. A
particle that hurts someone is a game entity.

**Effects are authored in Effekseer.** The slice converts the subset of its format the
engine draws (`.efkefc` through goldberg) and says what it leaves out. Slice 5 found the
subset enough (36 of the editor's 38 samples cook and play), so no tuner in Krome; one over
`.eok`'s fields may come in viewer3.

### Decals

**Basic projected decals**: a box in the world projects a texture onto whatever opaque
surface lies inside it, after the opaque pass, reading depth. Blend modes alpha and
multiply; a fade by angle so they don't smear down walls; lit by the ambient and
directional lights. Blood, scorch marks, bullet holes, and **blob shadows**, which carry a
Diablo-like until shadow mapping comes. A cap on live decals, oldest first out.

Decals are to work both ways in the end: projected after the opaque pass (first), and as a
per-object list read in the material shader, which lights them fully (later, beside the
clustered light list).

### Skeletal animation

- **A skin** is a set of joints with inverse bind matrices, up to 240 a skin (the rest of
  256 reserved for effects to come); up to four weights a vertex.
  **Rigid** parts are joints with a weight of one, or nodes animated directly with no
  skin.
- **Clips** are glTF's: translation, rotation (quaternions) and scale tracks, step or
  linear (nlerp for rotation: keys a frame apart are within a fraction of a degree of
  slerp). Cubic later.
- **A player** blends at least two clips: crossfades between states, and a clip over
  another on a mask of joints later.
- **Sockets**: a named joint another entity can be parented to, so a sword stays in a hand.
- **Where a pose is evaluated.** On the render side for looks; in the sim, with the
  engine's math, when the game reads the pose (hitboxes on bones, a socket the sim aims
  from). The sim's poses are deterministic and hashed; the render's are not.
- **Skinning** in the vertex shader on the GPU; on the CPU in the CPU renderer.

### Collision and the world

A 3D counterpart of `collision`, with the same model: sensors, solids and kinematic bodies
moving by intent (`Move3`), resolved in a fixed order, deterministic, with overlaps as
events.

- **Shapes**: sphere, capsule, box, convex hull. **Static world**: triangle meshes in a
  BVH, and convex hulls (TrenchBroom's brushes are already convex).
- **Queries**: raycast, shape cast (sweep) and overlap, against the world and the bodies,
  with layers and masks. Hitscan and click to move are raycasts.
- **The character controller**: a capsule that slides along walls, steps up a step height,
  refuses slopes past a limit, snaps to the ground going down stairs and slopes, and is
  pushed by moving platforms.
- **A world** is static geometry, its colliders, and its entities (spawn points, triggers,
  lights, props), loaded by `level` from a cooked glTF scene, a TrenchBroom map or a Tiled
  map that places 3D pieces.

### Navigation

For click to move: a navmesh baked from the level's walkable geometry by goldberg, and path
queries on it at runtime. Recast and Detour are vendored to start (zlib), under the
engine's allocator; they can be replaced later without changing what a game calls.

### Input and audio

- **Relative mouse mode** (pointer lock) in `platform_hid`, for mouse look.
- **Positional audio**: a listener transform and sources in 3D with distance attenuation
  and panning, in `audio3`, over `audio`'s voices (slice 3; `audio` gained nothing).

### Dev facilities

- **Debug drawing** in 3D: lines, boxes, spheres, capsules, axes, text at a point, from
  any system, gone the next frame unless kept. Colliders, bones, light ranges, the frustum.
- **A free camera**: in a dev build, a key detaches the view and flies.
- **A model viewer**, like `gallery`: a model, its materials, its skeleton, its clips, its
  colliders, under adjustable light, live-reloading.
- **Debug views**: normals, base color, roughness and metallic, lights per object, mip
  level, overdraw.
- **The render gate** compares 3D scenes with a perceptual measure (`kvimagetool compare`
  gains one), since GPUs don't agree on rasterized triangles bit for bit. How strict it can
  be is found by trying it. The CPU renderer still draws the same bytes on every ISA path.

### The tools

Each tool makes something; goldberg runs the converters and, later, talks to the monitors.

**Where people work:**

| Tool | Makes | How it reaches goldberg |
|---|---|---|
| Blender | Models, rigs, clips, materials, small scenes | The `.blend` is the source; a converter runs `blender -b f.blend --python export.py` to glTF. Custom properties become glTF `extras`: colliders (`*_col`), spawns, triggers. Later, a monitor. |
| TrenchBroom | Shooter levels | A `.map` (Valve 220); a converter makes meshes, convex hulls and an entity list. The game's entity list generates the FGD TrenchBroom reads. |
| Tiled (already read by `tilemap`) | Diablo-like levels from a kit | Tile and object layers place 3D pieces on a grid. |
| Crocotile 3D | Tile-built low-poly models and rooms | Exports glTF. |
| Material Maker, ArmorPaint, Substance | Textures and materials | PNG sets; Substance's `sbsrender` can run as a converter. |
| Effekseer | Particle effects | A subset of `.efkefc` converted by goldberg. |
| Mixamo | Rigs and clips | FBX, through Blender. |
| VS Code with JSON Schemas | Materials, entities, `.berg` files | The engine publishes schemas for its JSON. |

**Converters goldberg runs:**

| Tool | Does | License |
|---|---|---|
| gltfpack (meshoptimizer) | Quantize, reorder, simplify (LOD later) | MIT; the library may be linked into the model cook |
| gltf-transform | Inspect, dedupe, prune; a debugging aid | MIT |
| KTX-Software | Mipmaps, BCn, ASTC, Basis | Apache 2.0 |
| assimp | FBX, OBJ, DAE into glTF (not for rigs) | BSD |
| V-HACD | Convex decomposition for colliders | BSD |
| Recast | Navmeshes (Recast and Detour are also vendored for runtime queries) | zlib |
| cmgen (Filament) | Sky cubemaps, ambient from HDRIs, later prefiltered maps | Apache 2.0 |
| xatlas, ericw-tools | Lightmap UVs and baking, if lightmaps come | MIT, GPL (run, not linked) |

**What they ask of goldberg:**

- Blender takes seconds to start. Batch files into one run, or keep one running: that is
  the Blender monitor, which this roadmap moves up from goldberg's "Later".
- Blender writes `.blend1` backups and saves through a temporary file: an ignore rule in
  the conventions, and a `settle` time.
- Hashes decide. An exporter that stamps times or a nondeterministic encoder cooks
  everything downstream again; cooking twice and comparing hashes finds them.
- GPL tools run as processes and don't touch Korvid's license. A Blender add-on that
  imports `bpy` is GPL: the monitor's add-on is a separate GPL piece that talks to goldberg
  over its socket. Libraries linked into the engine or its tools are permissive.

## What the engine gets

| Need | Where | Slice |
|---|---|---|
| 3D vectors, quaternions, matrices, shapes, projections, on the engine's math | `math` | 1 |
| `Transform3`, `Local3`, parenting, interpolation by slerp | new, with `scene` | 1 |
| Cameras, views, viewports | new | 1, 5 |
| Depth, the world target and layer, tonemap, MSAA | `render`, every backend | 1, 2 |
| 3D debug drawing, a free camera | new, `render` | 1 |
| The model format and its cook | new, goldberg | 2 |
| Mipmaps, trilinear and anisotropic samplers, compressed formats | `render`, every backend, goldberg | 2 |
| PBR and unlit materials, lights, fog, sky | `render`, every backend | 2 |
| A model viewer | new tool | 2 |
| 3D collision, queries, the character controller | new | 3 |
| Levels from glTF, `.map` and Tiled | `level`, goldberg | 3 |
| Navmeshes | new, goldberg | 3 |
| Relative mouse mode | `platform_hid` | with the shooter |
| Positional audio | `audio` | 3 |
| Skins, clips, blending, sockets, skinning | `anim` or new, every backend | 4 |
| Blended sorting, billboards, particles, decals | `render`, `sprite`, new | 5 |
| The Blender monitor | goldberg | 6 |

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| TD1 | A game that links no 3D module links no 3D code and looks the same | P0 |
| TD2 | 3D math on the engine's transcendentals; the same results on every platform | P0 |
| TD3 | Linear lighting, sRGB-aware textures, a float world target, one tonemap and encode, from slice 1 | P0 |
| TD4 | The CPU renderer draws every 3D feature; it may skip games' 3D shaders and approximate precision, and logs where it does | P0 |
| TD4a | The CPU renderer's quality setting, from fast enough to good enough | P0 |
| TD5 | Every 3D feature on Vulkan, D3D12, Metal and CPU, held to the render gate by a perceptual measure | P0 |
| TD6 | glTF 2.0 in, through goldberg, into a cooked model format; no glTF at runtime | P0 |
| TD7 | Mesh instances are persistent rows, culled and sorted on the GPU; nothing visited per instance per frame on the CPU when nothing moved | P0 |
| TD8 | Mipmaps for every 3D texture; trilinear and anisotropic filtering | P0 |
| TD9 | Metal/roughness PBR with normal, occlusion and emissive maps; opaque, mask and blend; an unlit variant | P0 |
| TD10 | Ambient, directional and point lights, with a cap of four point lights per object | P0 |
| TD10a | The point-light cap configurable | P2 |
| TD11 | Distance fog per view, in linear light, on blended surfaces too | P0 |
| TD12 | MSAA on the world target; alpha to coverage for cutout | P0 |
| TD13 | Blended surfaces sorted far to near; the cases that still fail documented | P0 |
| TD14 | Billboards: sprites in world space, spherical and cylindrical, with everything sprites have | P0 |
| TD15 | Particles: emitters, shapes, over-life curves, billboards, soft option; cosmetic; authored in Effekseer | P0 |
| TD16 | Projected decals, alpha and multiply, angle fade, a live cap; blob shadows with them | P0 |
| TD16a | Decals as a per-object list read by the material shader, fully lit | P2 |
| TD17 | Skins of up to 240 joints with up to four weights a vertex, rigid parts, clips with quaternion rotation, crossfades, sockets | P0 |
| TD18 | Poses the sim reads are evaluated in the sim, deterministic and hashed | P0 |
| TD19 | 3D collision: shapes, static meshes and hulls, sensors, solids, kinematic bodies by intent, deterministic | P0 |
| TD20 | Raycasts, shape casts and overlaps, with layers and masks | P0 |
| TD21 | A character controller: slide, step, slope limit, ground snap, moving platforms | P0 |
| TD22 | Several views a frame into rectangles of a target, each with its own camera, layers and depth range | P0 |
| TD23 | 3D debug drawing and a free camera in dev builds | P0 |
| TD24 | A model viewer that live-reloads | P1 |
| TD25 | Levels from a glTF scene, a TrenchBroom map and a Tiled map | P1 |
| TD26 | Relative mouse mode; mouse look at the display's rate (with the shooter) | P2 |
| TD27 | Positional audio | P1 |
| TD28 | Navmeshes baked by goldberg, and path queries (Recast and Detour, vendored) | P0 |
| TD29 | A sky (cubemap or gradient) | P1 |
| TD30 | Game surface shaders on the GPU backends | P1 |
| TD31 | The Blender monitor: a save in Blender reaches a running game | P1 |
| TD32 | Clips layered on a joint mask | P2 |
| TD33 | Room left for shadow mapping, geometric LOD and environment mapping | P0 |

## Slices

Each slice is done on Vulkan and the CPU renderer; D3D12 and Metal follow inside the slice
or as their own milestone, as Krome's slices did. Since Metal took slice 1 with few
surprises, the next slice starts on Linux when one closes there, and the ports catch up.

1. **Space** ([3D-Slice-1-PRD.md](3D-Slice-1-PRD.md); built on Linux, D3D12 and Metal). The math; `Transform3` and
   parenting; cameras and one view; depth; the world target, the world layer, tonemap and
   encode; unlit meshes made in code; debug drawing and the free camera; the CPU
   renderer's quality setting; the perceptual measure in the gate; how 3D stays out of a
   2D program.
   *Done when* a scene of cubes and spheres made in C++ spins under a camera that orbits
   and flies, behind a HUD of sprites that looks exactly as it did, the same on Vulkan and
   CPU within tolerance, with a 2D example's render-gate images unchanged.
2. **Models** ([3D-Slice-2-PRD.md](3D-Slice-2-PRD.md); done on Linux, on Windows with D3D12 and on macOS with Metal, Dec 5). glTF through goldberg (Blender's converter first) into the model format;
   textures with mipmaps; PBR and unlit; ambient, directional and point lights; fog; MSAA;
   a sky; the model viewer.
   *Done when* a model saved in Blender appears lit and fogged in the viewer and in a
   game, the glTF sample models (the ones about materials) look right against the Khronos
   viewer, and a second cook with nothing changed does nothing.
3. **World** ([3D-Slice-3-PRD.md](3D-Slice-3-PRD.md); built on Linux through its
   milestone 7, ahead of slice 2's D3D12 and Metal, adding nothing to a backend; its
   example's three maps, doors, lift and HUD are built; Windows done Dec 4, macOS Dec 5). 3D collision, queries and
   the character controller; levels from Tiled and
   glTF scenes; navmeshes and click to move; positional audio. TrenchBroom's maps and
   relative mouse mode wait for the shooter.
   *Done when* a capsule walks, climbs stairs and slides along walls in a level laid out
   in Tiled from a Blender kit, a click on the ground walks it there around the walls by
   the navmesh, a ray picks what's under the mouse, and a replay of it hashes the same on
   Linux, Windows and macOS.
4. **Skins** ([3D-Slice-4-PRD.md](3D-Slice-4-PRD.md); closed on Linux Dec 4, D3D12 and Windows
   done the same day, Metal and macOS Dec 5). Skins, clips, the player with crossfades, sockets, GPU and CPU skinning, poses
   in the sim when asked.
   *Done when* a Mixamo character, through Blender, walks and runs with a crossfade and
   carries a sword in its hand, the same on every backend.
5. **Effects** ([3D-Slice-5-PRD.md](3D-Slice-5-PRD.md); closed on Linux Dec 5, with Effekseer's
   samples standing in for warren's own effects; Metal Dec 5, D3D12 to come; its sim matches on
   Windows and macOS). Blended sorting, billboards, particles, decals and blob shadows, several
   views a frame.
   *Done when* a scene with smoke, sparks, glass, foliage, scorch marks and a split screen
   with a minimap draws without visible sorting errors in the documented cases.
6. **Live.** The Blender monitor; models, materials and levels hot-reloaded through
   goldberg and `asset_reload`.
   *Done when* moving a vertex in Blender moves it in the running game.

**After this:** shadow mapping (directional first), geometric LOD from gltfpack's
simplifier, environment mapping and SH ambient from cmgen, a clustered light list and
decals beside it, layered clips. **For the shooter:** TrenchBroom's maps, relative mouse
mode and mouse look at the display's rate, a first-person weapon view.

## Decided

Dec 2, 2026, in the first planning pass:

- **PBR, metal/roughness**, as glTF has it, with an unlit variant.
- **A cap of point lights per object** to begin with; clustered lighting only if a game
  needs it.
- **The CPU renderer is fully functional** for 3D, possibly without games' own shaders.
- **The color pipeline is correct from the start**; the CPU renderer may approximate it.
- **MSAA.**
- **Basic decals and billboards** are in the minimal set.
- **The tools above** are the authoring story: Blender, TrenchBroom, Tiled, Crocotile,
  the texture tools, Effekseer, Mixamo, and the converters.
- **Shadow mapping, geometric LOD and environment mapping wait**, planned for.

Dec 2, 2026, the open questions answered:

- **A Diablo-like first.** Navmeshes, Tiled and click to move come before TrenchBroom and
  mouse look.
- **The conventions as proposed**: right-handed, Y up, meters, reverse-Z.
- **The 3D modules don't assume each other**, as far as that can go without costing speed.
- **Four point lights an object**, configurable someday.
- **Mouse look**: later, with the shooter.
- **Decals both ways** in the end; projected by depth after the opaque pass first.
- **240 joints a skin**, the rest of 256 reserved for future effects.
- **The CPU renderer is configurable** between fast enough and good enough.
- **The render gate's 3D measure is perceptual**; how strict it can be is found by trying.
- **Particles are authored in Effekseer.**
- **Recast and Detour are vendored** to start; they can be replaced.
- **The model format is `.mok`**, Korvid model.
- **A depth prepass**: no position yet; whichever the slices find pays.

## Found in slice 1

Dec 2, 2026, at slice 1's close (`3D-Slice-1-PRD.md`, `docs/design/render3-notes.md`):

- **The seam** is a hook, not a binding per program: `dispatch.cc` is not built per program,
  and the backends are unity builds. The 3D types and the GPU-free world live in `render`, so
  the backends see them; `render3` holds only what a game calls.
- **Debug drawing goes through an append resource**, so calls from any system on any thread
  need no lock and no order, and a ship build keeps only the module's record.
- **Systems name 3D columns through filters** (`*[Transform3].Transform3`): the plain form
  refuses a program that has no 3D ktable, and every 3D module must link into such programs.
- **The perceptual limits**: Vulkan against the CPU renderer at Good shows a worst FLIP mean of
  0.0014 and 99.9th percentile of 0.061 on the gallery's 3D scenes; the gate holds them to
  0.005 and 0.15. Two GPUs against each other are still to be measured.
- **The CPU renderer's composite** is the larger part of its 3D frame (a float tonemap a
  pixel); the world's tiles at Good the next.
- **D3D12 and Metal** keep the 3D world and draw no view yet: slice 1's milestone 5 waits for
  their machines.

## Found in slice 2

Dec 3, 2026, at slice 2's close on Linux (`3D-Slice-2-PRD.md`, `docs/design/render3-notes.md`):

- **Point lights are chosen in the cull**, not by the CPU: 32 moving lights over 10,000
  moving instances cost the CPU their upload alone. The GPU scores every light against every
  visible instance, which wants the clustered list in the hundreds of lights.
- **Textures are cooked per model**: a texture's slot (sRGB or linear, a normal map) is known
  only from the material that binds it, and goldberg's steps take one source. Two models that
  name one image each get a copy; sharing waits for a project that shares.
- **Compressed textures sooner**: uncompressed with their levels, the sample models' 33 MB of
  images cook to 313 MB of `.ktex`, where their 15 MB of geometry cook to 13 MB of `.mok`.
- **The `.blend` converter is goldberg's own** (Blender's exporter in a background run), and a
  save reaches a running viewer in well under a second (0.63 s for a small model, Blender's
  start included). The Blender monitor is for editing without saving, not for speed: slice 6
  starts from the viewer's watch and `asset_reload`.
- **Content made in Blender is committed exported** (`.glb` beside the `.blend`), so a build
  needs no Blender.
- **MSAA is the largest part of the lit frame** on an integrated GPU at a 2x display (0.50 ms
  to 1.06 ms on the laptop's Radeon 780M): it is a setting a game chooses, not a constant.
  The CPU renderer's four samples at Good cost its visibility pass; it shades once a pixel.
- **The CPU renderer's lit shading is its frame** (80% of it): scalar glTF BRDF at about 1,000
  cycles a pixel puts orbit at 20 ms at Good. Shading eight pixels at once, as the 2D kernels
  draw, is the step it needs before a lit game runs at 60 fps on it.
- **Overdraw** needs a pass of its own; the other debug views are early returns in the shading.
- **Metal draws slice 1** (slice 1's milestone 5, on macOS and iOS); its slice 2 half, and
  D3D12's, are slice 2's milestone 7.

## Found in slice 3

Dec 3, 2026, at slice 3's close on Linux (`3D-Slice-3-PRD.md`, `docs/design/collision3-notes.md`,
`docs/design/world3-notes.md`):

- **Collision's shapes are one thing**: a convex core with a radius around it. A sphere is a
  point, a capsule a segment; the tests are closed forms where they exist and GJK otherwise,
  and a cast is conservative advancement over the distance. Only round bodies move.
- **The static world is baked by the cook** (triangles and hulls under a four-wide BVH, read
  in place), and so is the navmesh, from that same collision: a level is a `.lok` and a
  `.nok`, in a format library of their own (`lok`) that the cook and the runtime share.
- **A Tiled map that places 3D pieces works**, with the kit's tileset made by the viewer.
  TrenchBroom's maps wait for the shooter, as planned.
- **The pointer is input, as a ray.** It is made at the frame from the view drawn, and
  recorded as an input value beside the actions (`platform_hid`), so the sim sees no pixel
  and a replay clicks where the player did.
- **Recast and Detour stay vendored and unedited**: their math and sorting are swapped for
  the engine's by a header compiled ahead of each file. One mesh a level, one agent size.
- **Positional audio is its own module** (`audio3`), a table over `audio`'s voices set once
  a tick; the mixer did not change. Whether a set a tick is smooth enough is not yet judged
  by ear.
- **1,000 character controllers are 3.9 ms a tick** against a level of 3,540 triangles; the
  casts against the static world are most of it.

## Found in slice 4

Dec 4, 2026, at slice 4's close on Linux (`3D-Slice-4-PRD.md`, `docs/design/anim3-notes.md`):

- **Animation is a module of its own** (`anim3`), not `anim` grown; clips live in `.mok`,
  and a file of clips with no mesh is a library bound to a model by joint name.
- **A skinned mesh is drawn at its model's root**, as glTF has it, whatever node it hangs
  from; its vertices and its palette are in the model's space.
- **Skinning is a flag on the quantized pipeline**, not pipelines of its own: a second
  vertex stream of 8 bytes and a palette of joint matrices a frame. On Vulkan it costs the
  GPU about 2 ms for 1,000 characters of 32,000 triangles; the triangles are the frame.
- **The pose drawn is the CPU's largest cost after collision** at 1,000 characters (8 ms a
  frame, on the main thread, one after another). Spreading it over the workers is where
  a crowd would go next.
- **A socket from the sim's pose is drawn along the chord** between ticks: a fast swing
  strays a few pixels from the drawn hand. A cosmetic socket is the fix where it shows.
- **A Mixamo character comes in through Blender by a script**, which also takes the root
  motion out and makes the material plain; the engine never reads FBX.

## Found on Windows

Dec 4, 2026, bringing slices 1 to 4 to Windows and D3D12 in one pass (`3D-Slice-1-PRD.md`, "On
Windows"; `docs/design/renderer-d3d12.md`, "3D"):

- **D3D12's half is Vulkan's file with other calls**, as Metal's was: three slices of it
  written in one sitting, clean under the debug layer on its first run. What differed in kind was
  known from the sprite pass (registers, the base instance, clip space) or small (no buffer
  fill, a resolve of its own, one sampler heap).
- **The same GPU under two drivers draws the same pictures** but for texture filtering:
  D3D12 against Vulkan's references is at a FLIP mean of 0.0000 on most scenes, and past
  the default percentiles only where a texture aliases. The gate's filtering limits serve
  GPU backends as they serve the CPU renderer.
- **The sim, the cooks and the CPU renderer are compiler-proof so far**: MSVC's builds give
  gcc's hashes for orbit and for warren's recording, gcc's bytes for every cooked model,
  level and navmesh checked, and gcc's pixels for the CPU renderer's 86 gallery pictures (48 at Good, the 38 3D ones at
  Fast).
- **A port left for the end collects other slices' debts**: Windows had not built since
  engine slice 14, and the catch-up's first failures were theirs, not 3D's.

## Found in slice 5

Dec 5, 2026, at slice 5's close on Linux (`3D-Slice-5-PRD.md`; `docs/design/render3-notes.md`,
"3D slice 5"):

- **Everything blended is one list a view**, meshes, billboards and particles alike, keyed in a
  fixed slot each and sorted on the GPU by a bitonic sort, drawn by one pipeline: no order known
  to the CPU, no pipeline change inside it. The sort is most of its cost at its 65,536 items
  (about 2 ms on the laptop's Radeon); a first stage in shared memory is the next step if a game
  needs it.
- **A billboard is a render3 instance of a quad** made from a sprite material, and particles are
  lists a frame, not rows: neither needed a table or a pass of its own.
- **Effekseer's runtime chunk is the format to read**, not its editor's: every value written, its
  layout spelled out by its MIT loader. The subset reaches further than planned (ribbons, rings,
  nesting), and a tuner in Krome is not needed. Effekseer blends in gamma and the engine in linear
  light, and it stays so: effects are tuned for the engine with viewer3 beside the editor.
- **Reading the depth splits the world pass**, only in a frame that needs it (soft particles,
  decals); about 0.1 ms. Decals' normals come from the depth's nearer neighbours, not its
  derivatives, which leave a rim at silhouettes.
- **A view costs its triangles in a real scene**: about 1.1 ms each for warren's halves and
  minimap, against orbit's mostly fixed 0.4 ms. Views share the cull's tables and run one after
  another.
- **New fields are new components** where a hash is at stake (`SortBias3`, `NoDecals3`), and new
  recorded names go at the end of their lists, so earlier recordings and hashes stand.
- **Effects need an artist's hand step** the slice could not take: warren's flames are
  Effekseer's samples until someone makes them in the editor.

## Open

- [x] How a backend keeps its 3D code out of a 2D build (TD1): one hook per backend, set
      when `render3` is linked, and each backend's 3D half in sources compiled alone
      (`docs/design/render3-seam.md`). Slice 1, milestone 1.
- [x] The Effekseer subset: which of its nodes, curves and renderers the engine draws. The
      `BIN_` chunk's sprites, ribbons, tracks and rings, nested to any depth, with their
      curves and flipbooks; not models, force fields, the material editor's materials,
      distortion, sounds or collisions, each said by node at the cook. Slice 5, milestone 4
      (`3D-Slice-5-PRD.md`).
