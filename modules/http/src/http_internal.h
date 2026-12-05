// http's own: the exchange as a machine over buffers that touches no socket (net slice 4,
// The blocking twins): the request's head written from what the caller said, and the
// response read from whatever pieces it arrives in. The guest on the net thread and the
// blocking twins both drive this; the tests drive it alone, whole, split at every byte and
// a byte at a time, and must get the same answer every way.
#pragma once
#include "korvid/http/http.h"
#include "korvid/inflate/inflate.h"
#include "korvid/platform/io.h"

namespace kv {

// ---- the request's head --------------------------------------------------------------------

enum class HttpBodyKind : u8 { None, Length, Chunked };

// What the writer needs of a request. The checks are the request's side of the PRD (H2): a
// method is a token of 32 bytes at most, a header's name a token and its value without CR,
// LF or NUL, a framing header never the caller's.
struct HttpHeadSpec {
    const char*            method = "GET";
    const HttpUrl*         url = nullptr;
    const char*            target = nullptr;       // sent exactly, in place of the URL's
    bool                   absolute = false;       // to a proxy: the absolute form
    Span<const HttpHeader> headers;                // the caller's, after the engine's, in order
    u32                    flags = 0;              // kHttp*
    HttpVersion            version = HttpVersion::V11;
    bool                   close = false;          // Connection: close
    const char*            upgrade = nullptr;      // Connection: Upgrade, Upgrade: this
    bool                   expect = false;         // Expect: 100-continue
    HttpBodyKind           body = HttpBodyKind::None;
    u64                    body_size = 0;          // for Length
    bool                   accept_encoding = true; // gzip, deflate asked for (not with kHttpNoDecode)
    const char*            user_agent = "korvid";
    const char*            proxy_userinfo = nullptr; // `user:password` (encoded) for Proxy-Authorization: Basic
};

// The head, from the request line to the blank line, appended to `out`. False with *why
// naming what is refused, and nothing written: the request is never made.
bool http_write_head(const HttpHeadSpec& s, PathBuf& out, const char** why);
// A chunk's size line, "1a2b\r\n", in `out`; its length. The last chunk is size 0, and the
// body then ends with a bare "\r\n" (no trailers are sent).
u32  http_chunk_line(u64 size, char out[24]);
// True for a header name that is secret whether marked or not.
bool http_secret_name(const char* name);
// ASCII case-insensitive equality of `n` bytes, and of two strings.
bool http_ieq(const char* a, const char* b);
bool http_ieqn(const char* a, const char* b, usize n);
// A byte of RFC 9110's token: a method, a header's name, a coding.
bool http_tchar(u8 b);

// ---- the response machine ----------------------------------------------------------------

// What the machine needs to know of the request.
struct HttpParseSpec {
    bool            head_method    = false;   // HEAD: no body, whatever the head says
    bool            connect_method = false;   // CONNECT: a 2xx is a tunnel
    const char*     upgrade        = nullptr; // the protocol asked for: a 101 naming it is the answer
    bool            reused         = false;   // the connection carried an exchange before: two blank lines are taken first
    bool            decode         = true;    // gzip and deflate decoded; false (kHttpNoDecode): the body as sent
    bool            coded_refused  = false;   // a range or a resume: a coded body is Malformed
    bool            end_settled    = false;   // a sha256 or kHttpLenientEnd: TLS's missing close after a read-to-close body is taken
    bool            lenient_lines  = false;   // kHttpLenientLines
    const HttpCaps* caps           = nullptr; // null: the defaults
    Allocator*      alloc          = nullptr; // the head, the trailers and the inflate window; null: general
};

// How the input ends. Unclean: the TLS session ended without its close.
enum class HttpEnd : u8 { No, Clean, Unclean };

// What a call to http_parse stopped at.
enum class HttpStep : u8 {
    More,    // every byte given was used: give more (or the end)
    Interim, // a 1xx head was read (interim_code): call again
    Head,    // the final head was read (resp): set the sink up, then call again
    Full,    // the body's room is full: drain it and call again with the rest of the input
    Done,    // the response is whole; what was not consumed is not its own
    Failed,  // err, why and stage say why
};

// What a server got wrong that was taken anyway, because one reading was possible. Each
// costs the connection its place in the pool.
enum HttpTolerated : u32 {
    kHttpTolBlankLines  = 1u << 0, // blank lines before the status line, on a reused connection
    kHttpTolNoReasonSp  = 1u << 1, // no space after the code
    kHttpTolBareLf      = 1u << 2, // a bare line feed ended a line (kHttpLenientLines)
    kHttpTolFolded      = 1u << 3, // a header folded onto a second line
    kHttpTolManyLengths = 1u << 4, // several Content-Lengths, all the same
    kHttpTolChunkPad    = 1u << 5, // spaces or tabs after a chunk's size
    kHttpTolNoFinalCrlf = 1u << 6, // the connection ended after the last chunk, before the final CRLF
    kHttpTolEmptyCoded  = 1u << 7, // a coded body with no bytes at all
    kHttpTolExtraBytes  = 1u << 8, // bytes after the body's end (the caller sees them; it says so with http_parse_extra)
    kHttpTolCount       = 9,
};
const char* http_tolerated_name(u32 bit); // "blank lines before the status line", ...

// One line-oriented head being read: the status line and headers, or a trailer section.
struct HttpLines {
    u8* buf      = nullptr;
    u32 cap      = 0;
    u32 len      = 0;
    u32 limit    = 0;     // the cap: head_bytes or trailer_bytes
    u32 line_len = 0;     // bytes of the line under way, its CR not counted
    u32 lines    = 0;     // lines ended with content
    u32 blanks   = 0;     // blank lines skipped before the first
    bool prev_cr = false;
};

struct HttpParse {
    HttpParseSpec spec;
    HttpCaps      caps;
    Allocator*    alloc = nullptr;
    u8            phase = 0;

    HttpLines     head;
    HttpLines     trail;
    HttpHeader*   hdrs  = nullptr;  // the final head's, into head.buf
    u32           nhdrs = 0;
    HttpHeader*   trs   = nullptr;  // the trailers', into trail.buf
    u32           ntrs  = 0;
    u32           interim = 0;      // 1xx heads read
    u16           interim_code = 0; // the last one's code

    HttpResponse  resp;             // code, version, reason, headers, trailers, framing, body_bytes, wire_bytes, decoded
    u64           remaining = 0;    // Length: body bytes still to come; Chunked: the chunk's
    u64           max_bytes = 0;    // the body's cap, as delivered; 0: none
    bool          tunnel   = false; // a 2xx to CONNECT
    bool          upgraded = false; // a 101 to the upgrade asked for
    bool          keep     = false; // the head allows reuse (version, Connection, framing)

    // Chunked.
    u8            cstate = 0;
    u32           cline  = 0;       // bytes of the size line so far
    bool          cdigit = false;

    // The coding.
    u8             coding = 0;      // 0 none, 1 gzip, 2 deflate
    InflateWindow* win    = nullptr;
    bool           coded_done = false; // the coded stream ended: a raw byte after it is Malformed

    u32           tolerated = 0;    // HttpTolerated bits
    i32           err = 0;          // Failed: Err
    const char*   why = "";         // Failed: the rule broken, in words
    HttpStage     stage = HttpStage::None;
};

void     http_parse_init(HttpParse& p, const HttpParseSpec& spec);
// Reads `in` (`in_n` bytes; `end` says whether more will come) and writes the body into
// `dst` (`dst_cap` bytes of room), stopping at the first step worth the caller's attention.
// *consumed and *produced say how much of each was used.
HttpStep http_parse(HttpParse& p, const u8* in, u32 in_n, HttpEnd end, u8* dst, u32 dst_cap, u32* consumed, u32* produced);
// The body's cap, as delivered: set after Head, before the body (a Content-Length past it
// fails before a byte is taken).
void     http_parse_set_max(HttpParse& p, u64 max_bytes);
// The caller found bytes after Done on the connection: tolerated, and not reused.
void     http_parse_extra(HttpParse& p);
// Whether the connection may carry another exchange: after Done, and only if nothing was
// tolerated, the head allowed it, and the body's end was stated.
bool     http_parse_reusable(const HttpParse& p);
// Gives back what the machine holds (the head too: resp's pointers die with it).
void     http_parse_free(HttpParse& p);
// The bytes the machine may hold at most with these caps and a coded body: what the
// counting allocator in the tests holds each exchange to.
u64      http_parse_bound(const HttpCaps& caps);

// ---- one exchange's reading, for the guest and the twin alike (exchange.cc) --------------------

// The machine and a Memory sink's body: what arrives fed in, the body grown as it comes
// (memory follows bytes received: 64 KiB at most before the bytes are there, then doubling).
struct HttpXfer {
    HttpParse  parse;
    Allocator* alloc     = nullptr; // the body's and the result's
    u8*        body      = nullptr;
    u64        len       = 0, cap = 0;
    u64        max_bytes = 0;       // the sink's
    bool       head_seen = false;   // the final head was read
    // Redirects: the codes that would be followed (kHttpFollow*). A final head with one of
    // them and a Location is drained: its body read and dropped (`dropped` counts it), not kept.
    u8         follow   = 0;
    bool       draining = false;
    u64        dropped  = 0;
    // Failed: why.
    i32        err   = 0;
    const char* why  = "";
    HttpStage  stage = HttpStage::None;
};
constexpr u8 kHttpFollow301 = 1u << 0, kHttpFollow302 = 1u << 1, kHttpFollow303 = 1u << 2,
             kHttpFollow307 = 1u << 3, kHttpFollow308 = 1u << 4;
// The kHttpFollow bit of a code; 0 for one that is not a redirect.
u8   http_follow_bit(u16 code);
void http_xfer_init(HttpXfer& x, const HttpParseSpec& spec, Allocator* alloc, u64 max_bytes);
// Feeds `n` bytes (`end` says whether more will come); *consumed how many were used. 0 more
// wanted, 1 the response is whole, -1 failed (err, why, stage).
i32  http_xfer_feed(HttpXfer& x, const u8* in, u32 n, HttpEnd end, u32* consumed);
void http_xfer_free(HttpXfer& x);
// A Done completion's bytes: the body (taken from `x`), its NUL, then the head and `url`,
// as http_result reads them. Empty without memory.
IoBytes http_xfer_result(HttpXfer& x, const char* url, const NetConnInfo* info, const HttpTook& took);
// A Failed completion's bytes: no body, the record http_failure reads.
IoBytes http_failure_bytes(Allocator* alloc, HttpStage stage, u16 code, i32 err, const char* why, const char* url);
// The stage a connect's failure belongs to: Lookup, Tls or Connect.
HttpStage http_connect_stage(i32 err);

} // namespace kv
