// The navmesh file (korvid/lok/nav.h).
#include "korvid/lok/nav.h"
#include <string.h>

namespace kv {

bool nok_read(const u8* data, usize size, NokView* out, const char** why) {
    *out = NokView{};
    auto fail = [&](const char* text) { if (why) *why = text; return false; };
    if (!data || ((usize)data & 15) != 0) return fail("the bytes are not 16-aligned");
    if (size < sizeof(NokHeader)) return fail("too short for a header");
    NokHeader h;
    memcpy(&h, data, sizeof h);
    if (h.magic != kNokMagic) return fail("not a .nok");
    if (h.version != kNokVersion) return fail("a .nok of another version");
    if (h.file_size != size) return fail("its size is not the header's");
    if ((h.tile_offset & 15) != 0 || h.tile_offset < sizeof(NokHeader) || h.tile_offset > size || h.tile_size > size - h.tile_offset || h.tile_size == 0)
        return fail("its tile runs past the file");
    out->header = h;
    out->tile = data + h.tile_offset;
    out->tile_size = (usize)h.tile_size;
    return true;
}

void nok_write(NokHeader header, const u8* tile, usize tile_size, Array<u8>& out) {
    usize at = (sizeof(NokHeader) + 15) & ~(usize)15, total = (at + tile_size + 15) & ~(usize)15;
    header.magic = kNokMagic;
    header.version = kNokVersion;
    header.file_size = total;
    header.tile_offset = at;
    header.tile_size = tile_size;
    u8* dst = out.push_n((u32)total);
    memset(dst, 0, total);
    memcpy(dst, &header, sizeof header);
    memcpy(dst + at, tile, tile_size);
}

} // namespace kv
