// tinfl and tdefl, once, and the Korvid API over them. The decompressor, the compressor
// (for writers: PNG) and mz_crc32 are built: everything that allocates, touches files or
// knows zip archives is configured out, so nothing of miniz reaches the rest of the engine
// but this file.
#include "korvid/inflate/inflate.h"
#include "korvid/core/bytes.h"
#include <string.h>

// miniz is vendored, not ours: its warnings are silenced for its own lines only.
#if KV_COMPILER_MSVC
#pragma warning(push, 0)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wcast-qual"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wtype-limits"
#if !defined(__clang__)
#pragma GCC diagnostic ignored "-Wclass-memaccess" // gcc's alone; clang errors on a group it does not know
#endif
#endif
#define MINIZ_NO_STDIO
#define MINIZ_NO_TIME
#define MINIZ_NO_ARCHIVE_APIS
#define MINIZ_NO_ZLIB_APIS
#define MINIZ_NO_MALLOC
// tinfl reads a few bytes ahead into its bit buffer. In one call over a whole stream it gives
// them back at the end; across calls (inflate_window) it cannot give back what an earlier
// call took, and asserts. inflate_window takes them back out of the bit buffer itself, so
// that assert is not an error here. The header is included first so this definition stands
// (miniz.h is #pragma once), and none of miniz's asserts are compiled: the rest are
// tdefl's and tinfl's own checks on themselves, which the tests and the fuzzers exercise.
#include "vendor/miniz.h"
#undef MZ_ASSERT
#define MZ_ASSERT(x) ((void)0)
#include "vendor/miniz.c"
#if KV_COMPILER_MSVC
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif

namespace kv {

static_assert(sizeof(tinfl_decompressor) <= KV_INFLATE_STATE_BYTES, "KV_INFLATE_STATE_BYTES is too small for tinfl");

namespace {

InflateResult from_status(tinfl_status st) {
    switch (st) {
    case TINFL_STATUS_DONE:                        return InflateResult::Ok;
    case TINFL_STATUS_HAS_MORE_OUTPUT:             return InflateResult::Overflow;
    case TINFL_STATUS_NEEDS_MORE_INPUT:
    case TINFL_STATUS_FAILED_CANNOT_MAKE_PROGRESS: return InflateResult::Truncated;
    case TINFL_STATUS_ADLER32_MISMATCH:            return InflateResult::BadChecksum;
    default:                                       return InflateResult::Corrupt;
    }
}

// One call over the whole input into the whole output.
InflateOut run(const u8* src, usize src_len, u8* dst, usize dst_cap, u32 flags) {
    tinfl_decompressor d;
    tinfl_init(&d);
    usize in = src_len, out = dst_cap;
    tinfl_status st = tinfl_decompress(&d, src, &in, dst, dst, &out, flags | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    InflateOut r;
    r.result   = from_status(st);
    r.consumed = in;
    r.produced = out;
    // A full output buffer with the stream not yet ended reads as "more output".
    if (r.result == InflateResult::Truncated && out == dst_cap && dst_cap) r.result = InflateResult::Overflow;
    return r;
}

bool zlib_header_ok(const u8* p, usize n) {
    if (n < 2) return false;
    u32 cmf = p[0], flg = p[1];
    return (cmf & 0x0F) == 8 && (cmf >> 4) <= 7 && ((cmf << 8) | flg) % 31 == 0 && !(flg & 0x20); // deflate, window <= 32K, no preset dictionary
}

} // namespace

InflateOut inflate_raw(const void* src, usize src_len, void* dst, usize dst_cap) {
    return run((const u8*)src, src_len, (u8*)dst, dst_cap, 0);
}

InflateOut inflate_zlib(const void* src, usize src_len, void* dst, usize dst_cap) {
    if (!zlib_header_ok((const u8*)src, src_len)) { InflateOut r; r.result = src_len < 2 ? InflateResult::Truncated : InflateResult::BadHeader; return r; }
    return run((const u8*)src, src_len, (u8*)dst, dst_cap, TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_COMPUTE_ADLER32);
}

InflateOut inflate_gzip(const void* src, usize src_len, void* dst, usize dst_cap) {
    const u8* p = (const u8*)src;
    InflateOut r;
    if (src_len < 18) { r.result = InflateResult::Truncated; return r; }
    if (p[0] != 0x1F || p[1] != 0x8B || p[2] != 8 || (p[3] & 0xE0)) { r.result = InflateResult::BadHeader; return r; }
    u8 flg = p[3];
    usize at = 10;
    if (flg & 0x04) { // FEXTRA
        if (at + 2 > src_len) { r.result = InflateResult::Truncated; return r; }
        at += 2 + ((usize)p[at] | (usize)p[at + 1] << 8);
    }
    const u8 strings[] = {0x08, 0x10}; // FNAME, FCOMMENT: NUL-terminated
    for (u8 bit : strings) {
        if (!(flg & bit)) continue;
        while (at < src_len && p[at]) ++at;
        ++at;
    }
    if (flg & 0x02) at += 2; // FHCRC
    if (at + 8 > src_len) { r.result = InflateResult::Truncated; return r; }
    r = run(p + at, src_len - at - 8, (u8*)dst, dst_cap, 0);
    r.consumed += at;
    if (r.result != InflateResult::Ok) return r;
    if (r.consumed + 8 > src_len) { r.result = InflateResult::Truncated; return r; }
    const u8* trailer = p + r.consumed;
    if (load_le32(trailer) != crc32(0, dst, r.produced) || load_le32(trailer + 4) != (u32)r.produced) r.result = InflateResult::BadChecksum;
    r.consumed += 8;
    return r;
}

const char* inflate_result_name(InflateResult r) {
    static const char* const names[] = {"ok", "truncated", "output overflow", "corrupt", "bad header", "bad checksum"};
    return (u32)r < KV_COUNTOF(names) ? names[(u32)r] : "?";
}

u32 crc32(u32 crc, const void* data, usize len) {
    return (u32)mz_crc32(crc, (const unsigned char*)data, len);
}

void inflate_stream_init(InflateStream& s, bool zlib, void* dst, usize dst_cap) {
    tinfl_init((tinfl_decompressor*)s.state);
    s.out      = (u8*)dst;
    s.out_cap  = dst_cap;
    s.produced = 0;
    s.flags    = TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF | (zlib ? TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_COMPUTE_ADLER32 : 0);
    s.done     = false;
}

InflateOut inflate_stream(InflateStream& s, const void* src, usize src_len, bool more) {
    InflateOut r;
    if (s.done) { r.result = InflateResult::Ok; return r; }
    usize in = src_len, out = s.out_cap - s.produced;
    tinfl_status st = tinfl_decompress((tinfl_decompressor*)s.state, (const u8*)src, &in, s.out, s.out + s.produced, &out,
                                       s.flags | (more ? TINFL_FLAG_HAS_MORE_INPUT : 0));
    s.produced += out;
    r.result   = from_status(st);
    r.consumed = in;
    r.produced = out;
    if (r.result == InflateResult::Ok) s.done = true;
    return r;
}

// ---- the windowed stream ---------------------------------------------------------------------

static_assert(KV_INFLATE_WINDOW_BYTES == TINFL_LZ_DICT_SIZE, "the window is tinfl's dictionary");

namespace {

enum WinStage : u8 {
    WSniff,      // ZlibOrRaw: the first two bytes, held, decide
    WGzHead,     // gzip: the ten fixed bytes, held
    WGzExtraLen, // FEXTRA's two length bytes, held
    WGzExtra,    // FEXTRA's bytes, skipped (need)
    WGzName,     // FNAME, to its NUL
    WGzComment,  // FCOMMENT, to its NUL
    WGzHcrc,     // FHCRC's two bytes, skipped (need)
    WDeflate,
    WGzTrailer,  // CRC-32 and ISIZE, held
    WGzMember,   // a member ended: another, or the end
    WDone,
    WFailed,
};

InflateOut win_fail(InflateWindow& s, InflateResult r, usize consumed, usize produced) {
    s.stage = WFailed;
    s.fail  = (u8)r;
    InflateOut o;
    o.result   = r;
    o.consumed = consumed;
    o.produced = produced;
    return o;
}

// Each deflate stream (each gzip member) starts on an empty window: nothing before it may be
// copied from.
void win_start_deflate(InflateWindow& s, bool zlib) {
    tinfl_init((tinfl_decompressor*)s.state);
    s.win_at  = 0;
    s.wrapped = false;
    s.zlib       = zlib;
    s.tinfl_done = false;
    s.stage      = WDeflate;
}

} // namespace

void inflate_window_init(InflateWindow& s, InflateFraming f) {
    s.win_at = s.pend_at = s.pend_n = 0;
    s.wrapped = false;
    s.crc = s.isize = s.need = 0;
    s.flags = s.held = s.over = 0;
    s.fail  = (u8)InflateResult::Corrupt;
    s.framing  = f;
    s.produced = 0;
    switch (f) {
    case InflateFraming::Raw:       win_start_deflate(s, false); break;
    case InflateFraming::Zlib:      win_start_deflate(s, true); break;
    case InflateFraming::Gzip:      s.stage = WGzHead; break;
    case InflateFraming::ZlibOrRaw: s.stage = WSniff; break;
    }
}

InflateOut inflate_window(InflateWindow& s, const void* src_v, usize src_len, void* dst_v, usize dst_cap, bool more) {
    const u8* src = (const u8*)src_v;
    u8*       dst = (u8*)dst_v;
    usize at = 0, out = 0; // src used, dst filled
    for (;;) {
        // What the window holds goes out first; tinfl may not run again until it has, since
        // it would write over it.
        if (s.pend_n) {
            usize n = dst_cap - out < s.pend_n ? dst_cap - out : s.pend_n;
            if (n) {
                memcpy(dst + out, s.window + s.pend_at, n);
                if (s.framing == InflateFraming::Gzip) { s.crc = crc32(s.crc, dst + out, n); s.isize += (u32)n; }
                out += n;
                s.pend_at += (u32)n;
                s.pend_n -= (u32)n;
                s.produced += n;
            }
            if (s.pend_n) { InflateOut o; o.result = InflateResult::Overflow; o.consumed = at; o.produced = out; return o; }
        }
        switch ((WinStage)s.stage) {
        case WFailed: return win_fail(s, (InflateResult)s.fail, at, out);
        case WDone: { InflateOut o; o.result = InflateResult::Ok; o.consumed = at; o.produced = out; return o; }
        case WSniff:
            while (s.held < 2 && at < src_len) s.hold[s.held++] = src[at++];
            if (s.held < 2 && more) { InflateOut o; o.result = InflateResult::Truncated; o.consumed = at; o.produced = out; return o; }
            {
                u8 keep[2] = {s.hold[0], s.hold[1]};
                u8 n = s.held;
                win_start_deflate(s, n == 2 && zlib_header_ok(keep, 2));
                s.hold[0] = keep[0]; s.hold[1] = keep[1]; s.held = n; // fed to tinfl first
            }
            continue;
        case WGzHead:
            while (s.held < 10 && at < src_len) s.hold[s.held++] = src[at++];
            // Checked as the bytes come: a byte after the last member is refused for what it
            // is, not as a cut.
            if ((s.held > 0 && s.hold[0] != 0x1F) || (s.held > 1 && s.hold[1] != 0x8B) || (s.held > 2 && s.hold[2] != 8) ||
                (s.held > 3 && (s.hold[3] & 0xE0)))
                return win_fail(s, InflateResult::BadHeader, at, out);
            if (s.held < 10) {
                if (!more) return win_fail(s, InflateResult::Truncated, at, out);
                InflateOut o; o.result = InflateResult::Truncated; o.consumed = at; o.produced = out; return o;
            }
            s.flags = s.hold[3];
            s.held  = 0;
            s.crc = s.isize = 0;
            s.stage = WGzExtraLen;
            continue;
        case WGzExtraLen:
            if (!(s.flags & 0x04)) { s.stage = WGzName; continue; }
            while (s.held < 2 && at < src_len) s.hold[s.held++] = src[at++];
            if (s.held < 2) break;
            s.need  = (u32)s.hold[0] | (u32)s.hold[1] << 8;
            s.held  = 0;
            s.stage = WGzExtra;
            continue;
        case WGzExtra: {
            usize n = src_len - at < s.need ? src_len - at : s.need;
            at += n;
            s.need -= (u32)n;
            if (s.need) break;
            s.stage = WGzName;
            continue;
        }
        case WGzName:
        case WGzComment: {
            u8 bit = s.stage == WGzName ? 0x08 : 0x10;
            if (s.flags & bit) {
                while (at < src_len && src[at]) ++at;
                if (at == src_len) break;
                ++at; // the NUL
            }
            if (s.stage == WGzName) { s.stage = WGzComment; continue; }
            s.need  = (s.flags & 0x02) ? 2 : 0;
            s.stage = WGzHcrc;
            continue;
        }
        case WGzHcrc: {
            usize n = src_len - at < s.need ? src_len - at : s.need;
            at += n;
            s.need -= (u32)n;
            if (s.need) break;
            win_start_deflate(s, false);
            continue;
        }
        case WDeflate: {
            if (s.tinfl_done) {
                if (s.framing == InflateFraming::Gzip) s.stage = WGzTrailer; // `hold` may have the trailer's start
                else s.stage = WDone;
                continue;
            }
            // The held sniff bytes, then the caller's.
            bool from_hold = s.held > 0;
            const u8* in   = from_hold ? s.hold : src + at;
            usize in_n     = from_hold ? s.held : src_len - at;
            bool has_more  = from_hold ? (more || at < src_len) : more;
            usize out_n    = KV_INFLATE_WINDOW_BYTES - s.win_at;
            // Until the window has been filled once, tinfl runs as if the window were the whole
            // output: then it checks that a match reaches back no further than what has been
            // decoded. In its wrapping mode it does not, and would copy the window's unwritten
            // bytes (another allocation's, before this one) into the body. Once the window has
            // wrapped every distance deflate can say lands on real history.
            u32 flags      = (s.zlib ? TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_COMPUTE_ADLER32 : 0) | (has_more ? TINFL_FLAG_HAS_MORE_INPUT : 0) |
                             (s.wrapped ? 0 : TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
            tinfl_status st = tinfl_decompress((tinfl_decompressor*)s.state, in, &in_n, s.window, s.window + s.win_at, &out_n, flags);
            if (from_hold) {
                memmove(s.hold, s.hold + in_n, s.held - in_n);
                s.held = (u8)(s.held - in_n);
            } else {
                at += in_n;
            }
            s.pend_at = s.win_at;
            s.pend_n  = (u32)out_n;
            if (s.win_at + out_n == KV_INFLATE_WINDOW_BYTES) s.wrapped = true;
            s.win_at  = (u32)((s.win_at + out_n) & (KV_INFLATE_WINDOW_BYTES - 1));
            if (st == TINFL_STATUS_DONE) {
                // Whole bytes still in the bit buffer were read ahead by an earlier call and
                // are past the deflate stream: a gzip trailer's first bytes, or not the
                // stream's at all. Held sniff bytes tinfl did not need are the same.
                tinfl_decompressor* d = (tinfl_decompressor*)s.state;
                u32 left = d->m_num_bits / 8;
                u8 back[8 + 2];
                for (u32 k = 0; k < left; ++k) back[k] = (u8)(d->m_bit_buf >> (8 * k));
                for (u32 k = 0; k < s.held; ++k) back[left++] = s.hold[k];
                d->m_num_bits = 0;
                d->m_bit_buf  = 0;
                s.held = 0;
                if (s.framing == InflateFraming::Gzip) { memcpy(s.hold, back, left); s.held = (u8)left; }
                else s.over = (u8)left;
                s.tinfl_done = true;
                continue;
            }
            if (st == TINFL_STATUS_HAS_MORE_OUTPUT) continue;
            if (st == TINFL_STATUS_NEEDS_MORE_INPUT) {
                if (from_hold) continue;
                if (s.pend_n) continue; // out first; then this case again, with no input, says so
                InflateOut o; o.result = InflateResult::Truncated; o.consumed = at; o.produced = out; return o;
            }
            // A failure comes after what was decoded before it: that goes out first, so the
            // same stream fails the same way however its input and output are cut.
            s.stage = WFailed;
            s.fail  = (u8)(st == TINFL_STATUS_FAILED_CANNOT_MAKE_PROGRESS ? InflateResult::Truncated
                           : st == TINFL_STATUS_ADLER32_MISMATCH          ? InflateResult::BadChecksum
                                                                          : InflateResult::Corrupt);
            continue;
        }
        case WGzTrailer:
            while (s.held < 8 && at < src_len) s.hold[s.held++] = src[at++];
            if (s.held < 8) break;
            if (load_le32(s.hold) != s.crc || load_le32(s.hold + 4) != s.isize) return win_fail(s, InflateResult::BadChecksum, at, out);
            s.held  = 0;
            s.stage = WGzMember;
            continue;
        case WGzMember:
            if (at < src_len) { s.stage = WGzHead; continue; } // another member: its header is checked as the first's
            if (more) { InflateOut o; o.result = InflateResult::Truncated; o.consumed = at; o.produced = out; return o; }
            s.stage = WDone;
            continue;
        }
        // A stage that ran out of input before its end.
        if (!more) return win_fail(s, InflateResult::Truncated, at, out);
        InflateOut o;
        o.result   = InflateResult::Truncated;
        o.consumed = at;
        o.produced = out;
        return o;
    }
}

// ---- deflate -------------------------------------------------------------------------------

static_assert(sizeof(tdefl_compressor) <= KV_DEFLATE_STATE_BYTES, "KV_DEFLATE_STATE_BYTES is too small for tdefl");

namespace {

struct DeflateSink {
    u8*   dst;
    usize cap;
    usize len;
    bool  overflow;
};

mz_bool deflate_put(const void* buf, int len, void* user) {
    DeflateSink& s = *(DeflateSink*)user;
    if (len < 0 || s.len + (usize)len > s.cap) { s.overflow = true; return MZ_FALSE; }
    memcpy(s.dst + s.len, buf, (usize)len);
    s.len += (usize)len;
    return MZ_TRUE;
}

} // namespace

// Stored blocks are the worst case: five bytes of header per 65,535 of data, plus the
// zlib header and trailer; the slack covers tdefl's own block boundaries.
usize deflate_bound(usize src_len) { return src_len + (src_len / 16383 + 1) * 5 + 64; }

usize deflate_zlib(const void* src, usize src_len, void* dst, usize dst_cap, void* state, int level) {
    if (!state || (!src && src_len)) return 0;
    if (level < 0) level = 0;
    if (level > 10) level = 10;
    DeflateSink sink{(u8*)dst, dst_cap, 0, false};
    // zlib framing (a 15-bit window, the default strategy), as inflate_zlib reads it.
    int flags = (int)tdefl_create_comp_flags_from_zip_params(level, 15, MZ_DEFAULT_STRATEGY);
    tdefl_compressor* d = (tdefl_compressor*)state;
    if (tdefl_init(d, deflate_put, &sink, flags) != TDEFL_STATUS_OKAY) return 0;
    tdefl_status st = tdefl_compress_buffer(d, src, src_len, TDEFL_FINISH);
    if (st != TDEFL_STATUS_DONE || sink.overflow) return 0;
    return sink.len;
}

} // namespace kv
