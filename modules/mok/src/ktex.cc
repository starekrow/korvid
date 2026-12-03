// The texture format and its mip levels (korvid/mok/ktex.h).
#include "korvid/mok/ktex.h"
#include "korvid/math/scalar.h"
#include <string.h>

namespace kv {

namespace {

usize ktex_align16(usize n) { return (n + 15) & ~(usize)15; }

// sRGB byte to linear and back, with kv's pow: the same numbers everywhere.
struct SrgbTables {
    f32 decode[256];
    bool made = false;
};

const SrgbTables& srgb() {
    static SrgbTables t;
    if (!t.made) {
        for (u32 i = 0; i < 256; ++i) {
            f64 c = (f64)i / 255.0;
            t.decode[i] = (f32)(c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4));
        }
        t.made = true;
    }
    return t;
}

u8 encode(f32 lin) {
    if (!(lin > 0.0f)) return 0;
    if (lin >= 1.0f) return 255;
    f64 c = lin <= 0.0031308f ? (f64)lin * 12.92 : 1.055 * pow((f64)lin, 1.0 / 2.4) - 0.055;
    i32 v = (i32)(c * 255.0 + 0.5);
    return (u8)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// One level from the one before: each texel the mean of the 2 x 2 under it, the last row or
// column taken twice where the size is odd.
void halve(const u8* src, u32 sw, u32 sh, u8* dst, u32 dw, u32 dh, bool color) {
    const SrgbTables& t = srgb();
    for (u32 y = 0; y < dh; ++y)
        for (u32 x = 0; x < dw; ++x) {
            u32 x0 = x * 2 < sw ? x * 2 : sw - 1, x1 = x * 2 + 1 < sw ? x * 2 + 1 : sw - 1;
            u32 y0 = y * 2 < sh ? y * 2 : sh - 1, y1 = y * 2 + 1 < sh ? y * 2 + 1 : sh - 1;
            const u8* p[4] = {src + ((usize)y0 * sw + x0) * 4, src + ((usize)y0 * sw + x1) * 4, src + ((usize)y1 * sw + x0) * 4,
                              src + ((usize)y1 * sw + x1) * 4};
            u8* d = dst + ((usize)y * dw + x) * 4;
            for (u32 k = 0; k < 4; ++k) {
                if (color && k < 3) {
                    f32 s = (t.decode[p[0][k]] + t.decode[p[1][k]]) + (t.decode[p[2][k]] + t.decode[p[3][k]]);
                    d[k] = encode(s * 0.25f);
                } else {
                    u32 s = (u32)p[0][k] + p[1][k] + p[2][k] + p[3][k];
                    d[k] = (u8)((s + 2) / 4);
                }
            }
        }
}

} // namespace

void ktex_make(const u8* rgba, u32 width, u32 height, KtexFormat format, bool mips, Array<u8>& out) {
    u32 levels = 1;
    if (mips) for (u32 w = width, h = height; (w > 1 || h > 1) && levels < kKtexMaxLevels; ++levels) { w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1; }
    KtexLevel table[kKtexMaxLevels] = {};
    usize at = ktex_align16(sizeof(KtexHeader) + levels * sizeof(KtexLevel));
    for (u32 i = 0, w = width, h = height; i < levels; ++i) {
        table[i] = KtexLevel{w, h, (u64)at, (u64)w * h * 4};
        at = ktex_align16(at + (usize)w * h * 4);
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    usize start = out.len;
    u8* dst = out.push_n((u32)at);
    memset(dst, 0, at);
    KtexHeader hd{kKtexMagic, kKtexVersion, width, height, levels, (u32)format, {0, 0}};
    memcpy(dst, &hd, sizeof hd);
    memcpy(dst + sizeof hd, table, sizeof(KtexLevel) * levels);
    memcpy(dst + table[0].offset, rgba, (usize)table[0].size);
    for (u32 i = 1; i < levels; ++i) {
        u8* base = out.data + start; // stable: nothing is pushed in the loop
        halve(base + table[i - 1].offset, table[i - 1].width, table[i - 1].height, base + table[i].offset, table[i].width, table[i].height,
              format == KtexFormat::RGBA8_SRGB);
    }
}

bool ktex_read(const u8* data, usize size, KtexView* out, const char** why) {
    auto no = [&](const char* text) { if (why) *why = text; return false; };
    *out = KtexView{};
    if (size < sizeof(KtexHeader)) return no("too short for a header");
    KtexHeader h;
    memcpy(&h, data, sizeof h);
    if (h.magic != kKtexMagic) return no("not a .ktex");
    if (h.version != kKtexVersion) return no("a .ktex of another version");
    if (h.format > (u32)KtexFormat::RGBA8_UNORM) return no("an unknown format");
    if (!h.width || !h.height || !h.levels || h.levels > kKtexMaxLevels) return no("its size or levels");
    if (sizeof h + (usize)h.levels * sizeof(KtexLevel) > size) return no("its level table runs past the file");
    out->width = h.width;
    out->height = h.height;
    out->levels = h.levels;
    out->format = (KtexFormat)h.format;
    u32 w = h.width, ht = h.height;
    for (u32 i = 0; i < h.levels; ++i) {
        KtexLevel l;
        memcpy(&l, data + sizeof h + (usize)i * sizeof l, sizeof l);
        if (l.width != w || l.height != ht || l.size != (u64)w * ht * 4) return no("a level's size");
        if (l.offset > size || l.size > size - l.offset) return no("a level runs past the file");
        out->pixels[i] = data + l.offset;
        out->level_width[i] = w;
        out->level_height[i] = ht;
        w = w > 1 ? w / 2 : 1;
        ht = ht > 1 ? ht / 2 : 1;
    }
    return true;
}

} // namespace kv
