// Recast 1.6.0, as vendored (modules/recast/vendor), under the engine's math and sort
// (src/prelude.h): include this, not the vendor's headers.
#pragma once
#include "../../../src/prelude.h"
#include "../../../vendor/Recast.h"
#include "../../../vendor/RecastAlloc.h"
#if defined(_MSC_VER)
#pragma warning(pop) // the prelude's push: Recast's headers are not ours to warn about
#endif

namespace kv {

// Recast's allocations from the engine's general allocator from here on. Call it once,
// before the first rcAlloc: a cook does, at its first bake.
void recast_use_engine_memory();

} // namespace kv
