# decal3

Decals: a box in the 3D world that projects a texture down its -y onto the opaque surfaces inside
it. Scorch marks where a bolt hit, footprints, stains, a sign painted on a wall, and the blob
shadow under a character until shadow maps come. Cosmetic throughout: nothing a tick depends on.

## How it works

**A row's decal.** A row with `Transform3` (scene3) and `Decal3` is a decal whose box is the
row's placement: its position the box's center, its rotation the box's turn, its scale the box's
size (a unit box scaled). It shows its `texture`'s `uv` rect (u along the box's +x, v along its
+z) times its `color`, whose alpha is its strength.

**Two blends.** `Alpha` lays the texel over the surface, lit by the view's ambient and suns (a
normal made from the depth) unless `lit` is false, and fogged. `Multiply` multiplies the surface
by it, unlit, fading to white in fog: a stain, a shadow. The multiplied go first.

**The angle fade.** A decal fades by the angle between the surface's normal and its box's +y:
whole up to `fade_start`, gone at `fade_end` (radians; 1.0 and 1.4 by default), so a decal on a
floor that reaches a wall or a stair's riser leaves it alone.

**Spawned decals.** `decal3_spawn(engine, desc, at, life)` puts a decal at a placement, for
`life` seconds (0: until pushed out), fading over its last second. The module keeps at most
`decal3_cap` (256 by default, `decal3_set_cap`); a spawn past the cap lets the oldest go.

**Blob shadows.** A row with `Transform3` and `BlobShadow3 { radius, strength, height }` has a
round, soft multiply decal under it each frame, looking straight down: its box's top a little
above the row, its bottom `height` below, darkening by `strength` at the top and nothing at the
bottom. A row rising off the floor loses its shadow. It reaches surfaces a little past upright,
so a wall beside the row takes it too.

**Who takes them.** Every opaque or cut-out mesh, unless `NoDecals3` (mesh3) is beside its
`Mesh3`: a body standing in its own blob shadow keeps its boots clean. Blended surfaces,
billboards drawn blended and particles never take decals; they are drawn after.

**The frame.** `decal3.draw` runs in the Frame cycle on the main thread: each row's decal and
blob shadow at its placement at the frame's alpha, the spawned ones aged by the frame's time,
all handed to the renderer (`renderer3_decals`), which draws them after the opaque and before
the sky and the blended list (render3's "Decals"). A texture's material is made the first time a
decal names it and kept until shutdown.

## Using it

```cpp
// A scorch where a bolt hit: a dark disc multiplied in, for ten seconds.
Decal3 scorch;
scorch.texture = scorch_texture;
scorch.color = color_rgba(0.2f, 0.15f, 0.1f, 0.9f);
scorch.blend = DecalBlend3::Multiply;
decal3_spawn(engine, scorch, placement3_at(hit, quat{}, vec3{1.5f, 0.6f, 1.5f}), 10.0f);

// A blob shadow under the hero, whose own mesh takes none.
KTable* heroes = engine_ktable(engine, "game.hero"); // "Transform3, Mesh3, NoDecals3, BlobShadow3"
heroes->spawn(transform3_at(start), mesh3_of(body, skin), NoDecals3{}, BlobShadow3{});
```

Add `"decal3"` to the module's `deps`. A ktable that holds `Decal3` or `BlobShadow3` is
cosmetic, or the columns are left out of its hash; a sim system that reads them fails
`engine_init`.

## Quick reference

Header `korvid/decal3/decal3.h`:

| name | kind | what |
|---|---|---|
| `Decal3` | component | `texture`, `uv`, `color`, `blend` (render's `DecalBlend3`: `Alpha`, `Multiply`), `fade_start`, `fade_end`, `lit`, `view_mask` |
| `BlobShadow3` | component | `radius`, `strength`, `height`, `view_mask` |

Header `korvid/decal3/module.h`:

| name | kind | what |
|---|---|---|
| `decal3_module` | record | the module |
| `decal3_spawn(engine, desc, at, life)` | function | a decal put at a placement, for a life or until pushed out |
| `decal3_set_cap(engine, n)`, `decal3_cap(engine)` | functions | the spawned decals kept at most |
| `decal3_clear(engine)` | function | every spawned decal gone |
| `decal3_enable(engine, on)` | function | off: nothing drawn or spawned (`--no-fx`) |
| `decal3_spawned(engine)`, `decal3_drawn(engine)` | functions | spawned decals kept, decals drawn the last frame |
| `decal3_blob(shadow, at)` | function | the decal a blob shadow is under a row at a point |

What the module registers with the engine: components `Decal3` and `BlobShadow3` (cosmetic);
system `decal3.draw` (Frame, main thread; reads `*[Decal3].Transform3`, `*[Decal3].Decal3`,
`*[BlobShadow3].Transform3`, `*[BlobShadow3].BlobShadow3`).

## Behaviour worth knowing

- **Spawned decals live in the module**, not in a ktable: a spawn is cosmetic and needs no
  row (as particle3's one-shots).
- **At most `kR3MaxDecals` (4,096) a frame** reach the renderer; past that the rest are dropped,
  said at most once a second.
- **Under MSAA a decal reads the resolved depth** (the samples' nearest where the device can):
  at a silhouette, its pixel shows the nearer surface's decal over the pixel's samples that take
  decals. The normal is taken toward the pixel's nearer neighbour each way, so an edge's pixel
  keeps its own surface's.
- **Without a stencil** (a device with no D32F and S8 depth, said once), every mesh takes decals.
- **D3D12 and Metal** draw no decals until 3D slice 5's milestones 7 and 8.

## Not in this module

Decals on blended surfaces, billboards or particles. Decals as a per-object list read in the
material shader (TD16a). Shadows from the lights (shadow maps).

## Seen in

`examples/gallery` (`decals3`), `examples/orbit` (`--decals N`, for the cost), `examples/warren`
(blob shadows under every body, the firebolt's scorch marks by `decal3_spawn`, `--no-fx`).

## See also

`modules/render3/README.md` ("Decals"), `modules/mesh3/README.md` (`NoDecals3`),
`docs/PRDs/3D-Slice-5-PRD.md` ("Decals").
