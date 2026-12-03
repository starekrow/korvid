// Korvid debug3: module record. It owns the append resource "debug3.shapes" (what the
// debug3_ calls append to) and, in dev and debug builds, two systems:
//
//   debug3.tick    phase PreSim, Always: a new tick's shapes start empty
//   debug3.frame   phase Frame, main thread: the last whole tick's shapes and this frame's,
//                  handed to the renderer (renderer3_debug_lines)
//
// In a ship build the module is the resource alone, so a game's `appends` still resolves.
#pragma once
#include "korvid/core/array.h"
#include "korvid/core/module.h"
#include "korvid/render/types3.h"

namespace kv {

KV_MODULE_DECLARE(debug3_module);

#if KV_DEV
// The lines a frame hands the renderer, for tests: the tick's and the frame's, last frame.
const Array<DebugLine3>* debug3_lines(Engine& e);
#endif

} // namespace kv
