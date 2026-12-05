# net_tls

TLS for [net](../net/README.md)'s connections: the OS's own, behind the queue's stream, so
a holder reads and writes plaintext exactly as on a plain connection. OpenSSL 3 on Linux,
found with `dlopen` at the first TLS connection and never linked; SChannel on Windows.
Planned in [Net Slice 3](../../docs/PRDs/Net-Slice-3-PRD.md); **not built yet**: this
module holds its place (Decided 1 there), and a request with `tls` fails `Err::NoTls`
until its first backend lands.

## How it works

`net` holds the seam: `NetTls` on a connect or a listen, a copy of it made at the request,
the handshake as a state of the connection, and a filter between the socket and the
stream's rings (`korvid/net/tls_backend.h`). This module is the filter: its engine module
installs this OS's backend at startup with `net_tls_use`, and a program that does not name
the module carries no TLS code.

## Using it

Name it beside `net`, and set `tls` on a request:

```lua
module "mygame" {
  deps = { "core", "net", "net_tls" },
}
```

```cpp
NetTls tls;                                   // the system's roots, the name checked
NetConnectRequest r;
r.host = "example.com"; r.port = 443; r.tls = &tls;
Handle h = net_connect(*io, r);
```

## Quick reference

Header `korvid/net_tls/module.h`: `net_tls_module`, the engine module. Everything a caller
names (`NetTls`, `NetTrust`, `NetIdentity`) is in [net](../net/README.md)'s `net.h`.

## Behaviour worth knowing

- **Without this module, TLS is refused, not skipped**: a request with `tls` fails
  `Err::NoTls` with a log line naming `net_tls`. Nothing falls back to plain TCP.
- **Verification cannot be turned off in ship.** `NetTrust::None` exists in dev and debug
  only, and warns on every connection.
- **Revocation is not checked yet**, on any OS (Net Slice 3, Decided 3). A check beside
  the connection, the default once built, comes after HTTP
  ([Revocation, later](../../docs/PRDs/Net-Slice-3-PRD.md#revocation-later)).

## Not in this module

- **The connection, the handshake's place in it, the copy of `NetTls`**: `net`.
- **HTTP**: net slice 4.
- **TLS on macOS, iOS and Android**: net slice 5.

## Seen in

Nothing yet: no example asks for TLS.

## See also

- [net](../net/README.md): connections on the I/O queue, which this secures.
- [Networking design](../../docs/design/net.md#tls): why the OS's TLS, and what a caller says.
