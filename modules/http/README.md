# http

An HTTP/1.1 client for the engine: a request on the I/O queue that the frame never waits
for, answered on the owner's list as a file's read is, and a blocking twin for tools. It
is being built in the milestones of [Net Slice 4](../../docs/PRDs/Net-Slice-4-PRD.md),
and the design is [net.md](../../docs/design/net.md)'s. **Built so far: milestones 1 to
3.** The pool of connections, redirects with their guards, a body from memory, the body
into memory. The other sinks and bodies, resume, upgrade and proxies come in the
milestones after.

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

**From a tool, waiting:**

```cpp
IoBytes b;
i32 err = 0;
HttpResponse r;
if (http_get_now(url, &b, 10.0, nullptr, &err) && http_bytes_result(b, &r) && r.ok()) use(b);
b.free();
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
| `HttpRequest` | record | `method`, `url`, `headers`, `body`, `sink`, `times`, `redirects` (5), `reuse`, `resend`, `flags`, `version`, `tls`, `target`, `connect_host`, `connect_port`, `connect_to`, `caps`, `alloc`, `priority`, `user`, `owner` |
| `HttpReuse` | enum | `Pool` (an idle connection with the same key, or a new one), `Fresh` (a new one, pooled after), `Close` (`Connection: close`, never pooled) |
| `HttpResend` | enum | `Safe` (GET, HEAD, PUT, DELETE, OPTIONS, TRACE), `Never`, `Always`: sent once more when a reused connection ends before a byte of answer |
| `http_pool_close(q, host)` | function | closes the pool's idle connections, every one or a host's |
| `HttpBody` | record | `memory(span)` (copied), `lent(span)` (kept by the caller until the completion) |
| `HttpSink` | record | `memory(max_bytes = 16 MB)` |
| `HttpTimes` | record | `connect` 30 s, `first_byte` 60 s, `head` 30 s, `stall` 30 s, `total` none, `min_rate` off: each ends the request `Err::TimedOut` |
| `http_result(c, &r)`, `http_bytes_result(b, &r)` | functions | a `Done` completion's response (any code), pointers into its bytes; the same from a twin's bytes |
| `HttpFailure`, `http_failure(c, &f)` | record, function | a `Failed` completion's `stage`, `code`, `error`, `why`, `url` |
| `http_get_now(url, &out, seconds, alloc, &err)` | function | the blocking twin: the same machine on a `NetStream`, the whole call in `seconds` |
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
| `HttpResponse`, `HttpTook` | records | the code, the headers and trailers, the final URL and the redirects followed, the framing, body and wire bytes, `reused`, the timings |
| `http_find(r, name)`, `http_find_all(r, name, out, cap)` | functions | a header by name, in any case |
| `HttpVersion`, `HttpFraming`, `HttpStage` | enums | what the server said; how the body was delimited; where a request failed |
| `http_stage_name(s)` | function | `"head"`, `"body"`, ... |
| `kHttpBare`, `kHttpOwnHost`, `kHttpNoDecode`, `kHttpLenientLines`, `kHttpLenientEnd`, `kHttpAllowUserinfo` | flags | the request's leniencies, each off by default |
| `kHttpAllowDowngrade`, `kHttpAllowPrivate`, `kHttpAnyHost`, `kHttpKeepMethod` | flags | a redirect's guards lifted, each off by default |
| `kHttpNoErrorBody` | flag | for a `File` sink, read from milestone 4 |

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
- **Each time limit is the stage's**: a request that dies waiting for its first byte fails
  at `Head` with `TimedOut`, one whose body stops at `Body`.

## Not in this module

HTTP/2 and 3, a server, a cookie jar, a cache, authentication schemes past Basic,
pipelining, brotli and zstd, retry policy, a form builder, proxies by `https://` or SOCKS
([the slice's list](../../docs/PRDs/Net-Slice-4-PRD.md#out-of-scope)).

## Seen in

`tests/client_test.cc` (every outcome against the scripted peer, on the thread and Inline;
`KV_NET_LIVE=1` adds a real `https` host). `tests/pool_test.cc` (the pool's reuse, limits
and resend; every redirect rule and refusal).

## See also

[net](../net/README.md), [net_tls](../net_tls/README.md), [inflate](../inflate/README.md),
[idna](../idna/README.md).
