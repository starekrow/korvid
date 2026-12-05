// Korvid billboard3: module record. The module declares the component Billboard3 and one
// system:
//
//   billboard3.extract  phase Frame, main thread, after mesh3.extract: reads *.Transform3,
//                       *.Sprite, *.Billboard3 of the ktables that have all three; what changed
//                       since the last frame, as Mesh3Deltas of its quad, applied to the
//                       renderer (renderer3_apply)
//
// The extract's rules are mesh3's, but for the Tick: mesh3's extract, which runs first, marks
// the ticks for every instance, billboards among them, so a game with billboards links mesh3.
#pragma once
#include "korvid/billboard3/billboard3.h"
#include "korvid/core/array.h"
#include "korvid/core/module.h"
#include "korvid/render/types3.h"

namespace kv {

KV_MODULE_DECLARE(billboard3_module);

// The deltas of the last extract (applied already when a renderer exists): for tests.
const Array<Mesh3Delta>* billboard3_deltas(Engine& e);

// The render3 material a sprite material is drawn with on a billboard, `lit` or not: made the
// first time it is asked for and kept; null with no renderer. A sprite material changed after
// (renderer_material_set) is not seen until billboard3_refresh.
Handle billboard3_material(Engine& e, Handle sprite_material, bool lit);
// Makes every kept material again from its sprite material, and sends every billboard again.
void   billboard3_refresh(Engine& e);

} // namespace kv
