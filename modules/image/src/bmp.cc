// BMP decoding (bmp.h). One pass: the headers, the palette, then the pixels row by row or, for
// RLE, run by run, every read and write checked against its end.
#include "korvid/image/bmp.h"
#include <string.h>

namespace kv {

namespace {

bool bmp_fail(const char** error, const char* why) {
    if (error) *error = why;
    return false;
}

u16 bmp16(const u8* p) { return (u16)(p[0] | (p[1] << 8)); }
u32 bmp32(const u8* p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }

// One channel of a bit-field mask: where it starts and how wide it is, and its value scaled to
// eight bits, rounded down (v * 255 / max, as Pillow scales it). An empty mask gives `none`.
struct BmpField {
    u32 shift = 0, bits = 0;
    u8 get(u32 v, u8 none) const {
        if (!bits) return none;
        u32 x = (v >> shift) & ((bits >= 32) ? 0xffffffffu : ((1u << bits) - 1));
        if (bits == 8) return (u8)x;
        u64 max = (bits >= 32) ? 0xffffffffull : ((1ull << bits) - 1);
        return (u8)(((u64)x * 255) / max);
    }
};

bool field_of(u32 mask, BmpField& f) {
    f = BmpField{};
    if (!mask) return true;
    while (!(mask & 1)) { mask >>= 1; ++f.shift; }
    while (mask & 1) { mask >>= 1; ++f.bits; }
    return mask == 0; // the bits of a mask are one run
}

enum : u32 { BiRgb = 0, BiRle8 = 1, BiRle4 = 2, BiBitfields = 3, BiAlphaBitfields = 6 };

} // namespace

bool bmp_decode(const void* data, usize size, const BmpOptions& opt, Allocator* pixels, BmpImage& out, const char** error) {
    const u8* p = (const u8*)data;
    if (!p || size < 14 + 12 || p[0] != 'B' || p[1] != 'M') return bmp_fail(error, "not a BMP");
    u32 data_at = bmp32(p + 10);
    u32 hdr = bmp32(p + 14);
    if (hdr != 12 && hdr != 40 && hdr != 52 && hdr != 56 && hdr != 64 && hdr != 108 && hdr != 124)
        return bmp_fail(error, "an unknown header size");
    if (14 + (usize)hdr > size) return bmp_fail(error, "the header runs past the end");
    const u8* h = p + 14;
    i64 w = 0, ht = 0;
    u32 planes = 0, bits = 0, comp = BiRgb, colors = 0;
    if (hdr == 12) {
        w = bmp16(h + 4); ht = bmp16(h + 6); planes = bmp16(h + 8); bits = bmp16(h + 10);
    } else {
        w = (i32)bmp32(h + 4); ht = (i32)bmp32(h + 8); planes = bmp16(h + 12); bits = bmp16(h + 14);
        comp = bmp32(h + 16); colors = bmp32(h + 32);
        if (hdr == 64 && comp >= 3) return bmp_fail(error, "OS/2's Huffman and RLE24 are not supported");
    }
    if (planes != 1) return bmp_fail(error, "planes other than 1");
    if (bits != 1 && bits != 4 && bits != 8 && bits != 16 && bits != 24 && bits != 32) return bmp_fail(error, "an unsupported depth");
    bool top_down = ht < 0;
    if (top_down) ht = -ht;
    if (w <= 0 || ht <= 0 || w > (1 << 24) || ht > (1 << 24)) return bmp_fail(error, "unsupported size");
    if ((u64)w * (u64)ht > opt.max_pixels) return bmp_fail(error, "too large");
    u32 W = (u32)w, H = (u32)ht;
    bool rle = comp == BiRle8 || comp == BiRle4;
    if (comp == BiRle8 && bits != 8) return bmp_fail(error, "RLE8 at a depth other than 8");
    if (comp == BiRle4 && bits != 4) return bmp_fail(error, "RLE4 at a depth other than 4");
    if ((comp == BiBitfields || comp == BiAlphaBitfields) && bits != 16 && bits != 32) return bmp_fail(error, "bit fields at a depth other than 16 or 32");
    if (comp != BiRgb && !rle && comp != BiBitfields && comp != BiAlphaBitfields) return bmp_fail(error, "an unsupported compression");
    if (rle && top_down) return bmp_fail(error, "a top-down RLE image");

    // The masks: in the header from V2 on, else after a 40-byte header for bit fields.
    usize after = 14 + (usize)hdr;
    u32 mr = 0, mg = 0, mb = 0, ma = 0;
    if (comp == BiBitfields || comp == BiAlphaBitfields) {
        if (hdr >= 52) {
            mr = bmp32(h + 40); mg = bmp32(h + 44); mb = bmp32(h + 48);
            if (hdr >= 56) ma = bmp32(h + 52);
        } else {
            usize n = comp == BiAlphaBitfields ? 16 : 12;
            if (after + n > size) return bmp_fail(error, "the masks run past the end");
            mr = bmp32(p + after); mg = bmp32(p + after + 4); mb = bmp32(p + after + 8);
            if (comp == BiAlphaBitfields) ma = bmp32(p + after + 12);
            after += n;
        }
    } else if (bits == 16) {
        mr = 0x7c00; mg = 0x03e0; mb = 0x001f;
    } else if (bits == 32) {
        mr = 0x00ff0000; mg = 0x0000ff00; mb = 0x000000ff; // the fourth byte unused, as Windows reads it
    }
    BmpField fr, fg, fb, fa;
    if (!field_of(mr, fr) || !field_of(mg, fg) || !field_of(mb, fb) || !field_of(ma, fa)) return bmp_fail(error, "a mask whose bits are not one run");

    // The palette.
    BmpImage img;
    img.bits = bits;
    if (bits <= 8) {
        u32 most = 1u << bits;
        u32 n = colors ? colors : most;
        if (n > most) return bmp_fail(error, "a palette larger than its depth allows");
        usize entry = hdr == 12 ? 3 : 4;
        if (after + (usize)n * entry > size) return bmp_fail(error, "the palette runs past the end");
        for (u32 i = 0; i < n; ++i) {
            const u8* e = p + after + (usize)i * entry;
            img.palette[i * 4 + 0] = e[2]; img.palette[i * 4 + 1] = e[1]; img.palette[i * 4 + 2] = e[0]; img.palette[i * 4 + 3] = 255;
        }
        img.palette_count = n;
    }
    if (data_at >= size) return bmp_fail(error, "the pixel data begins past the end");

    usize stride = (((usize)W * bits + 31) / 32) * 4;
    usize row_bytes = ((usize)W * bits + 7) / 8;
    if (!rle) {
        usize need = stride * (H - 1) + row_bytes; // the last row's padding may be missing
        if (need > size - data_at) return bmp_fail(error, "the pixel data runs past the end");
    }

    Allocator* a = pixels ? pixels : mem_general();
    usize n_px = (usize)W * H;
    u8* rgba = (u8*)alloc_in(a, n_px * 4);
    if (!rgba) return bmp_fail(error, "out of memory");
    bool want_index = opt.indexes && bits <= 8;
    u8* index = nullptr;
    if (want_index) {
        index = (u8*)alloc_in(a, n_px);
        if (!index) { free_in(a, rgba, n_px * 4); return bmp_fail(error, "out of memory"); }
    }
    u32 clipped = 0; // RLE runs clipped at their row's end (KR59)
    auto give_up = [&](const char* why) {
        free_in(a, rgba, n_px * 4);
        if (index) free_in(a, index, n_px);
        return bmp_fail(error, why);
    };
    // A palette pixel: an index past the palette is black, as Windows draws it; its index kept.
    auto put_index = [&](u32 x, u32 y, u32 v) {
        usize at = (usize)y * W + x;
        u8* d = rgba + at * 4;
        if (v < img.palette_count) memcpy(d, img.palette + v * 4, 4);
        else { d[0] = d[1] = d[2] = 0; d[3] = 255; }
        if (index) index[at] = (u8)v;
    };

    if (!rle) {
        const u8* src = p + data_at;
        for (u32 r = 0; r < H; ++r) {
            const u8* row = src + stride * r;
            u32 y = top_down ? r : H - 1 - r;
            u8* d = rgba + (usize)y * W * 4;
            switch (bits) {
            case 1: case 4: case 8: {
                u32 per = 8 / bits, mask = (1u << bits) - 1;
                for (u32 x = 0; x < W; ++x) {
                    u32 byte = row[x / per];
                    u32 v = (byte >> (8 - bits * (x % per + 1))) & mask;
                    put_index(x, y, v);
                }
                break;
            }
            case 24:
                for (u32 x = 0; x < W; ++x) { d[x * 4] = row[x * 3 + 2]; d[x * 4 + 1] = row[x * 3 + 1]; d[x * 4 + 2] = row[x * 3]; d[x * 4 + 3] = 255; }
                break;
            default: // 16 and 32, by their masks
                for (u32 x = 0; x < W; ++x) {
                    u32 v = bits == 16 ? bmp16(row + x * 2) : bmp32(row + x * 4);
                    d[x * 4] = fr.get(v, 0); d[x * 4 + 1] = fg.get(v, 0); d[x * 4 + 2] = fb.get(v, 0); d[x * 4 + 3] = fa.get(v, 255);
                }
                break;
            }
        }
    } else {
        // RLE: bottom-up. Every pixel starts as index 0; a delta or an early end leaves it so.
        for (u32 y = 0; y < H; ++y) for (u32 x = 0; x < W; ++x) put_index(x, y, 0);
        const u8* s = p + data_at;
        const u8* end = p + size;
        u32 x = 0, row = 0; // row counts up from the bottom; x never passes W
        bool done = false;
        while (!done) {
            if (end - s < 2) return give_up("the RLE data ends without an end of image");
            u32 count = s[0], value = s[1];
            s += 2;
            if (count) { // an encoded run
                if (row >= H) return give_up("an RLE run past the image");
                // Past its row: clipped at the row's end, as Windows draws it (KR59).
                u32 keep = count;
                if (x + count > W) { keep = W - x; ++clipped; }
                for (u32 i = 0; i < keep; ++i) {
                    u32 v = comp == BiRle8 ? value : (i & 1 ? value & 15 : value >> 4);
                    put_index(x + i, H - 1 - row, v);
                }
                x += keep;
                continue;
            }
            switch (value) {
            case 0: x = 0; ++row; break;          // end of line
            case 1: done = true; break;           // end of image
            case 2: {                             // a delta
                if (end - s < 2) return give_up("an RLE delta past the end");
                u32 dx = s[0], dy = s[1];
                s += 2;
                if (x + dx > W || row + dy > H) return give_up("an RLE delta past the image");
                x += dx; row += dy;
                break;
            }
            default: {                            // an absolute run of `value` pixels, padded to a word
                u32 n = value;
                usize bytes = comp == BiRle8 ? n : (n + 1) / 2;
                usize padded = (bytes + 1) & ~(usize)1;
                if ((usize)(end - s) < bytes) return give_up("an RLE run past the end");
                if (row >= H) return give_up("an RLE run past the image");
                u32 keep = n; // past its row: its bytes read, the pixels past the row's end dropped
                if (x + n > W) { keep = W - x; ++clipped; }
                for (u32 i = 0; i < keep; ++i) {
                    u32 v = comp == BiRle8 ? s[i] : (i & 1 ? s[i / 2] & 15 : s[i / 2] >> 4);
                    put_index(x + i, H - 1 - row, v);
                }
                x += keep;
                s += (usize)(end - s) < padded ? bytes : padded; // the last run's pad may be missing
                break;
            }
            }
            if (row > H) return give_up("an RLE run past the image");
        }
    }

    img.width = W;
    img.height = H;
    img.clipped_runs = clipped;
    img.rgba = rgba;
    img.index = index;
    out = img;
    return true;
}

} // namespace kv
