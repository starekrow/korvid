# light3

Point lights as components (3D slice 2). A row of any ktable with a `Transform3` (scene3) and a
`Light3` is a point light at the row's position; once a frame the extract turns what changed
into render3's `Light3Delta`s and hands them to the renderer, as `mesh3` does for meshes. The
view's own light, the ambient and up to four directional lights, is the view's
(`View3::env`, or `Camera3::env` through camera3).

## How it works

**The component.** `Light3 { color, candela, range, view_mask }`: a linear color, an intensity
in candela (glTF's `KHR_lights_punctual` units), and a range at which its light is windowed to
zero (0: none, the inverse square alone). Views whose mask shares a bit with `view_mask` see
it.

**The extract.** `light3.extract` runs in the Frame cycle on the main thread with mesh3's rules:
a Tick marker when ticks ran; a Remove for a row whose entity died or was replaced; a Set for a
row that is new, moved or changed (a turn alone is no change: a point light has no direction);
a move whose previous copy already equals the new position is a teleport (`snap`); with several
ticks in one frame, where each light was as the last tick began goes first, as a snap.

**In the renderer** the lights are rows like instances, interpolated by the frame's alpha into
a table each frame; the cull gives each visible instance the four that light it most.

## Using it

```cpp
constinit const KTableDesc k_ktables[] = {{.name = ".torches", .components = "Transform3, Light3", .capacity = 256}};
torches->spawn(transform3_at(point3{2, 1.5f, -3}), light3_of(color_rgba(1.0f, 0.6f, 0.3f), 12.0f, 6.0f));
```

A light that should follow something is a child of it (scene3's `Local3` and `Parent`). Add
`"light3"` to the module's `deps`.

## Quick reference

Header `korvid/light3/light3.h`:

| name | kind | what |
|---|---|---|
| `Light3` | component | `color` (linear), `candela`, `range` (0: none), `view_mask` |
| `light3_of(color, candela, range, view_mask)` | function | a constructor |

Header `korvid/light3/module.h`:

| name | kind | what |
|---|---|---|
| `light3_module` | record | the module |
| `light3_deltas(engine)` | function | the last extract's deltas |

What the module registers with the engine: component `Light3`; system `light3.extract`
(Frame, main thread; reads `*[Light3].Transform3`, `*[Light3].Light3`).

## Behaviour worth knowing

- **Four lights an instance**: a large mesh under many lights is lit by the four that score
  best at its bounding sphere. Split what should pool light (a floor) into pieces.
- **No shadows**, and no spot lights yet (3D slice 2's TM11, P1).

## Not in this module

Directional lights and the ambient (the view's `env`), fog and the sky (also the view's),
shadows (3D slice 5).

## Seen in

`light3`'s tests; the gallery's `lights3` draws point lights through `renderer3_lights`
directly.

## See also

`modules/mesh3/README.md` (the extract this mirrors), `modules/render3/README.md`,
`docs/PRDs/3D-Slice-2-PRD.md`.
