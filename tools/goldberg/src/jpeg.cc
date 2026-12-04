// JPEG for the model cook (glTF's base color and emissive images are often JPEG): stb_image
// 2.34 (vendor/stb_image.h, nothings/stb at 6b5799b; public domain or MIT, its end), its JPEG
// reader alone, built without SIMD so its integer IDCT and color conversion give the same bytes
// on every platform.
#include "model_cook.h"
#include "korvid/core/memory.h"
#include <string.h>

#if defined(_MSC_VER)
#pragma warning(push, 0)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wunused-value"
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_NO_SIMD
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_FAILURE_STRINGS
#include "../vendor/stb_image.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#pragma warning(disable: 4505) // stb_image's unused statics, reported at the file's end: this file is compiled alone (module.lua)
#else
#pragma GCC diagnostic pop
#endif

namespace kv {

bool cook_decode_jpeg(const u8* data, usize size, u8** rgba, u32* width, u32* height) {
    int w = 0, h = 0, n = 0;
    stbi_uc* px = stbi_load_from_memory(data, (int)size, &w, &h, &n, 4);
    if (!px || w <= 0 || h <= 0) { if (px) stbi_image_free(px); return false; }
    usize bytes = (usize)w * (usize)h * 4;
    u8* out = (u8*)alloc_in(mem_general(), bytes);
    if (out) memcpy(out, px, bytes);
    stbi_image_free(px);
    if (!out) return false;
    *rgba = out;
    *width = (u32)w;
    *height = (u32)h;
    return true;
}

} // namespace kv
