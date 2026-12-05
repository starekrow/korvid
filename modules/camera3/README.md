# camera3

The 3D cameras. `Camera3` is a resource, `"camera3.camera"`, that the sim moves, and up to
three more in `"camera3.cameras"`; once a frame the module resolves each enabled one at the
frame's alpha into render3's `View3` and hands them to the renderer, each into its rectangle
of the window. A camera follows an entity with an offset (the Diablo-like camera: a fixed
angle and distance above and behind), orbits a point, and in dev and debug builds lets a free
camera take its view without the sim knowing.

## How it works

**The resource.** `Camera3` holds a placement, a projection (perspective by vertical field of
view, or orthographic by height; near; an optional far), `follow` and `offset`, and what the
view draws with: the world layer, the clear, exposure, the tonemap, the view mask, and where
in the window (`rect`, fractions of its size from the top left). `enabled` false means no
view from that camera.

**More than one camera** (3D slice 5). `Cameras3` (`"camera3.cameras"`) holds the second to
fourth, each disabled until a game enables it. The enabled ones are drawn in order, first
camera first: split screen is two cameras with half the window each; a minimap is another in a
corner, at a higher `layer` so it draws over the HUD, with a `view_mask` of its own; a weapon
is a camera with `over_previous`, drawn into the one before's rectangle over its picture with
its own field of view (render3's "Several views").

**Following.** With `follow` set to an entity with a `Transform3`, the camera's placement is
that entity's, interpolated between its previous and current copies at the frame's alpha,
composed with `offset`: in the world's axes (`offset_in_world`, the default; the camera keeps
its angle whichever way the entity faces) or in the entity's own frame (a chase camera). The
interpolation is the renderer's own, so a followed entity stands still on screen however ticks
and frames fall. A stale `follow` leaves the camera at `placement`.

**The views.** `camera3.view` runs in the Frame cycle on the main thread: `camera3_resolve`
for each enabled camera, then the free camera, then `renderer3_views`.

**The pointer.** `camera3.pointer` runs in the Input phase, after the input is sampled:
it writes the resource `"camera3.pointer"` (`Pointer3`) as the world ray through the pixel
under the mouse, by `camera3_ray` over the view the last frame drew there and the main
window's size, with `over` 1 while the pointer is over a view and `view` the camera whose view
it is (the last drawn there, not counting a view drawn over another). The sim reads the ray and casts it
when a click's action goes down (`collision3_ray`), and so sees no pixel and no window.

**The free camera** (dev and debug builds). F8 detaches the view under the mouse (the first
camera's when it is over none) and flies it at render rate
from the raw input, which the sim never samples: right-drag turns, W A S D move along the
view, Q and E down and up, Shift is four times as fast, the wheel changes the speed by a fifth
a notch. F8 again gives the view back. It starts where the view was. Right-drag stands in for
mouse look until relative mouse mode exists.

**The debug views** (dev and debug builds, 3D slice 2). F7 shows the next of render's debug
views (`Debug3View`: base color, normals, roughness, metallic, occlusion, emissive, lights,
mip level), Shift+F7 the one before, logged by name; back at "shaded" the camera's own
`debug` holds again. Any program with camera3 has them.

## Using it

```cpp
// In a sim system that declares the write on "camera3.camera":
Camera3* cam = ctx.resource<Camera3>("camera3.camera");
cam->follow = player;
cam->offset = camera3_orbit(point3{0, 0.8f, 0}, 0.0f, 0.95f, 15.0f); // above and behind, looking down
cam->fov_y  = 0.8f;
```

Add `"camera3"` to the module's `deps`.

## Quick reference

Header `korvid/camera3/camera3.h`:

| name | kind | what |
|---|---|---|
| `Camera3` | record | `placement`, `projection`, `fov_y`, `height`, `near_z`, `far_z`, `follow`, `offset`, `offset_in_world`, `enabled`, `layer`, `clear`, `clear_color`, `exposure`, `tonemap`, `view_mask`, `samples` (MSAA), `env` (the view's light, fog and sky: render's `Environment3`, 3D slice 2), `debug` (a debug view: `Debug3View`), `rect`, `over_previous` (3D slice 5) |
| `Cameras3`, `kCamera3Count` | record, constant | `at`: the second to fourth cameras, the resource `camera3.cameras`; four cameras in all |
| `camera3_orbit(target, yaw, pitch, distance)` | function | a placement looking at `target`, turned and raised |
| `camera3_resolve(engine, cam, alpha)` | function | the `View3` a frame draws |
| `camera3_ray(view, x, y, width, height)` | function | the world ray through a window pixel of a view, in its rectangle |
| `Pointer3` | record | `ray`, `over`, `view`: the pointer for the sim, the resource `camera3.pointer` |
| `camera3_camera(engine, index)`, `camera3_pointer(engine)`, `camera3_free(engine)` | functions | a camera (0 to 3) and the pointer outside the schedule; whether the free camera has a view |
| `camera3_debug(engine)` | function | the debug view F7 chose (None: the camera's own) |

Header `korvid/camera3/module.h`: `camera3_module`.

What the module registers with the engine: resources `camera3.camera`, `camera3.cameras` and
`camera3.pointer`; systems `camera3.view` (Frame, main thread; reads `camera3.camera`,
`camera3.cameras`, `*[Transform3].Transform3`, `input.state`) and `camera3.pointer` (Input, main thread, after
`input.sample`; reads `input.state`, writes `camera3.pointer` and `input.values`).

## Behaviour worth knowing

- **The camera is not hashed.** It is presentation; a game that steers the sim by it keeps
  what it needs in its own state.
- **The pointer is input.** It is not hashed, as the actions are not, and it is sampled
  through `platform_hid`'s input values (`"camera3.pointer"`, seven floats: the ray's
  origin and direction, and `over`; and `"camera3.pointer_view"`, one: `view`). A game that
  casts it names it in `FrameLoopConfig::recorded_values`, and a recording then carries the
  ray: a replay casts what the recording's player pointed at, at any window size, on any
  renderer, or with none. A game that reads `view` names `"camera3.pointer_view"` too.
- **The ray is the last frame's view.** Under a free camera (F8) it is the free camera's:
  what is under the pointer is what the ray goes through.
- **Each camera is its own view**: culled, lit, fogged and tonemapped on its own, so a
  second camera costs the frame its triangles again (render3's "Several views"). Their MSAA
  is the first enabled camera's `samples`: one world target serves them all.
- **The free camera takes one view.** The others go on following the sim.

## Not in this module

Mouse look with the pointer captured (relative mouse mode), collision for the camera, shake.
What a ray hits: [collision3](../collision3/README.md)'s `collision3_ray`.

## Seen in

`examples/orbit`.

## See also

`modules/render3/README.md`, `modules/sprite/README.md` (`Camera2`, whose follow this
mirrors), `docs/PRDs/3D-Slice-1-PRD.md`.
