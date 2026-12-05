// Korvid http: an HTTP/1.1 client (docs/design/net.md; docs/PRDs/Net-Slice-4-PRD.md).
//
// Built so far (milestone 1): what a request and a response are, the URL and its helpers,
// and the caps a response is held to. The exchange itself, written once as a machine over
// buffers that touches no socket, is the module's own (src/http_internal.h); the queue's
// requests and the blocking twins are built on it in the milestones after this one.
//
// Three aims, in the order they win when they pull apart: paranoid (nothing the far end
// sends decides how much memory is allocated, how long a request lives, where a file is
// written, or which host a secret goes to), correct and tolerant where one reading is
// possible, and easy at the top.
#pragma once
#include "korvid/core/path.h"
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
    u64                    body_bytes = 0;           // as delivered (decoded)
    u64                    wire_bytes = 0;           // as sent (coded); chunk framing not counted
    u8                     sha256[32] = {};          // of the body as delivered: always for a File sink, else when asked
    bool                   reused = false, resumed = false, decoded = false;
    HttpTook               took;
    NetAddr                peer;
    u16                    tls_version = 0;
    bool ok() const { return code >= 200 && code < 300; }
};

// The first header of that name, in any case; null if there is none.
const char* http_find(const HttpResponse& r, const char* name);
// Every header of that name, in order, up to `cap` of them; the count found (which may pass `cap`).
u32 http_find_all(const HttpResponse& r, const char* name, const char** out, u32 cap);

} // namespace kv
