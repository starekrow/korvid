// Korvid mesh3: module record. The module declares the component Mesh3 and one system:
//
//   mesh3.extract   phase Frame, main thread: reads *.Transform3, *.Mesh3; what changed since
//                   the last frame, as Mesh3Deltas, applied to the renderer (renderer3_apply)
//
// The extract's rules are the sprite extract's: a Tick marker when ticks ran, a Remove for what
// is gone, a Set for what is new or changed, a teleport by the previous copy, and several ticks
// in one frame showing only the last tick's motion.
#pragma once
#include "korvid/core/array.h"
#include "korvid/core/module.h"
#include "korvid/mesh3/mesh3.h"
#include "korvid/render/types3.h"

namespace kv {

KV_MODULE_DECLARE(mesh3_module);

// The deltas of the last extract (applied already when a renderer exists): for tests.
const Array<Mesh3Delta>* mesh3_deltas(Engine& e);

} // namespace kv
