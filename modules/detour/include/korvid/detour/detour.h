// Detour 1.6.0, as vendored (modules/detour/vendor), under the engine's math and sort
// (src/prelude.h): include this, not the vendor's headers.
#pragma once
#include "../../../src/prelude.h"
#include "../../../vendor/DetourAlloc.h"
#include "../../../vendor/DetourCommon.h"
#include "../../../vendor/DetourNavMesh.h"
#include "../../../vendor/DetourNavMeshBuilder.h"
#include "../../../vendor/DetourNavMeshQuery.h"
#include "../../../vendor/DetourStatus.h"
#if defined(_MSC_VER)
#pragma warning(pop) // the prelude's push: Detour's headers are not ours to warn about
#endif

namespace kv {

// Detour's allocations from the engine's general allocator from here on. Call it once,
// before the first dtAlloc: nav3 does at startup, a cook at its first bake.
void detour_use_engine_memory();

} // namespace kv
