// Korvid camera3: module record. The module publishes "camera3.camera" (Camera3) and runs one
// system:
//
//   camera3.view   phase Frame, main thread: reads camera3.camera, *[Transform3].Transform3,
//                  input.state; the view at the frame's alpha, or the free camera's, handed to
//                  the renderer (renderer3_view)
//
// The free camera (dev and debug builds): F8 detaches the view from Camera3 and flies it at
// render rate (right-drag to look, W A S D to move, Q and E down and up, Shift for speed, the
// wheel to change it); F8 again gives the view back. The sim never sees it.
#pragma once
#include "korvid/core/module.h"
#include "korvid/camera3/camera3.h"

namespace kv {

KV_MODULE_DECLARE(camera3_module);

} // namespace kv
