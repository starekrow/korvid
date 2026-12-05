# http

An HTTP/1.1 client for the engine: a request on the net thread that the frame never waits
for, and a blocking twin for tools. It is being built in the milestones of
[Net Slice 4](../../docs/PRDs/Net-Slice-4-PRD.md), and the design is
[net.md](../../docs/design/net.md)'s. **Built so far: milestone 1, the machine with no
network.** URLs, the request's head written, the response read and decoded, and the caps
it is held to. Nothing here opens a socket yet.

## How it works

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

The URL helpers are public now; the requests that use them arrive with milestone 2.

```cpp
#include "korvid/http/http.h"

HttpUrl u;
const char* why = nullptr;
if (!http_url_parse(typed, &u, &why)) { KV_WARN("store", "'%s': %s", typed, why); return; }
LocalPath shown;
http_url_format(u, shown, /*query=*/false);   // https://api.example/v1/items?[struck]
u.free();

LocalPath next;
http_url_resolve("https://h/a/b", location, next);   // a Location, as RFC 3986 5.2 resolves it
```

## Quick reference

Header `korvid/http/http.h`:

| name | kind | what |
|---|---|---|
| `HttpUrl`, `HttpScheme` | record, enum | scheme, host (ASCII, lower case), port, encoded `target`, `userinfo`; `free()` when done |
| `http_url_parse(url, out, why)` | function | an http or https URL; refuses numeric hosts that are not dotted decimal, zones, control bytes, backslashes |
| `http_url_format(u, out, query)` | function | the URL as text, never the userinfo; `query` false writes `?[struck]` |
| `http_url_escape(text, out)` | function | one path segment or query value, percent-encoded |
| `http_url_query(url, name, value)` | function | appends `?name=value` or `&name=value`, escaped, before any fragment |
| `http_url_resolve(base, ref, out, why)` | function | RFC 3986 5.2, dot segments removed |
| `kHttpHostMax` | constant | the longest host an `HttpUrl` holds |
| `HttpCaps` | record | every size the far end would otherwise choose: head, headers, interim, trailer, chunk line, URL, ratio, error body, drain |
| `HttpHeader` | record | `name`, `value`, `secret` |
| `HttpResponse`, `HttpTook` | records | the code, the headers and trailers, the framing, body and wire bytes, the timings |
| `http_find(r, name)`, `http_find_all(r, name, out, cap)` | functions | a header by name, in any case |
| `HttpVersion`, `HttpFraming`, `HttpStage` | enums | what the server said; how the body was delimited; where a request failed |
| `http_stage_name(s)` | function | `"head"`, `"body"`, ... |
| `kHttpBare`, `kHttpOwnHost`, `kHttpNoDecode`, `kHttpLenientLines`, `kHttpLenientEnd`, `kHttpAllowUserinfo` | flags | the request's leniencies, each off by default |
| `kHttpAllowDowngrade`, `kHttpAllowPrivate`, `kHttpAnyHost`, `kHttpKeepMethod`, `kHttpNoErrorBody` | flags | for redirects and sinks, used from milestones 3 and 4 |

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

## Not in this module

HTTP/2 and 3, a server, a cookie jar, a cache, authentication schemes past Basic,
pipelining, brotli and zstd, retry policy, a form builder, proxies by `https://` or SOCKS
([the slice's list](../../docs/PRDs/Net-Slice-4-PRD.md#out-of-scope)).

## Seen in

`tests/` only, until milestone 2.

## See also

[net](../net/README.md), [net_tls](../net_tls/README.md), [inflate](../inflate/README.md),
[idna](../idna/README.md).
