// Korvid image: one call for any image file the module reads, chosen by its first bytes, never
// by its name: PNG (`\x89PNG`), JPEG (`\xFF\xD8`) and BMP (`BM`). What a texture, a mask or a
// bitmap font loads goes through it, so each reads every format.
#pragma once
#include "korvid/core/memory.h"

namespace kv {

enum class ImageFormat : u8 { Unknown, Png, Jpeg, Bmp };

struct ImageOptions {
    u64  max_pixels = 64ull << 20; // the largest image made, checked from the header before anything is allocated
    bool indexes    = false;       // a palette image's indexes as well (PNG and BMP)
};

struct Image {
    u32 width  = 0;
    u32 height = 0;
    u8* rgba   = nullptr;          // width * height * 4, tightly packed, top row first; the caller frees it
    u8* index  = nullptr;          // a palette image's indexes, when asked for; the caller frees it
    u8  palette[256 * 4] = {};     // a palette image's colours, RGBA
    u32 palette_count = 0;         // 0 for an image with no palette
    ImageFormat format = ImageFormat::Unknown;
};

// The format the bytes begin as: Unknown for anything else.
ImageFormat image_format(const void* data, usize size);
const char* image_format_name(ImageFormat f); // "png", "jpeg", "bmp", "unknown"

// Decodes [data, data + size) by its first bytes into `out`, whose pixels (and indexes) come
// from `pixels` (null: the general allocator). A JPEG is decoded whole, its EXIF orientation
// applied. On failure returns false, allocates nothing, and sets *error to a static string
// ("not an image file this reads", or the decoder's own reason).
bool image_decode(const void* data, usize size, const ImageOptions& opt, Allocator* pixels, Image& out, const char** error);

} // namespace kv
