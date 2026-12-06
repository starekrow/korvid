# net_tls

TLS for [net](../net/README.md)'s connections: the OS's own, behind the queue's stream, so
a holder reads and writes plaintext exactly as on a plain connection. OpenSSL 3 on Linux,
found with `dlopen` at the first TLS connection and never linked; SChannel on Windows;
`SSLEngine` over JNI on Android; Network.framework on macOS and iOS. Planned in
[Net Slice 3](../../docs/PRDs/Net-Slice-3-PRD.md) and slice 5. **Built on Linux, Windows,
Android, macOS and iOS**: the system's roots, a caller's own or both, pins, a client's and
a listener's identity, a listener that requires one, ALPN, and every check named when it
fails.

## How it works

**Linux: OpenSSL 3, by `dlopen`.** `libcrypto.so.3` and `libssl.so.3` are loaded at the
first TLS context, on the net thread, and never linked: a program that makes no TLS
connection never maps them, and no OpenSSL header is needed to build (the calls used are
declared in `src/linux/openssl.cc`). A machine without them fails each TLS request
`Err::NoTls`, with a log line naming the library. The filter is OpenSSL with two memory
BIOs: net's ciphertext goes in one, what OpenSSL sends comes out of the other, and OpenSSL
never touches the socket. Neither BIO is filled past about a record, so the stream's
limits hold. The system's roots are OpenSSL's own paths (or `SSL_CERT_FILE` and
`SSL_CERT_DIR`); where those are not there, the bundle the distribution keeps
(`/etc/ssl/certs/ca-certificates.crt` and four others), said once in the log.

**Windows: SChannel.** The same filter over SSPI (`src/windows/schannel.cc`): SChannel
decrypts a record in place, fed net's ciphertext through buffers, and never sees the
socket. secur32, crypt32 and ncrypt are delay-loaded, so a program that makes no TLS
context does not load them. The engine checks the peer itself, as soon as SChannel has its
certificate: the chain by `CertGetCertificateChain` (an engine whose only roots are the
caller's for `Only`), the name by the SSL chain policy. A PKCS#12 identity's key is
imported to the user's CNG store and deleted when the context is freed, since SChannel
cannot use a key that is not stored; a process killed in between leaves it there. A
listener sends its leaf alone unless the intermediates are in the machine's stores, so
give a chain's intermediates in `roots`. TLS 1.3 on Windows 11; Windows 10 stops at 1.2
(`KV_NET_TLS13=0` takes that path on 11, to test it).

**Android: the platform's `SSLEngine`, over JNI** (`src/android/sslengine.cc`). Conscrypt,
which is BoringSSL inside, driven from C++ through method IDs cached at the first context;
no Java is built or shipped. The VM is the app's (`JNI_GetCreatedJavaVMs`). A program under
adb's shell, a test, has none, and the first context makes one (about 200 ms) on a thread
that then parks. Outside ship that VM runs with CheckJNI. Each thread that steps a session
is attached the first time and detached as it ends. The filter is wrap and unwrap over
direct buffers on the session's own memory, a record at a time each way. The chain and the
name are checked by the engine in the handshake: a `TrustManagerFactory` over the system's
store (an app's network security config), the caller's roots, or both copied into one;
endpoint identification for the name. A listener reads the client's hello before the
engine does: for ALPN, and to refuse a server name that is not ASCII, which Conscrypt
would pass to JNI unchecked (a debuggable app's CheckJNI aborts on it). What Android does
otherwise is below.

**macOS and iOS: Network.framework.** Not a filter: `nw_connection` cannot be given a
socket, so this backend owns the connection (`src/apple/network.cc`, the `owns` half of
`tls_backend.h`). net still looks the name up, filters it and races its addresses, but
asks the backend for a connection to one address at a time, and an `nw_listener` for a
TLS listener; Network.framework's callbacks, on a dispatch queue of the module's, only
copy bytes and wake the net thread, which steps the session as it steps a filter, with
plaintext alone. The peer is checked in the verify block by `SecTrust` (the SSL policy,
the caller's roots as anchors for `Only`, no network fetch), so the same Tls names come
back as elsewhere. A PKCS#12 identity is imported to memory only
(`kSecImportToMemoryOnly`): nothing is written to a keychain. `NetIdentity::stored` is a
keychain label. TLS 1.3; `KV_NET_TLS13=0` takes 1.2.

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

**Pin a server's key**, under a chain that still has to verify:

```cpp
static const u8 pins[32] = {/* SHA-256 of the key's SubjectPublicKeyInfo */};
NetTls tls;
tls.pins = Span<const u8>(pins, 32);   // one of the chain's keys must be one of these
```

**Mutual TLS**: a listener that requires a client's certificate under its own authority,
and a client that has one.

```cpp
NetTls server;                         // the listener's
server.identity.pkcs12 = server_p12; server.identity.password = pass;
server.roots = our_ca_pem; server.require_peer = true;
NetTls client;                         // the client's
client.trust = NetTrust::Only; client.roots = our_ca_pem;
client.identity.pkcs12 = client_p12; client.identity.password = pass;
```

The listener's connection's `NetConnInfo::peer_sha256` is the client's certificate's hash:
who it is, for the owner to judge.

**ALPN**: `tls.alpn = "kv/2,kv/1"` on both ends. A listener takes its own first choice
that the client offers; `NetConnInfo::alpn` says which.

**From straight-line code**, waiting: `net_connect_now(host, port, &stream, seconds, &err,
&tls)`; the handshake and every record run on the caller's thread, and `stream` reads and
writes plaintext as a plain one does.

**Terminate or originate TLS**: `splice` a TLS stream into a plain one and back (or the
other way round); each end's filter does its part on the net thread.

**A tool with no engine** installs the backend itself: `net_tls_use(net_tls_os())`.

**See it**: `print /net/tls` in the CLI names the backend, the library loaded and where the
system's roots came from; `ls /net/conns` gives each connection's TLS version and cipher.

## Quick reference

Header `korvid/net_tls/module.h`:

| name | kind | what |
|---|---|---|
| `net_tls_module` | module | its startup installs this OS's backend (`net_tls_use`) |
| `net_tls_os()` | function | this OS's backend: OpenSSL on Linux, SChannel on Windows, SSLEngine on Android, Network.framework on macOS and iOS |
| `net_tls_library_names(ssl, crypto)` | function | tests: the library names `dlopen` is asked for, before the first load |

Everything a caller names (`NetTls`, `NetTrust`, `NetIdentity`) is in
[net](../net/README.md)'s `net.h`.

## Behaviour worth knowing

- **Without this module, TLS is refused, not skipped**: a request with `tls` fails
  `Err::NoTls` with a log line naming `net_tls`. Nothing falls back to plain TCP.
- **Verification cannot be turned off in ship.** `NetTrust::None` exists in dev and debug
  only, and warns on every connection.
- **A failed check names itself at both ends**: the client's completion has `TlsExpired`,
  `TlsName`, `TlsUntrusted` or `TlsProtocol`, and the listener counts a failed handshake
  whose log line says the client refused its certificate (`TlsIdentity`, with OpenSSL's
  "alert unknown ca" or "alert bad certificate").
- **The name is always checked**: a host name against the certificate's names (and sent as
  SNI), an address against its IP entries (and no SNI). `NetTls::server_name` checks
  another name than the one connected to.
- **Pins narrow a chain that verified; they never stand in for one.** A pinned key under a
  chain to no root still fails `TlsUntrusted`, and `NetTrust::None` with pins is refused.
- **A listener's refusal of a client's certificate reaches the client late in TLS 1.3**: the
  client's handshake ends before the listener judges its certificate, so the connect
  completes and the stream then fails `TlsIdentity` at its first read. In TLS 1.2 the
  connect itself fails.
- **A listener with ALPN refuses a client that offers only others** (`TlsProtocol` at the
  client); a client that offers no ALPN is taken, with none agreed.
- **Every fault in transit ends a stream, never changes it**: the tests cut and flip every
  byte of a handshake and three records each way through a relay (`net_peer`), and a soak
  (`KV_FUZZ_SECONDS`) puts random cuts and flips under random sessions; no byte other than
  what was sent has ever arrived. A flip in a record's length can leave both ends waiting:
  the connect's deadline ends a handshake, and a stream waits as TCP would.
- **On Android a close ends both ways.** The `SSLEngine` answers the peer's close_notify
  with its own and takes no more: the reader gets the end in order, and a write after it
  fails `Err::Pipe`. A protocol that ends its request by shutting its side does not work
  over TLS there. `NetTrust::None` would need a Java class of its own and fails
  `NotSupported`: give a dev server's root as `Only`. So does `NetIdentity::stored`, since
  Android's `KeyChain` is asked through an activity.
- **A blocking `NetStream` with TLS makes its own context** at the connect and frees it at
  the close; the queue's connections share one per configuration.
- **Apple's TLS has no half-close.** Network.framework sends a final message's close only
  when the connection is cancelled, so on macOS and iOS `shut_write` is held: it is said
  sent once what was written has gone, the backend logs once that the end goes with the
  close, and the peer sees this end's close when the stream is closed. A protocol that
  shuts and then waits for an answer (an echo's end, say) waits until its own close there.
- **On Apple, a cut stream is not always told from a closed one.** Network.framework gives
  no error for a TCP end with no TLS close before it; the backend tells one by the context
  the end comes in and fails it `TlsTruncated`, but in the fault tests one cut in a few
  thousand, late in the server's records, still reads as an end in order. A protocol that
  knows its length (HTTP's `Content-Length`, chunked's last chunk) catches it; one that
  reads to the end does not. Under review with the net thread's new event handling.
- **Apple refuses server certificates valid for more than 825 days** ("not standards
  compliant"). Under the caller's own roots (`Only` or `Both`) the engine checks such a
  certificate itself instead: the chain by the basic X.509 policy, then the name and the
  server-auth use from the certificate. Under the system's roots Apple's rule stands.
- **Revocation is not checked yet**, on any OS (Net Slice 3, Decided 3). A check beside
  the connection, the default once built, comes after HTTP
  ([Revocation, later](../../docs/PRDs/Net-Slice-3-PRD.md#revocation-later)).

## Not in this module

- **The connection, the handshake's place in it, the copy of `NetTls`**: `net`.
- **HTTP**: [http](../http/README.md), which names this module for `https`.

## Seen in

[sockit2m](../../examples/sockit2m/README.md): its `tls` scenarios, bulk, splice and
handshakes a second. [http](../http/README.md)'s tests, for `https`. The module's tests talk
to OpenSSL's own tools by hand (`KV_TLS_SERVER=port`, `KV_TLS_LISTEN=port`) and to
`example.com` (`KV_NET_LIVE=1`).

## See also

- [net](../net/README.md): connections on the I/O queue, which this secures.
- [Networking design](../../docs/design/net.md#tls): why the OS's TLS, and what a caller says.
