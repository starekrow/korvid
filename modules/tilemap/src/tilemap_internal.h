// Korvid tilemap: what the module's sources share.
#pragma once
#include "korvid/tilemap/tilemap.h"

namespace kv {

bool tilemap_build_solids(TilemapAsset& m, Allocator* a); // false: the arena refused

} // namespace kv
