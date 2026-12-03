// Korvid light3: module record. The module declares the component Light3 and one system:
//
//   light3.extract   phase Frame, main thread: reads *.Transform3, *.Light3; what changed since
//                    the last frame, as Light3Deltas, applied to the renderer (renderer3_lights)
//
// The extract's rules are mesh3's: a Tick marker when ticks ran, a Remove for what is gone, a
// Set for what is new, moved or changed (a turn alone is no change: a point light has no
// direction), a teleport by the previous copy, and several ticks in one frame showing only the
// last tick's motion.
#pragma once
#include "korvid/core/array.h"
#include "korvid/core/module.h"
#include "korvid/light3/light3.h"
#include "korvid/render/types3.h"

namespace kv {

KV_MODULE_DECLARE(light3_module);

// The deltas of the last extract (applied already when a renderer exists): for tests.
const Array<Light3Delta>* light3_deltas(Engine& e);

} // namespace kv
