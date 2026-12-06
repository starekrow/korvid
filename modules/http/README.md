# http

An HTTP/1.1 client for the engine: a request on the I/O queue that the frame never waits
for, answered on the owner's list as a file's read is, and a blocking twin for tools. It
is being built in the milestones of [Net Slice 4](../../docs/PRDs/Net-Slice-4-PRD.md),
and the design is [net.md](../../docs/design/net.md)'s. **Built so far: milestones 1 to
5.** The pool of connections, redirects with their guards, every body and sink, a download
that lands whole with its hash and resumes after a cut, `Expect: 100-continue`, an upgrade
or a `CONNECT` that hands the connection over, and the blocking twins. Proxies come in the
milestone after.

## How it works

**Where it runs.** A request is copied at the call into one block (the URL, the headers,
a memory body unless it is lent) and handed to http's guest on the net thread
([net](../net/README.md), `korvid/net/guest.h`). There the URL is parsed (its host through
idna), the connection made, the head and the body sent, and every byte of the answer read
and decoded; the main thread's part is the copy and, at the pump, moving what finished
onto its owner's list. http is a provider of its own on the queue, so its requests have
their own count (64 on a tool's queue unless `HttpConfig::requests` says, 256 for the
engine's) and a storm of them refuses no connect.

**The pool.** A connection outlives its exchange. When the answer is whole, the head
allowed it, and nothing was tolerated, the connection goes back to the pool, idle, under
a key: the scheme, the host, the port, the TLS settings, and `connect_host` or
`connect_to`. A request with the same key takes it, and the next head on it is the same
head; nothing is pipelined. Six connections a key and 24 in all (`HttpConfig::per_host`,
`pool`); past them a request waits, the higher `priority` first and then the earlier, and
the wait counts against its `connect` time. At the total, the idle connection used
longest ago is closed for the newcomer. An idle connection lives 90 s (`idle`), or the
server's `Keep-Alive: timeout` less a second, and is closed sooner if the server closes it
or sends anything on it. When a reused connection ends before a byte of the answer (the
server closed it as the request went out), the request is sent once more on a new one if
`resend` allows: by default only for the methods a server may receive twice. Once a byte
has come it is the request's failure, since the server may have acted.

**Redirects.** A 301, 302, 303, 307 or 308 with a `Location` is followed, five times at
most (`HttpRequest::redirects`; 0 makes the 3xx the answer). Its body is read and dropped
to keep the connection, up to `drain_bytes`; past that the connection is closed. 303 makes
the next request a `GET` (a `HEAD` stays one); 301 and 302 make a `POST` a `GET` unless
`kHttpKeepMethod`; 307 and 308 keep the method and the body. A method turned `GET` drops
the body and its `Content-` headers. The `Location` is resolved against the URL it came
from (RFC 3986). Each guard is on unless a flag says otherwise:

- **Secrets stay with their origin.** `Authorization`, `Cookie` and every `secret` header
  are dropped when the scheme, host or port changes.
- **No `https` to `http`** (`kHttpAllowDowngrade`).
- **No public host sends the client to a private one** (`kHttpAllowPrivate`). When the
  3xx came from a public address, the next connect carries `deny` for loopback, private
  and link-local addresses ([net](../net/README.md)), checked on what the name resolves
  to. A game's server cannot aim it at the player's router, or at the engine's own CLI
  port on loopback.
- **A request with its own `tls` stays on its host** (`kHttpAnyHost`): its roots, pins and
  client certificate were chosen for that host.
- **Refused outright**, `Err::HttpRedirect` at the stage `Redirect`: a scheme that is not
  `http` or `https`, a `user@` in the `Location`, one past `url_bytes`, two `Location`s
  that differ, the same method and URL twice in one chain, and one hop past `redirects`.

The response has the final URL, the count, and `reused` when its connection carried an
earlier exchange.

**Where the body goes** is the request's `sink`. `memory` (the default, to 16 MB) is the
completion's `bytes`. `file` writes `<path>.part` beside the path and renames it over the
path when whole, so a reader sees the old file or the new one and a failure leaves the
path as it was. The writes, the SHA-256, the `fsync` and the rename are a thread of
http's own, started at the first download: the net thread hands it 64 KiB blocks, 16 in
all, and when none is free it stops reading the socket. A response that is not 2xx never
touches the file: its body comes back in `bytes`, up to `error_body`. `chunks` is a
bounded queue the owner drains with `http_read`, as a stream's read; the net thread stops
reading when it is full. `conn` is another of the owner's streams, lent to the request
(below) and written at its pace on the net thread. `discard` counts and, when asked, hashes. Every sink but `memory` has
no `max_bytes` unless said; the head rides in `bytes` all the same, which then holds no
body.

**What is sent after the head** is the request's `body`. `memory` and `lent` are bytes;
`file` is read on the file thread, its size at open the `Content-Length`, and a file that
changes size under the send fails the request. `pieces` is what the owner gives with
`http_send` as room allows, ended by `http_send_end`: chunked, or a `Content-Length` when
its size is said. `conn` is another of the owner's streams, lent to the request, read to
its end on the net thread and sent chunked. A body in pieces or from a stream cannot be sent twice, so a reused
connection's failure is the request's and a 307 or 308 is refused. A body past 1 MB asks
`Expect: 100-continue` and waits a second for the 100 (`HttpRequest::expect`); a final
answer instead costs no upload, and the body stops when one comes early.

**A stream lent.** A `conn` body or sink is one of the owner's streams, and from the call
to the completion it is the request's, as a splice's streams are: the net thread holds it
and moves its bytes with no copy through the main thread, and the owner's `read` (a body's)
or `write` (a sink's) says 0 or false meanwhile; `stream_info` still answers. A stream lent
already, or in a splice, refuses the request at the call. The owner's `close` cancels the
request. At the completion the stream is the owner's again: a body's read to its end, a
sink's shut after the body unless `HttpSink::conn(stream, false)`. A stream of any backend
may be lent: while it is, its backend wakes the net thread as well as the queue
([platform](../platform/README.md)'s `io_stream_lend`).

**A cut download resumes.** With `HttpSink::file(path, resume = true)`, the default, a
download that is cut (the connection's end, a time limit, a cancel, a full disk) keeps
`<path>.part` and writes `<path>.part.kv` beside it: the URL, the validator the server gave
(a strong `ETag`, else `Last-Modified`) and the whole's length. The next request for the
same URL and path sends `Range: bytes=N-` and `If-Range`. A 206 from `N` is appended (the
part's first `N` bytes hashed first, so the hash is the whole file's); a 200 starts the
part over; a 206 from anywhere else, or of another length, is `Malformed` and the part is
removed; a 416 that says the whole is `N` bytes lands the part as it is; any other 416
removes the part and asks once more without a range. No validator, or only a weak `ETag`,
saves nothing. The record is read as a stranger's: anything out of place, and there is
nothing to resume. The completion's `resumed` says the part was used, and `body_bytes` is
the file's size.

**An upgrade or a tunnel** hands the connection over. With `HttpRequest::upgrade`
(`"websocket"`) the request sends `Connection: Upgrade` and `Upgrade:`; a 101 that names
it completes `Done` with the connection as the completion's `made`, an ordinary stream of
the owner's from then on, with whatever the server sent after its head already in it. A
`CONNECT` the caller makes completes the same way on a 2xx. Any other answer is an
ordinary one. The twins refuse both: they have no stream to give.

**A hash** (`HttpRequest::sha256`) is of the body as delivered, decoded. A request with
one, a `Range` header or a `file` sink asks for no coding, so the same file hashes the
same whatever the server does; a server that codes it anyway is decoded. A body that does
not match fails `Err::HashMismatch` at the stage `Hash`, and a download is not landed.

**What comes back.** A status is an answer: a 404 is `Done`, with `code` 404. `Failed`
means no coherent answer was had, and `http_failure` says the stage (`Url`, `Lookup`,
`Connect`, `Tls`, `Send`, `Head`, `Body`, `Decode`, `Sink`, `Redirect`), the rule broken in words, and
the code if a head was read; one log line says the same, with the URL's query struck. The
head rides in the completion's `bytes` after the body and its NUL, in the one block, and
`http_result` gives pointers into it: nothing else to free, and `bytes.size` is still the
body's.

The exchange is one machine over buffers (`src/http_internal.h`). It is handed the bytes
that arrived and room for the body, and says what happened: more bytes wanted, an interim
(1xx) head, the head, room wanted for the body, the end, or a failure with the stage and
the reason in words. It never touches a socket, a clock or a file, so the same machine
serves the net thread, the blocking twin and the tests. They can cut a response at every
byte and get the same answer.

The far end is a stranger, so the machine is strict:

- **Memory follows bytes received.** The head buffer grows by doubling as lines arrive, up
  to `HttpCaps::head_bytes`. Fields are parsed in place, and their count is capped. The
  body goes to the caller's room. A coded body is decoded through a 32 KiB
  [`InflateWindow`](../inflate/README.md#streaming-through-a-window) and held to a ratio of
  decoded to coded bytes, so a gzip bomb fails at the cap. `http_parse_bound(caps)` is the
  most one exchange can hold, and the tests check it with a counting allocator.
- **Framing as RFC 9112 orders it.** `HEAD`, 204 and 304 have no body. A `CONNECT`'s 2xx is
  a tunnel. `Transfer-Encoding: chunked` must be the only coding, and is refused beside a
  `Content-Length`, and in HTTP/1.0. A list of lengths must agree. With no length the
  body runs to the connection's end. Over TLS, a body that ends without TLS's close is
  `TlsTruncated`.
- **What a server gets wrong** is refused unless it has one reading. A few things are
  tolerated: a blank line before a reused connection's status line, a status line with
  no space after its code, a folded header, equal lengths repeated, padding after a
  chunk's size, a missing final CRLF. Each one costs the connection its place in the
  pool. A bare line feed is taken only with `kHttpLenientLines`.
- **The request's head** is written by the engine in a fixed order. A caller's header
  that would change the framing (`Content-Length`, `Transfer-Encoding`, `Connection`,
  `Upgrade`, `Expect`, and `Host` without `kHttpOwnHost`) is refused. A name that is not
  a token is refused, and so is a value with a line break.

## Using it

**Get something.** Ask, and look for the answer on a later tick:

```cpp
#include "korvid/http/http.h"

state.req = http_get(*io, "https://example.com/scores.json", &state);
...                                               // a later tick, from the owner's list:
IoCompletion c;
if (io->take(state.req, &c)) {
    HttpResponse r;
    HttpFailure f;
    if (http_result(c, &r) && r.ok()) parse_scores((const char*)c.bytes.data);
    else if (http_failure(c, &f)) KV_WARN("scores", "%s: %s", http_stage_name(f.stage), f.why);
    c.bytes.free();                              // the head with it
}
```

**Everything else** is a field of `HttpRequest`, each with a default that is the common case:

```cpp
HttpHeader hs[] = {{"Authorization", token, true}};    // secret: struck from every log
HttpRequest r;
r.method = "PUT";
r.url = url;
r.headers = hs;
r.body = HttpBody::memory(Span<const u8>(save, save_len));   // copied at the call; lent() is not
r.sink = HttpSink::memory(64 * 1024);                        // a bigger answer fails TooBig
r.times.total = 20.0;
r.owner = &state;
Handle h = http_request(*io, r);
```

**Download a file**, landing whole and checked:

```cpp
state.patch = http_download(*io, url, path, &state, expected_sha256);   // an OS path: `<path>.part` beside it
...                                               // its completion: Done and ok() means it is there
```

A cut (the network gone, a cancel, a full disk) keeps the part when the server gave a
validator; asking again for the same URL and path picks up where it stopped, and
`HttpResponse::resumed` says it did.

**Relay a stream**, or take one as the answer's destination: the stream is the request's
until the completion.

```cpp
HttpRequest r;
r.url = url;
r.sink = HttpSink::conn(client_stream);          // written on the net thread, shut after the body
Handle h = http_request(*io, r);                 // io->write(client_stream, ...) says false until it completes
```

**Open a WebSocket's connection** (the framing is the caller's):

```cpp
HttpRequest r;
r.url = "https://game.example/live";
r.upgrade = "websocket";
r.headers = ws_headers;                          // Sec-WebSocket-Key and Sec-WebSocket-Version
r.owner = &state;
state.ws = http_request(*io, r);
...                                               // its completion:
if (c.status == IoStatus::Done && !c.made.is_null()) state.conn = c.made;   // a 101: the connection is a stream of yours
```

**Stream an answer, or send one in pieces:**

```cpp
HttpRequest r;
r.url = url;
r.sink = HttpSink::chunks(64 * 1024);
r.body = HttpBody::pieces();                     // chunked: no size said
r.method = "POST";
Handle h = http_request(*io, r);
...                                               // each tick:
while (u32 room = http_send_room(*io, h)) { ... http_send(*io, h, data, n); }   // until it is all given
http_send_end(*io, h);
i32 n = http_read(*io, h, buf, sizeof buf);       // bytes, 0 for none now, -1 at the end
HttpResponse head;
if (http_head(*io, h, &head)) show(head.code);    // before the completion
HttpProgress p;
http_progress(*io, h, &p);                        // the stage, bytes each way, the length if said
```

**From a tool, waiting:**

```cpp
IoBytes b;
i32 err = 0;
HttpResponse r;
if (http_get_now(url, &b, 10.0, nullptr, &err) && http_bytes_result(b, &r) && r.ok()) use(b);
b.free();
http_download_now(url, "out/data.bin", 60.0, sha256, &err);   // lands whole, checked
http_each_now(url, each_piece, &state, 60.0, &err);           // the body to a function as it comes
HttpResult res;
http_request_now(request, &res, &err);                        // any request but pieces, chunks or a stream
res.free();
```

**A URL from a player's text** goes through the helpers, never `snprintf`:

```cpp
LocalPath url;
url.set("https://api.example/search");
http_url_query(url, "q", typed);                 // ?q=... escaped
HttpUrl u;
const char* why = nullptr;
if (!http_url_parse(url.c_str(), &u, &why)) KV_WARN("store", "%s", why);
u.free();
```

A program that asks for `https` names [net_tls](../net_tls/README.md) in its deps; without
it the request fails `Err::NoTls`. The engine module attaches itself; a tool's queue says
`http_attach(q, storage)` after `net_attach`, and `http_detach` before `net_detach`.

## Quick reference

Header `korvid/http/http.h`:

| name | kind | what |
|---|---|---|
| `HttpUrl`, `HttpScheme` | record, enum | scheme, host (ASCII, lower case), port, encoded `target`, `userinfo`; `free()` when done |
| `http_get(q, url, owner, user)`, `http_post(q, url, body, content_type, owner, user)`, `http_request(q, req)` | functions | a request's handle; null with a log line for one that cannot be made |
| `http_download(q, url, path, owner, sha256, user)` | function | a GET into a `File` sink, checked against `sha256` if given |
| `HttpRequest` | record | `method`, `url`, `headers`, `body`, `sink`, `times`, `redirects` (5), `sha256`, `expect`, `reuse`, `resend`, `flags`, `version`, `tls`, `target`, `connect_host`, `connect_port`, `connect_to`, `upgrade`, `caps`, `alloc`, `priority`, `user`, `owner` |
| `HttpExpect` | enum | `Auto` (a body of a stated size past 1 MB), `Never`, `Always`: `Expect: 100-continue` |
| `HttpReuse` | enum | `Pool` (an idle connection with the same key, or a new one), `Fresh` (a new one, pooled after), `Close` (`Connection: close`, never pooled) |
| `HttpResend` | enum | `Safe` (GET, HEAD, PUT, DELETE, OPTIONS, TRACE), `Never`, `Always`: sent once more when a reused connection ends before a byte of answer |
| `http_pool_close(q, host)` | function | closes the pool's idle connections, every one or a host's |
| `HttpBody`, `kHttpSizeUnknown` | record, constant | `memory(span)` (copied), `lent(span)` (kept by the caller until the completion), `file(path)`, `conn(stream)` (lent to the request), `pieces(size)` |
| `HttpSink` | record | `memory(max_bytes = 16 MB)`, `file(path, resume = true, sync = true)`, `chunks(limit = 256 KiB)`, `conn(stream, shut_after = true)` (lent to the request), `discard()`; `max_bytes` on each |
| `http_head(q, h, &r)`, `http_progress(q, h, &p)`, `HttpProgress` | functions, record | before the completion: the final head once it is in; the stage, the body's bytes sent and received, the length if said |
| `http_read(q, h, buf, cap)` | function | a `Chunks` sink's bytes, as a stream's read, until the completion is reaped |
| `http_send(q, h, data, size)`, `http_send_room(q, h)`, `http_send_end(q, h)` | functions | a `Pieces` body's bytes, as a stream's write; its end |
| `HttpTimes` | record | `connect` 30 s, `first_byte` 60 s, `head` 30 s, `stall` 30 s, `total` none, `min_rate` off: each ends the request `Err::TimedOut` |
| `http_result(c, &r)`, `http_bytes_result(b, &r)` | functions | a `Done` completion's response (any code), pointers into its bytes; the same from a twin's bytes |
| `HttpFailure`, `http_failure(c, &f)` | record, function | a `Failed` completion's `stage`, `code`, `error`, `why`, `url` |
| `http_get_now(url, &out, seconds, alloc, &err)` | function | the blocking twin: the same machine on a `NetStream`, redirects followed, the whole call in `seconds` |
| `http_download_now(url, path, seconds, sha256, &err)`, `http_each_now(url, fn, user, seconds, &err)` | functions | a download landed whole on the caller's thread (false for an answer not 2xx); the body to `fn` in pieces |
| `http_request_now(req, &res, &err)`, `HttpResult` | function, record | any request but a `Pieces` or `Conn` body, a `Chunks` or `Conn` sink, an `upgrade` or a `CONNECT`; `bytes` and the `response` pointing into them, `free()` |
| `http_attach(q, storage, config)`, `http_detach(q)`, `HttpConfig` | functions, record | http on a tool's queue, after net; `caps`, `user_agent` (`korvid`), `requests`, `per_host` (6), `pool` (24), `idle` (90 s) |
| `http_module` | module | the engine module: attaches to the platform's queue |
| `http_url_parse(url, out, why)` | function | an http or https URL; refuses numeric hosts that are not dotted decimal, zones, control bytes, backslashes |
| `http_url_format(u, out, query)` | function | the URL as text, never the userinfo; `query` false writes `?[struck]` |
| `http_url_escape(text, out)` | function | one path segment or query value, percent-encoded |
| `http_url_query(url, name, value)` | function | appends `?name=value` or `&name=value`, escaped, before any fragment |
| `http_url_resolve(base, ref, out, why)` | function | RFC 3986 5.2, dot segments removed |
| `kHttpHostMax` | constant | the longest host an `HttpUrl` holds |
| `HttpCaps` | record | every size the far end would otherwise choose: head, headers, interim, trailer, chunk line, URL, ratio, error body, drain |
| `HttpHeader` | record | `name`, `value`, `secret` |
| `HttpResponse`, `HttpTook` | records | the code, the headers and trailers, the final URL and the redirects followed, the framing, body and wire bytes, `reused`, `resumed`, the timings; `ok()`: 2xx, or a part resumed |
| `http_find(r, name)`, `http_find_all(r, name, out, cap)` | functions | a header by name, in any case |
| `HttpVersion`, `HttpFraming`, `HttpStage` | enums | what the server said; how the body was delimited; where a request failed |
| `http_stage_name(s)` | function | `"head"`, `"body"`, ... |
| `kHttpBare`, `kHttpOwnHost`, `kHttpNoDecode`, `kHttpLenientLines`, `kHttpLenientEnd`, `kHttpAllowUserinfo` | flags | the request's leniencies, each off by default |
| `kHttpAllowDowngrade`, `kHttpAllowPrivate`, `kHttpAnyHost`, `kHttpKeepMethod` | flags | a redirect's guards lifted, each off by default |
| `kHttpNoErrorBody` | flag | a `File` sink's answer that is not 2xx keeps no body |

Errors, in `core`'s `Err`: `HttpTruncated` (a body cut short), `HttpRedirect`, `HttpProxy`,
`HashMismatch`; also `Malformed`, `TooBig`, `NotSupported` and `TlsTruncated`.

## Behaviour worth knowing

- **A URL's host is held to one reading.** `0x7f.1`, `2130706433`, `127.1` and any name
  whose last label is a number are refused. Filters and resolvers read those differently.
- **A query is struck from logs** by default (`http_url_format(u, out, false)`), and
  `user:password@` in a URL is used only with `kHttpAllowUserinfo`.
- **A server's two codings, or a coding it was not offered**, are refused rather than guessed.
  `deflate` is read as zlib or raw, since servers have sent both.
- **Bytes after a coded body's end** are `Malformed`, not dropped.
- **A pooled connection is never shared mid-exchange.** One request, its answer read to
  its end, then the next; bytes that come outside that order close the connection.
- **A connection is pooled only after a clean answer**: not after `Connection: close`,
  HTTP/1.0 without keep-alive, a body read to the connection's end, anything tolerated, a
  failure, a cancel, or a server's `Keep-Alive: timeout` of a second or less.
- **A body's memory follows its bytes**: at most 64 KiB is reserved before they come (less
  for a smaller stated length), then the block doubles as they do, to the sink's
  `max_bytes`. A `Content-Length` past it fails before a byte of body is read.
- **A request moves at most 256 KiB a pass** of the net thread, then asks for another at
  once, so one download does not hold every other connection up.
- **A sink that is behind is not a stalled server.** While a `Chunks` queue is full or
  the file thread has no block free, the body's `stall` time does not run.
- **A download's failure completes after its part is gone** (or kept, with its record, to
  resume), so a request for the same path made at once never loses its own part to the
  old one's cleanup.
- **A resumed download's 416 is `ok()`.** When the part was the whole already the answer
  is a 416, and `resumed` with it says the file landed: `ok()` is true for either.
- **A `conn` stream that is lent cannot be lent again or spliced**, and its owner's reads
  or writes that way say nothing until the completion.
- **Each time limit is the stage's**: a request that dies waiting for its first byte fails
  at `Head` with `TimedOut`, one whose body stops at `Body`.

## Not in this module

HTTP/2 and 3, a server, a cookie jar, a cache, authentication schemes past Basic,
pipelining, brotli and zstd, retry policy, a form builder, proxies by `https://` or SOCKS
([the slice's list](../../docs/PRDs/Net-Slice-4-PRD.md#out-of-scope)).

## Seen in

`tests/client_test.cc` (every outcome against the scripted peer, on the thread and Inline;
`KV_NET_LIVE=1` adds a real `https` host). `tests/pool_test.cc` (the pool's reuse, limits
and resend; every redirect rule and refusal). `tests/sinks_test.cc` (every sink and body,
a download landed and every way it is not, `Expect`, the codings end to end, the twins).

## See also

[net](../net/README.md), [net_tls](../net_tls/README.md), [inflate](../inflate/README.md),
[idna](../idna/README.md).
