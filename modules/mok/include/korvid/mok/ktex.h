// Korvid mok: the texture format, .ktex (docs/PRDs/3D-Slice-2-PRD.md, "The cook"): RGBA8, sRGB
// or linear, with its mip levels, each tightly packed, largest first. A header, a level table,
// the levels 16-aligned. ktex_read checks every bound.
#pragma once
#include "korvid/core/array.h"

namespace kv {

constexpr u32 kKtexMagic   = 0x5845544Bu; // "KTEX"
constexpr u32 kKtexVersion = 1;
constexpr u32 kKtexMaxLevels = 16;

enum class KtexFormat : u32 { RGBA8_SRGB = 0, RGBA8_UNORM = 1 };

struct KtexHeader {
    u32 magic, version;
    u32 width, height;
    u32 levels;
    u32 format;   // KtexFormat
    u32 pad[2];
};

struct KtexLevel {
    u32 width, height;
    u64 offset;   // from the file's start
    u64 size;     // width * height * 4
};

struct KtexView {
    u32        width = 0, height = 0, levels = 0;
    KtexFormat format = KtexFormat::RGBA8_SRGB;
    const u8*  pixels[kKtexMaxLevels] = {};
    u32        level_width[kKtexMaxLevels] = {}, level_height[kKtexMaxLevels] = {};
};

bool ktex_read(const u8* data, usize size, KtexView* out, const char** why);

// The levels of an RGBA8 image down to 1 x 1, each from the one before by a 2 x 2 box (the last
// row or column taken twice where a size is odd). A color image (srgb) is filtered in linear
// light and encoded again; a data image byte by byte; alpha always linear. The same bytes on
// every platform. Appended to `out` as a .ktex.
void ktex_make(const u8* rgba, u32 width, u32 height, KtexFormat format, bool mips, Array<u8>& out);

} // namespace kv
