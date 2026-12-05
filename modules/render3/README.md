# render3

The 3D render interface: meshes made from plain data or cooked (quantized), glTF's
metal/roughness materials, instances and point lights written by delta as sprites are, and one
view a frame with its light, fog and sky, drawn between the sprite layers
(`docs/PRDs/3D-Slice-1-PRD.md`, `docs/PRDs/3D-Slice-2-PRD.md`). Like `render` it knows nothing
of ktables: `mesh3` and `light3` turn components into deltas, and a game (or `camera3`) makes
the view.

## How it works

**Three homes.** The types (`Vertex3`, `MeshDesc`, `Material3Desc`, `Mesh3Delta`, `View3`)
and the 3D world that knows no GPU (`korvid/render/world3.h`) are `render`'s, so each
backend's 3D half sees them without linking this module; that world is an object of its own
in `libkv_render.a`, linked only where something calls it. The functions are this module's
(`korvid/render3/render3.h`): each finds the drawing backend's 3D world through
`r3_world`, in that backend's `src/render3.cc`, and works on it. The backend draws from it.
`docs/design/render3-seam.md` says why a 2D program links none of this.

**The world.** Meshes are packed into one vertex and one index array (geometry freed by a
destroyed mesh is reused once the frames in flight are done). Instances are persistent rows
keyed by entity: a row keeps its previous and current placement and the tick it was set in,
so a Tick costs no copy and only rows that were set upload. Each instance belongs to a draw
group, a mesh and a material, whose live count the world keeps; the groups with instances,
ordered by pipeline (opaque, then mask; one- then two-sided) and material, are the draw
order, made again only when a group empties or fills.

**The frame** (the render core's hook, `korvid/render/core/core.h`, "the 3D pass"): the rows
that changed upload with the sprites'; three compute passes cull each live row against the
view's frustum at the frame's alpha (position and scale lerped, rotation nlerped), count the
visible ones per group, write one indexed indirect draw per group, and pack the visible rows'
indices by group; the world target (RGBA16F) and its depth (D32F, reverse-Z, cleared to 0)
take one multi-draw-indirect per pipeline. Before the world layer's sprite buckets, one
triangle composites it over what the layers below drew: exposure, the tonemap, premultiplied.
The output's encode is the one every pixel gets. A frame with no view makes no target and
records none of it.

**Several views** (3D slice 5). A frame draws up to four (`renderer3_views`), in order, each
into its rectangle of the one world target (`View3::rect`, fractions of the window from its top
left; `view3_pixels` turns it into pixels, so views that tile the window cover every pixel
once). Each view is culled, scanned and scattered on its own, with its own view block and light
table, so its instances, its four point lights an instance, its environment and its tonemap are
its own; the rows upload once a frame whatever the views. The views share the cull's tables,
so each waits for the one before's draws: a second view costs the GPU its triangles again,
in series. Each composites over its rectangle at its own `layer`, the core's frame stopping at
each layer the views name; sprite layers above a view draw over it, so a minimap at a layer
over the HUD's sits on top. A view with `over_previous` is drawn into the one before's
rectangle, its depth cleared and its color kept, and composited with it (a first-person weapon
with its own field of view); it takes that view's exposure, tonemap and layer. Debug lines are
drawn in every view, against that view's depth. The world target's samples are the first
view's.

**Light** (3D slice 2). A material is unlit (the default: its base color is the light, as
slice 1 drew) or lit: glTF's BRDF, Lambert diffuse and GGX specular with the height-correlated
Smith visibility and Schlick's Fresnel, with its metal/rough, normal, occlusion and emissive
maps. The light is the view's `Environment3` (`View3::env`): an ambient color or hemisphere
(its specular by Karis's analytic fit of the split sum, the occlusion map darkening it), up to
four directional lights in lux; and point lights in candela, rows by `Light3Delta` like
instances, windowed to zero at their range. Each frame the CPU interpolates the lights into a
table; the cull, for each visible instance, scores every light that reaches its sphere
(brightness over distance squared) and keeps the best four for the fragment shader, so no
instance is visited on the CPU for its lights. A normal map bends the normal through the
vertex's tangent, or, for a mesh with none (the shapes), through a frame from the screen
derivatives. Then the view's fog (linear, exponential, exponential squared, by distance from
the camera) in linear light; then the sky where nothing was drawn (a gradient, or six textures
as a cubemap), fogged toward the horizon if the view asks. Under no light a lit material is
its emission alone, and slice 1's views (no light, unlit materials) draw as they did.

**Blending** (3D slice 5). A material with `AlphaMode3::Blend` is drawn after the opaque, the
cutouts and the sky, far to near, premultiplied (one over one minus alpha), testing depth and
writing none. Its groups are left out of the draw order; the world keeps a blended list, the
slots of their instances in slot order, made again only when one joins or leaves. Per view,
after the cull has placed every visible row, a pass keys each slot of the list by its center's
distance along the view's forward axis less its sort bias (`RenderMesh3State::sort_bias`,
mesh3's `SortBias3`), culled ones last; a bitonic sort orders the (key, slot) pairs, equal keys by
slot, so the order is the same every frame and on every backend; a pass writes one draw a
slot, none for a culled one. One pipeline draws them all with no vertex input: the vertex
stage reads the mesh's index and its vertex itself (either format, skinned or not), and the
fragment stage drops a single-sided material's back faces, since the pipeline culls none. The
CPU renderer sorts by the same keys, draws the blended triangles after each tile's opaque, and
blends them a sample at a time over the opaque's resolved color, so it matches the GPU's
per-sample blend within the gallery's limits.

**Billboards** (3D slice 5). An instance whose `RenderMesh3State::facing` is not `None` is a
billboard (billboard3 sends them): a quad mesh, turned in the cull, every view, to face the
camera (`Camera`, the view's right and up from its block) or about its own up axis toward it
(`Axis`), its scale kept (`rw3_billboard_turn` is the rule, which the CPU renderer follows); or
left as placed (`Fixed`). Its uv rect, tint and pivot are a row of their own beside its instance
(`GpuBillboard3`, uploaded with the instance rows once the world has a billboard), which the
vertex stage applies. Otherwise it is any instance: grouped and instanced when cut out, in the
blended list when blended, lit by its four point lights. A blended material may be `additive`:
its light is added to what is behind, its alpha scaling it.

**Particles** (3D slice 5). `renderer3_particles` hands over the frame's particles and their runs
(particle3 calls it once a frame), replacing the last frame's. Each run's particles join each
view's blended list after the blended instances: as an item each (`ParticleSort3::Each`), or the
run as one item at its bounds' center (`Group`). The keys pass tests each item against the view's
mask and frustum (the cull does not see them), the sort orders them with the instances, and the
draws pass writes six vertices an item, or six a particle of a group, which the blended vertex
stage makes into quads facing the camera or stretched along their velocity, with their flipbook
cell's uv. The CPU renderer keys, sorts and draws them alike. A run with a soft distance
(`ParticleRun3::soft`, meters) fades its quads out where they near the opaque behind them, by
their gap along the view's forward axis to the opaque depth at the pixel: soft particles. A lit
run takes the ambient, the suns and four point lights: those of the view's table that light its
bounds most, chosen by the backend before the view's cull (`rw3_particle_lights`, the cull's
scoring) and kept in the run's row, a place a view (`GpuView3::view_index`).

**Decals** (3D slice 5). `renderer3_decals` hands over the frame's decals (`RenderDecal3`,
which decal3 sends): boxes that project a texture down their -y onto the opaque surfaces inside
them. Each is drawn by its box's back faces, with no depth test, after the opaque and before the
sky and the blended list, multiplied ones first. A pixel makes the opaque surface from the view's
depth, drops it outside the box, takes a normal from the surface toward its nearer neighbour each
way (for the angle fade and the light), and blends the texel in: `Alpha` premultiplied over,
lit by the ambient and the suns and fogged; `Multiply` times the surface, unlit, white in fog.
The world's depth has a stencil beside it (D32F and S8 where the device has them): an instance
whose `RenderMesh3State::decals` is false (mesh3's `NoDecals3`) writes a bit there in the opaque
pass, and the decals leave its pixels alone. A group takes decals or not as a whole, so a mesh
and material drawn both ways is two groups. The CPU renderer draws the same after each tile's
opaque shading, its normal the face of the triangle at the pixel. At most `kR3MaxDecals`
(4,096).

**The depth read** (3D slice 5). A frame with something that reads the opaque's depth (soft
particles, decals) draws each view in two passes on Vulkan: the opaque and cutout groups, whose depth
(its resolve, under MSAA) is then made readable; then the sky and the blended list, which test
it and write none while their fragments read it. A frame with no reader draws one pass, as
before, its picture and cost unchanged. The CPU renderer has the depth already: each tile's
blended triangles follow its opaque shading.

**MSAA** (3D slice 2). The world target and its depth take `View3::samples` a pixel (4 by
default; the most the device has at or below), resolved as the pass ends: color to the
samples' average, depth to their nearest where the device can (else the first), into the
single-sampled target the composite reads and the depth debug3 tests against, so the resolve
is before the tonemap. A mask material takes coverage from its alpha (sharpened about its
cutoff over a pixel's change of it) through the shader's coverage output rather than the
hardware's alpha to coverage, so the target's alpha, which the composite reads as the world's
coverage, stays 1. One sample is slice 1's path exactly.

**Debug views** (3D slice 2). `View3::debug` (`Debug3View`) has a lit material show one input
of its shading in its place: base color, the world normal, roughness, metallic, occlusion,
emission, the point lights the cull chose for its instance (a color a count), or its base
map's mip level (a color a level; an unlit material shows it too). The passes are the same;
the shader returns early. A value in [0, 1] shows as itself (`renderer3_view` sets exposure 1
and no tonemap while a view is on), and fog is off. An unlit material shows its color as base
color and emission, gray for the rest. camera3's F7 cycles them in any program (dev builds).

**Skins** (3D slice 4). A quantized mesh may carry a skin stream (`MeshDesc::skin`, a
`SkinVertex3` a vertex: four joints, four weights summing to 255), packed beside the
quantized vertices. Each frame `renderer3_palette_begin` forgets the last frame's poses and
`renderer3_palette_set(owner, node, joints)` adds a skinned node's joint matrices (anim3
does both: the joint's placement in the model times its inverse bind, in the node's space).
An instance whose `RenderMesh3State` names a `skin_owner` and `skin_node` is given its
palette's place as the frame begins and flagged skinned; one with no palette this frame is
drawn as cooked. The vertex stage blends the four joints' matrices by the weights and
applies the blend before the instance's matrix, the normal and tangent by its linear part;
there are no extra pipelines, only a branch on the instance's flag. A skinned mesh is culled
by a sphere twice its cooked one, since a pose may reach past the cooked box. The palette is
a host-visible buffer a frame in flight (`kR3MaxPalette` joint matrices, about 3 MB);
the skin stream a device table beside the quantized vertices. Vulkan, D3D12 and the CPU
renderer skin; Metal draws skinned meshes as cooked until its milestone (its shaders neither
declare nor read the two tables).

**The color pipeline.** Factors and vertex colors are linear; the base color texture is
sampled as sRGB (one made `RGBA8_UNORM` is logged by name and read as it is); the world stays
linear until the tonemap: `None` clamps, `Neutral` (Khronos PBR Neutral, the default) leaves
colors below about 0.8 as they are, `Filmic` is an ACES fit.

## Using it

```cpp
Renderer* r = renderer_get(engine);
MeshData m;
Handle ball = renderer3_mesh_create(r, shape3_sphere(m, 0.5f).desc());
Handle mat  = renderer3_material_create(r, Material3Desc{.base_color = color_rgba(0.2f, 0.6f, 1.0f)});

View3 v;
v.position = point3{0, 4, 8};
v.rotation = quat_look_rotation(point3{0, 0, 0} - v.position);
v.layer    = 0;     // sprites below layer 0 are under the world, the rest over it
renderer3_view(r, &v);
```

Instances come from `mesh3`, or from `renderer3_apply` with deltas made by hand (the gallery
does); point lights from `light3`, or `renderer3_lights`. Light the view through its `env`:

```cpp
v.env.hemisphere = true;
v.env.ambient = color_rgba(0.4f, 0.45f, 0.5f);         // the sky's half
v.env.ambient_ground = color_rgba(0.15f, 0.14f, 0.13f);
v.env.sun_count = 1;
v.env.suns[0] = DirLight3{vec3{-0.4f, -0.8f, -0.45f}, color_white(), 3.0f}; // lux
v.env.fog = Fog3::Exp2;
v.env.sky = Sky3::Gradient;
```
 Add `"render3"` to the module's `deps`.

## Quick reference

Header `korvid/render3/render3.h`:

| name | kind | what |
|---|---|---|
| `renderer3_supported` | function | whether the drawing backend has its 3D half (Vulkan, D3D12 and the CPU renderer; Metal draws slice 1 and takes slices 2 and 4 in its milestones) |
| `renderer3_mesh_create`, `renderer3_mesh_destroy`, `renderer3_mesh_bounds` | functions | meshes; destruction deferred past the frames in flight |
| `renderer3_material_create`, `renderer3_material_set`, `renderer3_material_destroy`, `renderer3_default_material` | functions | materials, unlit or lit; row 0 the default |
| `renderer3_apply`, `renderer3_instance_count` | functions | instances by `Mesh3Delta` |
| `renderer3_palette_begin`, `renderer3_palette_set` | functions | the frame's skinned poses (3D slice 4): a skinned node's joint matrices, by the entity that owns them |
| `renderer3_lights`, `renderer3_light_count` | functions | point lights by `Light3Delta` |
| `renderer3_view` | function | the view the next frames draw; null for none |
| `renderer3_views` | function | the views the next frames draw, in order, at most `kR3MaxViews` (3D slice 5) |
| `renderer3_particles` | function | the frame's particles and their runs (3D slice 5), replacing the last call's |
| `renderer3_decals` | function | the frame's decals (3D slice 5), replacing the last call's |
| `renderer3_debug_lines` | function | lines the next frame draws in every view, then forgets (dev and debug builds; `debug3` hands its shapes over through it) |
| `renderer3_stats`, `Render3Stats` | function, record | instances, groups, draws, meshes, materials, lights, rows uploaded |

Header `korvid/render/types3.h` (render's): `Vertex3`, `Vertex3Q` (3D slice 2's quantized vertex,
a `.mok`'s own, decoded by the mesh's `qmin` and `qmax`), `MeshDesc`, `AlphaMode3`, `Filter3`
(nearest, linear, trilinear), `Wrap3` (repeat, clamp, mirror), `TextureMap3` (a texture, its
filters and wraps, its uv set and KHR_texture_transform), `texture_map3`, `Material3Desc`,
`RenderMesh3State`, `Mesh3DeltaKind`, `Mesh3Delta`, `DirLight3`, `RenderLight3State`,
`Light3DeltaKind`, `Light3Delta`, `Fog3`, `Sky3`, `Environment3` (a view's light, fog and sky),
`Billboard3Facing`, `Particle3`, `ParticleRun3`, `ParticleFacing3`, `ParticleSort3` (3D slice 5), `Projection3`, `Tonemap3`, `Debug3View`, `debug3_view_name`, `View3` (with 3D slice 5's `rect`
and `over_previous`), `view3_view`, `view3_projection`, `kR3MaxViews`, `ViewPixels3`,
`view3_pixels` (a view's rectangle in a window's pixels).

Header `korvid/render3/module.h`:

| name | kind | what |
|---|---|---|
| `render3_module` | record | the module; its startup installs the bound backends' 3D passes |
| `render3_backends()` | function | how many backends have theirs installed |

What the module registers with the engine: nothing but its startup. Its shaders (`cull3`,
`mesh3`, `sky3`, `composite3`) are compiled into `bin/shaders/`.

## Behaviour worth knowing

- **A 2D program is unchanged.** Without this module the hook is null, the frame records
  exactly what it did, and no 3D object is linked; `nm` on a 2D program finds no `r3_` symbol.
- **A still frame uploads nothing and visits no instance on the CPU**: the dirty bitmaps are
  empty and the draw order is not made again.
- **No game shaders for 3D** yet (3D slice 2's TM22, P1).
- **Four point lights an instance**, chosen in the cull: a large instance under many lights
  is lit by the four that score best at its sphere, so split a floor into tiles where lights
  should pool on it (the gallery's `lights3` shows the seam a cap makes).
- **No shadows**: slice 5 brings blob shadows.
- **Blended surfaces sort by their centers, a whole instance at a time.** What still goes wrong
  (the gallery's `blend3` shows each): two blended meshes through each other, each drawn whole
  over the other; a large blended mesh round a small one, whose center may be nearer (a glass
  case round a candle: the case's back wall is drawn over the candle); blended triangles of one
  mesh, drawn in index order. The workarounds: split the mesh; cut it out (`Mask`); move the
  inner one's sort point toward the camera (`SortBias3`).
- **A blended surface in another's plane** z-fights as any surface does, and the GPU and the
  CPU renderer settle a tie of depths differently: keep decals off their surface (or wait for
  slice 5's decals).
- **D3D12 and Metal draw `Blend` as a mask at 0.5**, said once by name, until their
  milestones of slice 5.
- **At most 65,536 blended items a view** (`kR3MaxBlended`): the blended instances first, then
  the particles' items; past it the last by slot are not drawn, logged. At most 262,144
  particles and 4,096 runs a frame.
- **Particles have no point lights**: a lit particle takes the view's ambient and suns.
- **Soft particles read one depth a pixel**: under MSAA the opaque's resolve (its samples'
  nearest, where the device can), so a soft quad fades against a silhouette's nearest sample.
  The split pass costs about 0.1 ms of a 2560 x 1440 frame (`docs/design/render3-notes.md`,
  "The depth read").
- **Skinning blends matrices** (linear blend skinning): a joint turned far bends its weighted
  vertices toward its axis (the familiar "candy wrapper"); dual quaternions are not done.
  Normals go by the blend's linear part, right for rotation and uniform scale, as joints are.
- **The CPU renderer draws all of it**, within perceptual limits of Vulkan's pictures that the
  render gate holds it to: the defaults for most scenes; looser where smooth light differs by a
  level (the backends' transcendental functions) and where texture filtering differs (designed
  aliasing, hard texture edges). At most four samples a pixel, and none at Fast.
- **Views draw one after another**, sharing the cull's tables: four views of a scene cost
  about four times one on the GPU. A view that sees few things costs its cull and its share
  of the passes' setup (a minimap of the same scene does not: mask what it need not draw).
- **One MSAA setting for every view**, the first view's `samples`.
- **D3D12 and Metal draw the first view alone**, over the whole window, until their
  milestones of 3D slice 5.
- **Changing `samples` makes the world's pipelines and targets again** on the next frame
  (logged); it is a setting, not a per-frame choice.

## Not in this module

The `Mesh3` component and its extract (`mesh3`), cameras (`camera3`), debug drawing
(`debug3`), models from files (`model3`), point lights as components (`light3`).

## Seen in

`examples/gallery`: `cubes3`, `ortho3`, `depth3`, `tonemap3_*`.

## See also

`modules/render/README.md`; `docs/design/renderer.md`, "The core and the backends";
`docs/design/render3-seam.md`.
