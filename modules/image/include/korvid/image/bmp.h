// Korvid image: BMP decoded (KR51), as Windows and every skin format of its era write it.
//
// Headers: BITMAPCOREHEADER (OS/2 1.x, 12 bytes), BITMAPINFOHEADER (40) and its later forms
// (52, 56, the V4's 108 and the V5's 124, read for their masks), and OS/2 2.x's 64-byte header
// read as the 40 it begins with. Depths 1, 4, 8, 16, 24 and 32 bits; BI_RGB, BI_BITFIELDS and
// BI_ALPHABITFIELDS; rows bottom-up or top-down; RLE8 and RLE4 with their deltas and their
// ends of line and of image. Not taken: JPEG or PNG inside a BMP, OS/2's Huffman and RLE24,
// and colour profiles (a V5's profile is skipped; its pixels are read as sRGB).
//
// Produces tightly packed RGBA8, top row first. A palette image (1, 4 or 8 bits) also gives
// its palette and, when asked, its indexes, as png_decode gives them (a mask that numbers its
// regions, KR33). Alpha is 255 except where a mask gives one: a 32-bit BI_RGB file's fourth
// byte is unused, as Windows reads it. A pixel an RLE delta or early end skips is index 0.
//
// A hostile file: the size is checked against `max_pixels` before anything is allocated, a
// palette larger than its depth allows is refused, the pixel data must begin inside the file
// and its rows end inside it (the last row's padding may be missing), and an RLE run or delta
// past its row or past the image is an error, not a write.
#pragma once
#include "korvid/core/memory.h"

namespace kv {

struct BmpOptions {
    u64  max_pixels = 64ull << 20; // the largest image it makes, checked from the header
    bool indexes    = false;       // a palette image's indexes as well (BmpImage::index)
};

struct BmpImage {
    u32 width  = 0;
    u32 height = 0;
    u8* rgba   = nullptr;          // width * height * 4 bytes, from the allocator given; the caller frees it
    u8* index  = nullptr;          // a palette image's indexes, width * height bytes, when asked; the caller frees it
    u8  palette[256 * 4] = {};     // a palette image's colours, RGBA (alpha 255)
    u32 palette_count = 0;         // 0 for an image with no palette
    u32 bits   = 0;                // the file's depth: 1, 4, 8, 16, 24 or 32
    // RLE runs, encoded or absolute, that went past their row's end and were clipped there,
    // as Windows draws them (the run does not wrap to the next row). A run past the image's
    // last row is still an error.
    u32 clipped_runs = 0;
};

// Decodes [data, data + size) into `out`, whose pixels come from `pixels` (null: the general
// allocator). On failure returns false, allocates nothing, and sets *error to a static
// string naming the reason ("not a BMP", "too large", "an RLE run past its row", ...).
bool bmp_decode(const void* data, usize size, const BmpOptions& opt, Allocator* pixels, BmpImage& out, const char** error);

} // namespace kv
