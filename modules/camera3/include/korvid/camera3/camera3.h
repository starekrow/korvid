// Korvid camera3: the 3D cameras. The first is published by the camera3 module as the resource
// "camera3.camera", the second to fourth (3D slice 5) as "camera3.cameras" (Cameras3); a sim
// system that moves one declares the write and reaches it with ctx.resource<...>(...). Once a
// frame the module resolves each enabled camera at the frame's alpha into a View3, in order,
// and hands them to the renderer (renderer3_views): split screen is two cameras with a half
// of the window each, a minimap a third in a corner.
//
// Following. With `follow` set to an entity that has a Transform3, the camera's placement is
// that entity's, interpolated at the alpha the renderer draws it with, composed with
// `offset`: in the world's axes (`offset_in_world`, the default: the Diablo-like camera, a
// fixed angle and distance whatever way the entity faces) or in the entity's own frame (a
// chase camera). A stale `follow` leaves the camera at `placement`.
//
// The pointer. A click is something the sim casts as a ray in the world, so it never sees a
// pixel or a window: each tick, in the Input phase, the module writes the resource
// "camera3.pointer" (Pointer3) from the mouse the sim sampled and the views the last frame
// drew, so the ray goes through what the player saw under the pointer, in whichever view it
// was over (the last drawn there, not counting one drawn over another). A Sim system reads
// it (`.reads = "camera3.pointer"`) and casts it when its action goes down
// (collision3_ray). It is input, like the actions: not part of the state hash, and sampled
// through platform_hid's input values ("camera3.pointer", seven floats, and
// "camera3.pointer_view", one), so a recording that names them in
// FrameLoopConfig::recorded_values carries them and a replay hands them back.
#pragma once
#include "korvid/core/handle.h"
#include "korvid/render/types3.h"

namespace kv {

struct Engine;

struct Camera3 {
    Placement3  placement;                 // where it is when it follows nothing; scale ignored
    Projection3 projection = Projection3::Perspective;
    f32         fov_y  = 1.0471976f;       // perspective: radians, vertical
    f32         height = 10.0f;            // orthographic: the view's height in meters
    f32         near_z = 0.1f;
    f32         far_z  = 0.0f;             // 0: perspective's far plane at infinity
    Handle      follow;                    // an entity with a Transform3, or null
    Placement3  offset;                    // from the followed entity
    bool        offset_in_world = true;
    bool        enabled = true;            // false: no 3D view, the frame is the 2D one
    // What the view draws with (View3's): the world layer, the clear, the exposure, the
    // tonemap, the view mask.
    i32         layer = 0;
    bool        clear = false;
    color       clear_color{0.0f, 0.0f, 0.0f, 1.0f};
    f32         exposure = 1.0f;
    Tonemap3    tonemap = Tonemap3::Neutral;
    u32         view_mask = 0xFFFFFFFFu;
    u32         samples = 4;               // MSAA (View3's, 3D slice 2)
    Environment3 env;                      // the view's light, fog and sky (3D slice 2)
    Debug3View  debug = Debug3View::None;  // what lit materials show (View3's); F7 overrides it in dev builds
    // Where in the window (View3's, 3D slice 5): x, y, width, height as fractions of its size
    // from the top left; and whether it is drawn over the camera before it (a weapon over the
    // world), in that one's rectangle.
    f32         rect[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    bool        over_previous = false;
};

// The second to fourth cameras: the resource "camera3.cameras". Each starts disabled.
constexpr u32 kCamera3Count = 4;
struct Cameras3 {
    Camera3 at[kCamera3Count - 1];
};

// A placement `distance` from `target`, looking at it, turned `yaw` about +y and raised
// `pitch` above the horizontal (radians): for a viewer, and for an offset that looks down at
// the followed entity.
Placement3 camera3_orbit(point3 target, f32 yaw, f32 pitch, f32 distance);

// The view a frame draws: `cam` with its follow applied at `alpha`. Not written back.
View3 camera3_resolve(Engine& e, const Camera3& cam, f32 alpha);

// The ray through the pixel (x, y) of `view` drawn in a window `width` by `height` pixels: the
// window's pixels, origin at the top left, +y down, as the mouse has them, in the view's
// rectangle (View3::rect; outside it, the ray continues the view's projection). From the
// camera's position for a perspective view, from the near plane under the pixel for an
// orthographic one; its direction is unit length.
ray3 camera3_ray(const View3& view, f32 x, f32 y, f32 width, f32 height);

// The pointer for the sim: the resource "camera3.pointer". Plain floats.
struct Pointer3 {
    ray3 ray;         // in the world, through what is under the pointer; unit direction
    f32  over = 0.0f; // 1 when the pointer is over a view of the main window, else 0: the ray is then the last one that was
    f32  view = 0.0f; // which camera's view it is over (0 to 3), as the ray's; the last one when not over any
};

// Camera `index` (0 to 3; 0 the first, "camera3.camera"), or null if the module is not
// started or the index is past them. For code outside the schedule.
Camera3* camera3_camera(Engine& e, u32 index = 0);
// The pointer as of the last tick, likewise. Systems read the resource "camera3.pointer".
const Pointer3* camera3_pointer(Engine& e);

// Whether the free camera (dev and debug builds: F8) has a view now: the view under the
// mouse when F8 was pressed.
bool camera3_free(Engine& e);

// The debug view F7 chose (dev and debug builds: F7 the next, Shift+F7 the one before), which
// replaces Camera3::debug while it is not None.
Debug3View camera3_debug(Engine& e);

} // namespace kv
