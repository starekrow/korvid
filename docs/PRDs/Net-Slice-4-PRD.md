# Net Slice 4 — HTTP/1.1, the client

Dec 5, 2026 · reviewed Dec 5 (see [Decided](#decided))

## Goal and exit criteria

The fourth slice of the networking design ([docs/design/net.md](../design/net.md), slice 4
of its seven): **an HTTP/1.1 client on the I/O queue**. A program asks with a request and
gets a completion on the list it already reaps for files, with a response that is
coherent or an error that says why it is not. Over plain TCP, and over TLS wherever
`net_tls` has a backend.

Three aims, in the order they win when they pull apart:

1. **Paranoid.** The far end is a stranger. Nothing it sends decides how much memory is
   allocated, how long a request lives, where a file is written, or which host a secret
   goes to. Every size is the caller's cap or the engine's
   ([The far end is a stranger](#the-far-end-is-a-stranger-h4-h5-h6)).
2. **Correct, and tolerant where tolerance is safe.** RFC 9110 and 9112 as written. What
   servers get innocently wrong is taken when one reading of it is possible, and the
   connection it came on is then not used again; what can be read two ways is refused
   ([Tolerated, and refused](#tolerated-and-refused-h4)).
3. **Easy at the top, complete underneath.** `http_get(q, url, owner)` is a whole request.
   `HttpRequest` reaches everything a finicky server needs: the exact headers and their
   order, the request target as written, the address connected to, the version, reuse,
   resend, `Expect`, the encodings ([What a caller says](#what-a-caller-says-h1-h2)).

HTTP goes **on the net thread** ([Net Slice 2, The main
thread](Net-Slice-2-PRD.md#the-main-thread)): parsing, decoding and redirects are not the
tick's. [Net Slice 3](Net-Slice-3-PRD.md) is what this stands on.

It is done when:

- `http_get` of a real `https` URL completes `Done` with the body in `bytes` and the code,
  headers and final URL in `http_result`, on Linux, with one call to submit and one to
  read the answer (H1, H2, W10).
- A 404 completes `Done` with `code` 404. `Failed` means no coherent answer was had, and
  `http_failure` names the stage, the rule and the code if a head was read (H3).
- The response parser is held to a table of responses, each row an RFC section or a
  server seen to do it, each taken or refused as [Tolerated, and
  refused](#tolerated-and-refused-h4) says, and every row gives the same result whole,
  split at every byte, and a byte at a time (H4, H20).
- No response makes the client allocate past its caps. A counting allocator in the tests
  holds every exchange to a bound worked out from `HttpCaps` and the sink's `max_bytes`,
  the fuzzer's included (H5, H20).
- A fuzzer that mutates good responses runs ten minutes under each sanitizer: every
  request completes exactly once; none completes `Done` with bytes other than the ones
  the server's script meant; a response gives the same result however it is cut (H20).
- Connections are reused, six a host. A reused one that turns out dead is retried once
  on a fresh one, only when the request is safe to send twice. Bytes that arrive on an
  idle connection cost it its place (H9).
- Redirects follow each code's method rule, drop secrets when the origin changes, and
  refuse `https` to `http`, a scheme that is not HTTP, and a public host sending the
  client to a private or loopback address (H10).
- `gzip` and `deflate` bodies are decoded as they stream, in bounded memory, with a ratio
  cap; a bomb fails `Err::TooBig` having cost the caps and no more (H11).
- A download to a file lands whole or not at all, verifies a SHA-256 when given one,
  resumes after a cut, and never writes anywhere the caller did not name (H12, H13).
- Every sink (`Memory`, `File`, `Chunks`, `Conn`, `Discard`) and every body (memory, a
  file, a connection, pieces from the owner) works, with backpressure both ways (H7, H8).
- The blocking twins give the same answers from the same parser, with no queue and no
  thread (H15).
- A request through a proxy works for `http` and, by `CONNECT`, for `https` (H16).
- The main thread parses nothing, inflates nothing and writes no file: shown by counters
  (M1).
- `/net/http` lists requests and the pool; `--net-log` writes each connection's timeline
  and each exchange's heads with secrets struck out (H17, H18).
- sockit2m has HTTP rows and its README their numbers: requests a second with and
  without reuse, download throughput to memory and to a file, and the net thread's
  longest pass and a frame's p99 with a download beside a busy stream (W9).

## What the code has

Checked Dec 5 on `network` (e8508c42).

| ID | Where | What is there now |
|---|---|---|
| H1 | — | No `http` module, no URL parser anywhere in the tree. `net.md` has `HttpRequest` and the sink table as a sketch |
| H3 | core `os_error.h` | `Malformed`, `TooBig`, `TimedOut`, `Invalid`, `Io`, `NoSpace`, `NotSupported`; own names from `Err::Own`: `NoName` and the eight TLS names, to `Own + 9` |
| H3 | platform `io.h` | `IoCompletion` has `status`, `error`, `bytes` (`data`, `size`, `alloc`), `made`, `user`. Nowhere for a code or headers. `net_lookup_result(c, &out)` reads its answer out of `bytes`: the precedent |
| H5 | — | The design's `NetCaps` does not exist. `IoMountCaps` is the model: a stranger's sizes are its own word |
| H6 | net `net.h` | A connect goes wherever the name resolves. Nothing says "not loopback, not a private address" |
| H7 | platform `io.h` | `io_rename` replaces in one step; `io_copy_file` hashes as it streams; `IoFileWriter` writes in pieces and blocks. No temporary-name helper, no `fsync` call in the public interface |
| H11 | inflate `inflate.h` | `inflate_gzip` buffer to buffer. `InflateStream` takes input in pieces but writes into **one output buffer the size of the whole result**, raw or zlib only. No window, no gzip in pieces: a body of unknown size cannot be decoded with it |
| H14 | net `net_internal.h`, `conn.cc` | Everything on the thread is `net`'s own: `NetConn`, the pass, the wait. **No way for another module to run on the net thread** or to hold a connection there. A stream's holder calls (`IoQueue::read`, `write`) go through the queue's handle pool, which is the main thread's |
| H14 | net `conn.cc` | A TLS handshake starts when the race is won and at no other time. A `CONNECT` tunnel needs one started on a connection already open |
| H14 | platform `io_provider.h` | Up to 8 providers a queue, each with its own request count. `net` is one (`max_conns` + 64 requests) |
| H15 | net `NetStream` | The blocking stream, TLS behind it. What the twins are written on |
| H16 | core `os_process.h` | `os_env_set`; reading the environment is `getenv` where it is used |
| H17 | net `mount.cc` | `/net/conns`, `/net/listeners`, `/net/tls`, `/net/stats` |
| H18 | — | No `--net-log` ([Net Slice 2](Net-Slice-2-PRD.md): "comes with HTTP") |
| H20 | net_peer `peer.h` | `Expect` compares exact bytes: a request whose headers the test does not spell out byte for byte cannot be expected. `net_peer_every_split` runs a script at every cut of one `Send` |
| — | net_tls | OpenSSL on Linux; SChannel on Windows (slice 3's milestone 6, built Dec 5) |
| — | core `sha256.h`, `base64.h`, `json.h` | A streaming hash; base64 for Basic; a JSON reader for what comes back |
| — | idna | `idna_from_utf8`: the host of a URL goes through it once, as a connect's name does |

## The main thread

The slice 2 rule again: **the main thread does only what cannot be done anywhere else.**

| on the main thread | what it is | cost |
|---|---|---|
| submitting | the request copied into one block: the URL, the headers, a memory body unless it is lent | one allocation; a `memcpy` of the body's size, or none with `HttpBody::lent` |
| `http_head`, `http_progress` | a copy of what the thread wrote once, and atomics | when asked |
| `http_read` (a `Chunks` sink), `http_send` (a body in pieces) | a copy out of or into a bounded queue, as a stream's | the bytes copied; no lock, no allocation |
| the pump's collection | finished exchanges moved onto owners' lists | proportional to completions |
| `http_result`, `http_failure` | pointers into the completion's `bytes` | none |

**What is the thread's**: the URL's parse and the host's `idna`, the pool, the proxy's
choice, the connect, sending, every byte of parsing, redirects, inflating, a `Memory`
sink's buffer and its growth, every log line. **What is neither's**: a `File` sink's
writes, hash, `fsync` and rename, which are a thread of their own
([Decided](#decided) 2). A request that cannot be made (no URL, a header with a line
feed in it) is refused at the call with a null handle and a log line, as `net_connect`
refuses: that check is a scan of the caller's own strings.

## What is built

### The module (H14)

```
http      requests, sinks, redirects, the pool, proxies           deps: core, platform, net, inflate
net_tls   (unchanged) named by a program that wants https
net       gains a seam: a guest on its thread
inflate   gains a windowed stream
```

`http` is an engine module that adds a provider of its own to the platform's queue (the
second of eight), so its requests have their own count (64 unless said) and a storm of
them refuses no connect. `http_attach(q, storage, config)` is for a tool's queue, after
`net_attach`. A program that asks for an `https` URL without `net_tls` in its deps gets
`Err::NoTls` with the module named, as a connect does.

### A guest on the net thread (H14, net)

HTTP has to run where the bytes are. Nothing lets it today, so `net` gains a seam, public
as `tls_backend.h` is and for the same reason: one module fills it and a test can.

```cpp
// korvid/net/guest.h: another module's work on the net thread. Every call is the thread's
// (the pump's, Inline) but net_guest_add.
struct NetGuest {
    const char* name = "";                     // "http"
    void*       user = nullptr;
    void (*pass)(void* user, f64 now) = nullptr;       // once a pass of the thread's, after its connections are served
    f64  (*deadline)(void* user) = nullptr;            // the nearest time it has work at, or -1
    void (*stop)(void* user) = nullptr;                // detach: close what it holds
};
u32  net_guest_add(IoQueue& q, const NetGuest& g);     // 0: no room (4 at most)
void net_guest_wake(IoQueue& q);                       // any thread: a pass soon

// A connection the guest holds, on the thread: never adopted by the main thread unless
// handed over. The same connect as net_connect's (idna, the lookup, the race, TLS).
struct NetGuestConn;
NetGuestConn* net_guest_connect(IoQueue& q, u32 guest, const NetConnectRequest& req);
i32  net_guest_state(NetGuestConn* c, i32* err);       // 0 connecting, 1 up, -1 failed (*err)
i32  net_guest_read(NetGuestConn* c, void* buf, u32 cap);        // as IoQueue::read
u32  net_guest_peek(NetGuestConn* c, const u8** data);           // what has arrived, as one run, not taken
void net_guest_take(NetGuestConn* c, u32 n);
bool net_guest_write(NetGuestConn* c, const void* data, u32 size);
u32  net_guest_room(NetGuestConn* c);
void net_guest_shut(NetGuestConn* c);
void net_guest_close(NetGuestConn* c);
// TLS begun on a connection already up (a CONNECT tunnel): its state is 0 again until the
// handshake ends, on the handshake thread as any other.
bool net_guest_start_tls(NetGuestConn* c, const NetTls& tls, const char* name);
// The connection becomes an ordinary stream of `owner`'s (a 101, a CONNECT a caller asked
// for): a NetDone with `made`, adopted at the pump.
IoStream* net_guest_hand_over(NetGuestConn* c);
void net_guest_info(NetGuestConn* c, NetConnInfo* out);
```

- **A guest's connection is a `NetConn` with its stream's two queues**, as any other, and
  the guest is the holder, on the thread. The holder's side of a stream is reached today
  through the queue's handle pool, which is the main thread's, so `platform` gains the
  same calls by pointer (`io_stream_hold_read`, `_peek`, `_take`, `_write`, `_room`,
  `_shut`, `_close`). The cost is the copy a stream already has. The gain is that
  `conn.cc`'s paths, TLS, backpressure, `/net/conns`, and the hand-over to an ordinary
  holder (`io_stream_adopt`) need nothing new. The slice measures the copy (W9); if it
  shows, a guest connection without queues is the next step and the seam does not change.
- **`deny`** is a new field of `NetConnectRequest`, for any connect: address classes the
  lookup's answer is filtered of before the race, `kNetDenyLoopback`, `kNetDenyPrivate`
  (RFC 1918, `fc00::/7`), `kNetDenyLinkLocal`. Nothing left is `Err::Denied` with a log
  line naming what was dropped. It is what a redirect's guard is made of
  ([Redirects](#redirects-h10)).
- **A guest's pass has a budget**: `http` moves at most 256 KiB an exchange a pass, then
  asks for another pass at once, as a splice moves one queue a pass
  ([Net Slice 3](Net-Slice-3-PRD.md#status), "Splice, one queue a pass").
- **Inline**: the pump runs the guests' passes with the rest. Every test runs both ways.

### What a caller says (H1, H2)

The top, which is most requests a game makes:

```cpp
Handle http_get(IoQueue& q, const char* url, const void* owner, u64 user = 0);
Handle http_post(IoQueue& q, const char* url, Span<const u8> body, const char* content_type,
                 const void* owner, u64 user = 0);
Handle http_download(IoQueue& q, const char* url, const char* path, const void* owner,
                     const u8* sha256 = nullptr, u64 user = 0);   // resumes; lands whole

// A later tick, from the owner's list:
HttpResponse r;
if (c.request == h && http_result(c, &r) && r.ok()) use(c.bytes);   // NUL-ended, as a file's
c.bytes.free();
```

Underneath, one record. Every field has a default that is the common case:

```cpp
struct HttpHeader { const char* name; const char* value; bool secret = false; };

struct HttpRequest {
    const char*  method = "GET";               // any token; copied
    const char*  url    = nullptr;             // http or https; copied
    Span<const HttpHeader> headers;            // after the engine's own, in this order, spelled as given
    HttpBody     body;                         // none, memory, a file, a connection, pieces (below)
    HttpSink     sink;                         // where the response's body goes (below)
    HttpTimes    times;                        // connect 30 s, first byte 60 s, head 30 s, stall 30 s, total none
    u8           redirects = 5;                // followed at most; 0: the 3xx is the answer
    const u8*    sha256 = nullptr;             // 32 bytes the body must hash to; copied
    const NetTls* tls = nullptr;               // null: the system's roots. Copied
    u32          flags = 0;                    // kHttp* (below)
    HttpVersion  version = HttpVersion::V11;   // or V10, for a peer that wants it
    HttpReuse    reuse  = HttpReuse::Pool;     // Pool; Fresh (a new connection, pooled after); Close (Connection: close, never pooled)
    HttpResend   resend = HttpResend::Safe;    // Safe (GET HEAD PUT DELETE OPTIONS); Never; Always
    HttpExpect   expect = HttpExpect::Auto;    // Auto (a body past 1 MB); Never; Always
    const char*  target = nullptr;             // the request target sent, exactly: "*", an absolute URL, a path the engine would have encoded otherwise
    const char*  connect_host = nullptr;       // connect here instead of the URL's host; Host, SNI and the
    u16          connect_port = 0;             //   certificate's name stay the URL's
    NetAddr      connect_to;                   // or to exactly this address
    NetFamily    only = NetFamily::None;       // one family's addresses
    const char*  upgrade = nullptr;            // "websocket": a 101 completes with the connection as `made`
    HttpProxyUse proxy = HttpProxyUse::Auto;   // Auto (the configuration's); None; or
    const char*  proxy_url = nullptr;          //   this one
    const HttpCaps* caps = nullptr;            // null: the configuration's
    Allocator*   alloc = nullptr;              // the completion's bytes; null: general
    IoPriority   priority = IoPriority::Normal;
    u64          user = 0;
    const void*  owner = nullptr;
};
Handle http_request(IoQueue& q, const HttpRequest& req);
```

**Headers, at three depths.**

- *By default* the engine sends `Host`, `User-Agent`, `Accept: */*`, and
  `Accept-Encoding: gzip, deflate` when it will decode, then the caller's, then the
  framing it works out itself (`Content-Length` or `Transfer-Encoding: chunked`,
  `Expect`, `Connection`, `Upgrade`).
- *By name*: a caller's header with the name of one of the first four replaces it, and
  with an empty value removes it (`{"User-Agent", ""}`). Order and spelling are the
  caller's, since some servers read both.
- *`kHttpBare`*: the engine adds `Host` and the framing and nothing else.

The framing headers are never the caller's to write: one in `headers` refuses the request
(`Err::Invalid`) with a line naming the field that says the same thing (`body`,
`expect`, `reuse`, `upgrade`). A client that sends a `Content-Length` it did not count is
the one smuggling. `kHttpOwnHost` lets `Host` be given, for a virtual host under test.

**`secret`** marks a header that is struck from every log and dropped when a redirect
changes origin. `Authorization`, `Proxy-Authorization` and `Cookie` are secret whether
marked or not.

**Flags**, each off by default:

| flag | what |
|---|---|
| `kHttpBare` | no `User-Agent`, `Accept` or `Accept-Encoding` of the engine's |
| `kHttpOwnHost` | `Host` may be given in `headers` |
| `kHttpNoDecode` | no `Accept-Encoding` sent; the body arrives as sent, `Content-Encoding` and all |
| `kHttpLenientLines` | a bare line feed ends a line ([Tolerated, and refused](#tolerated-and-refused-h4)) |
| `kHttpLenientEnd` | a read-to-close body over TLS that ends without TLS's close is taken |
| `kHttpAllowDowngrade` | a redirect from `https` to `http` is followed |
| `kHttpAllowPrivate` | a redirect from a public address to a private or loopback one is followed |
| `kHttpAnyHost` | a request with its own `tls` follows a redirect to another host |
| `kHttpKeepMethod` | a 301 or 302 to a `POST` is sent again as `POST` |
| `kHttpNoErrorBody` | a `File` sink's response that is not 2xx: no body kept at all |
| `kHttpAllowUserinfo` | `user:password@` in the URL is taken and sent as `Authorization: Basic`; struck from logs ([The request's side](#the-requests-side-h2)) |

**Bodies** (H8):

| body | sent as | resent on a retry or a 307 |
|---|---|---|
| `HttpBody::memory(span)` | copied at the call; `Content-Length` | yes |
| `HttpBody::lent(span)` | not copied: the caller keeps it until the completion | yes |
| `HttpBody::file(path)` | read on the file thread; `Content-Length` from its size at open, and a file that changes size under the send fails the request | yes |
| `HttpBody::conn(stream)` | the stream read to its end, lent to the request ([Decided 15](#decided)); chunked | no |
| `HttpBody::pieces()` | what the owner gives with `http_send(q, h, data, size)`, bounded as a stream's write is, ended with `http_send_end`; chunked, or `Content-Length` when `size` is said | no |

**Sinks** (H7):

| sink | the body goes | the completion has |
|---|---|---|
| `HttpSink::memory(max_bytes = 16 MB)` | into `alloc` | `bytes`, NUL-ended as a file's |
| `HttpSink::file(path, resume = true, sync = true)` | beside the path, renamed when whole ([Downloads](#downloads-h12-h13)) | the size and the SHA-256, in the result |
| `HttpSink::chunks(limit = 256 KiB)` | a bounded queue the owner drains: `http_read(q, h, buf, cap)`, as a stream's `read` | the count |
| `HttpSink::conn(stream)` | another stream's outbound queue, at its pace, lent to the request ([Decided 15](#decided)) | the count |
| `HttpSink::discard()` | nowhere: counted and hashed | the count |

`max_bytes` is on every sink (none unless said, but for `memory`). A consumer that is
slow slows the download: the thread stops reading the socket. For `chunks` and `conn`,
and for anything that wants progress, the head is there before the completion:

```cpp
bool http_head(IoQueue& q, Handle request, HttpResponse* out);     // true once the final head is in; valid until the request is reaped
bool http_progress(IoQueue& q, Handle request, HttpProgress* out); // the stage, bytes sent and received, the length if said
```

**Times.** `connect` is `net`'s: the lookup, the race and the handshake, and the wait
for one of the host's six connections. `first_byte` runs from the request's last byte
sent to the status line's first. `head` from there to the head's end. `stall` is the
longest either direction may make no progress in the body. `total` is the whole request,
redirects included. `min_rate` (bytes a second over 30 s, 0: off) is for a caller who
will not be trickled at. Each ends the request `Err::TimedOut` with the stage in the
failure.

**Helpers**, because a URL built by `snprintf` from a player's text is the usual way a
request goes wrong:

```cpp
bool http_url_parse(const char* url, HttpUrl* out, const char** why = nullptr);  // scheme, host (ASCII), port, path, query
void http_url_escape(const char* text, PathBuf& out);                             // one path segment or one value
void http_url_query(PathBuf& url, const char* name, const char* value);           // appends ?name=value or &name=value, both escaped
const char* http_find(const HttpResponse& r, const char* name);                   // the first of that name, any case; null
u32  http_find_all(const HttpResponse& r, const char* name, const char** out, u32 cap);
```

### What comes back (H3)

```cpp
struct HttpResponse {
    u16  code = 0;                      // 100 to 599
    HttpVersion version;                // what the server said
    const char* reason = "";            // as sent; bytes, not promised UTF-8
    Span<const HttpHeader> headers;     // as received: order kept, names as spelled, values trimmed
    Span<const HttpHeader> trailers;    // a chunked body's; never mixed into `headers`
    const char* url = "";               // the final one, after redirects
    u8   redirects = 0;
    HttpFraming framing;                // None, Length, Chunked, Close
    u64  body_bytes = 0, wire_bytes = 0;// as delivered; as sent (they differ when decoded)
    u8   sha256[32] = {};               // of the body as delivered: always for a File sink, else when asked
    bool reused = false, resumed = false, decoded = false;
    HttpTook took;                      // lookup, connect, handshake, first byte, total: seconds
    NetAddr peer;  u16 tls_version = 0;
    bool ok() const { return code >= 200 && code < 300; }
};
bool http_result(const IoCompletion& c, HttpResponse* out);   // Done, and an HTTP request's
struct HttpFailure { HttpStage stage; u16 code; const char* why; const char* url; };
bool http_failure(const IoCompletion& c, HttpFailure* out);   // Failed: where and why, in words
```

- **A status is an answer, not a failure** (the design's rule). `Failed` means no
  coherent answer.
- **The head rides in the completion's `bytes`**, after the body and its terminator, in
  the one allocation, and `http_result` gives pointers into it: nothing else to free,
  nothing that dies when the completion is taken, and `bytes.size` is still the body's.
  `net_lookup_result` is the precedent. A sink that is not `memory` has a `bytes` of
  size 0 that holds only the head ([Decided](#decided) 8).
- **`HttpStage`** says where it failed: `Url`, `Proxy`, `Lookup`, `Connect`, `Tls`,
  `Send`, `Head`, `Body`, `Decode`, `Sink`, `Hash`, `Redirect`. With a head read, `code`
  has it.
- **`framing == Close`** tells the caller the length was never stated: the body ended
  because the connection did. Over plain TCP nothing more can be known about it.

**Errors** (core). Existing names where they fit, four new ones past `TlsTruncated`:

| name | means | words |
|---|---|---|
| `Malformed` | a head or a framing that breaks the grammar, or can be read two ways; a compressed body that does not decode | (as now) |
| `TooBig` | past a cap: the head, a header count, the sink's `max_bytes`, the ratio | (as now) |
| `Denied` | an address class the request may not connect to | (as now) |
| `NotSupported` | a transfer or content coding the client does not have | (as now) |
| `HttpTruncated` | the connection ended inside a head or a body whose length was stated | "response cut short" |
| `HttpRedirect` | a redirect that may not be followed, or one too many | "redirect refused" |
| `HttpProxy` | the proxy refused, or wants credentials | "proxy refused the request" |
| `HashMismatch` | the body is whole and is not the one asked for | "content does not match its hash" |

Every failure is one log line: the method, the URL with its query struck, the address,
the stage, the rule broken in words, and how long it took.

### The far end is a stranger (H4, H5, H6)

`HttpCaps`, the design's `NetCaps` under the name of the module that has them, set in the
configuration and overridable a request:

| cap | default | what it bounds |
|---|---|---|
| `head_bytes` | 64 KiB | a status line and its headers, each head (an interim one included) |
| `headers` | 100 | fields in a head |
| `interim` | 8 | 1xx responses before the final one |
| `trailer_bytes`, `trailers` | 16 KiB, 32 | a chunked body's trailer section |
| `chunk_line` | 1 KiB | a chunk's size line, extensions included |
| `url_bytes` | 8 KiB | a request's URL, and a `Location` |
| `ratio`, `ratio_after` | 200, 1 MiB | decoded to encoded, checked once that much is decoded |
| `error_body` | 64 KiB | what is kept of a response that is not 2xx, for a `File` sink |
| `drain_bytes` | 64 KiB | what is read and dropped of a redirect's body to keep its connection |

The rules the caps serve:

- **Memory follows bytes received, never bytes promised.** A `Content-Length` past
  `max_bytes` fails before anything is allocated. One under it reserves at most 64 KiB
  and grows by doubling to the stated length as the bytes come: a server that promises 16
  MB and sends nothing holds 64 KiB. A chunk's size reserves nothing.
- **Every number is parsed into 64 bits with the overflow refused**, never wrapped: a
  `Content-Length` of twenty digits, a chunk size of seventeen hex digits, a
  `Content-Range`, a port.
- **A request's memory is bounded by its caps before it starts**: the head buffer (to
  `head_bytes`), the trailer, one inflate state and window (43 KiB) when a body is coded,
  the sink's bound. The tests' counting allocator holds each exchange to that sum.
- **The server names no file.** A `File` sink writes at the caller's path and beside it.
  `Content-Disposition` is a header in the response and nothing more.
- **The server sends secrets nowhere.** [Redirects](#redirects-h10) says where a secret
  header, a client certificate and a body may follow.
- **The server does not choose the address**, past the name the caller gave: `deny` on a
  redirect's connect.
- **Time is bounded** by `HttpTimes`; a trickle by `min_rate` or `total` when the caller
  says. An endless run of `100 Continue` ends at `interim`.
- **What goes into a log is escaped.** A reason phrase and a header value are bytes from
  a stranger: control bytes are written `\xNN` in every log line, in `/net` and in the
  wire log.
- **A connection never carries two answers at once.** No pipelining. One request, its
  response read to its end, then the next; anything that arrives outside that order
  closes the connection.

### Tolerated, and refused (H4)

The rule for all of it: **a response is taken only if it can be read one way.** Where a
server's mistake leaves one reading, it is taken, counted in `/net/http`, and **the
connection is closed after the response** rather than pooled, so nothing that follows on
it is ever trusted. Where two readings are possible, it is `Err::Malformed` with the rule
in the log line. Leniency past that is a flag on the request, never a default.

**The status line and the head.**

| the server sends | then |
|---|---|
| `HTTP/1.0`, or `HTTP/1.` and any other digit | taken; 1.0 is not reused unless it says `Connection: keep-alive` with a length |
| any other version, `ICY 200 OK`, no `HTTP/` at all | refused: not HTTP/1 |
| no reason phrase, with or without the space before it | taken |
| a reason phrase with bytes past ASCII | taken, as bytes |
| a code that is not three digits, or under 100 or over 599 | refused |
| blank lines before the status line, on a reused connection | up to 2 taken (an old server's stray CRLF after a `POST`) |
| a bare CR anywhere in the head | refused |
| a bare LF ending a line | refused; taken with `kHttpLenientLines`, and then not reused |
| a NUL, or a control byte other than a tab, in a value | refused |
| a header line with no colon, an empty name, a name with a byte that is not a token's | refused |
| a space between a name and its colon | refused: it is how `Transfer-Encoding : chunked` is hidden from one reader |
| a folded line (one that starts with a space or a tab) | joined with one space, as RFC 9112 asks of a client; refused as the first line, or in a framing header |
| bytes past ASCII in a value | taken, as bytes: `HttpResponse` promises no encoding |
| spaces and tabs round a value | trimmed |
| the same header twice | both kept, in order; `http_find` gives the first |
| a head past `head_bytes`, or more than `headers` fields | `Err::TooBig` |
| a 1xx nobody asked for (102, 103) | skipped, counted, to `interim` |
| a 101 when no upgrade was asked | refused |
| a final response before the request's body is all sent | taken; the body stops, and the connection is closed after |

**Framing**, in RFC 9112's order (section 6.3):

| the server sends | then |
|---|---|
| a response to `HEAD`, a 1xx, a 204, a 304 | no body, whatever the headers say; a `Content-Length` there is a header |
| a 2xx to `CONNECT` | a tunnel; its `Content-Length` and `Transfer-Encoding` are ignored, as the RFC says |
| `Transfer-Encoding: chunked` (any case) | chunked |
| `Transfer-Encoding` and `Content-Length` together | refused: the smuggler's pair |
| `Transfer-Encoding` in an HTTP/1.0 response | refused |
| `Transfer-Encoding` that names anything but `chunked`, names it twice, or comes twice | refused (`NotSupported` for a coding, `Malformed` for the rest): the client asked for none |
| one `Content-Length` of digits | that length |
| several `Content-Length`s, or a list in one, every value the same | that length, not reused |
| several that differ | refused |
| a `Content-Length` with a sign, a space inside, hex, nothing, or past 2^63 | refused |
| neither | read to close: `framing` is `Close` |
| fewer bytes than the length, then the end | `Err::HttpTruncated`. A `File` sink with `resume` keeps what came |
| more bytes than the length | the body is the length; the rest closes the connection |
| bytes after a 204 or a 304 | the same: the response stands, the connection goes |

**Chunked.**

| the server sends | then |
|---|---|
| spaces or tabs after the size, before the CRLF or the `;` | taken (old Apache and IIS pad the size) |
| `0x`, a sign, a space before the size, no digits | refused |
| extensions | skipped, inside `chunk_line` |
| anything but CRLF after a chunk's data | refused |
| trailers | kept apart in `trailers`, to their caps; never read for framing, never merged |
| the end after the last chunk's line and before the final CRLF | taken: the body is whole; not reused |
| the end before the last chunk | `Err::HttpTruncated` |

**The end of the connection** ([Net Slice 3](Net-Slice-3-PRD.md#the-ends-of-a-tls-stream-t10)
left this to here):

| over TLS, the socket ends without TLS's close | then |
|---|---|
| after a body whose length or last chunk was met | nothing: the response is whole. Half the web's servers do it |
| inside a body with a length, or chunked | `Err::HttpTruncated` |
| where the end is what delimits the body (`framing == Close`) | `Err::TlsTruncated`: a body cut by someone in the middle cannot be told from a whole one. Taken with `kHttpLenientEnd`, or when the request has a `sha256`, which settles it |

**The pool's side.** A pooled connection that receives a byte, or ends, while idle is
dropped; one found readable when it is taken for a request is dropped and another used.

### The request's side (H2)

The client is held to the same grammar it holds servers to, because a game builds
requests from what players type.

- **The method** is a token of 32 bytes at most. **A header's name** is a token; **its
  value** has no CR, LF or NUL. Otherwise no request is made: a null handle, a log line
  naming the header, and nothing on the wire.
- **The URL**: `http` or `https`, any case. The host is a name (through `idna`, once), an
  IPv4 address in dotted decimal as `net_addr_parse` reads it, or an IPv6 address in
  brackets. `0x7f.1`, `2130706433` and a name whose last label is all digits are refused:
  they are how a filter is told one host and a resolver another. A port is 1 to 65535.
  **`user:password@` is refused** unless the request says `kHttpAllowUserinfo`, with a
  line that names the flag: it is how `https://trusted.example@evil.example/` is made to
  look like somewhere else. With the flag, the two are percent-decoded and sent as
  `Authorization: Basic`, a secret header like any other (a caller's own `Authorization`
  wins, and the URL's is then dropped), and they are never part of the URL again: struck
  from every log line, from `/net/http` and the wire log, and absent from the final URL
  in the response and the failure. A redirect that changes origin drops them with the
  header; a `Location` that carries its own is refused, flag or no
  ([Decided](#decided) 9).
- **The path and query**: bytes past ASCII are percent-encoded as UTF-8, a space is
  `%20`, a `%` not followed by two hex digits is `%25`, and what is already encoded is
  left alone (the design's rule). A control byte refuses the URL. The path is sent as
  written, dot segments and all: some servers mean them. The fragment is not sent. No
  path is `/`.
- **`target`** replaces the encoded path and query with exactly what is given (no control
  byte, no space), for `OPTIONS *`, an absolute form, or an encoding a server insists on.
- **`Expect: 100-continue`** on a body past 1 MB (or as `expect` says): the body waits 1
  second for the 100 or a final response, then goes anyway, as RFC 9110 has it. A final
  response instead costs no upload.
- **A body from a connection or in pieces** is chunked. To a peer of `version` `V10` it
  cannot be: the request is refused unless a size is said.

### The pool (H9)

- **The key** is the scheme, the ASCII host, the port, the TLS configuration's hash
  (slice 3's canonical bytes), the proxy, and `connect_host` or `connect_to`. Two
  requests share a connection only when all of it is equal.
- **Six a host, 24 in all** (`HttpConfig`), out of `net`'s `max_conns`. A request with no
  connection free waits in priority order, then in the order asked, inside its `connect`
  time. At the total, the idle connection used longest ago is closed for the newcomer.
- **Idle for 90 s closes it**, or for the server's `Keep-Alive: timeout=N` less a second
  when that is shorter. `Connection: close`, HTTP/1.0 without keep-alive, a read-to-close
  body, anything tolerated above, a failure, a cancel mid-response: not pooled.
- **A request on a reused connection that fails before a byte of response** is sent once
  more on a fresh connection, when `resend` allows and the body can be sent again. A
  failure after the first byte is the request's failure: the server may have acted.
- **`http_pool_close(q, host = nullptr)`** closes idle connections (all, or a host's),
  for a program that has learned the network changed.
- **Measured**: a full handshake against a reused connection, by host, in sockit2m and
  against a real host. Slice 3 left session resumption to this number: if a pool with
  six a host still makes a handshake for more than one request in ten in the download
  scenario, resumption goes to review with it.

### Redirects (H10)

- **301, 302, 303, 307, 308**, when a `Location` is there; without one the 3xx is the
  answer. 303 becomes `GET` (a `HEAD` stays). 301 and 302 turn a `POST` into a `GET` and
  keep any other method. 307 and 308 keep the method and the body; a body that cannot be
  sent again makes the 3xx the answer, with a log line.
- **`Location`** may be absolute, `//host/path`, a path, or relative, resolved as RFC
  3986 section 5.2 does, dot segments removed. Spaces and bytes past ASCII in it are
  encoded and it is followed (servers send them). Refused (`Err::HttpRedirect`): a scheme
  that is not `http` or `https`, a `user@`, one past `url_bytes`, several `Location`s
  that differ, the same method and URL a second time in one chain, and the sixth hop.
- **What does not cross an origin** (scheme, host and port): `Authorization`, `Cookie`,
  every `secret` header. A method that became `GET` loses the body's headers too.
- **`https` to `http` is refused**, unless `kHttpAllowDowngrade`.
- **A public host may not send the client to a private one.** A redirect's connect
  carries `deny` for loopback, private and link-local addresses when the response came
  from an address that was none of those, unless `kHttpAllowPrivate`. It is checked on
  the addresses the name resolves to, so a name that points at `127.0.0.1` is caught as
  the literal is. Without it any server a game talks to can aim the game at the player's
  router, or at a tool on loopback, the engine's own CLI port among them. Through a proxy
  the lookup is the proxy's and only a literal can be checked; the log says so.
- **A request with its own `tls` stays on its host**, unless `kHttpAnyHost`: its pins and
  roots were chosen for that host, and its client certificate is not for showing to
  whoever a server names.
- **A redirect's own body** is read and dropped to `drain_bytes` to keep the connection;
  past that the connection is closed instead.
- The completion has the final URL and the count; the wire log has every hop.

### Encodings (H11)

- **Asked for and decoded**: `gzip` (and `x-gzip`) and `deflate`. One coding a response;
  two or more, or one not asked for (`br`, `zstd`), is `Err::NotSupported`, since the
  server was told what the client has. With `kHttpNoDecode` nothing is asked and whatever
  comes is delivered as sent.
- **`deflate` is taken either way**: zlib-wrapped as the RFC says, or raw as some servers
  have always sent it, told apart by the first two bytes.
- **`gzip` in pieces**: the header's optional fields skipped, the CRC-32 and the length
  checked, members after the first decoded (RFC 1952 allows them). Anything else after
  the last member is `Err::Malformed`, as is a stream that ends early or a checksum that
  fails.
- **The window is the engine's**: `inflate` gains a stream that writes through a 32 KiB
  window into whatever buffer it is handed, so output is bounded by the caller and input
  arrives as it does:

  ```cpp
  struct InflateWindow { /* tinfl's state, the window, the framing's own state: 43 KiB */ };
  void       inflate_window_init(InflateWindow& s, InflateFraming f);  // Raw, Zlib, Gzip, ZlibOrRaw
  // Uses what it can of `src`, fills what it can of `dst`. Ok at the stream's end.
  InflateOut inflate_window(InflateWindow& s, const void* src, usize src_len, void* dst, usize dst_cap, bool more);
  ```

  One is allocated when a coded body begins and freed with the exchange.
- **A bomb costs the caps.** The sink's `max_bytes` bounds the output outright. Where
  there is none (a file, a queue), `ratio` does: past `ratio_after` decoded, more than
  200 out for each byte in is `Err::TooBig`. Deflate cannot pass 1032, and a body of real
  text rarely passes 20.
- **A hash, a range and a resume are of the file, so they ask for no coding.** A request
  with `sha256`, a `Range` header, or a `File` sink sends no `Accept-Encoding`. A server
  that codes the body anyway is decoded, and the hash is of what was decoded; with a
  range or a resume it is `Err::Malformed`, since a range of a coded stream cannot be
  joined to anything. **This changes the design**, which had the hash "of the bytes as
  sent": the same file hashes differently by the server's mood under that rule
  ([Decided](#decided) 4).

### Downloads (H12, H13)

- **Landing whole.** A `File` sink writes `<path>.part` in the same directory, then
  `fsync`s (unless `sync` is off), then renames over `<path>`. A reader sees the old file
  or the new one. A failure leaves `<path>` untouched.
- **Not 2xx never touches the file**: the body goes to memory, to `error_body`, and comes
  back in `bytes` so the server's explanation can be logged.
- **The hash** is computed as the bytes are written. With `sha256` given, a mismatch is
  `Err::HashMismatch`, the part is removed, and nothing is renamed.
- **Resume.** With `resume`, a cut leaves `<path>.part` and beside it `<path>.part.kv`: the
  URL, the validator the server gave (a strong `ETag`, else `Last-Modified`, each as
  sent), and the length. The next request for the same URL and path sends
  `Range: bytes=N-` and `If-Range`, and:

  | the server answers | then |
  |---|---|
  | 206 with `Content-Range: bytes N-M/T`, `N` the one asked | appended. The part's first `N` bytes go through the hash first |
  | 206 with any other start, a total that differs from the one saved, or `multipart/byteranges` | `Err::Malformed`; the part is removed |
  | 200 | the whole thing: the part is started over |
  | 416 with `*/T` and the part is `T` bytes | nothing to fetch: hashed, and landed if it matches (or if no hash was given) |
  | 416 otherwise | the part is removed and the request made again without a range, once |

  No validator, or only a weak `ETag`, saves nothing: the next request starts over. The
  record beside the part is the engine's own and is read as a stranger's all the same.
- **The file thread** ([Decided](#decided) 2). A `File` sink's writes, its hash, the
  `fsync` and the rename, and a `file` body's reads, run on a thread of `http`'s started
  at the first of them. The net thread hands it filled blocks of 64 KiB through a bounded
  list (16 blocks); the list full is the backpressure, and the socket is not read. A
  `fsync` is tens of milliseconds on a good day and seconds on a bad one, and SHA-256 of
  a 2 GB patch is seconds of CPU: slice 3's burst number is what happens when either sits
  in the net thread's pass.
- **A disk that fills** is `Err::NoSpace` at stage `Sink`; the part stays when `resume`
  is on.
- **Revocation's room** ([Net Slice 3, Revocation, later](Net-Slice-3-PRD.md#revocation-later)):
  an exchange has one step, `finish`, between its last byte and its completion or its
  rename. Nothing waits there in this slice. It is where the verdict will be waited for.

### Upgrade, and a tunnel a caller asks for (H19)

With `upgrade` set the request sends `Connection: Upgrade` and `Upgrade: <that>`. A 101
that names the same protocol completes `Done` with the connection as the completion's
`made`: an ordinary stream of the owner's from then on, with whatever the server sent
after its head already in it. Any other response is an ordinary answer. A `CONNECT` a
caller makes completes the same way on a 2xx. WebSocket's framing is slice 6; this is the
piece of it that is HTTP's.

### Proxies (H16)

- **Which**: `HttpConfig::proxy` if set; else `HTTPS_PROXY`, `HTTP_PROXY`, `ALL_PROXY`
  and `NO_PROXY` (either case, read once at attach); else none. The OS's own setting on
  Windows comes with the Windows catch-up. Automatic configuration scripts are not run.
- **`NO_PROXY`**: names by suffix (ASCII, after `idna`), addresses exactly, `*`.
  Loopback and `localhost` are never sent to a proxy unless the request names one itself.
- **To an `http` URL**: the request goes to the proxy in absolute form, with
  `Proxy-Authorization` (Basic) when the proxy's URL has a `user:password@`, which a
  proxy's URL may without a flag; struck from logs the same way.
- **To an `https` URL**: `CONNECT host:port`, the same head parser on the answer, then
  `net_guest_start_tls` on the tunnel and the handshake with the origin, checked as ever.
  The proxy sees the host and nothing else. A `Proxy-Authorization` goes to the proxy and
  never into the tunnel.
- **A refusal** is `Err::HttpProxy` at stage `Proxy`, with the proxy's code in the
  failure (a 407 says credentials are wanted).
- **The proxy itself is reached over plain TCP.** A proxy by `https://` and SOCKS are
  not in this slice.

### The blocking twins (H15)

```cpp
bool http_get_now(const char* url, IoBytes* out, f64 seconds, Allocator* alloc = nullptr, i32* err = nullptr);
bool http_download_now(const char* url, const char* path, f64 seconds, const u8* sha256 = nullptr, i32* err = nullptr);
bool http_each_now(const char* url, bool (*fn)(void* user, const u8* data, usize n), void* user, f64 seconds, i32* err = nullptr);
// Everything: any HttpRequest but a `pieces` body or a `chunks` sink. `out` owns the head and a memory sink's bytes.
bool http_request_now(const HttpRequest& req, HttpResult* out, i32* err = nullptr);
```

The exchange is written once, as a machine over buffers that touches no socket (what the
TLS filter is to a connection): `feed` it what arrived, `take` what it wants sent, ask it
what it is waiting for. The guest drives it from a connection on the thread; the twin
drives the same machine from a `NetStream` on the caller's thread, with redirects, the
encodings, the file landing and the hash, and no pool: a connection a call. `seconds` is
the whole call. False with `*err` and one log line; a 404 is true, with the code in
`out`. They warn from a paced loop's system as every blocking call does.

### Visible (H17, H18)

```
/net/http/requests/3   GET https://cdn.example.com/patch/12.bin  body 41.2 of 310.0 MB  2.1 MB/s  18.4 s  conn 4 (reused)  opened by updater
/net/http/pool         cdn.example.com:443 tls  2 busy, 1 idle 12 s   api.example.com:443 tls  0 busy, 1 idle 71 s
/net/http/stats        requests, by outcome; reused and fresh; retried; redirects followed and refused;
                       tolerated, by rule; refused, by rule; bytes each way, decoded; the file thread's queue
```

`HttpStats` has the same numbers. `--net-log FILE` (frameloop and `tool`) writes one line
an event: a connection's lookup, addresses tried, connect, handshake and close, with
times; an exchange's request line and headers, each response's status line and headers
(interim ones too), the framing chosen, each rule tolerated, the end and why. **Bodies
never.** Secret headers are written as their name and `[struck]`. A URL's query is
struck unless `--net-log-queries`: a key in a query string is the commonest secret there
is. Everything is escaped.

### sockit2m (W9)

Against a server in the process (a `net` listener and a small responder of the
scenario's own, not a module):

- `http small`: 1 KB responses a second, reused and with `HttpReuse::Close`, plain and
  TLS.
- `http download`: 256 MB to `discard`, to `memory` in 16 MB pieces, to a file with its
  hash, and gzip-coded: MB/s each, and what the file thread's queue held.
- `http beside`: one download to a file beside one busy stream: the stream's rate against
  its rate alone, the net thread's longest pass, the file thread's, a frame's p99 and
  worst in engine mode. The number for the guest's budget and for
  [Decided](#decided) 2.

Ship sizes with them: `http`, what the seam adds to `net`, what the window adds to
`inflate`, against the parent.

### Tests (H20)

- **The machine alone**, no socket: the table of [Tolerated, and
  refused](#tolerated-and-refused-h4), every row, each whole, at every split and a byte at
  a time, with the same result required of all three. Request serialization against
  expected bytes. URLs: a table of taken and refused, and RFC 3986's resolution examples
  for `Location`.
- **The counting allocator**: every case above and every fuzz case, under an allocator
  that fails the test if an exchange's high-water mark passes its bound.
- **The fuzzer** (`KV_FUZZ_SECONDS`, the seed printed, `KV_FUZZ_SEED` to run one again):
  good responses of every framing and coding, mutated (bytes flipped, lines doubled,
  lengths changed, pieces cut and repeated, numbers made huge), fed at random splits.
  What must hold: no crash and no sanitizer report; the bound above; an outcome that does
  not depend on the splits; `Done` only with a body equal to what an independent, slow
  reference decoder in the test gives for the same bytes, or to nothing.
- **Against the scripted peer**: `net_peer` gains `ExpectHead` (reads to the blank line,
  checks the request line and the headers a test names, in any order) and `ExpectBody`
  (a length, or chunked, checked against the pattern). Reuse, the retry on a dead
  connection and its limits, each timeout, a cancel at every stage, `drain(owner)`,
  redirects of every code and every refusal, `Expect`, each sink and body with a slow far
  end, resume's table, the proxy's paths. Over TLS with slice 3's certificates, and
  through the relay with `cut_after` and `flip_at`.
- **The soak**: random requests against random server scripts, a third through a faulty
  relay, with cancels and drains: every request completes exactly once; `Done` only with
  the bytes the script meant; nothing open at the end. Ten minutes under each sanitizer.
- **By hand** (W10, `KV_NET_LIVE=1`): real hosts over `https`; `python3 -m http.server`,
  nginx and `openssl s_server -www` locally; a large file from a CDN cut and resumed;
  through a local proxy (`tinyproxy` or `squid`). `curl -v` beside each, the two answers
  compared.

## Out of scope

- **HTTP/2 and HTTP/3** (the design's decision). **An HTTP server.**
- **WebSocket's framing** (slice 6); the upgrade that hands it a connection is here.
- **A cookie jar, a cache, authentication schemes** (Digest, NTLM, Negotiate). Headers go
  out as given and come back as received; a conditional request is the caller's headers
  and a 304 is an answer. `base64.h` is there for Basic.
- **HSTS and `Alt-Svc`.** A game names `https` in its URLs.
- **Brotli and zstd.** Not asked for, so not sent by a correct server.
- **Pipelining**, ever.
- **Retry policy**: backoff on a 429 or a 503. `Retry-After` is a header; the policy is
  the caller's.
- **A form or multipart builder**, charset conversion, `Content-Disposition` as a file
  name.
- **Several ranges at once**, a download in parallel segments, a cap on bytes a second.
- **Proxies by `https://`, SOCKS, automatic configuration.**
- **Revocation** ([Net Slice 3](Net-Slice-3-PRD.md#revocation-later)): built on this,
  after it.
- **HTTP over a local socket** (slice 7's, when something asks: Docker's API is one).
- **Apple and Android**: plain `http` works wherever `net` does; `https` there is slice
  5's.
- **Windows**: built and tested Dec 5, `https` by SChannel (see Status). The OS's proxy
  setting waits for milestone 6, proxies, which is not built on any OS.
- **Moving anything onto it.** `asset_live`, a crash uploader and a patcher are users,
  each with its own record.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| H1 | `http_get`, `http_post`, `http_download`; `http_request` with `HttpRequest`; the URL helpers and `http_find` | P0 |
| H2 | The request's side: the engine's headers at three depths, framing never the caller's, the method, header and URL checks, `kHttpAllowUserinfo`, `target`, `connect_host` and `connect_to`, `version`, `reuse`, `resend`, `only` | P0 |
| H3 | `HttpResponse` in the completion's bytes, `http_result`; `http_failure` with the stage; the four new `Err` names with words; one log line a failure | P0 |
| H4 | The response machine: status line, head, framing, chunked, the connection's end, every row of [Tolerated, and refused](#tolerated-and-refused-h4); a tolerated response's connection never reused | P0 |
| H5 | `HttpCaps`, every cap; memory follows bytes received; every number's overflow refused; an exchange's memory bounded before it starts | P0 |
| H6 | `deny` on a connect (`net`); a redirect's guard on it; logs escaped; no pipelining; no file named by a server | P0 |
| H7 | Sinks: `memory`, `file`, `chunks` with `http_read`, `conn`, `discard`; `max_bytes` on each; `http_head`, `http_progress`; backpressure to the socket | P0 |
| H8 | Bodies: `memory`, `lent`, `file`, `conn`, `pieces` with `http_send`; `Content-Length` or chunked; `Expect: 100-continue` | P0 |
| H9 | The pool: the key, six a host and 24 in all, the idle time and the server's, what is never pooled, the retry once, `http_pool_close`; the handshake-to-request number | P0 |
| H10 | Redirects: the five codes' rules, `Location` resolved, secrets and bodies at an origin change, the refusals, the private-address guard, a `tls` request's host | P0 |
| H11 | Encodings: `gzip`, `deflate` either way, `InflateWindow` in `inflate`, the ratio cap, no coding asked with a hash, a range or a file | P0 |
| H12 | A file landing whole: the part, `fsync`, the rename; not 2xx never touches it; the hash and `HashMismatch`; the file thread | P0 |
| H13 | Resume: the record beside the part, `Range` and `If-Range`, every row of its table | P1 |
| H14 | The module and its provider; `NetGuest` and guest connections in `net`, the holder's calls by pointer in `platform`, `net_guest_start_tls`, the hand-over; Inline | P0 |
| H15 | The blocking twins on the same machine: `http_get_now`, `http_download_now`, `http_each_now`, `http_request_now` | P0 |
| H16 | Proxies: the configuration and the environment, `NO_PROXY`, absolute form, `CONNECT` and TLS inside it, `HttpProxy` | P1 |
| H17 | `/net/http`: requests, the pool, the stats; `HttpStats`; a request's handle describing itself | P1 |
| H18 | `--net-log`: timelines and heads, bodies never, secrets and queries struck, everything escaped | P1 |
| H19 | `upgrade` and a caller's `CONNECT`: the connection as `made` | P1 |
| H20 | The table at every split; the counting allocator; the fuzzer with its reference decoder; `net_peer`'s `ExpectHead` and `ExpectBody`; the soak, ten minutes under each sanitizer | P0 |
| H21 | `HttpTimes`: `connect`, `first_byte`, `head`, `stall`, `total`, `min_rate`; a cancel and a drain at every stage, each completing exactly once | P0 |
| M1 | No parsing, inflating, hashing or file write on the main thread, counted | P0 |
| W9 | sockit2m's HTTP rows and their numbers; the ship sizes | P1 |
| W10 | Interop by hand: real hosts, three local servers, a proxy, a resumed download, each beside `curl` | P0 |
| W1 | Every game's demo hashes and render-gate's pictures as they were | P0 |
| R16 | A module page for `http`; `net`'s, `inflate`'s and `platform`'s pages and quick references with their headers; `docs/tasks.md` gains its lines; `docs/design/net.md` brought in line with what the review decides; `tools/doccheck.sh` reports nothing new | P0 |

## Milestones

1. **The machine, with no network** (H4, H5, H2's checks, H3's names, H11's
   `InflateWindow`): URLs, the request written, the response read, framing, chunked, the
   codings, the caps. The table at every split, the counting allocator, the fuzzer. The
   paranoid half is done and soaked before a socket is opened.
2. **One exchange on the thread** (H14, H1, H3, H7's `memory`, H8's `memory`, H21, H15's
   `http_get_now`): the guest seam and every `net` suite unchanged by it; the provider; a
   `GET` and a `POST` to the scripted peer and, by hand, to a real `https` host; every
   timeout, cancel and drain.
3. **The pool and redirects** (H9, H10, H6).
4. **Sinks, bodies and files** (H7, H8, H12, H15's rest): the file thread, landing, the
   hash, `Expect`, coded bodies end to end.
5. **Resume and upgrade** (H13, H19), and the lent stream of Decided 15 first: the
   stream's wake in `platform`, `conn` held on the thread, the pump's copy gone.
6. **Proxies** (H16).
7. **Visible and measured** (H17, H18, W9, M1, W10): `/net/http`, `--net-log`, sockit2m,
   the sizes, the soak's ten minutes under each sanitizer. **The `http beside` number
   decides** whether the guest's budget and the file thread stand as written.
8. **Windows**, after slice 3's milestone 6: every test, the OS's proxy setting.

**Verification.** `kormake test` on linux-debug, linux-dev and linux-ship after every
milestone, every suite (`ninja -k 0`). `http`, `net`, `net_tls`, `inflate` and `platform`
under `--sanitize address,undefined` and `--sanitize thread` after every milestone.
`--no-unity` in all three. `tools/determinism-check.sh` and `tools/render-gate.sh linux`
after milestone 2 (it changes `conn.cc` and `io_stream.cc`) and at the end.

## Decided

Dec 5, 2026, by the owner, on the first read. Each was proposed by the draft, with what
else there was; 9 was changed at the review.

1. **HTTP runs on the net thread, as a guest through a new seam in `net`**, holding
   connections there by the stream's own holder calls. The design already says the net
   thread parses HTTP; the seam is how. Instead of: `http` as an ordinary holder on the
   main thread (parsing in the tick, against slice 2's rule), or a thread of its own
   holding sockets (a second wait, a second pool of connections `/net` does not list).
   Cost: a public header in `net`, seven calls in `platform`, and one copy a byte that a
   guest without queues would not make.
2. **A file thread in `http`**, started at the first `File` sink or `file` body, for the
   writes, the hash, `fsync` and the rename. The design had the net thread write the
   file. Instead of: writes on the net thread under the pass's budget with `fsync` handed
   to one helper. The draft proposes the thread from the start because slice 3 measured
   what a few milliseconds a pass does to every other connection, and `fsync` is worse.
   `http beside` is the number that would undo it.
3. **Strict by default, lenient by flag, and a tolerated response costs its connection.**
   The table in [Tolerated, and refused](#tolerated-and-refused-h4) is the proposal row
   by row. The rows most open to a different answer: several equal `Content-Length`s
   (taken), a bare line feed (refused without the flag), a space before a colon
   (refused), bytes after a `gzip` body's last member (refused), two codings on one
   response (refused).
4. **A hash is of the body as delivered, and a request with a hash, a range or a file
   asks for no coding.** Changes the design's "of the bytes as sent".
5. **Redirects are guarded by default**: no `https` to `http`, no public host to a
   private or loopback address, no other host for a request with its own `tls`. Each has
   a flag. The private-address guard needs `deny` on `net`'s connect, which is public.
6. **TLS's missing close is an error only when the connection's end delimits the body**,
   and not then if the request has a hash or `kHttpLenientEnd`. Slice 3 left this here.
7. **Four new `Err` names**: `HttpTruncated`, `HttpRedirect`, `HttpProxy`,
   `HashMismatch`; `Malformed`, `TooBig`, `Denied` and `NotSupported` reused.
8. **The response's head rides in the completion's `bytes`**, after the body. Instead of
   a record in `http` that lives until the completion is reaped, which `take` would
   outlive. Cost: `bytes.data` is not null when `bytes.size` is 0 for a sink that is not
   `memory`, and it must still be freed.
9. **`user:password@` in a URL is refused by default, and taken with a flag**,
   `kHttpAllowUserinfo`, which sends it as `Authorization: Basic` and strips it from every
   log and from the URL the response reports. The draft refused it outright, a proxy's
   aside; the flag is the owner's, at the review. A `Location` with one is still refused.
   And a URL's query is struck from every log unless asked for.
10. **Proxies and resume are in this slice**, as P1 and late milestones. Either could be
    a piece of its own after it; nothing earlier depends on them but
    `net_guest_start_tls`.
11. **`HttpCaps`, not the design's `NetCaps`**, with the defaults in its table.
12. **The default `User-Agent` is `korvid`**, with no version and no program name unless
    `HttpConfig::user_agent` says: a version is a fingerprint.
13. **The upgrade's hand-over is here**, so that WebSocket in slice 6 is framing alone.
14. **Six a host and 24 in all**, with `net`'s `max_conns` at 64: a program that wants
    more says so at attach.
15. **A `conn` body's or sink's stream is lent to the request, and held on the net
    thread.** Dec 5, by the owner, after milestone 4, which copied them at the main
    thread's pump: a copy and a main-queue turn a piece, so a relay ran at a queue a frame
    and stalled with the tick. Seen from the API, the rules are a splice's:
    - The caller's `read` (for a body) or `write` (for a sink) says 0 or false until the
      completion; `stream_info` still answers. A stream lent already or in a splice is
      refused at the call.
    - The caller's `close` cancels the request (`Cancelled`), as it ends a splice: the
      handle goes at once, the stream at the guest's next pass.
    - At the completion the stream is the caller's again. A body's has been read to its
      end; a sink's is shut after the body, unless the request says not to (a splice's
      `shut_after`). The count moved is in the completion.
    - Any stream may be lent, whatever its backend: the holder's side is the same rings,
      reached by pointer (`io_stream_hold_*`), and one thread holds it at a time.

    **The stream's wake.** A backend that fills `in` or empties `out` wakes the queue's
    holder, the main thread. `platform` gains a wake on the stream itself, which a lend
    sets to `net_guest_wake` and the return clears; a backend calls it in place of the
    queue's while it is set. A `net` stream needs none (the thread serves it), any other
    does. Instead of: the provider's pump looking at lent streams on the queue's wake and
    waking the guest, which needs nothing in `platform` and keeps a main-queue turn for
    every stream not `net`'s. Cost: a field and a call in `platform`'s stream, and the
    order of the lend against the backend's wake to get right. Gone with it: the pump's
    copy (`http_move_conns`) and the completions held for a sink's last bytes.

## Open questions

- **Session resumption**: the pool's handshake-to-request number
  ([The pool](#the-pool-h9)) decides whether it is asked for.
- **A guest connection without queues**: W9's copy cost decides.
- **Whether `http_get` wants a default `total`.** The design has none. A request with no
  total and a server that sends a byte every 29 seconds lives as long as the server
  likes, holding one of its host's six connections and nothing else.
- **`Content-Length` and `Transfer-Encoding` together.** Refused here, as the design has
  it. RFC 9112 lets a client take the chunked reading and close the connection after,
  which is this draft's own rule for a tolerated response. If a server that does it turns
  up in W10, the row moves.
- **Where a download's part lives** when the destination's directory is read-only but
  the file is not: beside the path is the only place a rename is one step.
- **`cli_tests` crashed once, cause unknown** (milestone 5). Kept in the
  [known flakes](../flakes.md), with the others this slice saw.

## Status

**Milestone 1, the machine with no network (H4, H5, H2's checks, H3's names, H11's
`InflateWindow`): built on Linux, Dec 5.**

- **`http`** is a module (`core`, `platform`, `idna`, `inflate`; `net` joins at milestone
  2). Its public header has the URL, the caps, the flags, `HttpResponse` and the stage
  names. The machine, the request writer and their types are `src/http_internal.h`, as
  [the module](#the-module-h14) says, until the queue's requests are built on them.
- **URLs** (H2's checks): the parse, the format with the query struck, the escape, the
  query, and RFC 3986 5.2's resolution. They are tested against every example in 5.4. A
  host in brackets must hold a colon. `[1.2.3.4]` is refused, and a zone is refused.
- **The request's head** (H2): written in the order of
  [the request's side](#the-requests-side-h2), with every refusal there. A refusal leaves
  the output untouched.
- **The response machine** (H4, H5): every row of
  [Tolerated, and refused](#tolerated-and-refused-h4). Each tolerance is a bit the pool
  will read, so a connection that needed one is not reused.
- **Errors**: `HttpTruncated`, `HttpRedirect`, `HttpProxy` and `HashMismatch`, at
  `Err::Own` + 10 to 13, are in `os_error_test`'s table.
- **`InflateWindow`** (H11): `inflate_window` over a 32 KiB window. The framings are raw,
  zlib, gzip (every member, each trailer checked) and `ZlibOrRaw` for HTTP's `deflate`.
  It is 43 KiB, from the exchange's allocator, and only when a body is coded.
- **Tests** (H20's first three):
  - Every table row is run whole, at every 2-split and a byte at a time, each with room
    for 1, 3 and 65,536 body bytes. That is 21,607 runs. The three must agree, and an
    exchange's peak, by a counting allocator, must stay within `http_parse_bound(caps)`.
  - The fuzzer compares against a slow reference decoder written in the test.
  - `KV_HTTP_FUZZ_DUMP` writes a failing case to a file and `KV_HTTP_CASE` runs it again.
  - A minute at linux-debug: 9,072,583 cases, none wrong. A minute under
    `address,undefined`: 1,210,370 cases, none wrong.
- **Verified**: every suite on linux-debug, linux-dev and linux-ship (`ninja -k 0`).
  `http`, `net`, `net_tls`, `inflate`, `platform` and `core` pass under
  `address,undefined` and `thread`. All three build with `--no-unity`. On linux-dev,
  `cli` and `goldberg watch` failed once, with `cli`'s test port already in use. Both
  pass alone and neither touches this milestone's code.
- **Found while testing**, in `inflate`:
  - **tinfl reads ahead.** At a stream's end, up to a few bytes past it can sit in its
    bit buffer. The window gives them back, as the gzip trailer's start or, for raw and
    zlib, as `over`, which the machine refuses as bytes after the body.
  - miniz's `MZ_ASSERT(!num_bits)` at that point aborted a debug build when a stream's end
    fell inside one of its reads. The assertion is compiled out. A test puts a stream's end
    at every byte around the window's edge.
  - **A match reaching back past the stream's start read the window's unwritten bytes.**
    tinfl does not check a distance in its wrapping mode, so a crafted body could hand out
    whatever the window's memory held, including an earlier gzip member's. The window now
    runs non-wrapping until it first fills, and again from each member's start. Such a
    match is `Corrupt`, as the one-call forms always said, and a test holds both.
  - **A failure waited for its output.** Bytes decoded before a fault are handed out
    first, and a body's end or a chunk's is judged only once the window is empty.
  - The machine had a chunk stuck once its data was done and the room filled, found by
    the byte-at-a-time runs.
- **Left as it is**: tinfl's fast path reads a corrupt table with one code as zero-length
  literals, where its slow path refuses the table. So a corrupt coded body can fail for
  another reason, `Malformed` or `TooBig`, depending on where it was cut. It still fails
  every way and within the caps. The fuzzer and `KV_HTTP_CASE` accept a coded failure
  whose reason differs, and require the same outcome of everything else. For the same
  reason a gzip bomb's body, up to the ratio's failure, depends on the cuts, so the table
  compares bodies only on `Done`.

**Milestone 2, one exchange on the thread (H14, H1, H3, H7's `memory`, H8's `memory`, H21,
H15's `http_get_now`): built on Linux, Dec 5.**

- **The guest seam** (`korvid/net/guest.h`), as [A guest on the net
  thread](#a-guest-on-the-net-thread-h14-net) has it, less `net_guest_start_tls` and
  `net_guest_hand_over` (milestones 5 and 6) and `deny` (milestone 3). A guest's pass runs
  after the thread's connections are served, under a lock that `net_guest_remove` takes,
  so a guest removed is never in a pass. Its connection is a `NetConn` whose connect's end
  is told to the guest's record (`NetGuestConn`) instead of posted; the record outlives a
  connection that failed. `net_guest_start` (the main thread's: it starts the net thread)
  is beside `net_guest_wake` (any thread's).
- **`platform`'s holder calls by pointer**: `io_stream_hold_read`, `_peek`, `_take`,
  `_write`, `_room`, `_unsent`, `_shut`, `_close`, `_error`, and `io_stream_hold` for the
  holder's reference. `IoQueue`'s own stream calls are now these, through the handle.
  `IoBytes` gains `cap`, the block's size when it is more than `size + 1`: the head after
  the body (Decided 8) needs it, since `free` gave back `size + 1`.
- **`http`'s requests**: `http_attach`, the engine module, `http_get`, `http_post`,
  `http_request` with the fields this milestone reads (`method`, `url`, `headers`, `body`
  as `memory` or `lent`, `sink` as `memory`, `times`, `flags`, `version`, `tls`, `target`,
  `connect_host`, `connect_port`, `connect_to`, `caps`, `alloc`, `priority`, `user`,
  `owner`). `http_result`, `http_failure` and `http_bytes_result`. Every request says
  `Connection: close` until the pool. A request is checked at the call by writing its
  head against a stand-in URL; the URL itself is the thread's.
- **`net_peer`** gains `ExpectHead` and `ExpectBody`.
- **Found while testing**: a guest's connection made after the pass served the others was
  not served until something else woke the thread. A name the platform answers at once
  (`localhost`) sends no wake, so an `https://localhost` request sat until the server's
  handshake time ran out. `net_guest_connect` now asks for another pass. Net's guest test
  connects by name and fails without it.
- **Tests**: net's guest test (both families, by name, refused, closed while connecting,
  four guests at most, none run after removal, the detach's stop), on the thread, Inline
  and through the identity TLS filter. `http`'s client test, each on the thread and
  Inline: a GET with the head checked line by line, a 404, a POST lent and one copied, a
  chunked answer with a trailer, read to the close, 3 MB, the sink's cap by length and by
  bytes, not HTTP, two framings, cut in the head and in the body, a reset, refused, two
  URLs that are not ones, four requests refused at the call, each time limit (`first_byte`,
  `head`, `stall`, `total`, and `connect` through the seam), a cancel in the inbox, while
  connecting, waiting and in the body, a drain, a request out at detach, and `https` by
  name and by `connect_host` against a TLS listener on the same queue with net_tls's
  certificates, and untrusted with the system's roots. `http_get_now` against the peer.
  By hand (`KV_NET_LIVE=1`): `https://example.com/`, 200 over TLS 1.3 on IPv6 in 133 ms,
  and the same from the twin.
- **Not yet tested**: `min_rate`, whose window is 30 seconds.
- **Verified**: every suite on linux-debug, linux-dev and linux-ship; `http`, `net`,
  `net_tls`, `inflate`, `platform` and `core` under `address,undefined` and `thread`.
  `cli`'s TCP test failed once at ship: it picks its port at random from 42,000 to 62,000,
  which is inside Linux's range for outgoing ports, and the network suites had left
  14,709 sockets in TIME-WAIT. It passes once they have gone.
  `--no-unity` on all three, with `http`, `net` and `platform` run there. `determinism-check`:
  ok. `render-gate linux`: every picture within tolerance and no validation message; its
  shader check has no baseline on this machine (`--baseline` is run at `main`), and no
  shader source differs from `main`'s.

**Milestone 3, the pool and redirects (H9, H10, H6): built on Linux, Dec 5.**

- **`deny`** on `NetConnectRequest` and `net_connect_now`, with `kNetDenyLoopback`
  (`0.0.0.0/8` and `::` with the loopbacks, since a connect to either reaches this host),
  `kNetDenyPrivate`, `kNetDenyLinkLocal` and `kNetDenyLocal` for all three. The classes
  are dropped from the lookup's answer before the race, and a literal is refused before
  its connect; an IPv4 address mapped into IPv6 is the IPv4 one's. `net_addr_classes` is
  public, since http asks it of the address a 3xx came from.
- **The pool**: as [The pool](#the-pool-h9) has it, with `HttpReuse`, `HttpResend`,
  `HttpConfig::per_host`, `pool` and `idle`, and `http_pool_close`. The key holds a hash
  of every field of the request's `NetTls`, not net's canonical bytes, which are net's
  own. An idle connection the server closes, or sends anything on, is closed at the next
  pass. The handshake-to-request number is milestone 7's, with sockit2m.
- **Redirects**: as [Redirects](#redirects-h10) has it, with `HttpRequest::redirects`. A
  3xx that will be followed is recognised as its head is read, so its body is drained
  (and not held to the sink's `max_bytes`) rather than kept. Within an origin a URL's
  `user:password@` is kept for the next hop; across one it is dropped with the secrets.
  `connect_host` and `connect_to` apply only to the URL's own host and port. A connect
  that `deny` refuses fails at the stage `Redirect`.
- **H6**: no pipelining (one exchange a connection at a time, and bytes outside it close
  the connection), logs escaped and no file named by the server were milestone 1's and
  stand.
- **Tests**: net's conn test, on the thread, Inline and through the identity TLS filter:
  every class told apart (25 addresses), a literal, a name and the twin refused, a
  lookup's answer with the private addresses dropped connecting to what is left, and
  with none left `Denied`. http's pool test, on the thread and Inline: reuse with the
  connect counted; `Close`; `Fresh`; the server's close, HTTP/1.0, `Keep-Alive:
  timeout=1` and a tolerated head never pooled; a timeout of 2 closing after about a
  second; a resend for `GET` and for `POST` with `Always`, none for `Never` or a `POST`;
  two a host with the waiting served `High` before `Low`; three in all with the one used
  longest ago closed for a fourth; `http_pool_close` by a host it has nothing of and by
  its own. Redirects: a relative `Location` with dot segments on the same connection with
  a secret kept; every code's method and body (nine cases); secrets dropped at another
  origin; a body past `drain_bytes`; a 3xx as the answer with no `Location` and with
  `redirects` 0; each refusal (another scheme, userinfo, two `Location`s, a loop, one too
  many, past `url_bytes`); and against the TLS listener, `https` to `http` refused and
  allowed, and a request's own `tls` to another host refused.
- **Not tested**: the private-address guard end to end. Every address a test can listen
  on is loopback, so the 3xx never comes from a public one; `deny` itself is tested in
  net, and the guard is one line over it.
- **Verified**: every suite on linux-debug, linux-dev and linux-ship; `http`, `net`,
  `net_tls`, `inflate`, `platform` and `core` under `address,undefined` and `thread`;
  `--no-unity` on all three, with `http`, `net` and `platform` run there. `goldberg`'s
  watch test failed once at dev, as `cli`'s did at milestone 2 and for the same reason: its
  port is random from 41,000 to 61,000, inside the range for outgoing ports, with 34,108
  sockets in TIME-WAIT; it passes alone. Neither test links `net`.

**Milestone 4, sinks, bodies and files (H7, H8, H12, H15's rest): built on Linux, Dec 5.**

- **Sinks** (H7): `memory`, `file`, `chunks` with `http_read`, `conn` and `discard`, each
  with `max_bytes`, and `http_head` and `http_progress` before the completion. The machine
  writes into the exchange's room for every sink but `memory`: a block of the file
  thread's, the `chunks` stream's inbound queue directly, or scratch. With no room the net
  thread stops reading the socket, and `stall` does not run while the sink is behind.
- **Bodies** (H8): `memory`, `lent`, `file`, `pieces` with `http_send`, `http_send_room`
  and `http_send_end` (chunked, or a `Content-Length` when its size is said), and `conn`.
  `Expect: 100-continue` as [the request's side](#the-requests-side-h2) has it. A final
  answer that comes before the body is all sent stops the body and costs the connection.
  A body in pieces or from a stream is never sent twice: no resend, and a 307 or 308 is
  refused. A file body is read again from its start for either.
- **A chunks sink and a body in pieces are a stream's two queues** (`io_stream_make`,
  held by the main thread with the holder's calls by pointer), with no new lock: the
  owner reads and writes them by the request's handle, and a read or write that makes
  room pokes the guest.
- **`conn` sinks and bodies are copied at the queue's pump, on the main thread**, through
  the same two queues. That is a copy on the main thread that the PRD's table did not
  list. It costs what an owner calling `http_read` and `write` would. The other way is
  the net thread taking over the stream's holder side, as a splice does, which needs a
  seam in `net`. **This is the owner's call**; nothing else depends on it.
- **The file thread** (H12, Decided 2): `src/files.cc`. It is started at the first job,
  takes 64 KiB blocks (16 in all, per queue), and wakes the guest when a block comes back
  or a job moves on. A download is written to `<path>.part`, hashed as it is written,
  synced (unless `sync` is off), then renamed, and the directory flushed. A mismatch
  removes the part. An answer that is not 2xx keeps its body to `error_body` and never
  opens the part. Past that, the answer completes with what was kept and the connection
  goes. `HttpLand` is the landing alone, and the twin lands with it on its own thread.
- **Decided 4**: a request with a hash, a `Range` header or a `file` sink sends no
  `Accept-Encoding`, and a hash is of the body as delivered. `docs/design/net.md` now says
  so, and says where the file thread is (Decided 2).
- **`platform`** gains `IoFileWriter::sync`, `IoFileReader` (`open`, `size`, `read_at`,
  `close`) and `io_sync_dir`.
- **The twins** (H15): `http_download_now`, `http_each_now` and `http_request_now` with
  `HttpResult`, and `http_get_now` on them. All four follow redirects now. The redirect
  rules moved out of the guest into `HttpChain` (`http_chain_url`, `http_chain_direct`,
  `http_chain_follow`), which both use. `http_request_now` refuses a `pieces` or `conn`
  body and a `chunks` or `conn` sink (`Err::NotSupported`): the twin has no queue.
- **`resume`** is in `HttpSink::file` but not yet read. Until milestone 5, a cut removes
  the part.
- **Found while testing**: a download that failed or was cancelled completed before the
  file thread had removed its part. A request for the same path made at once could open
  its part, then lose it to the old one's cleanup. Such a completion now waits for the
  removal. The test that found it checks the part is gone the moment the completion comes.
- **Tests** (`tests/sinks_test.cc`), on the thread and Inline:
  - Discard and memory with a hash, and the wrong one.
  - A 1 MB chunks sink read 3,000 bytes at a time. Before any read, `http_progress` says
    no more than the queue's 16 KiB arrived and `http_head` has the head. A chunks sink's
    failure reaches the reader.
  - gzip by length and deflate chunked, into memory and into a file.
  - A 3 MB download with and without a hash.
  - What leaves the file as it was and no part behind: the wrong hash, a 404 with its
    body and with `kHttpNoErrorBody`, a cut, past `max_bytes`, a directory that is not
    there.
  - A file body, one that is not there, and one sent again after a 307.
  - Pieces sized and chunked, one that ends short, and chunked to HTTP/1.0 refused at the
    call.
  - A stream as the body, and an answer into a stream checked byte for byte by a third
    peer.
  - Expect three ways: a 100, a 401 instead with no body sent, and no answer for a second.
  - The twins: a download with its hash, a 404 that lands nothing, pieces to a callback,
    a POST of a file through a 307 by `http_request_now`, a 301 by `http_get_now`, and a
    chunks sink refused.
- **Not tested**: a file body that changes size under the send, which the file thread
  checks by reading one byte past the size. A full disk (`Err::NoSpace` at `Sink`). The
  counting allocator's bound with the file thread's blocks: they are the queue's, 1 MiB
  at most, not an exchange's.
- **`conn` sinks and bodies** are copied by the provider's pump on the main thread, as
  the `chunks` and `pieces` streams are read and written there: a copy and a main-queue
  turn a piece. The owner chose the other way after this milestone, the stream lent and
  held on the net thread (Decided 15), for milestone 5.
- **Verified**: every suite on linux-debug, linux-dev and linux-ship; `http`, `net`,
  `net_tls`, `inflate`, `platform` and `core` under `address,undefined` and `thread`;
  `--no-unity` on all three, with `http`, `net` and `platform` run there. At dev,
  `asset`'s glyph check failed once and passes alone, and `goldberg`'s watch test failed
  once, for the port reason of milestone 3, then crashed once (signal 11) and passed the
  four times after. Neither links `http`, and `platform` only gained functions.

**Milestone 5, resume and upgrade (H13, H19), and Decided 15: built on Linux, Dec 5.**

- **The lent stream** (Decided 15). `platform` gains `io_stream_lend` and
  `io_stream_lend_end`, with `kIoLendRead` and `kIoLendWrite`. A lent way says 0 or false
  to the handle (`read`, `write`, `room`; `shut_write` does nothing), and a lend or a
  splice of a stream lent or spliced is refused. The handle's `close` sets the holder's
  flag and calls the borrower's wake, and the lend's own reference keeps the stream until
  `io_stream_lend_end`. The wake is called from `platform`'s backend calls themselves
  (`fill`, `in_commit`, `out_consume`, `end`, the two fails), so every backend has it with
  no change; those stores became sequentially consistent, a store and a load each way
  against the lend's. The holder's own counters (`read_end`, `read_failed`, `refused`,
  `out.high`) are atomic now, since `stream_info` reads them on the handle's thread while
  the borrower writes them.
- In `http` a `conn` body is read with `io_stream_hold_peek` and `_take` straight onto the
  connection, and a `conn` sink is written from the machine's scratch, no more than the
  stream's room. `http_move_conns`, the completions held for a sink's last bytes and the
  queue between the guest and the pump are gone. `HttpSink::conn(stream, shut_after)`
  shuts the stream after the body unless asked not to; a sink stream already shut is
  refused at the call, and so is one stream as both body and sink.
- **Resume** (H13). The record is four lines (`korvid part 1`, `url`, `validator`,
  `total`), read strictly: a line out of place, a byte outside visible ASCII in the
  validator, a number past 19 digits, another URL, and there is nothing to resume. A part
  bigger than the record's total is not resumed either. The table's rows are
  `http_resume_act`, one function the guest and the twin share. The guest asks the file
  thread for the record before the first hop (a phase, `XProbe`); a 416 that is not the
  whole has the part forgotten there, then the request goes again without a range, on the
  same connection if it was kept. A cut keeps the part when the 2xx gave a validator and
  the failure is not `Malformed`, `TooBig` or `HashMismatch`: the connection's end, a time
  limit, a cancel, a full disk. The part is synced (with `sync`) before its record is
  written, through a rename, so a record never speaks for bytes that are not on the disk.
- **Two calls of the owner's** in resume. A 416 that lands the part as the whole completes
  with code 416, so `HttpResponse::ok()` is now also true when `resumed` is: a caller that
  checks `ok()` sees the file landed. And a `File` sink's `body_bytes` is the file's size,
  a resumed one's whole, not the bytes of the last answer.
- **Upgrade** (H19). `HttpRequest::upgrade`; a 101 that names it, or a `CONNECT`'s 2xx,
  hands the connection over: `net_guest_hand_over` makes it an ordinary connection and
  gives its stream, which the provider's pump adopts as the completion's `made` for the
  request's owner (`platform`'s new `io_stream_unhold` drops the guest's reference). What
  came after the head stays in the stream. The twins refuse both, `Err::NotSupported`.
- `platform` gains `IoFileWriter::open_append` (`O_APPEND` on POSIX; on Windows the
  writes are at the end already) for the part resumed.
- **Tests**: the lend in `platform`'s stream test (the ways, the wake from the backend's
  calls and the close, a second lend and a splice refused, the reference after the
  close); in `http`'s sinks test a stream kept open after with `shut_after` false, and a
  lent body that the owner reads 0 from, cannot lend again or splice, and closes to
  cancel. `tests/resume_test.cc`: the record's every wrong shape; the table against heads
  fed through the machine; then on the thread, Inline and through the twin a cut kept and
  resumed with its hash, a cut with only a weak `ETag`, `resume` off, a 200 to the range,
  a 206 from the wrong place, a 416 for a whole part, a record for another URL, a part
  past its total; on the queue a 416 for a part that is not the whole, and a cancel that
  keeps the part by the time the completion comes. An upgrade with bytes after the 101,
  one not taken, a `CONNECT` tunnel, and the twin's refusal.
- **Not tested**: a full disk keeping the part (`Err::NoSpace`), as at milestone 4. A lent
  stream of a backend other than `net`'s through `http`: `platform`'s test calls the wake
  from a backend of its own, but no request has used one. The Windows append, which does
  not build here.
- **Verified**: every suite on linux-debug, linux-dev and linux-ship; `http`, `net`,
  `net_tls`, `inflate`, `platform` and `core` under `address,undefined` and `thread`;
  `--no-unity` on all three, with `http`, `net` and `platform` run there. Ship found one
  bug the sanitizers could not: a head refused in the guest's pick (a 206 from the wrong
  place) ended the exchange inside the read loop, which then took from the freed
  connection's record (the pool's own allocator, out of ASan's sight); the loop now
  stops there. At dev, `cli_tests` crashed once (signal 11) in the run before that fix
  and passed 92 times after, alone and twelve at a time; it uses no lent stream.

**Windows (milestone 8's tests; the proxy setting waits for milestone 6): Dec 5**, in the
Windows catch-up (branch `windows-catchup-dec5`), with slice 3's milestone 6.

- **Every test**: `http_tests` 1,185 checks on windows-debug and windows-dev, 1,199 on
  windows-ship, `https` through SChannel; `net_tests` 1,135 and `idna_tests` 81 in all
  three. The Windows root in `kormake.lua` now names `idna`, `net`, `net_peer`, `net_tls`
  and `http`, so `kormake test` and `check` run them there; before, `net` was built for
  sockit2m and its tests were not run.
- **The one change**: `fuzz_test.cc` takes `_stricmp` for `strcasecmp` (no `strings.h` in
  MSVC). `IoFileWriter::open_append` builds and its tests pass, so milestone 5's "does not
  build here" no longer holds.
- **Not done**: the OS's proxy setting (`WinHttpGetIEProxyConfigForCurrentUser`), with
  milestone 6.
