// Korvid http: an HTTP/1.1 client (docs/design/net.md; docs/PRDs/Net-Slice-4-PRD.md).
//
// A request on the I/O queue, run on the net thread as a guest of net's (korvid/net/guest.h):
// the URL's parse, the connect, every byte sent and read, the decoding. The program
// submits it and reaps a completion on the owner's list, as for a file:
//
//   Handle h = http_get(*io, "https://example.com/data.json", &state);
//   ...                                            // a later tick, from the owner's list:
//   HttpResponse r;
//   if (c.request == h && http_result(c, &r) && r.ok()) use(c.bytes);  // NUL-ended, as a file's
//   c.bytes.free();
//
// Built so far (net slice 4, milestones 1 to 4): the pool, redirects, every body and sink,
// a download landing whole with its hash, and the blocking twins. Resume, upgrade and
// proxies come in the milestones after.
//
// Three aims, in the order they win when they pull apart: paranoid (nothing the far end
// sends decides how much memory is allocated, how long a request lives, where a file is
// written, or which host a secret goes to), correct and tolerant where one reading is
// possible, and easy at the top.
#pragma once
#include "korvid/core/module.h"
#include "korvid/core/path.h"
#include "korvid/net/net.h"
#include "korvid/platform/io.h"
#include "korvid/platform/net.h"

namespace kv {

enum class HttpVersion : u8 { V10, V11 };
// How a response's body was delimited. Close: by the connection's end; the length was never
// stated, and over plain TCP nothing more can be known about whether it is whole.
enum class HttpFraming : u8 { None, Length, Chunked, Close };
// Where a request failed.
enum class HttpStage : u8 { None, Url, Proxy, Lookup, Connect, Tls, Send, Head, Body, Decode, Sink, Hash, Redirect };
const char* http_stage_name(HttpStage s); // "head", "body", ...

// A header, sent or received. `secret` (sent): struck from every log and dropped when a
// redirect changes origin. Authorization, Proxy-Authorization and Cookie are secret whether
// marked or not.
struct HttpHeader {
    const char* name   = "";
    const char* value  = "";
    bool        secret = false;
};

// ---- flags (HttpRequest::flags), each off by default ---------------------------------------
constexpr u32 kHttpBare           = 1u << 0;  // no User-Agent, Accept or Accept-Encoding of the engine's
constexpr u32 kHttpOwnHost        = 1u << 1;  // Host may be given in the headers
constexpr u32 kHttpNoDecode       = 1u << 2;  // no Accept-Encoding; the body arrives as sent
constexpr u32 kHttpLenientLines   = 1u << 3;  // a bare line feed ends a line (and the connection is not reused)
constexpr u32 kHttpLenientEnd     = 1u << 4;  // a read-to-close body over TLS that ends without TLS's close is taken
constexpr u32 kHttpAllowDowngrade = 1u << 5;  // a redirect from https to http is followed
constexpr u32 kHttpAllowPrivate   = 1u << 6;  // a redirect from a public address to a private or loopback one is followed
constexpr u32 kHttpAnyHost        = 1u << 7;  // a request with its own tls follows a redirect to another host
constexpr u32 kHttpKeepMethod     = 1u << 8;  // a 301 or 302 to a POST is sent again as POST
constexpr u32 kHttpNoErrorBody    = 1u << 9;  // a File sink's response that is not 2xx keeps no body
constexpr u32 kHttpAllowUserinfo  = 1u << 10; // user:password@ in the URL is sent as Authorization: Basic

// ---- the caps: a stranger's sizes are its own word --------------------------------------
// Set in the configuration, overridable a request. Every one bounds memory or work that
// the far end would otherwise choose.
struct HttpCaps {
    u32 head_bytes    = 64 * 1024;   // a status line and its headers, each head (an interim one included)
    u32 headers       = 100;         // fields in a head
    u32 interim       = 8;           // 1xx responses before the final one
    u32 trailer_bytes = 16 * 1024;   // a chunked body's trailer section
    u32 trailers      = 32;          // fields in it
    u32 chunk_line    = 1024;        // a chunk's size line, extensions included
    u32 url_bytes     = 8 * 1024;    // a request's URL, and a Location
    u32 ratio         = 200;         // decoded bytes for each coded one, at most,
    u64 ratio_after   = 1024 * 1024; //   checked once this much is decoded
    u32 error_body    = 64 * 1024;   // what is kept of a response that is not 2xx, for a File sink
    u32 drain_bytes   = 64 * 1024;   // what is read and dropped of a redirect's body to keep its connection
};

// ---- URLs ---------------------------------------------------------------------------------
// The longest host an HttpUrl holds: DNS's 253, an IPv6 address, and room.
constexpr u32 kHttpHostMax = 256;

enum class HttpScheme : u8 { Http, Https };

// A URL as the client uses it. Plain data with PathBufs inside: free() when done.
struct HttpUrl {
    HttpScheme scheme = HttpScheme::Http;
    char       host[kHttpHostMax] = {}; // ASCII (after idna), lower case; an IPv6 address without its brackets
    bool       host_v6    = false;      // an IPv6 address: in brackets wherever it is written
    bool       host_addr  = false;      // an address, not a name
    u16        port       = 0;          // as given, or the scheme's
    bool       port_given = false;
    PathBuf    target;                  // the path and the query, encoded: "/a%20b?q=1"; "/" for none
    u32        path_len   = 0;          // the path's bytes at the start of target
    PathBuf    userinfo;                // `user:password` as written (still encoded); empty for none

    bool tls() const { return scheme == HttpScheme::Https; }
    u16  default_port() const { return scheme == HttpScheme::Https ? 443 : 80; }
    void free() { target.free(); userinfo.free(); }
};

// Reads an http or https URL (the scheme in any case). The host is a name (through idna,
// once), an IPv4 address in dotted decimal, or an IPv6 address in brackets; `0x7f.1`,
// `2130706433` and any name whose last label is a number are refused, since they are how a
// filter is told one host and a resolver another. A port is 1 to 65,535. The path and query
// are kept with bytes past ASCII, spaces, `"`, `<`, `>` (and in the path `` ` ``, `{`, `}`)
// percent-encoded, a `%` not followed by two hex digits written `%25`, and what is already
// encoded left alone; a control byte or a backslash refuses the URL. The fragment is dropped.
// `user:password@` is read into `userinfo`; whether it may be used is the request's to say
// (kHttpAllowUserinfo).
//
// False with *why saying what is wrong, in words for a log, and `out` cleared.
bool http_url_parse(const char* url, HttpUrl* out, const char** why = nullptr);
// The URL as text: the scheme, the host (in brackets if IPv6), the port when it is not the
// scheme's, the target. Never the userinfo. With `query` false, a query is written `?[struck]`,
// which is what a log shows unless asked otherwise: a key in a query string is the
// commonest secret there is.
void http_url_format(const HttpUrl& u, PathBuf& out, bool query = true);
// `text` percent-encoded as one path segment or one query value: everything but RFC 3986's
// unreserved bytes (letters, digits, `-._~`).
void http_url_escape(const char* text, PathBuf& out);
// Appends `?name=value` (or `&name=value` when `url` has a query already), both escaped,
// before any fragment.
void http_url_query(PathBuf& url, const char* name, const char* value);
// `ref` (a Location) resolved against `base` as RFC 3986 section 5.2 does, dot segments
// removed. Any scheme is resolved; whether it may be followed is the redirect's to say.
// False, with *why, for a reference or a base that is not one.
bool http_url_resolve(const char* base, const char* ref, PathBuf& out, const char** why = nullptr);

// ---- what comes back ------------------------------------------------------------------------
// How long each step took, in seconds.
struct HttpTook {
    f64 lookup = 0, connect = 0, handshake = 0, first_byte = 0, total = 0;
};

struct HttpResponse {
    u16                    code = 0;                 // 100 to 599
    HttpVersion            version = HttpVersion::V11; // what the server said
    const char*            reason = "";              // as sent: bytes, not promised UTF-8
    Span<const HttpHeader> headers;                  // as received: order kept, names as spelled, values trimmed
    Span<const HttpHeader> trailers;                 // a chunked body's; never mixed into `headers`
    const char*            url = "";                 // the final one, after redirects
    u8                     redirects = 0;
    HttpFraming            framing = HttpFraming::None;
    u64                    body_bytes = 0;           // as delivered (decoded); a File sink's: the file's size, a resumed one's whole
    u64                    wire_bytes = 0;           // as sent (coded); chunk framing not counted
    u8                     sha256[32] = {};          // of the body as delivered: always for a File sink, else when asked
    // resumed: a File sink's part from a cut was completed (a 206), or was the whole already
    // (a 416 that says so): landed either way, and ok() says so.
    bool                   reused = false, resumed = false, decoded = false;
    HttpTook               took;
    NetAddr                peer;
    u16                    tls_version = 0;
    bool ok() const { return (code >= 200 && code < 300) || resumed; }
};

// ---- a request ------------------------------------------------------------------------------
KV_MODULE_DECLARE(http_module);

// How long each part may take, in seconds; 0: no limit. Each ends the request
// Err::TimedOut with the stage it was in.
struct HttpTimes {
    f64 connect    = 30.0; // the lookup, the race and the TLS handshake
    f64 first_byte = 60.0; // from the request's last byte sent to the response's first
    f64 head       = 30.0; // from the response's first byte to its head's end
    f64 stall      = 30.0; // the longest the body may make no progress, either way
    f64 total      = 0.0;  // the whole request
    f64 min_rate   = 0.0;  // bytes a second the body must keep up, over each 30 s; 0: off
};

// A size not said: a body in pieces sent chunked.
constexpr u64 kHttpSizeUnknown = ~0ull;

// What is sent after the head (H8). Memory, Lent and File are sent with a Content-Length and
// sent again on a resend or a 307; Conn and Pieces are chunked (or a Content-Length, for
// pieces whose size is said) and never sent twice. A body that is chunked cannot go to a
// peer of HttpVersion::V10: such a request is refused at the call.
struct HttpBody {
    enum Kind : u8 { None, Memory, Lent, File, Conn, Pieces };
    Kind           kind = None;
    Span<const u8> data;                    // Memory, Lent
    const char*    path = nullptr;          // File: read on http's file thread; copied
    Handle         stream;                  // Conn: one of the owner's streams, read to its end; lent to the request
    u64            size = kHttpSizeUnknown; // Pieces: the bytes the owner will send, if it knows
    static HttpBody memory(Span<const u8> d) { HttpBody b; b.kind = Memory; b.data = d; return b; } // copied at the call
    static HttpBody lent(Span<const u8> d) { HttpBody b; b.kind = Lent; b.data = d; return b; }     // the caller keeps it until the completion
    // Its size at open is the Content-Length; a file that changes size under the send fails the request.
    static HttpBody file(const char* path) { HttpBody b; b.kind = File; b.path = path; return b; }
    // Lent to the request from the call to the completion, as a splice's source is
    // (Decided 15): read on the net thread, and the owner's read says 0 meanwhile. A stream
    // lent already, or in a splice, refuses the request. Closing it cancels the request.
    static HttpBody conn(Handle stream) { HttpBody b; b.kind = Conn; b.stream = stream; return b; }
    // What the owner gives with http_send, ended by http_send_end.
    static HttpBody pieces(u64 size = kHttpSizeUnknown) { HttpBody b; b.kind = Pieces; b.size = size; return b; }
};

// Where the response's body goes (H7). `max_bytes`, as delivered (decoded), is on every one:
// past it the request fails Err::TooBig. None (0) unless said, but for Memory. A consumer
// that is slow slows the download: the thread stops reading the socket.
struct HttpSink {
    enum Kind : u8 { Memory, File, Chunks, Conn, Discard };
    Kind        kind      = Memory;
    u64         max_bytes = 16u << 20;
    const char* path   = nullptr;     // File: the file landed; copied
    bool        resume = true;        // File: a cut keeps what came, for the next request for the same URL and path
    bool        sync   = true;        // File: fsync before the rename
    u32         limit  = 256 * 1024;  // Chunks: the queue http_read drains
    Handle      stream;               // Conn: one of the owner's streams, written at its pace; lent to the request
    bool        shut_after = true;    // Conn: the stream's shut_write once the body is whole
    // Into `alloc`: the completion's bytes, NUL-ended as a file's.
    static HttpSink memory(u64 max_bytes = 16u << 20) { HttpSink k; k.max_bytes = max_bytes; return k; }
    // Written beside the path (`<path>.part`) on http's file thread, hashed as it is written,
    // and renamed over `path` when whole and, with a sha256 given, matching: a reader sees
    // the old file or the new. A response that is not 2xx never touches either: its body
    // comes back in the completion's bytes, up to the caps' error_body (none with
    // kHttpNoErrorBody). The result has the size and the SHA-256.
    static HttpSink file(const char* path, bool resume = true, bool sync = true) {
        HttpSink k; k.kind = File; k.max_bytes = 0; k.path = path; k.resume = resume; k.sync = sync; return k;
    }
    // A bounded queue the owner drains with http_read, as a stream's read. What is still in
    // it when the request completes may be read until the completion is reaped.
    static HttpSink chunks(u32 limit = 256 * 1024) { HttpSink k; k.kind = Chunks; k.max_bytes = 0; k.limit = limit; return k; }
    // Another of the owner's streams' outbound queue, at its pace, lent to the request from
    // the call to the completion as a splice's destination is (Decided 15): written on the
    // net thread, and the owner's write says false meanwhile. The request completes once
    // the last byte is in that queue, and shuts it then unless `shut_after` is false; a
    // failure leaves it open. A stream lent already, or in a splice, refuses the request.
    // Closing it cancels the request.
    static HttpSink conn(Handle stream, bool shut_after = true) {
        HttpSink k; k.kind = Conn; k.max_bytes = 0; k.stream = stream; k.shut_after = shut_after; return k;
    }
    // Nowhere: counted, and hashed when a sha256 is given.
    static HttpSink discard() { HttpSink k; k.kind = Discard; k.max_bytes = 0; return k; }
};

// Expect: 100-continue: the body waits for the 100 (or a final response, which then costs
// no upload) for 1 second, then goes anyway. Auto: for a body whose size is said and past 1 MB.
enum class HttpExpect : u8 { Auto, Never, Always };

// Which connection a request goes on.
enum class HttpReuse : u8 {
    Pool,  // an idle one of the pool's with the same key, or a new one, pooled after
    Fresh, // a new one, pooled after
    Close, // a new one, with Connection: close, never pooled
};
// Whether a request that fails on a reused connection before a byte of response is sent once
// more, on a new one. Safe: GET, HEAD, PUT, DELETE, OPTIONS and TRACE, which a server may
// receive twice. A failure after the first byte is never resent: the server may have acted.
enum class HttpResend : u8 { Safe, Never, Always };

// Every field's default is the common case.
struct HttpRequest {
    const char*            method = "GET";       // any token; copied
    const char*            url    = nullptr;     // http or https; copied
    Span<const HttpHeader> headers;              // after the engine's own, in this order, spelled as given; copied
    HttpBody               body;
    HttpSink               sink;
    HttpTimes              times;
    u8                     redirects = 5;        // followed at most, then Err::HttpRedirect; 0: a 3xx is the answer
    const u8*              sha256 = nullptr;     // 32 bytes the body as delivered must hash to, else Err::HashMismatch; copied
    HttpExpect             expect = HttpExpect::Auto;
    HttpReuse              reuse = HttpReuse::Pool;
    HttpResend             resend = HttpResend::Safe;
    u32                    flags = 0;            // kHttp*
    HttpVersion            version = HttpVersion::V11;
    const NetTls*          tls = nullptr;        // null: the system's roots. Copied
    const char*            target = nullptr;     // the request target sent, exactly, in place of the URL's
    const char*            connect_host = nullptr; // connect here instead of the URL's host; Host, SNI and
    u16                    connect_port = 0;       //   the certificate's name stay the URL's
    NetAddr                connect_to;           // or to exactly this address
    // A protocol to switch to ("websocket"; a token): Connection: Upgrade and Upgrade: this
    // are sent, and a 101 that names it completes Done with the connection as the
    // completion's `made`, an ordinary stream of the owner's from then on with whatever
    // the server sent after its head already in it. A CONNECT's 2xx completes the same
    // way. Any other answer is an ordinary one. Not for the blocking twins.
    const char*            upgrade = nullptr;
    const HttpCaps*        caps = nullptr;       // null: the configuration's
    Allocator*             alloc = nullptr;      // the completion's bytes; null: general
    IoPriority             priority = IoPriority::Normal;
    u64                    user = 0;
    const void*            owner = nullptr;      // the request's: drain cancels it
};

// The module's settings: the engine module's, or a tool's queue's at http_attach.
struct HttpConfig {
    HttpCaps    caps;
    const char* user_agent = "korvid";  // no version: a version is a fingerprint (Decided 12)
    u32         requests = 64;          // requests out at once, the queue's room for them
    // The pool (H9): connections to one key (the scheme, host, port, TLS settings, and
    // connect_host or connect_to), and in all, out of net's max_conns. A request with none
    // free waits, in priority order then the order asked, inside its `connect` time; at
    // `pool`, the idle connection used longest ago is closed for it.
    u32         per_host = 6;
    u32         pool = 24;
    f64         idle = 90.0;            // an idle connection's life, or the server's Keep-Alive timeout less a second
};

// http on a tool's own queue, after net_attach: false if net is not attached, the queue
// has http already, or no room for another provider. http_detach before net_detach.
bool http_attach(IoQueue& q, Allocator* storage, const HttpConfig& config = HttpConfig{});
void http_detach(IoQueue& q);
// Closes the pool's idle connections: every one, or those to `host` (as the URL has it), for
// a program that has learned the network changed. Connections in use finish their exchange.
void http_pool_close(IoQueue& q, const char* host = nullptr);

// The request's handle. Null with a log line for a request that cannot be made: no URL, a
// method that is not a token, a header with a line break or a framing header (H2), more
// requests out than the configuration allows. Everything else is the completion's.
Handle http_request(IoQueue& q, const HttpRequest& req);
Handle http_get(IoQueue& q, const char* url, const void* owner, u64 user = 0);
Handle http_post(IoQueue& q, const char* url, Span<const u8> body, const char* content_type, const void* owner, u64 user = 0);
// A GET into a File sink at `path`, checked against `sha256` (32 bytes, copied) if given.
Handle http_download(IoQueue& q, const char* url, const char* path, const void* owner, const u8* sha256 = nullptr, u64 user = 0);

// ---- while it is out ------------------------------------------------------------------------
// The final head, once it is in (a redirect's is not): valid until the request is reaped.
// False before, and for a handle that is not an HTTP request's.
bool http_head(IoQueue& q, Handle request, HttpResponse* out);
// Where a request is: atomics the thread keeps, read when asked.
struct HttpProgress {
    HttpStage stage    = HttpStage::None; // Connect, Send, Head, Body, then Sink or Hash while a file lands
    u64       sent     = 0;               // the body's bytes sent
    u64       received = 0;               // the body's bytes delivered (decoded)
    u64       length   = 0;               // the Content-Length, when said (length_known)
    bool      length_known = false;
};
bool http_progress(IoQueue& q, Handle request, HttpProgress* out);
// A Chunks sink's bytes, as a stream's read: the count, 0 for none now, -1 at the body's end
// or the request's failure. Until the completion is reaped.
i32  http_read(IoQueue& q, Handle request, void* buf, u32 cap);
// A Pieces body's bytes, as a stream's write: false, and nothing taken, when they do not fit
// now (http_send_room says what does) or the request is over. http_send_end ends the body;
// with a size said, sending more than it, or ending short of it, fails the request.
bool http_send(IoQueue& q, Handle request, const void* data, u32 size);
u32  http_send_room(IoQueue& q, Handle request);
void http_send_end(IoQueue& q, Handle request);

// A Done completion's response: any code, 404 included. The head rides in the
// completion's bytes after the body and its NUL (Decided 8): `r`'s pointers are into
// them, alive until c.bytes.free(), and bytes.size is the body's. False for a completion
// that is not an HTTP request's Done.
bool http_result(const IoCompletion& c, HttpResponse* out);
// A Failed completion's where and why: no coherent answer was had. `code` is the head's,
// if one was read. False for a completion that is not an HTTP request's failure (a
// Cancelled one is not: it has nothing).
struct HttpFailure {
    HttpStage   stage = HttpStage::None;
    u16         code  = 0;
    i32         error = 0;
    const char* why   = "";   // the rule broken, in words
    const char* url   = "";   // the URL, its query struck
};
bool http_failure(const IoCompletion& c, HttpFailure* out);
// As http_result, from bytes alone: a blocking twin's.
bool http_bytes_result(const IoBytes& b, HttpResponse* out);

// ---- the blocking twin (H15) ------------------------------------------------------------
// The same exchange on the caller's thread, with no queue and no net thread: a NetStream
// (net_connect_now) and the same machine. `seconds` is the whole call. True for any
// coherent answer (a 404 too: http_bytes_result has the code), with the body and the head
// in `out` as a completion's; false with *err and one log line. Blocking: a paced loop's
// system that calls it is warned in dev and debug.
bool http_get_now(const char* url, IoBytes* out, f64 seconds, Allocator* alloc = nullptr, i32* err = nullptr);
// A download to a file, landing whole as a File sink's does; `sha256` (32 bytes) checked if
// given. True for a 2xx landed; false for anything else, with *err (Err::HashMismatch, or
// for an answer that is not 2xx, Err::Io with the code in the log line).
bool http_download_now(const char* url, const char* path, f64 seconds, const u8* sha256 = nullptr, i32* err = nullptr);
// The body in pieces, each handed to fn as it is decoded; fn returning false stops it (not a
// failure). True for any coherent answer, a 404 included: the pieces are its body.
bool http_each_now(const char* url, bool (*fn)(void* user, const u8* data, usize n), void* user, f64 seconds, i32* err = nullptr);
// A twin's whole answer: `bytes` holds a Memory sink's body and the head, as a completion's;
// `response` points into it. free() when done.
struct HttpResult {
    IoBytes      bytes;
    HttpResponse response;
    void free() { bytes.free(); response = HttpResponse{}; }
};
// Everything: any HttpRequest but a Pieces or Conn body, or a Chunks or Conn sink (refused,
// Err::NotSupported). Redirects, the codings, a file landed whole and the hash, with no pool:
// a connection a call. The times are the request's, `total` the whole call's.
bool http_request_now(const HttpRequest& req, HttpResult* out, i32* err = nullptr);

// The first header of that name, in any case; null if there is none.
const char* http_find(const HttpResponse& r, const char* name);
// Every header of that name, in order, up to `cap` of them; the count found (which may pass `cap`).
u32 http_find_all(const HttpResponse& r, const char* name, const char** out, u32 cap);

} // namespace kv
