// Korvid scene3: module record and helpers. The module declares the components Transform3
// (with a previous copy) and Local3, and one system:
//
//   scene3.compose   phase PostSim, Always, after scene.compose: reads *.Local3, *.Parent,
//                    writes *.Transform3 and *.Parent (orphans detached); destroys
//                    orphans by command
//
// Attaching is a row write, as in scene: a 3D child ktable's row gets a Parent and a
// Local3, at spawn or later with scene3_attach. See the module's README.
#pragma once
#include "korvid/core/module.h"
#include "korvid/scene3/transform3.h"

namespace kv {

struct KTable;

KV_MODULE_DECLARE(scene3_module);

// Makes `child` (a live row of `table`, which must have Parent and Local3) a child of
// `parent` at `local`. False if the handle is stale or the ktable lacks the columns.
bool scene3_attach(KTable& table, Handle child, Handle parent, const Local3& local, OrphanPolicy orphan = OrphanPolicy::Destroy);
// Clears the parent; the child keeps its current Transform3 as a root. False as above.
bool scene3_detach(KTable& table, Handle child);

// The schema, for the extracts' change detection.
const ComponentDesc& transform3_schema();

// Counters, for tests and the overlay.
struct Scene3Stats {
    u32 composed  = 0; // children composed last tick
    u32 orphaned  = 0; // orphans handled last tick (parents that are gone or not 3D)
    u32 cycles    = 0; // rows skipped as cycles last tick
    u32 max_depth = 0; // deepest child last tick
};
const Scene3Stats* scene3_stats(Engine& e);

} // namespace kv
