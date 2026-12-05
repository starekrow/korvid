// Korvid inflate: deflate decompression and CRC-32, over miniz's tinfl (vendored, MIT).
// Nothing here allocates: the caller supplies the output buffer (sized from the format's
// own record of the uncompressed size: a zip entry's, a PNG's dimensions, a gzip trailer)
// and, for the streaming form, the decompressor state.
//
//   InflateOut r = inflate_raw(entry_bytes, compressed_size, out, uncompressed_size);
//   if (r.result != InflateResult::Ok || r.produced != uncompressed_size) ... corrupt
//
// Three framings of the same stream: raw deflate (RFC 1951, what a zip entry holds), zlib
// (RFC 1950: a two-byte header and an Adler-32 trailer; PNG's IDAT, Tiled's "zlib"
// layers) and gzip (RFC 1952: a header with optional name and comment, a CRC-32 and
// length trailer; Tiled's "gzip" layers). The checksums are checked.
#pragma once
#include "korvid/core/types.h"

namespace kv {

enum class InflateResult : u8 {
    Ok,          // the stream ended and everything checked out
    Truncated,   // the input ended before the stream did
    Overflow,    // the output buffer filled before the stream ended
    Corrupt,     // the deflate data is invalid
    BadHeader,   // a zlib or gzip header that is not one
    BadChecksum, // the data decoded but the trailer's checksum or length disagrees
    Count
};

struct InflateOut {
    InflateResult result   = InflateResult::Corrupt;
    usize         consumed = 0; // input bytes used, the trailer included
    usize         produced = 0; // output bytes written
};

InflateOut  inflate_raw(const void* src, usize src_len, void* dst, usize dst_cap);
InflateOut  inflate_zlib(const void* src, usize src_len, void* dst, usize dst_cap);
InflateOut  inflate_gzip(const void* src, usize src_len, void* dst, usize dst_cap);
// "ok", "truncated", ...
const char* inflate_result_name(InflateResult r);

// CRC-32 (the zip, gzip and PNG one: polynomial 0xEDB88320, reflected). Start with 0 and
// feed the previous result back to continue: crc32(crc32(0, a, n), b, m) == crc32(0, ab, n + m).
u32 crc32(u32 crc, const void* data, usize len);

// Streaming: the input arrives in pieces (chunked reads), the output is one buffer the
// size of the whole result. Init, then feed each piece with `more` true until the last;
// a result of Truncated with `more` true means "give me the next piece". Raw or zlib
// framing.
constexpr usize KV_INFLATE_STATE_BYTES = 11264; // tinfl_decompressor, checked at compile time
struct InflateStream {
    alignas(8) u8 state[KV_INFLATE_STATE_BYTES];
    u8*   out      = nullptr;
    usize out_cap  = 0;
    usize produced = 0;
    u32   flags    = 0;
    bool  done     = false;
};
void       inflate_stream_init(InflateStream& s, bool zlib, void* dst, usize dst_cap);
InflateOut inflate_stream(InflateStream& s, const void* src, usize src_len, bool more);

// Streaming through a window: the input arrives in pieces and the output goes into
// whatever buffer each call is handed, so a stream of unknown size (an HTTP body) is
// decoded in bounded memory. tinfl writes into the 32 KiB window and the call copies out
// of it; what does not fit waits there for the next call. The framings:
//
//   Raw        deflate alone (RFC 1951)
//   Zlib       RFC 1950, the Adler-32 checked
//   Gzip       RFC 1952: the header's optional fields skipped, the CRC-32 and the length
//              checked, members after the first decoded. Any other byte after a member
//              is BadHeader
//   ZlibOrRaw  zlib when the first two bytes are a zlib header, else raw: HTTP's
//              `deflate`, which servers have sent both ways
//
// Each call uses what it can of `src` and fills what it can of `dst`:
//
//   Ok         the stream ended and everything checked out; `consumed` says where (the
//              rest of `src` is not the stream's). Gzip says Ok only with `more` false,
//              since another member could follow. Raw and zlib: `over` counts bytes past
//              the stream's end that an earlier call had already taken (the decoder reads
//              a little ahead); a caller that refuses bytes after the end refuses those too
//   Truncated  every byte of `src` was used: give the next piece. With `more` false the
//              stream is cut short
//   Overflow   `dst` is full and decoded bytes wait: call again with room
//   Corrupt, BadHeader, BadChecksum: as the one-call forms (a match that reaches back past
//              the stream's start is Corrupt, as there); the stream is spent. What was
//              decoded before the fault is handed out first (Overflow until it has been)
//
//   InflateWindow* s = ...;                        // 43 KiB: from an allocator
//   inflate_window_init(*s, InflateFraming::Gzip);
//   r = inflate_window(*s, piece, n, out, cap, /*more=*/!last);
constexpr usize KV_INFLATE_WINDOW_BYTES = 32768; // tinfl's dictionary: deflate's longest distance
enum class InflateFraming : u8 { Raw, Zlib, Gzip, ZlibOrRaw };
struct InflateWindow {
    alignas(8) u8 state[KV_INFLATE_STATE_BYTES];
    u8  window[KV_INFLATE_WINDOW_BYTES];
    u32 win_at   = 0; // where tinfl writes next
    u32 pend_at  = 0; // decoded bytes in the window not yet handed out
    u32 pend_n   = 0;
    u32 crc      = 0; // gzip: the member so far
    u32 isize    = 0;
    u32 need     = 0; // bytes still wanted by the stage (a header's part, the trailer)
    u8  stage    = 0;
    u8  flags    = 0; // gzip header's FLG
    u8  held     = 0; // bytes in `hold`: the zlib sniff, a gzip header's fixed part, the trailer
    u8  over     = 0; // raw, zlib: bytes past the stream's end taken by an earlier call
    u8  fail     = 0; // the InflateResult a failed stream keeps giving
    u8  hold[10] = {};
    InflateFraming framing = InflateFraming::Raw; // as asked
    bool zlib    = false;                         // what tinfl parses now
    bool tinfl_done = false;
    bool wrapped = false;                         // the window has been filled once: every distance is real history
    u64 produced = 0; // handed out in all
};
void        inflate_window_init(InflateWindow& s, InflateFraming f);
InflateOut  inflate_window(InflateWindow& s, const void* src, usize src_len, void* dst, usize dst_cap, bool more);

// Compression, for writers (a PNG's IDAT): miniz's tdefl, zlib framing (RFC 1950: what
// inflate_zlib reads). As above, nothing is allocated here: the caller supplies the
// compressor's state, KV_DEFLATE_STATE_BYTES (about 320 KB: from an allocator, not the
// stack), and the output, which deflate_bound(src_len) bytes always hold. `level` is 0
// (stored blocks) to 10 (smallest); 6 is zlib's default. Returns the bytes written, or 0
// when they did not fit in dst_cap.
constexpr usize KV_DEFLATE_STATE_BYTES = 320 * 1024; // tdefl_compressor, checked at compile time
usize deflate_bound(usize src_len);
usize deflate_zlib(const void* src, usize src_len, void* dst, usize dst_cap, void* state, int level = 6);

} // namespace kv
