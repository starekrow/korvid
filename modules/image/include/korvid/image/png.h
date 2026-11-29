// Korvid image: PNG on zlib (the inflate module's), both ways.
//
// Decoding: 8-bit samples, every color type (gray, gray+alpha, RGB, RGBA, palette with or
// without tRNS), and 1, 2 and 4-bit gray and palette; no 16-bit samples, no interlace;
// always produces tightly packed RGBA8, top row first, and for a palette image, when asked,
// its indexes too (a mask that numbers its regions). CRCs are not verified. The PRD
// names libpng; this stands in until it is vendored, and the call does not change.
//
// Encoding: 8-bit RGB or RGBA, one IDAT, every row filtered by whichever of the five
// filters leaves the smallest sum of absolute bytes (the usual heuristic), deflated at
// zlib's best. What it writes, png_decode reads back exactly.
#pragma once
#include "korvid/core/array.h"
#include "korvid/core/memory.h"

namespace kv {

// The largest image png_decode makes by default, in pixels: checked from the header, before
// anything is allocated. 64 Mi pixels, as JPEG's and BMP's.
constexpr u64 KV_PNG_MAX_PIXELS = 64ull << 20;

struct PngImage {
    u32 width  = 0;
    u32 height = 0;
    u8* rgba   = nullptr; // width * height * 4 bytes, from the allocator given; the caller frees it
    u8* index  = nullptr; // a palette image's indexes, width * height bytes, when asked for; the caller frees it too
    u8  palette[256 * 4] = {}; // a palette image's colours, RGBA (tRNS's alpha, else 255), palette_count of them
    u32 palette_count = 0;     // 0 for an image with no palette
};

// Decodes [data, data + size) into `out`, whose pixels come from `pixels` (null: the
// general allocator). Temporaries use the calling thread's scratch and are released
// before return. On failure returns false, allocates nothing, and sets *error to a
// static string naming the reason ("not a PNG", "corrupt image data", "too large", ...).
// `indexes`: a palette image's indexes as well, a byte a pixel (out.index); null for any
// other image. `max_pixels`: the largest image it makes (0: KV_PNG_MAX_PIXELS), checked
// from the header before anything is allocated.
bool png_decode(const void* data, usize size, Allocator* pixels, PngImage& out, const char** error, bool indexes = false,
                u64 max_pixels = 0);

// Encodes `width` x `height` pixels of `channels` bytes each (3: RGB, 4: RGBA), tightly
// packed, top row first, appending the file to `out` (whose allocator it uses). The
// compressor's state and the filtered rows come from the calling thread's scratch and are
// released before return. False, with `out` as it was and *error set, for a size or
// channel count it cannot write.
bool png_encode(const u8* pixels, u32 width, u32 height, u32 channels, Array<u8>& out, const char** error);

} // namespace kv
