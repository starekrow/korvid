// http's own: the exchange as a machine over buffers that touches no socket (net slice 4,
// The blocking twins): the request's head written from what the caller said, and the
// response read from whatever pieces it arrives in. The guest on the net thread and the
// blocking twins both drive this; the tests drive it alone, whole, split at every byte and
// a byte at a time, and must get the same answer every way.
#pragma once
#include "korvid/http/http.h"
#include "korvid/core/array.h"
#include "korvid/core/sha256.h"
#include "korvid/inflate/inflate.h"
#include "korvid/platform/io.h"

namespace kv {

// ---- the request's head --------------------------------------------------------------------

enum class HttpBodyKind : u8 { None, Length, Chunked };

constexpr u64 kHttpExpectAuto = 1u << 20; // Expect: 100-continue on a body past this, by default
constexpr f64 kHttpExpectWait = 1.0;      // how long the body waits for the 100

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

// The machine and the body's room. A Memory sink's body is grown as it comes (memory follows
// bytes received: 64 KiB at most before the bytes are there, then doubling). Any other sink
// is the caller's room (`ext`): the caller says where the next bytes go, and takes what was
// written there each time feed returns.
struct HttpXfer {
    HttpParse  parse;
    Allocator* alloc     = nullptr; // the body's and the result's
    u8*        body      = nullptr;
    u64        len       = 0, cap = 0;
    u64        max_bytes = 0;       // the sink's
    bool       head_seen = false;   // the final head was read
    bool       pick      = false;   // feed returns 2 at the final head (a redirect's aside): the caller chooses the sink
    bool       ext       = false;   // the room is the caller's
    u8*        ext_dst   = nullptr;
    u32        ext_cap   = 0, ext_len = 0; // the room, and what is in it
    u64        delivered = 0;       // the body's bytes as delivered, every sink (a drained redirect's not)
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
// wanted, 1 the response is whole, -1 failed (err, why, stage), 2 the final head is in (with
// `pick`: choose the sink, then feed the rest), 3 the caller's room is full (`ext`: take what
// is in it and give more, then feed the rest).
i32  http_xfer_feed(HttpXfer& x, const u8* in, u32 n, HttpEnd end, u32* consumed);
// Appends to the Memory body (an error body kept from a File sink's answer). False without memory.
bool http_xfer_append(HttpXfer& x, const u8* data, u32 n);
void http_xfer_free(HttpXfer& x);
// A Done completion's bytes: the body (taken from `x`), its NUL, then the head and `url`,
// as http_result reads them. Empty without memory.
IoBytes http_xfer_result(HttpXfer& x, const char* url, const NetConnInfo* info, const HttpTook& took);
// A Failed completion's bytes: no body, the record http_failure reads.
IoBytes http_failure_bytes(Allocator* alloc, HttpStage stage, u16 code, i32 err, const char* why, const char* url);
// The stage a connect's failure belongs to: Lookup, Tls or Connect.
HttpStage http_connect_stage(i32 err);
// The final head alone, as http_head reads it: a result's bytes with no body.
IoBytes http_head_bytes(const HttpParse& p, const char* url, Allocator* alloc);

// ---- a request's hops (exchange.cc), for the guest and the twin alike ---------------------

// What each hop sends, changed by a redirect (Redirects, H10).
struct HttpChain {
    const char*       method = "GET";
    bool              body   = false;  // the hop sends the request's body (a redirect to GET drops it)
    Array<HttpHeader> hdrs;            // the caller's, less what a change of origin dropped
    PathBuf           url_text;        // the hop's URL: the caller's, then each Location resolved
    PathBuf           carry;           // userinfo kept across a redirect within the origin
    u32               hops = 0;        // redirects followed
    Array<u64>        seen;            // each hop's method and URL
    u8                deny = 0;        // kNetDeny*: the redirect's guard
    char              first_host[kHttpHostMax] = {};
    u16               first_port = 0;
    void free() { hdrs.free(); seen.free(); url_text.free(); carry.free(); }
};
// What the request says of redirects.
struct HttpChainRules {
    u8   redirects = 5;
    u32  flags     = 0;
    bool has_tls   = false;  // the request's own tls
    bool body_once = false;  // a body that cannot be sent twice (Conn, Pieces): a 307 or 308 is refused
    u32  url_bytes = 8 * 1024;
};
// The hop's URL from url_text, the userinfo carried; the first hop's host noted. False with *why.
bool http_chain_url(HttpChain& c, HttpUrl* u, const char** why);
// Whether connect_host and connect_to apply: the hop is to the first's host and port.
bool http_chain_direct(const HttpChain& c, const HttpUrl& u);
// A 3xx with a Location, from `peer`: the next hop made ready (url_text, method, headers,
// body), or false with *why (Err::HttpRedirect). `p` is the 3xx's machine, `cur` its URL.
bool http_chain_follow(HttpChain& c, const HttpParse& p, const HttpUrl& cur, const NetAddr& peer, const HttpChainRules& r, const char** why);
// Whether the request's method may be sent twice (HttpResend::Safe).
bool http_safe_method(const char* method);

// ---- resume (H13, exchange.cc) ------------------------------------------------------------------

// What a cut download left beside its part (`<path>.part.kv`): the URL, the validator the
// server gave (a strong ETag, else Last-Modified, as sent) and the whole's length (0: not
// said); with the part's own size, `have`. The record is the engine's own and is read as a
// stranger's all the same: a line out of place, a validator that could not be a header's
// value, a number that overflows, another URL, and there is nothing to resume.
constexpr u32 kHttpValidatorMax = 192;
struct HttpResume {
    u64  have  = 0;
    u64  total = 0;
    char validator[kHttpValidatorMax] = {};
};
bool http_resume_read(const u8* data, usize n, const char* url, HttpResume* out);
void http_resume_write(PathBuf& out, const char* url, const char* validator, u64 total);
// From a 2xx's head: its validator (false: none worth saving, so a cut saves nothing) and
// the whole's length (0: not said).
bool http_resume_validator(const HttpParse& p, char* out, u32 cap);
u64  http_resume_total(const HttpParse& p);
// What a response to a request that asked for `Range: bytes=have-` (`r.have` > 0) means for
// the part (the table in the PRD's Downloads), or for one that asked for none (`r.have` 0:
// Fresh, but a 206 is Bad).
enum class HttpResumeAct : u8 {
    Fresh,  // a 2xx with the whole: the part started over
    Append, // a 206 from `have`: appended, the part's first bytes hashed first
    Whole,  // a 416 and the part is the whole: hashed and landed as it is
    Again,  // a 416 otherwise: the part forgotten, the request made again without a range, once
    Bad,    // a 206 that is not the range asked: Err::Malformed, the part forgotten
    Leave,  // not 2xx: neither the file nor the part touched
};
HttpResumeAct http_resume_act(const HttpParse& p, const HttpResume& r, const char** why);

// ---- a file landed whole (files.cc) ------------------------------------------------------------

// `<path>.part` written and hashed, then synced and renamed over `path`. The file thread's,
// and the twin's on its own thread.
struct HttpLand {
    PathBuf      path, part, record; // plain data, so a record holding one is: free() gives them back
    IoFileWriter w;
    Sha256       sha;
    u64          size = 0;
    bool         open_ = false;
    // The part made new (its record removed), or with `from`, the part that is there opened
    // at its end: it must be `from` bytes, which are hashed first (Err::Malformed if not).
    bool open(const char* path, i32* err, u64 from = 0);
    bool write(const void* data, usize n, i32* err);
    // Synced (with `sync`), closed, hashed into `hash`, checked against `expect` (32 bytes, or
    // null), renamed, the record removed. False with *err, *stage (Sink or Hash) and *why; the
    // part is then removed.
    bool finish(bool sync, const u8* expect, u8 hash[32], i32* err, HttpStage* stage, const char** why);
    void abort(); // closed, the part and its record removed
    void free() { path.free(); part.free(); record.free(); } // the names' bytes, once it is done with
    // A cut that may be resumed: the part synced (with `sync`) and closed, and its record
    // written beside it. Nothing written yet: aborted instead. True if kept.
    bool keep(const char* url, const char* validator, u64 total, bool sync);
    // What a cut left for `path` and `url` (http_resume_read), the part's size in `have`;
    // false: nothing to resume.
    static bool probe(const char* path, const char* url, HttpResume* out);
    static void forget(const char* path); // the part and its record removed
};

// The file thread (Decided 2): a File sink's writes, hash, fsync and rename, and a file
// body's reads, off the net thread. Started at the first job. The net thread hands it 64 KiB
// blocks, 16 in all: none free is the backpressure, and the socket is not read meanwhile.
// The thread wakes the guest whenever a block comes back or a job moves on.
struct HttpFiles;
struct HttpJob;
constexpr u32 kHttpBlock  = 64 * 1024;
constexpr u32 kHttpBlocks = 16;
HttpFiles* http_files_make(IoQueue* q);
void       http_files_free(HttpFiles* f);  // jobs left are aborted, the thread joined
// A File sink: the part opened at once, new, or with `from` the part there opened at its end
// (HttpLand::open). With `url` and a `validator`, a cut may keep it to resume
// (http_job_keep, and a full disk). A file body: opened, its size read, then read ahead.
HttpJob*   http_job_sink(HttpFiles* f, const char* path, bool sync, const u8* expect, u64 from = 0, const char* url = nullptr,
                         const char* validator = nullptr, u64 total = 0);
// What a cut left for `path` (HttpLand::probe): Done, its finding in http_job_resume.
HttpJob*   http_job_probe(HttpFiles* f, const char* path, const char* url);
HttpResume http_job_resume(HttpJob* j);
// The part and its record removed (HttpLand::forget), whatever else is asked: then Done.
HttpJob*   http_job_forget(HttpFiles* f, const char* path);
HttpJob*   http_job_body(HttpFiles* f, const char* path);
u8*        http_job_block(HttpFiles* f);                 // a free block, or null
void       http_job_unblock(HttpFiles* f, u8* block);    // a block back, unused or sent
void       http_job_put(HttpJob* j, u8* block, u32 len); // a sink's: written in order
void       http_job_finish(HttpJob* j);                  // a sink's: the last block put
u32        http_job_next(HttpJob* j, u8** block);        // a body's: the next block read, or 0
void       http_job_rewind(HttpJob* j);                  // a body's: from its start again
void       http_job_abort(HttpJob* j);                   // a sink's: the part removed, then Failed (Cancelled)
void       http_job_keep(HttpJob* j);                    // a sink's: a cut, kept to resume if it may be (else as abort)
enum class HttpJobState : u8 { Pending, Open, Done, Failed };
// Where it is; Open: *size (a body's at open); Done: a sink landed (*hash, *size the file's), a body read to its
// size and checked not to have grown; Failed: *err, *stage, *why.
HttpJobState http_job_state(HttpJob* j, u64* size, u8 hash[32], i32* err, HttpStage* stage, const char** why);
void       http_job_drop(HttpJob* j); // the net thread lets go: a sink not finished is aborted, its part removed

} // namespace kv
