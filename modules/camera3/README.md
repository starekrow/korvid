# camera3

The 3D camera. `Camera3` is one resource, `"camera3.camera"`, that the sim moves; once a
frame the module resolves it at the frame's alpha into render3's `View3` and hands it to the
renderer. It follows an entity with an offset (the Diablo-like camera: a fixed angle and
distance above and behind), orbits a point, and in dev and debug builds lets a free camera
take the view without the sim knowing.

## How it works

**The resource.** `Camera3` holds a placement, a projection (perspective by vertical field of
view, or orthographic by height; near; an optional far), `follow` and `offset`, and what the
view draws with: the world layer, the clear, exposure, the tonemap, the view mask. `enabled`
false means no 3D view.

**Following.** With `follow` set to an entity with a `Transform3`, the camera's placement is
that entity's, interpolated between its previous and current copies at the frame's alpha,
composed with `offset`: in the world's axes (`offset_in_world`, the default; the camera keeps
its angle whichever way the entity faces) or in the entity's own frame (a chase camera). The
interpolation is the renderer's own, so a followed entity stands still on screen however ticks
and frames fall. A stale `follow` leaves the camera at `placement`.

**The view.** `camera3.view` runs in the Frame cycle on the main thread: `camera3_resolve`,
then the free camera, then `renderer3_view`.

**The free camera** (dev and debug builds). F8 detaches the view and flies it at render rate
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
| `Camera3` | record | `placement`, `projection`, `fov_y`, `height`, `near_z`, `far_z`, `follow`, `offset`, `offset_in_world`, `enabled`, `layer`, `clear`, `clear_color`, `exposure`, `tonemap`, `view_mask`, `samples` (MSAA), `env` (the view's light, fog and sky: render's `Environment3`, 3D slice 2), `debug` (a debug view: `Debug3View`) |
| `camera3_orbit(target, yaw, pitch, distance)` | function | a placement looking at `target`, turned and raised |
| `camera3_resolve(engine, cam, alpha)` | function | the `View3` a frame draws |
| `camera3_camera(engine)`, `camera3_free(engine)` | functions | the resource outside the schedule; whether the free camera has the view |
| `camera3_debug(engine)` | function | the debug view F7 chose (None: the camera's own) |

Header `korvid/camera3/module.h`: `camera3_module`.

What the module registers with the engine: resource `camera3.camera`; system `camera3.view`
(Frame, main thread; reads `camera3.camera`, `*[Transform3].Transform3`, `input.state`).

## Behaviour worth knowing

- **The camera is not hashed.** It is presentation; a game that steers the sim by it keeps
  what it needs in its own state.
- **One view a frame.** Slice 5 draws several.

## Not in this module

Mouse look with the pointer captured (relative mouse mode), collision for the camera, shake.

## Seen in

`examples/orbit`.

## See also

`modules/render3/README.md`, `modules/sprite/README.md` (`Camera2`, whose follow this
mirrors), `docs/PRDs/3D-Slice-1-PRD.md`.
