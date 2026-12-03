# render3

The 3D render interface: meshes made from plain data, unlit materials, instances written by
delta as sprites are, and one view a frame, drawn between the sprite layers
(`docs/PRDs/3D-Slice-1-PRD.md`). Like `render` it knows nothing of ktables: `mesh3` turns
components into deltas, and a game (or `camera3`) makes the view.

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
does). Add `"render3"` to the module's `deps`.

## Quick reference

Header `korvid/render3/render3.h`:

| name | kind | what |
|---|---|---|
| `renderer3_supported` | function | whether the drawing backend has its 3D half (Vulkan and the CPU renderer; D3D12 and Metal from 3D slice 1's milestone 5) |
| `renderer3_mesh_create`, `renderer3_mesh_destroy`, `renderer3_mesh_bounds` | functions | meshes; destruction deferred past the frames in flight |
| `renderer3_material_create`, `renderer3_material_set`, `renderer3_material_destroy`, `renderer3_default_material` | functions | unlit materials; row 0 the default |
| `renderer3_apply`, `renderer3_instance_count` | functions | instances by `Mesh3Delta` |
| `renderer3_view` | function | the view the next frames draw; null for none |
| `renderer3_stats`, `Render3Stats` | function, record | instances, groups, draws, meshes, materials, rows uploaded |

Header `korvid/render/types3.h` (render's): `Vertex3`, `Vertex3Q` (3D slice 2's quantized vertex,
a `.mok`'s own, decoded by the mesh's `qmin` and `qmax`), `MeshDesc`, `AlphaMode3`, `Filter3`
(nearest, linear, trilinear), `Wrap3` (repeat, clamp, mirror), `TextureMap3` (a texture, its
filters and wraps, its uv set and KHR_texture_transform), `texture_map3`, `Material3Desc`,
`RenderMesh3State`, `Mesh3DeltaKind`, `Mesh3Delta`, `Projection3`, `Tonemap3`,
`View3`, `view3_view`, `view3_projection`.

Header `korvid/render3/module.h`:

| name | kind | what |
|---|---|---|
| `render3_module` | record | the module; its startup installs the bound backends' 3D passes |
| `render3_backends()` | function | how many backends have theirs installed |

What the module registers with the engine: nothing but its startup. Its shaders (`cull3`,
`mesh3`, `composite3`) are compiled into `bin/shaders/`.

## Behaviour worth knowing

- **A 2D program is unchanged.** Without this module the hook is null, the frame records
  exactly what it did, and no 3D object is linked; `nm` on a 2D program finds no `r3_` symbol.
- **A still frame uploads nothing and visits no instance on the CPU**: the dirty bitmaps are
  empty and the draw order is not made again.
- **No game shaders for 3D** in this slice, and no lighting: the normal is carried for
  slice 2.
- **One view a frame.** `View3` is a record so slice 5 can draw several.

## Not in this module

The `Mesh3` component and its extract (`mesh3`), cameras (`camera3`), debug drawing
(`debug3`), models from files, lights, MSAA (3D slice 2).

## Seen in

`examples/gallery`: `cubes3`, `ortho3`, `depth3`, `tonemap3_*`.

## See also

`modules/render/README.md`; `docs/design/renderer.md`, "The core and the backends";
`docs/design/render3-seam.md`.
