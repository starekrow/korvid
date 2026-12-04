# lok

The engine's cooked level formats, as plain functions over bytes: the level file (`.lok`),
the baked static collision it holds (`static3`), triangles and convex hulls under a BVH, and
the navmesh file (`.nok`). goldberg writes them; [level3](../level3/README.md) reads the
level, [collision3](../collision3/README.md) the static collision and
[nav3](../nav3/README.md) the navmesh ([3D slice 3](../../docs/PRDs/3D-Slice-3-PRD.md)). Games do not call it for the most
part: they load a level through `level3`, and read an entity's properties with `lok_int`
and its kin. Depends on `core` and `math` only; no engine state, no I/O.

## How it works

**A `.lok`** (`korvid/lok/level.h`) is a header, a table of sections, each 16-aligned,
little-endian, no pointers, read in place as a `.mok` is: the models it uses by asset path;
the pieces (a model, a node of it, a placement in the world); the static block below; the
entities (a name, a class, a placement, a size, a range of properties); the properties, as
typed values (string, int, float, bool, color); the point lights. Its header holds the
agent (who walks the level: a radius, a height, a step height, a slope limit) and the
level's own properties. `lok_read` checks the header, the version, every section's and
every reference's bounds, that every float is finite, and the static block with
`static3_read`, before `LokView` points into the bytes.

**A `.nok`** (`korvid/lok/nav.h`) is a header (the agent it was baked for, its box, the
bake's grid, its counts) and one Detour navmesh tile as Detour's builder made it,
16-aligned. `nok_read` checks the header, the version and the sizes; what is in the tile is
Detour's to check when `nav3` hands it over.

**A static block** is a header (`Static3Header`: magic, version, counts, the box around everything,
the size) and then its arrays in a fixed order, each 16-aligned, little-endian, no pointers:
vertices, triangles (three vertex indices, a layer, a surface word), hulls (ranges into the
hulls' points, planes and edges, a layer, a surface word, a box), the BVH's nodes, and the
items its leaves list. A layer is bits, as a `Collider3`'s; a surface word is the game's (a
material to step on, "no walk").

**The BVH** has four children a node, each a box and either a later node or a leaf of up to
four items. `Static3Writer::write` builds it: a binary tree over the items, cut where the
surface area of the two sides times their counts is least among fifteen cuts an axis (the
first of equals), by a stable partition; past twenty levels, in halves; then each node's
larger children opened until it has four. Nothing in it depends on the platform or on a
thread, so the same shapes added in the same order are the same bytes.

**`static3_read`** checks the header, the version, the size against the counts, every
triangle's vertices, every hull's ranges and its edges' corners, every item, every leaf's
range, and that a node's child node comes later in the array than it does, which is what
makes a walk end. Floats must be finite. `Static3View` then points into the bytes.

**The walks** are in the block's own space and allocate nothing: `static3_ray` (the nearest
shape a ray enters), `static3_cast` (the first a moving shape meets, with `convex3_cast`'s
rules), `static3_each` (every shape whose box touches a box, in the walk's order) and
`static3_overlaps`. Each shape is tested by `math`'s `convex3` functions
(`korvid/math/collide3.h`): a triangle is a `convex3`, hit from either side.

## Using it

**Write a block** (a cook, a test). From `collision3`'s tests, a floor and a wall:

```cpp
Static3Writer w;
w.init(mem_general());
u32 a = w.add_vertex(point3{-5, 0, -5}), b = w.add_vertex(point3{5, 0, -5}),
    c = w.add_vertex(point3{5, 0, 5}),   d = w.add_vertex(point3{-5, 0, 5});
w.add_triangle(a, c, b, L_GROUND, 7); // counter-clockwise from above; surface word 7
w.add_triangle(a, d, c, L_GROUND, 7);
w.add_hull(hull, placement3_at(point3{2, 0.5f, 0}), L_PROP, 22); // a hull3, placed
w.write(bytes); // the BVH is built here
w.free();
```

**Read and ask it** without an engine:

```cpp
Static3View v;
const char* why = "";
if (!static3_read(bytes.data, bytes.len, &v, &why)) { /* why says what was wrong */ }
Static3Hit hit;
if (static3_ray(v, ray3{point3{0, 3, 0}, vec3{0, -1, 0}}, 10.0f, 0xFFFFFFFFu, &hit)) { /* hit.t, .point, .normal, .surface */ }
```

In a game the block is installed instead: `collision3_static_add(e, bytes, size, placement, owner)`.

## Quick reference

Header `korvid/lok/level.h`:

| name | kind | what |
|---|---|---|
| `LokHeader`, `LokSectionEntry`, `LokSection`, `LokAgent` | records, enum | the file's frame; the agent: `radius`, `height`, `step_height`, `slope_limit` |
| `LokPiece`, `LokEntity`, `LokProp`, `LokPropType`, `LokLight` | records, enum | the sections' items |
| `kLokMagic`, `kLokVersion`, `kLokNone` | constants | |
| `LokView` | record | a checked file in place: `models`, `pieces`, `static_bytes` and `statics`, `entities`, `props`, `lights`, `agent`, `level_props`; `str(at)`, `props_of(entity)` |
| `lok_read(data, size, out, why)` | function | checks a file; false with why |
| `lok_prop(v, props, key)` | function | a property by its key, or null |
| `lok_string`, `lok_int`, `lok_float`, `lok_bool`, `lok_color` | functions | a property as each type, a fallback when it is absent or another |
| `LokWriter` | record | `init`, `free`, `add_string`, `add_model`, `write`; the cook's |

Header `korvid/lok/nav.h`: `NokHeader` (`agent`, `box_min`, `box_max`, `cell_size`,
`cell_height`, `polygons`, `vertices`, the tile's offset and size), `NokView`,
`nok_read(data, size, out, why)`, `nok_write(header, tile, tile_size, out)`; `kNokMagic`,
`kNokVersion`.

Header `korvid/lok/static3.h`:

| name | kind | what |
|---|---|---|
| `Static3Header`, `Static3Triangle`, `Static3Hull`, `Static3Node` | records | the block's header and its arrays' items |
| `kStatic3Magic`, `kStatic3Version`, `kStatic3Empty`, `kStatic3Leaf`, `kStatic3Hull`, `kStatic3LeafItems`, `kStatic3MaxItems` | constants | the format's numbers: a child that is not there, a leaf, a hull item, the limits |
| `Static3View` | record | a checked block's arrays in place; `triangle(i)`, `hull(i)`, `item_count()` |
| `static3_read(data, size, out, why)` | function | checks a block; false with why |
| `Static3Writer` | record | `init`, `free`, `add_vertex`, `add_triangle`, `add_hull`, `write` |
| `Static3Hit` | record | `t`, `point`, `normal`, `item`, `layer`, `surface`, `hit` |
| `static3_ray(v, ray, max_t, layers, out)` | function | the nearest shape a ray enters |
| `static3_cast(v, mover, delta, layers, out)` | function | the first shape a moving shape meets |
| `Static3Item`, `Static3Visit`, `static3_each(v, box, layers, visit, user)` | record, function type, function | every shape whose box touches a box |
| `static3_overlaps(v, shape, layers)` | function | whether a shape overlaps anything |

The module registers nothing with the engine; it has no `ModuleDesc`.

## Behaviour worth knowing

- **A level's formats are versioned**, and a reader refuses another version: the cook of
  the new one makes them again.
- **A color property is `0xAARRGGBB`** as it was written (sRGB bytes), not linear floats.
- **An int reads as a float and a float as an int** (truncated); a string reads as neither.
- **A block is content, not state.** Nothing of it is hashed or saved.
- **Triangles have two sides.** A ray or a mover meets a triangle from behind as from in
  front; the normal faces whoever asked.
- **A triangle with no area is refused** by `add_triangle`, and so is one that names a
  vertex not added.
- **A hull's placement has no scale.** `add_hull` turns and moves a hull; a scaled hull is
  another hull.
- **At most 16,777,216 items** (triangles and hulls together), four to a leaf.
- **Ties go to the walk's order**, which the bytes fix: two shapes hit at the same `t` give
  the one the walk meets first, the same on every platform.
- **A block the writer did not make** may pass the reader and be deeper than the walk's
  stack (160 entries; the writer's trees need at most 133). The walk then stops short:
  shapes are missed, nothing is read out of bounds. The tests flip every byte of a block in
  turn and walk whatever still reads, under the address sanitizer.

## Not in this module

Loading a level and building it ([level3](../level3/README.md)); placing a static block in
the world, several at once, owners, the queries a game calls
([collision3](../collision3/README.md)); the cooks that write a `.lok`
([goldberg](../../tools/goldberg/README.md#converters)); the navmesh's bake
([navbake](../navbake/README.md)) and its queries ([nav3](../nav3/README.md)).

## Seen in

`level3` (the level), `collision3` (its static world and its tests), goldberg (the level
cooks), the gallery's `level3` scene; `lok`'s own tests (`tests/static3_test.cc`: random
worlds against a pass over every shape; `tests/level_test.cc`).

## See also

- [level3](../level3/README.md): the level at runtime.
- [collision3](../collision3/README.md): where a block is installed and asked.
- [math](../math/README.md#quick-reference): `convex3` and the tests each shape is held to.
- [mok](../mok/README.md): the model format, which carries a model's colliders to the cook.
