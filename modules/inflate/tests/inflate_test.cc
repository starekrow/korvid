// The three framings against Python's zlib; stored blocks; an empty stream; every way to
// fail (a cut stream, a small buffer, flipped bits, a bad header, a bad checksum); the
// streaming form fed one byte at a time and in pieces; CRC-32's check value.
#include "korvid/inflate/inflate.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"
#include "streams.h"
#include <string.h>

namespace {

using namespace kv;

constexpr usize kPlainLen = 40 * 35 * 2 + 3000;
u8 g_plain[kPlainLen];

void test_plain() {
    usize at = 0;
    const char* s = "Korvid inflates what deflate made. ";
    for (u32 i = 0; i < 40; ++i) { memcpy(g_plain + at, s, 35); at += 35; }
    u32 x = 7;
    for (u32 i = 0; i < 3000; ++i) { x = (x * 1103515245u + 12345u) & 0x7FFFFFFFu; g_plain[at++] = (u8)((x >> 16) & 255); }
    for (u32 i = 0; i < 40; ++i) { memcpy(g_plain + at, s, 35); at += 35; }
}

u8 g_out[kPlainLen + 64];

// ---- the windowed stream ----------------------------------------------------------------

// A stream through the window in pieces of `piece` bytes into calls of `cap` bytes of
// room; the result of the last call, and what came out in `out`.
struct WinRun {
    InflateResult result = InflateResult::Corrupt;
    usize produced = 0, consumed = 0;
};

WinRun win_run(InflateWindow& s, InflateFraming f, const u8* src, usize n, usize piece, usize cap, u8* out, usize out_cap) {
    inflate_window_init(s, f);
    WinRun w;
    usize at = 0;
    for (;;) {
        usize len = n - at < piece ? n - at : piece;
        bool more = at + len < n;
        InflateOut r = inflate_window(s, src + at, len, out + w.produced, out_cap - w.produced < cap ? out_cap - w.produced : cap, more);
        at += r.consumed;
        w.produced += r.produced;
        w.result = r.result;
        if (r.result == InflateResult::Overflow) {
            if (w.produced == out_cap) break; // the caller's buffer is full
            continue;
        }
        if (r.result == InflateResult::Truncated && more) continue;
        break;
    }
    w.consumed = at;
    return w;
}

// The plain text a large stream is made of: runs a window apart and more, so the decoder's
// copies cross the window's wrap.
u8* big_plain(usize n) {
    u8* p = (u8*)alloc_in(mem_general(), n, 8);
    KV_TEST_HAVE(p);
    u32 x = 1;
    for (usize i = 0; i < n; ++i) {
        x = x * 1103515245u + 12345u;
        if (i >= 40000 && (x >> 28) < 12) p[i] = p[i - 40000 + (x >> 20) % 1000]; // far back, past the window
        else p[i] = (u8)("korvid window "[(i * 7 + (x >> 29)) % 14]);
    }
    return p;
}

// A gzip member around raw deflate (from deflate_zlib, the zlib header and Adler-32 cut).
usize gzip_wrap(const u8* zlib, usize zn, const u8* plain, usize pn, u8* out, u8 flags) {
    usize at = 0;
    const u8 head[10] = {0x1F, 0x8B, 8, flags, 0, 0, 0, 0, 0, 3};
    memcpy(out, head, 10); at = 10;
    if (flags & 0x04) { out[at++] = 3; out[at++] = 0; out[at++] = 'a'; out[at++] = 'b'; out[at++] = 'c'; }
    if (flags & 0x08) { memcpy(out + at, "name.txt", 9); at += 9; }
    if (flags & 0x10) { memcpy(out + at, "a comment", 10); at += 10; }
    if (flags & 0x02) { out[at++] = 0x12; out[at++] = 0x34; }
    memcpy(out + at, zlib + 2, zn - 6); at += zn - 6;
    u32 crc = crc32(0, plain, pn);
    for (u32 i = 0; i < 4; ++i) out[at++] = (u8)(crc >> (8 * i));
    for (u32 i = 0; i < 4; ++i) out[at++] = (u8)((u32)pn >> (8 * i));
    return at;
}

} // namespace

// The window: each framing in pieces of every size from one byte to the whole, into room of
// one byte to more than the window; a stream four windows long; gzip members after the
// first and each optional header field; HTTP's `deflate` either way; and each failure.
void test_inflate_window(kv::TestCtx& c) {
    using namespace kv;
    c.begin("inflate window");
    InflateWindow* s = (InflateWindow*)alloc_in(mem_general(), sizeof(InflateWindow), 8);
    KV_TEST_HAVE(s);
    const usize outcap = 300 * 1024;
    u8* out = (u8*)alloc_in(mem_general(), outcap, 8);
    KV_TEST_HAVE(out);
    KV_CHECK(c, sizeof(InflateWindow) < 44 * 1024);

    // The small streams of the one-call tests.
    const usize pieces[] = {1, 2, 3, 7, 100, 4096, 1 << 30};
    const usize caps[]   = {1, 5, 333, 32768, 1 << 30};
    struct { InflateFraming f; const u8* src; usize n; } small[] = {
        {InflateFraming::Raw, k_raw, sizeof k_raw}, {InflateFraming::Raw, k_stored, sizeof k_stored},
        {InflateFraming::Zlib, k_zlib, sizeof k_zlib}, {InflateFraming::Gzip, k_gzip, sizeof k_gzip},
        {InflateFraming::ZlibOrRaw, k_zlib, sizeof k_zlib}, {InflateFraming::ZlibOrRaw, k_raw, sizeof k_raw},
    };
    for (auto& t : small)
        for (usize p : pieces)
            for (usize cap : caps) {
                memset(out, 0, kPlainLen + 1);
                WinRun w = win_run(*s, t.f, t.src, t.n, p, cap, out, outcap);
                bool ok = w.result == InflateResult::Ok && w.produced == kPlainLen && w.consumed == t.n && memcmp(out, g_plain, kPlainLen) == 0;
                if (!ok) KV_ERROR("test", "window: framing %d, pieces %zu, room %zu: %s, %zu out", (int)t.f, p, cap, inflate_result_name(w.result), w.produced);
                KV_CHECK(c, ok);
            }

    // Large: four windows and more, each framing, the optional gzip fields, two members.
    const usize big = 150 * 1024;
    u8* plain = big_plain(big);
    void* dstate = alloc_in(mem_general(), KV_DEFLATE_STATE_BYTES, 8);
    KV_TEST_HAVE(dstate);
    usize zcap = deflate_bound(big);
    u8* z = (u8*)alloc_in(mem_general(), zcap, 8);
    KV_TEST_HAVE(z);
    usize zn = deflate_zlib(plain, big, z, zcap, dstate, 6);
    u8* g = (u8*)alloc_in(mem_general(), 2 * zcap + 128, 8);
    KV_TEST_HAVE(g);
    KV_CHECK(c, zn > 0 && zn < big);
    {
        WinRun w = win_run(*s, InflateFraming::Zlib, z, zn, 777, 1000, out, outcap);
        KV_CHECK(c, w.result == InflateResult::Ok && w.produced == big && memcmp(out, plain, big) == 0);
        w = win_run(*s, InflateFraming::Raw, z + 2, zn - 6, 1 << 30, 1 << 30, out, outcap);
        KV_CHECK(c, w.result == InflateResult::Ok && w.produced == big && memcmp(out, plain, big) == 0);
        w = win_run(*s, InflateFraming::ZlibOrRaw, z + 2, zn - 6, 3, 65536, out, outcap);
        KV_CHECK(c, w.result == InflateResult::Ok && w.produced == big && memcmp(out, plain, big) == 0);
        const u8 gz_flags[] = {0, 0x1E};
        for (u8 flags : gz_flags) {
            usize gn = gzip_wrap(z, zn, plain, big, g, flags);
            const usize gz_pieces[] = {1, 4093, (usize)1 << 30};
            for (usize p : gz_pieces) {
                memset(out, 0, big);
                w = win_run(*s, InflateFraming::Gzip, g, gn, p, p == 1 ? 1 << 30 : 1, out, outcap);
                KV_CHECK(c, w.result == InflateResult::Ok && w.produced == big && w.consumed == gn && memcmp(out, plain, big) == 0);
            }
        }
        // Two members: the plain text twice.
        usize half = 100 * 1024;
        usize zh = deflate_zlib(plain, half, z, zcap, dstate, 6);
        usize g1 = gzip_wrap(z, zh, plain, half, g, 0x08);
        usize g2 = gzip_wrap(z, zh, plain, half, g + g1, 0);
        w = win_run(*s, InflateFraming::Gzip, g, g1 + g2, 5000, 70000, out, outcap);
        KV_CHECK(c, w.result == InflateResult::Ok && w.produced == 2 * half && memcmp(out, plain, half) == 0 && memcmp(out + half, plain, half) == 0);
        // Failures: a byte after the last member is not a member; a cut anywhere; a CRC.
        g[g1 + g2] = 0;
        w = win_run(*s, InflateFraming::Gzip, g, g1 + g2 + 1, 1 << 30, 1 << 30, out, outcap);
        KV_CHECK(c, w.result == InflateResult::BadHeader);
        const usize cuts[] = {5, 12, g1 / 2, g1 - 3, g1 + 4};
        for (usize cut : cuts) {
            w = win_run(*s, InflateFraming::Gzip, g, cut, 1 << 30, 1 << 30, out, outcap);
            KV_CHECK(c, w.result == InflateResult::Truncated);
        }
        g[g1 - 6] ^= 1;
        w = win_run(*s, InflateFraming::Gzip, g, g1, 1 << 30, 1 << 30, out, outcap);
        KV_CHECK(c, w.result == InflateResult::BadChecksum);
        w = win_run(*s, InflateFraming::Zlib, z, zh / 2, 100, 1 << 30, out, outcap);
        KV_CHECK(c, w.result == InflateResult::Truncated && w.consumed == zh / 2);
        z[zh - 1] ^= 1;
        w = win_run(*s, InflateFraming::Zlib, z, zh, 100, 1 << 30, out, outcap);
        KV_CHECK(c, w.result == InflateResult::BadChecksum);
        // Streams that end near a window's edge, in pieces: a call that stops on a full
        // window has read a little ahead, and the bytes it took must come back for the
        // trailer (gzip) or be counted past the end (raw: `over`).
        {
            u32 checked = 0, bad = 0;
            const usize ends_pieces[] = {5, 64, 4096};
            for (usize len = 32768 - 40; len <= 32768 + 40; len += 3)
                for (usize p : ends_pieces) {
                    usize zl = deflate_zlib(plain + 7, len, z, zcap, dstate, 1 + (u32)(len % 9));
                    usize gl = gzip_wrap(z, zl, plain + 7, len, g, 0);
                    w = win_run(*s, InflateFraming::Gzip, g, gl, p, 1 << 30, out, outcap);
                    bad += !(w.result == InflateResult::Ok && w.produced == len && memcmp(out, plain + 7, len) == 0);
                    memcpy(g, z + 2, zl - 6); // the raw stream and four bytes after it
                    memcpy(g + zl - 6, "junk", 4);
                    w = win_run(*s, InflateFraming::Raw, g, zl - 2, p, 1 << 30, out, outcap);
                    bad += !(w.result == InflateResult::Ok && w.produced == len && w.consumed + s->over == zl - 6);
                    checked += 2;
                }
            if (bad) KV_ERROR("test", "window: %u of %u streams ending near the window's edge", bad, checked);
            KV_CHECK(c, bad == 0);
        }
        // A match that reaches back before the stream's start (fixed codes: a length of 3 at
        // distance 1, first thing) is corrupt, as the one-call form has it: the window's
        // unwritten bytes never reach the output. And each gzip member is a stream of its own.
        {
            const u8 too_far[] = {0x03, 0x02, 0x00};
            memset(out, 0xEE, 16);
            w = win_run(*s, InflateFraming::Raw, too_far, sizeof too_far, 1 << 30, 1 << 30, out, outcap);
            KV_CHECK(c, w.result == InflateResult::Corrupt && w.produced == 0);
            KV_CHECK(c, inflate_raw(too_far, sizeof too_far, out, 16).result == InflateResult::Corrupt);
            usize zl = deflate_zlib(plain, 100, z, zcap, dstate, 6);
            usize gl = gzip_wrap(z, zl, plain, 100, g, 0);
            g[gl] = 0x1F; g[gl + 1] = 0x8B; g[gl + 2] = 8; memset(g + gl + 3, 0, 6); g[gl + 9] = 3;
            memcpy(g + gl + 10, too_far, 3);
            const u8 empty_trailer[8] = {};
            memcpy(g + gl + 13, empty_trailer, 8);
            w = win_run(*s, InflateFraming::Gzip, g, gl + 21, 1 << 30, 1 << 30, out, outcap);
            KV_CHECK(c, w.result == InflateResult::Corrupt && w.produced == 100);
        }
        // Raw and zlib end where their stream ends: what follows is the caller's.
        w = win_run(*s, InflateFraming::Raw, k_raw, sizeof k_raw, 1 << 30, 1 << 30, out, outcap);
        KV_CHECK(c, w.result == InflateResult::Ok && w.consumed == sizeof k_raw);
        // An empty input is a cut stream, whatever the framing.
        const InflateFraming all[] = {InflateFraming::Raw, InflateFraming::Zlib, InflateFraming::Gzip, InflateFraming::ZlibOrRaw};
        for (InflateFraming f : all) {
            inflate_window_init(*s, f);
            KV_CHECK(c, inflate_window(*s, nullptr, 0, out, 10, false).result == InflateResult::Truncated);
        }
        // Garbage never reads or writes out of bounds, and a failed stream stays failed.
        static u8 junk[512];
        u32 x = 7;
        for (u32 trial = 0; trial < 200; ++trial) {
            for (u8& b : junk) { x = x * 1664525u + 1013904223u; b = (u8)(x >> 24); }
            inflate_window_init(*s, (InflateFraming)(trial % 4));
            InflateOut j = inflate_window(*s, junk, sizeof junk, out, 1024, trial & 1);
            KV_CHECK(c, j.produced <= 1024 && j.consumed <= sizeof junk);
        }
    }
    free_in(mem_general(), g, 2 * zcap + 128);
    free_in(mem_general(), z, zcap);
    free_in(mem_general(), dstate, KV_DEFLATE_STATE_BYTES);
    free_in(mem_general(), plain, big);
    free_in(mem_general(), out, outcap);
    free_in(mem_general(), s, sizeof(InflateWindow));
}

void test_inflate(kv::TestCtx& c) {
    using namespace kv;
    c.begin("inflate");
    test_plain();

    InflateOut r = inflate_raw(k_raw, sizeof k_raw, g_out, sizeof g_out);
    KV_CHECK(c, r.result == InflateResult::Ok && r.produced == kPlainLen && r.consumed == sizeof k_raw && memcmp(g_out, g_plain, kPlainLen) == 0);
    memset(g_out, 0, sizeof g_out);
    r = inflate_raw(k_stored, sizeof k_stored, g_out, sizeof g_out);
    KV_CHECK(c, r.result == InflateResult::Ok && r.produced == kPlainLen && memcmp(g_out, g_plain, kPlainLen) == 0);
    memset(g_out, 0, sizeof g_out);
    r = inflate_zlib(k_zlib, sizeof k_zlib, g_out, sizeof g_out);
    KV_CHECK(c, r.result == InflateResult::Ok && r.produced == kPlainLen && r.consumed == sizeof k_zlib && memcmp(g_out, g_plain, kPlainLen) == 0);
    memset(g_out, 0, sizeof g_out);
    r = inflate_gzip(k_gzip, sizeof k_gzip, g_out, sizeof g_out);
    KV_CHECK(c, r.result == InflateResult::Ok && r.produced == kPlainLen && r.consumed == sizeof k_gzip && memcmp(g_out, g_plain, kPlainLen) == 0);
    r = inflate_raw(k_empty_raw, sizeof k_empty_raw, g_out, sizeof g_out);
    KV_CHECK(c, r.result == InflateResult::Ok && r.produced == 0);
    // An exact-size buffer is enough.
    KV_CHECK(c, inflate_raw(k_raw, sizeof k_raw, g_out, kPlainLen).result == InflateResult::Ok);

    // Failures.
    KV_CHECK(c, inflate_raw(k_raw, sizeof k_raw / 2, g_out, sizeof g_out).result == InflateResult::Truncated);
    KV_CHECK(c, inflate_raw(k_raw, sizeof k_raw, g_out, kPlainLen - 1).result == InflateResult::Overflow);
    KV_CHECK(c, inflate_zlib(k_raw, sizeof k_raw, g_out, sizeof g_out).result == InflateResult::BadHeader);
    KV_CHECK(c, inflate_gzip(k_zlib, sizeof k_zlib, g_out, sizeof g_out).result == InflateResult::BadHeader);
    KV_CHECK(c, inflate_zlib(k_zlib, 1, g_out, sizeof g_out).result == InflateResult::Truncated);
    static u8 bad[sizeof k_zlib];
    memcpy(bad, k_zlib, sizeof bad);
    bad[sizeof bad - 1] ^= 1; // the Adler-32
    KV_CHECK(c, inflate_zlib(bad, sizeof bad, g_out, sizeof g_out).result == InflateResult::BadChecksum);
    static u8 badg[sizeof k_gzip];
    memcpy(badg, k_gzip, sizeof badg);
    badg[sizeof badg - 5] ^= 1; // the CRC-32
    KV_CHECK(c, inflate_gzip(badg, sizeof badg, g_out, sizeof g_out).result == InflateResult::BadChecksum);
    // Garbage never reads or writes out of bounds, whatever it decodes to.
    static u8 junk[512];
    u32 x = 99;
    for (u32 trial = 0; trial < 200; ++trial) {
        for (u8& b : junk) { x = x * 1664525u + 1013904223u; b = (u8)(x >> 24); }
        InflateOut j = inflate_raw(junk, sizeof junk, g_out, 1024);
        KV_CHECK(c, j.produced <= 1024 && j.consumed <= sizeof junk);
    }

    // Streaming: one byte at a time, then in pieces of 100.
    InflateStream s;
    inflate_stream_init(s, false, g_out, sizeof g_out);
    InflateOut last;
    usize fed = 0;
    for (; fed < sizeof k_raw; ++fed) {
        last = inflate_stream(s, k_raw + fed, 1, fed + 1 < sizeof k_raw);
        KV_CHECK(c, last.consumed == 1 || last.result == InflateResult::Ok);
        if (last.result != InflateResult::Truncated) break;
    }
    KV_CHECK(c, last.result == InflateResult::Ok && s.produced == kPlainLen && memcmp(g_out, g_plain, kPlainLen) == 0);
    memset(g_out, 0, sizeof g_out);
    inflate_stream_init(s, true, g_out, sizeof g_out);
    for (usize at = 0; at < sizeof k_zlib; at += 100) {
        usize n = sizeof k_zlib - at < 100 ? sizeof k_zlib - at : 100;
        last = inflate_stream(s, k_zlib + at, n, at + n < sizeof k_zlib);
    }
    KV_CHECK(c, last.result == InflateResult::Ok && s.produced == kPlainLen && memcmp(g_out, g_plain, kPlainLen) == 0);
    KV_CHECK(c, inflate_stream(s, k_zlib, 1, false).result == InflateResult::Ok); // done stays done

    // CRC-32: the standard check value, and continuation.
    KV_CHECK(c, crc32(0, "123456789", 9) == 0xCBF43926u);
    KV_CHECK(c, crc32(crc32(0, "1234", 4), "56789", 5) == 0xCBF43926u && crc32(0, "", 0) == 0);
    KV_CHECK(c, strcmp(inflate_result_name(InflateResult::BadChecksum), "bad checksum") == 0);

    // Deflate: what it writes, inflate_zlib reads back exactly, at every level; the text
    // runs shrink, stored blocks do not; a buffer too small says so with 0; the bound
    // holds the worst case (incompressible bytes, stored).
    void* state = alloc_in(mem_general(), KV_DEFLATE_STATE_BYTES, 8);
    KV_TEST_HAVE(state);
    usize cap = deflate_bound(kPlainLen);
    u8* packed = (u8*)alloc_in(mem_general(), cap, 8);
    KV_TEST_HAVE(packed);
    KV_CHECK(c, state && packed);
    usize sizes[3] = {};
    const int levels[3] = {0, 6, 10};
    for (u32 l = 0; l < 3; ++l) {
        usize n = deflate_zlib(g_plain, kPlainLen, packed, cap, state, levels[l]);
        sizes[l] = n;
        memset(g_out, 0, sizeof g_out);
        InflateOut back = inflate_zlib(packed, n, g_out, kPlainLen);
        KV_CHECK(c, n > 0 && back.result == InflateResult::Ok && back.produced == kPlainLen && memcmp(g_out, g_plain, kPlainLen) == 0);
    }
    KV_CHECK(c, sizes[0] > kPlainLen && sizes[1] < kPlainLen && sizes[2] <= sizes[1]);
    KV_CHECK(c, deflate_zlib(g_plain, kPlainLen, packed, 100, state, 6) == 0);
    KV_CHECK(c, deflate_zlib(g_plain + 2800, 3000, packed, deflate_bound(3000), state, 0) > 3000); // the noise, stored
    usize empty = deflate_zlib(nullptr, 0, packed, cap, state, 6);
    KV_CHECK(c, empty > 0 && inflate_zlib(packed, empty, g_out, 1).result == InflateResult::Ok);
    free_in(mem_general(), packed, cap);
    free_in(mem_general(), state, KV_DEFLATE_STATE_BYTES);

    test_inflate_window(c);
}
