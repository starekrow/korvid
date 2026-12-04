// Korvid lok: the navmesh file (docs/PRDs/3D-Slice-3-PRD.md, "Navigation"). A `.nok` is a
// level's navigation mesh, baked by the level's cook beside its `.lok`: a header, then one
// Detour navmesh tile as Detour's builder made it (a block Detour reads in place),
// 16-aligned. nok_read checks the header, the version and the size; what is in the tile is
// Detour's to check when nav3 hands it over (its own magic and version).
#pragma once
#include "korvid/lok/level.h"

namespace kv {

constexpr u32 kNokMagic   = 0x4B4F4E4Bu; // "KNOK"
constexpr u32 kNokVersion = 1;

struct NokHeader {
    u32      magic, version;
    u64      file_size;
    LokAgent agent;          // who it was baked for
    f32      box_min[3], box_max[3];
    f32      cell_size, cell_height; // the bake's grid
    u32      polygons, vertices;     // for reports
    u64      tile_offset, tile_size; // Detour's data
};
static_assert(sizeof(NokHeader) == 88, "the navmesh file's header");

struct NokView {
    NokHeader header;
    const u8* tile = nullptr;
    usize     tile_size = 0;
};

// False, with why, unless the header holds. `data` must be 16-aligned.
bool nok_read(const u8* data, usize size, NokView* out, const char** why);
// The file: `header` with its magic, version, sizes and offset filled in, then the tile.
void nok_write(NokHeader header, const u8* tile, usize tile_size, Array<u8>& out);

} // namespace kv
