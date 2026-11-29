// image_decode (image.h): the first bytes choose the decoder.
#include "korvid/image/image.h"
#include "korvid/image/bmp.h"
#include "korvid/image/jpeg.h"
#include "korvid/image/png.h"
#include <string.h>

namespace kv {

ImageFormat image_format(const void* data, usize size) {
    const u8* p = (const u8*)data;
    if (!p) return ImageFormat::Unknown;
    if (size >= 8 && memcmp(p, "\x89PNG\r\n\x1a\n", 8) == 0) return ImageFormat::Png;
    if (size >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) return ImageFormat::Jpeg;
    if (size >= 2 && p[0] == 'B' && p[1] == 'M') return ImageFormat::Bmp;
    return ImageFormat::Unknown;
}

const char* image_format_name(ImageFormat f) {
    switch (f) {
    case ImageFormat::Png:  return "png";
    case ImageFormat::Jpeg: return "jpeg";
    case ImageFormat::Bmp:  return "bmp";
    default:                return "unknown";
    }
}

bool image_decode(const void* data, usize size, const ImageOptions& opt, Allocator* pixels, Image& out, const char** error) {
    out = Image{};
    ImageFormat f = image_format(data, size);
    switch (f) {
    case ImageFormat::Png: {
        PngImage img;
        if (!png_decode(data, size, pixels, img, error, opt.indexes, opt.max_pixels)) return false;
        out.width = img.width; out.height = img.height; out.rgba = img.rgba; out.index = img.index;
        memcpy(out.palette, img.palette, sizeof out.palette);
        out.palette_count = img.palette_count;
        break;
    }
    case ImageFormat::Jpeg: {
        JpegOptions o;
        o.max_pixels = opt.max_pixels;
        JpegImage img;
        if (!jpeg_decode(data, size, o, pixels, img, error)) return false;
        out.width = img.width; out.height = img.height; out.rgba = img.rgba;
        break;
    }
    case ImageFormat::Bmp: {
        BmpOptions o;
        o.max_pixels = opt.max_pixels;
        o.indexes = opt.indexes;
        BmpImage img;
        if (!bmp_decode(data, size, o, pixels, img, error)) return false;
        out.width = img.width; out.height = img.height; out.rgba = img.rgba; out.index = img.index;
        memcpy(out.palette, img.palette, sizeof out.palette);
        out.palette_count = img.palette_count;
        break;
    }
    default:
        if (error) *error = "not an image file this reads";
        return false;
    }
    out.format = f;
    return true;
}

} // namespace kv
