# debug3

Debug drawing in 3D: lines, boxes (by `aabb3` or by placement and half extents), spheres,
capsules, axes, arrows, a grid and a frustum, in a color and a pixel width, hidden behind the
world or drawn on top. Dev and debug builds only: in a ship build every call is an empty
inline and the module is its record alone (`docs/principles.md`, 7: checks cost in dev, never
in ship).

## How it works

A call makes one shape record and appends it to the resource `"debug3.shapes"`; the engine
hands each record to the module at the boundary of the phase it was made in, so calls from
systems on many threads need no lock and no order. There the shape becomes line segments.

- **From a tick's phases** a shape is kept until the next tick begins (`debug3.tick`, PreSim,
  on paused ticks too) and drawn on every frame between, so a shape drawn every tick never
  flickers, and a shape the sim stops drawing is gone after one tick.
- **From a Frame system** it goes to the renderer at once, for that frame.

`debug3.frame` hands the tick's lines to the renderer each frame (`renderer3_debug_lines`).
The renderer draws them after the composite, into the output: their colors are exactly what
was asked, not tonemapped. Each line is a quad its width in pixels across, made in clip space
so widths work on every backend; a tested line is hidden where the world's depth is nearer
(reverse-Z), read at the world's resolution. Nothing here is hashed or recorded.

## Using it

```cpp
// A sim system, declared with  .appends = "debug3.shapes":
debug3_box(ctx, player_placement, vec3{0.4f, 1.0f, 0.4f}, debug3_style(color_rgba(1, 1, 0, 1), 1.5f));
debug3_axes(ctx, moon_placement, 0.6f);
debug3_line(ctx, from, to, debug3_style(color_red(), 2.0f, Depth3::OnTop));
```

Outside the schedule, each call has a form whose first argument is an `Array<DebugLine3>`; hand
the array to `renderer3_debug_lines` (the gallery's `debug3` scene does). Add `"debug3"` to the
module's `deps`.

## Quick reference

Header `korvid/debug3/debug3.h`:

| name | kind | what |
|---|---|---|
| `Depth3`, `Debug3Style`, `debug3_style(c, width, depth)` | enum, record, function | the color, the width in pixels, tested or on top |
| `debug3_line`, `debug3_box`, `debug3_sphere`, `debug3_capsule`, `debug3_axes`, `debug3_arrow`, `debug3_grid`, `debug3_frustum`, `debug3_convex` | functions | the shapes (`debug3_convex`: a collision shape of `korvid/math/collide3.h`); each takes a `TickContext&` or an `Array<DebugLine3>&` first |

Header `korvid/debug3/module.h`: `debug3_module`; `debug3_lines(engine)` (dev and debug
builds), the lines the last frame handed over.

What the module registers with the engine: the append resource `debug3.shapes`; in dev and
debug builds, systems `debug3.tick` (PreSim, `Always`) and `debug3.frame` (Frame, main thread).

## Behaviour worth knowing

- **No view, no lines.** They need the 3D view's projection and depth; a frame without one
  drops them.
- **Axes ignore the style's color**: x red, y green, z blue.

## Not in this module

Text in 3D, filled shapes, persistent shapes with a lifetime in seconds.

## Seen in

`examples/orbit`, `examples/gallery` (`debug3`).

## See also

`modules/render3/README.md`, `docs/PRDs/3D-Slice-1-PRD.md`.
