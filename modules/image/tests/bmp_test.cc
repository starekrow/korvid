// BMP (KR51): every depth, header, row order and RLE form against the pixels its file was
// written from (make_bmp_data.py, checked by Pillow); the palette and the indexes; image_decode
// choosing by the first bytes; each refusal a hostile file can reach; and, as a heavy test, a
// mutation fuzzer over every file (KV_FUZZ_SECONDS; docs/design/heavy-tests.md).
#include "korvid/image/bmp.h"
#include "korvid/image/image.h"
#include "korvid/image/png.h"
#include "korvid/core/test.h"
#include "bmp_data.h"
#include "png_data.h"
#include <string.h>

namespace {

using namespace kv;

struct Case {
    const char* name;
    const unsigned char* data; usize size;
    const unsigned char* rgba;
    const unsigned char* index; // null for an image with no palette
    u32 bits;
};
#define PAL(n, b) {#n, k_bmp_##n, sizeof k_bmp_##n, k_bmp_##n##_rgba, k_bmp_##n##_index, b}
#define TRUE(n, b) {#n, k_bmp_##n, sizeof k_bmp_##n, k_bmp_##n##_rgba, nullptr, b}

const Case k_cases[] = {
    PAL(p1, 1), PAL(p4, 4), PAL(p8, 8), PAL(p8_top, 8), PAL(p8_ten, 8), PAL(core8, 8),
    TRUE(rgb16, 16), TRUE(bf565, 16), TRUE(rgb24, 24), TRUE(rgb24_top, 24), TRUE(rgb32, 32),
    TRUE(v4_argb, 32), TRUE(v5_argb, 32),
    PAL(rle8, 8), PAL(rle4, 4), PAL(rle8_plain, 8), PAL(rle4_plain, 4),
};

void release(BmpImage& img) {
    mem_free(img.rgba);
    mem_free(img.index);
    img.rgba = img.index = nullptr;
}

// A copy of one file to break: `at` set to `v`, or cut to `cut` bytes.
struct Broken {
    unsigned char b[2048];
    usize n;
    Broken(const unsigned char* d, usize size) { n = size < sizeof b ? size : sizeof b; memcpy(b, d, n); }
    Broken& set32(usize at, u32 v) { b[at] = (u8)v; b[at + 1] = (u8)(v >> 8); b[at + 2] = (u8)(v >> 16); b[at + 3] = (u8)(v >> 24); return *this; }
    Broken& set16(usize at, u32 v) { b[at] = (u8)v; b[at + 1] = (u8)(v >> 8); return *this; }
    Broken& set(usize at, u8 v) { b[at] = v; return *this; }
    Broken& cut(usize to) { n = to; return *this; }
};

// Decoded with `clipped` runs clipped at their row's end (KR59), the bottom row's indexes
// these, and every other row the file's own (`whole`'s indexes).
bool clipped_to(const Broken& f, u32 clipped, const u8 bottom[7], const u8* whole) {
    BmpOptions o;
    o.indexes = true;
    BmpImage img;
    const char* why = nullptr;
    if (!bmp_decode(f.b, f.n, o, nullptr, img, &why)) { KV_WARN("test", "bmp refused: %s", why); return false; }
    bool ok = img.width == 7 && img.height == 5 && img.clipped_runs == clipped &&
              memcmp(img.index + 4 * 7, bottom, 7) == 0 && memcmp(img.index, whole, 4 * 7) == 0;
    release(img);
    return ok;
}

// Refused, with this reason, and nothing allocated.
bool refused(const Broken& f, const char* reason, u64 max_pixels = 64ull << 20) {
    BmpOptions o;
    o.max_pixels = max_pixels;
    o.indexes = true;
    BmpImage img;
    const char* why = nullptr;
    bool ok = bmp_decode(f.b, f.n, o, nullptr, img, &why);
    if (ok) { release(img); return false; }
    if (img.rgba || img.index || !why) return false;
    if (strcmp(why, reason) != 0) { KV_WARN("test", "bmp refused '%s', not '%s'", why, reason); return false; }
    return true;
}

} // namespace

void test_bmp(kv::TestCtx& c) {
    using namespace kv;
    c.begin("bmp");

    // Each file to its pixels, top row first, and a palette image's indexes and palette.
    for (const Case& k : k_cases) {
        BmpOptions o;
        o.indexes = true;
        BmpImage img;
        const char* why = nullptr;
        bool ok = bmp_decode(k.data, k.size, o, nullptr, img, &why);
        if (!ok) KV_WARN("test", "bmp %s: %s", k.name, why);
        KV_CHECK(c, ok && img.width == 7 && img.height == 5 && img.bits == k.bits);
        bool same = ok && memcmp(img.rgba, k.rgba, 7 * 5 * 4) == 0;
        if (ok && !same) KV_WARN("test", "bmp %s: pixels differ", k.name);
        KV_CHECK(c, same);
        if (k.index) {
            KV_CHECK(c, ok && img.index && memcmp(img.index, k.index, 7 * 5) == 0);
            KV_CHECK(c, ok && img.palette_count > 0 && img.palette_count <= (1u << k.bits));
            // The palette is the pixels' colours: index 0's pixel is palette entry 0.
            for (u32 i = 0; ok && i < 7 * 5; ++i)
                if (img.index[i] < img.palette_count && memcmp(img.palette + img.index[i] * 4, img.rgba + i * 4, 4) != 0) { KV_CHECK(c, false); break; }
        } else {
            KV_CHECK(c, ok && !img.index && img.palette_count == 0);
        }
        release(img);
    }
    // Without asking, no indexes, but the palette still.
    {
        BmpImage img;
        const char* why = nullptr;
        KV_CHECK(c, bmp_decode(k_bmp_p8, sizeof k_bmp_p8, BmpOptions{}, nullptr, img, &why) && !img.index && img.palette_count == 256);
        release(img);
    }

    // image_decode by the first bytes: a BMP, a PNG with its palette, and neither.
    {
        ImageOptions o;
        o.indexes = true;
        Image img;
        const char* why = nullptr;
        KV_CHECK(c, image_decode(k_bmp_p4, sizeof k_bmp_p4, o, nullptr, img, &why) && img.format == ImageFormat::Bmp);
        KV_CHECK(c, img.index && img.palette_count == 16 && memcmp(img.rgba, k_bmp_p4_rgba, sizeof k_bmp_p4_rgba) == 0);
        mem_free(img.rgba); mem_free(img.index);
        KV_CHECK(c, image_decode(k_png_pal4, sizeof k_png_pal4, o, nullptr, img, &why) && img.format == ImageFormat::Png);
        KV_CHECK(c, img.index && img.palette_count == 16 && img.palette[3] == 0 && img.palette[1 * 4 + 3] == 255); // tRNS's alpha, for entry 0 alone
        KV_CHECK(c, memcmp(img.rgba, k_png_pal4_rgba, sizeof k_png_pal4_rgba) == 0);
        mem_free(img.rgba); mem_free(img.index);
        const unsigned char gif[] = {'G', 'I', 'F', '8', '9', 'a', 0, 0};
        KV_CHECK(c, !image_decode(gif, sizeof gif, o, nullptr, img, &why) && !strcmp(why, "not an image file this reads") && !img.rgba);
        KV_CHECK(c, image_format(k_bmp_rgb24, sizeof k_bmp_rgb24) == ImageFormat::Bmp && !strcmp(image_format_name(ImageFormat::Bmp), "bmp"));
        // The cap reaches each decoder: a 7 x 5 image past a cap of 34 pixels.
        o.max_pixels = 34;
        KV_CHECK(c, !image_decode(k_bmp_p8, sizeof k_bmp_p8, o, nullptr, img, &why) && !strcmp(why, "too large"));
        KV_CHECK(c, !image_decode(k_png_filters, sizeof k_png_filters, ImageOptions{19, false}, nullptr, img, &why) && !strcmp(why, "too large"));
    }

    // Each refusal a hostile file can reach. Offsets: the file header is 14 bytes; the
    // 40-byte header's width at 18, height at 22, planes at 26, depth at 28, compression at 30,
    // colours used at 46; p8's palette at 54, its pixels at 1078.
    const usize size8 = sizeof k_bmp_p8;
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set(0, 'X'), "not a BMP"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).cut(20), "not a BMP"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set32(14, 41), "an unknown header size"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).cut(40), "the header runs past the end"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set16(26, 2), "planes other than 1"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set16(28, 2), "an unsupported depth"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set32(18, 0), "unsupported size"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set32(18, 0xffffffffu), "unsupported size"));    // a negative width
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set32(22, 0x80000000u), "unsupported size"));    // INT_MIN rows
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set32(18, 1u << 16).set32(22, 1u << 16), "too large")); // 4 Gi pixels, from a header
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8), "too large", 34));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set32(30, 7), "an unsupported compression"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set32(30, 2), "RLE4 at a depth other than 4"));
    KV_CHECK(c, refused(Broken(k_bmp_p4, sizeof k_bmp_p4).set32(30, 1), "RLE8 at a depth other than 8"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set32(30, 3), "bit fields at a depth other than 16 or 32"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set32(46, 257), "a palette larger than its depth allows"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).cut(600), "the palette runs past the end"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set32(10, (u32)size8 + 4), "the pixel data begins past the end"));
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).cut(1078 + 8 * 4 + 6), "the pixel data runs past the end")); // a row short
    {   // The last row's padding may be missing: cut to one byte short of its stride.
        Broken f(k_bmp_p8, size8);
        f.cut(size8 - 1);
        BmpImage img;
        const char* why = nullptr;
        KV_CHECK(c, bmp_decode(f.b, f.n, BmpOptions{}, nullptr, img, &why) && memcmp(img.rgba, k_bmp_p8_rgba, sizeof k_bmp_p8_rgba) == 0);
        release(img);
    }
    KV_CHECK(c, refused(Broken(k_bmp_bf565, sizeof k_bmp_bf565).set32(54, 0xf00f), "a mask whose bits are not one run"));
    KV_CHECK(c, refused(Broken(k_bmp_bf565, sizeof k_bmp_bf565).cut(60), "the masks run past the end"));
    // RLE: a run past the image, a delta out of it, a top-down RLE image, an end
    // missing. rle8's data begins at 1078: an encoded run (4, 5), then an absolute run of 3.
    const usize rle_at = 1078, rle_size = sizeof k_bmp_rle8;
    // A run past its row is clipped at the row's end, and the decode goes on (KR59): an encoded
    // run of 8 in a 7-wide row, which leaves the absolute run after it no room; an absolute run
    // of 4 after 4, its fourth byte (the old padding) read and dropped; RLE4's run of 6, then
    // its odd absolute run of 3 cut to 1.
    {
        const u8 eight[7] = {5, 5, 5, 5, 5, 5, 5}, four[7] = {5, 5, 5, 5, 1, 2, 3}, six4[7] = {5, 9, 5, 9, 5, 9, 1};
        KV_CHECK(c, clipped_to(Broken(k_bmp_rle8, rle_size).set(rle_at, 8), 2, eight, k_bmp_rle8_index));
        KV_CHECK(c, clipped_to(Broken(k_bmp_rle8, rle_size).set(rle_at + 3, 4), 1, four, k_bmp_rle8_index));
        KV_CHECK(c, clipped_to(Broken(k_bmp_rle4, sizeof k_bmp_rle4).set(118, 6), 1, six4, k_bmp_rle4_index));
        BmpImage img;
        const char* why = nullptr;
        KV_CHECK(c, bmp_decode(k_bmp_rle8, rle_size, BmpOptions{}, nullptr, img, &why) && img.clipped_runs == 0);
        release(img);
    }
    KV_CHECK(c, refused(Broken(k_bmp_rle8, rle_size).set(rle_at + 12, 9), "an RLE delta past the image")); // dx 9 of a 7-wide row
    KV_CHECK(c, refused(Broken(k_bmp_rle8, rle_size).set(rle_at + 13, 9), "an RLE delta past the image")); // dy 9 of 5 rows
    KV_CHECK(c, refused(Broken(k_bmp_rle8, rle_size).set32(22, (u32)-5), "a top-down RLE image"));
    KV_CHECK(c, refused(Broken(k_bmp_rle8, rle_size).cut(rle_size - 2), "the RLE data ends without an end of image"));
    {   // Ends of line past the last row, then a run: past the image.
        Broken f(k_bmp_rle8, rle_size);
        usize at = rle_at;
        for (u32 i = 0; i < 6; ++i) { f.set(at++, 0); f.set(at++, 0); }
        f.set(at++, 2); f.set(at++, 9);
        f.cut(at);
        KV_CHECK(c, refused(f, "an RLE run past the image"));
    }
    KV_CHECK(c, refused(Broken(k_bmp_p8, size8).set32(14, 64).set32(30, 3), "OS/2's Huffman and RLE24 are not supported"));

    // The mutation fuzzer, a heavy test: every file with bytes set, flipped, inserted and cut.
    // Nothing may read or write out of bounds (run it under --sanitize address,undefined); each
    // decode fails with a reason or gives an image of the size it says.
    TestFuzz f("bmp");
    u32 decoded = 0, refusals = 0;
    static unsigned char buf[2048 + 64];
    while (f.more()) {
        const Case& k = k_cases[f.below(KV_COUNTOF(k_cases))];
        usize n = k.size;
        memcpy(buf, k.data, n);
        for (u32 e = 0, edits = 1 + f.below(6); e < edits; ++e) {
            u32 what = f.below(5), at = f.below((u32)n);
            if (f.below(2)) at = f.below(n < 54 ? (u32)n : 54); // the headers more often than their share
            if (what == 0) buf[at] = (unsigned char)f.next();
            else if (what == 1) buf[at] ^= (unsigned char)(1u << f.below(8));
            else if (what == 2 && n + 1 < sizeof buf) { memmove(buf + at + 1, buf + at, n - at); buf[at] = (unsigned char)f.next(); ++n; }
            else if (what == 3) { static const u8 v[] = {0, 1, 2, 0x7f, 0x80, 0xff}; buf[at] = v[f.below(6)]; }
            else n = at > 2 ? at : n;
        }
        BmpOptions o;
        o.indexes = f.below(2) != 0;
        o.max_pixels = 1u << 20;
        BmpImage img;
        const char* why = nullptr;
        if (bmp_decode(buf, n, o, nullptr, img, &why)) {
            ++decoded;
            u64 sum = 0;
            for (usize i = 0; i < (usize)img.width * img.height * 4; i += 61) sum += img.rgba[i];
            (void)sum;
            release(img);
        } else {
            ++refusals;
            KV_CHECK(c, why && why[0] && !img.rgba);
        }
    }
    if (f.on) {
        KV_INFO("test", "bmp fuzz: %u mutated files, %u decoded, %u refused", decoded + refusals, decoded, refusals);
        KV_CHECK(c, decoded > 0 && refusals > 0);
    }
}

// PNG's own mutation fuzzer, a heavy test as BMP's: PNG had none before slice 16.
void test_png_fuzz(kv::TestCtx& c) {
    using namespace kv;
    c.begin("png fuzz");
    struct P { const unsigned char* d; usize n; };
    const P files[] = {{k_png_filters, sizeof k_png_filters}, {k_png_pal4, sizeof k_png_pal4}, {k_png_gray2, sizeof k_png_gray2}};
    TestFuzz f("png");
    u32 decoded = 0, refusals = 0;
    static unsigned char buf[1024];
    while (f.more()) {
        const P& k = files[f.below(KV_COUNTOF(files))];
        usize n = k.n;
        memcpy(buf, k.d, n);
        for (u32 e = 0, edits = 1 + f.below(6); e < edits; ++e) {
            u32 what = f.below(4), at = f.below((u32)n);
            if (what == 0) buf[at] = (unsigned char)f.next();
            else if (what == 1) buf[at] ^= (unsigned char)(1u << f.below(8));
            else if (what == 2 && n + 1 < sizeof buf) { memmove(buf + at + 1, buf + at, n - at); buf[at] = (unsigned char)f.next(); ++n; }
            else n = at > 8 ? at : n;
        }
        PngImage img;
        const char* why = nullptr;
        if (png_decode(buf, n, nullptr, img, &why, f.below(2) != 0, 1u << 20)) {
            ++decoded;
            mem_free(img.rgba); mem_free(img.index);
        } else {
            ++refusals;
            KV_CHECK(c, why && why[0] && !img.rgba);
        }
    }
    if (f.on) {
        KV_INFO("test", "png fuzz: %u mutated files, %u decoded, %u refused", decoded + refusals, decoded, refusals);
        KV_CHECK(c, decoded > 0 && refusals > 0);
    }
}
