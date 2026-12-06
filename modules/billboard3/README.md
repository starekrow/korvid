# billboard3

Sprites standing in the 3D world. A row with a `Transform3` (scene3), a `Sprite` (sprite) and a
`Billboard3` is drawn as a quad of the sprite's size, its material, uv rect and tint, turned
each frame to face the camera or about its own up axis, depth-tested and fogged with the rest
of the world, lit or not. A 2D game's art and its `anim` clips stand in the world unchanged:
trees and characters in a Diablo-like, icons on a minimap, the quads particles are drawn with.

## How it works

**The rows.** `billboard3.extract` runs in the Frame cycle on the main thread, after
`mesh3.extract`, over the ktables that have `Transform3`, `Sprite` and `Billboard3`. It is
mesh3's extract with a `Sprite` in place of a `Mesh3`: per ktable it keeps what it last told the
renderer, and sends a render3 `Mesh3Delta` for what is new, moved or changed and a `Remove` for
what is gone. Each billboard is an instance of one quad mesh in render3's table, beside the
meshes; it sends no Tick of its own, since mesh3's, before it, marks the ticks for that whole
table. So a game with billboards links mesh3.

**The quad.** Corners at plus and minus half a meter in its own xy, facing +z, scaled by the
sprite's `size` (meters now) times the `Transform3`'s scale. Its `pivot` (fractions from its
bottom left) is the point that sits at the row's position: (0.5, 0.5) the middle, (0.5, 0) a
tree's foot. The sprite's `uv` rect maps onto it as on a 2D sprite (v down the texture, the
quad's top at the rect's top), and its `tint` multiplies its color.

**The facing** is the renderer's, every frame and every view, so a billboard costs the CPU
nothing when it does not move: `Camera` turns the quad to face the view, its up the view's up
(spherical); `Axis` turns it about the row's own up axis toward the camera (cylindrical: trees,
standing characters); `Fixed` leaves it as placed (a sprite on a wall). The quad's scale is
kept; its rotation, but for `Axis`'s up, is the view's.

**The material** is the sprite's, made into a render3 material the first time a billboard
names it (`billboard3_material`): its texture and filter, its tint as the base color, two-sided,
unlit or (with `lit`) lit by the view's ambient, its suns and the four point lights the cull
chooses, with the quad's normal toward the camera. Its blend decides how it is drawn: `Opaque`
is cut out at half alpha, drawn with the opaque, writing depth (alpha to coverage under MSAA),
so a forest needs no sort; `Alpha` is blended, sorted far to near with every other blended
thing; `Additive` is blended and added (its alpha scales what it adds).

## Using it

```cpp
// A ktable of trees, each a sprite of the kit's sheet standing on its foot.
{.name = ".tree", .components = "Transform3, Sprite, Billboard3", .capacity = 256},

Sprite s;
s.material = kit_sheet;                     // a sprite material: Opaque, so cut out
s.uv = rect2{0.0f, 0.0f, 0.25f, 0.5f};      // its cell of the sheet
s.size = vec2{2.0f, 3.5f};                  // meters
Billboard3 b;
b.facing = Billboard3Facing::Axis;          // turns about its trunk
b.pivot = vec2{0.5f, 0.0f};                 // stands on its foot
trees->spawn(transform3_at(point3{4, 0, -2}), s, b);
```

Add `"billboard3"` to the module's `deps` (it brings mesh3, scene3 and sprite).

## Quick reference

Header `korvid/billboard3/billboard3.h`:

| name | kind | what |
|---|---|---|
| `Billboard3` | component | `facing` (render's `Billboard3Facing`: `Camera`, `Axis`, `Fixed`), `lit`, `pivot`, `view_mask` |

Header `korvid/billboard3/module.h`:

| name | kind | what |
|---|---|---|
| `billboard3_module` | record | the module |
| `billboard3_deltas(engine)` | function | the last extract's deltas |
| `billboard3_material(engine, sprite_material, lit)` | function | the render3 material a sprite material is drawn with on a billboard |
| `billboard3_refresh(engine)` | function | every kept material made again from its sprite material, every billboard sent again |

What the module registers with the engine: component `Billboard3`; system `billboard3.extract`
(Frame, main thread, after `mesh3.extract`; reads `*[Billboard3].Transform3`,
`*[Billboard3].Sprite`, `*[Billboard3].Billboard3`).

## Behaviour worth knowing

- **A sprite material changed later is not seen** until `billboard3_refresh`: the render3
  material is made once, from what the sprite material was then.
- **A material's game fragment shader does not run** on a billboard; it draws with the
  engine's shading, said once by name.
- **The sprite's `layer`, `space`, `anchor`, `sort` and `order` mean nothing here.** Sprite's own
  extract leaves the row alone (it has no `Transform2`), so nothing is drawn twice.
- **`anim` plays on a billboard's `Sprite`**: its uv and tint channels move the quad's rect and
  tint. Its position, rotation and scale channels write a `Transform2`, which a billboard does
  not have.
- **The tint is linear**, as 3D colors are, where a 2D sprite's multiplies the output's encoded
  color: a mid-grey tint darkens a billboard less than the same sprite in 2D.
- **D3D12 and Metal** turn billboards but draw them without their uv rect, tint or pivot until
  3D slice 5's milestones 7 and 8.

## Not in this module

Particles (`particle3`, 3D slice 5's milestone 4), which are drawn as quads without being rows.
A billboard's own shader. Sorting billboards within a layer the 2D way: they sort by depth.

## Seen in

`examples/gallery` (`billboard3`), `examples/warren` (grass tufts facing `Axis`, and the minimap's
icons on a view mask bit of their own).

## See also

`modules/sprite/README.md` (the `Sprite` and its materials), `modules/mesh3/README.md` (the
extract this mirrors), `modules/render3/README.md` (blending and the cull),
`docs/PRDs/3D-Slice-5-PRD.md`.
