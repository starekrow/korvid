// Korvid render3: the module record. Its startup gives each backend the build binds its 3D
// pass (the render core's hook, korvid/render/core/core.h, "the 3D pass"); the module
// registers nothing else with the engine.
#pragma once
#include "korvid/core/module.h"

namespace kv {

KV_MODULE_DECLARE(render3_module);

// How many backends have their 3D pass installed: the bound ones, once the module is up.
u32 render3_backends();

} // namespace kv
