# Net Slice 3 — TLS, on Linux and Windows

Dec 4, 2026 · reviewed Dec 4 (see [Decided](#decided)) · milestones 1 to 5 built on Linux Dec 4; milestone 5's review decided a handshake thread (Decided 9), built Dec 4; milestone 6, SChannel, built on Windows Dec 5 (see Status)

## Goal and exit criteria

The third slice of the networking design ([docs/design/net.md](../design/net.md), slice 3
of its seven): **a connection that is encrypted and checked**, client and server, with
the OS's TLS where the OS has one. On Windows that is SChannel. On Linux it is OpenSSL 3,
found with `dlopen` at the first TLS connect and never linked: the one external
dependency in the design, decided Dec 2 ([net.md, Decided](../design/net.md#decided)).
Apple and Android are slice 5.

TLS goes **behind the stream** ([Net Slice 2, Decided 2](Net-Slice-2-PRD.md#decided)): a
holder reads and writes plaintext through `IoQueue::read` and `write` exactly as it does
for plain TCP, and the handshake, the records and the close are the net thread's. The
blocking `NetStream` gets the same, with no existing caller's code changed (slice 2,
Decided 4). No HTTP: slice 4, written on this.

[Net Slice 2](Net-Slice-2-PRD.md) is what this stands on, with its Windows catch-up
(Decided 11 there): SChannel is written on a machine that compiles it, not blind.

It is done when:

- A connect with `tls` set to the defaults reaches a real host on port 443 by name, on
  Linux and on Windows, with the system's roots, the name checked, TLS 1.3 where both
  ends have it, and the stream reads and writes plaintext as a plain one does (T3, T5).
- A program that links `net` and never asks for TLS never loads `libssl`, has no TLS code
  in it ([Decided](#decided) 1), and its ship size says so (T1, T2).
- On a Linux machine without `libssl.so.3`, a TLS connect fails with `Err::NoTls` and one
  log line naming the library looked for; plain connects are unaffected (T2).
- Each check fails with its own name and a log line saying which: a certificate with no
  path to a root (`TlsUntrusted`), expired or not yet valid (`TlsExpired`), for another
  name (`TlsName`), a chain without the pinned key (`TlsPin`), a server that refused our
  identity (`TlsIdentity`), and a peer that is not speaking TLS or breaks it
  (`TlsProtocol`). Every one tested on both OSes against the checked-in certificates
  (T4, T7, T9).
- Verification cannot be turned off in a ship build: `NetTrust::None` does not compile
  there, and in dev and debug it logs a warning on every connection (T6).
- `SystemAnd` and `Only` with a test's root, pins, and mutual TLS each work as a client
  and as a server, on both OSes, and the two OSes' ends talk to each other (T6, T7, T8).
- A listener with a `NetTls` hands its owner only connections whose handshake finished;
  a failed handshake is a log line and a count, and a client that stalls in it is closed
  at the listener's handshake deadline without holding anything else up (T8).
- A stream that ends without TLS's close is an error, not an end; `shut_write` sends the
  close and the stream still reads; `close` sends what is queued, then the close (T10).
- With the scripted peer relaying between two of our ends, a cut at every byte of a
  handshake and of a few records, and a flipped byte at each, every request completes
  exactly once with an error named above, and nothing leaks (T11).
- `splice` moves a TLS stream to a plain one and back: a terminator and an originator,
  each one request (T12).
- `NetConnInfo` and `/net` say the version, the cipher, the protocol agreed, the peer's
  certificate's SHA-256 and the handshake's time (T13).
- The main thread makes no TLS call: no handshake step, no record, no root loaded on it,
  shown by the counters and once by `perf` (M1 again, below).
- sockit2m has TLS scenarios, and its README their numbers: throughput against plain
  streams, handshakes a second, and a frame's p99 with handshakes running (W6).

## What the code has

Checked Dec 4 on `network` (963fd6d4).

| ID | Where | What is there now |
|---|---|---|
| T1 | net `module.lua` | `deps = { "core", "platform", "idna" }`. Nothing about TLS. kormake builds a module as one unity object and has no dead-code pass in ship (slice 2's Status, milestone 6): whatever of a module is linked is all of it |
| T1 | — | `hello` ship with `cli` on `net` (branch `cli-on-net`) is 71,818 bytes over the parent against Decided 8's 40 KB: the CLI's move is back at review. Anything this slice adds to `net` is added to that number |
| T2 | core, platform | No dynamic loader. `dlopen` and `LoadLibrary` appear only in `renderer-vulkan`'s platform files |
| T2 | this machine | `libssl.so.3` and `libcrypto.so.3`, OpenSSL 3.5.5; **no OpenSSL headers** (`/usr/include/openssl` is absent). The `openssl` command is there |
| T3 | net `net.h` | `NetConnectRequest` and `NetListenRequest` have no `tls`; the header says slice 3 adds it with a default |
| T3 | net `conn.cc` | `receive` reads the socket straight into the inbound ring (`io_stream_in_span`, `io_stream_in_commit`); `send` sends straight from the outbound one (`io_stream_out_peek`, `send_some`, `io_stream_out_consume`). No place between socket and ring for a transform |
| T3 | net `conn.cc`, `splice_run` | Moves `from`'s inbound ring to `to`'s outbound one (`io_stream_splice_move`), then `send`s: ring to ring, so a filter behind `send` and `receive` serves it unchanged |
| T4 | core `os_error.h` | `Err::Own` (1 << 20) and one name past it, `NoName`. The design's `NoTls` and six `Tls*` names are not there |
| T5 | net `NetStream` | Holds a `NetSocket` and forwards its blocking calls; "slice 3 puts TLS behind it" |
| T8 | net `listen.cc` | An accepted connection is up at once (`net_conn_accepted`) and posted as an arrival in the same pass |
| T11 | net_peer `peer.h` | A scripted peer on a loopback port: expect, send in pieces, cut, reset, echo, source, sink; faults `accept_after`, `cut_after`, `reset`, `never_reads`. No relay: it is always the far end, never between two |
| T13 | net `NetConnInfo` | peer, local, lookup and connect seconds, host. No TLS fields |
| T13 | net `mount.cc` | `/net/conns/N` shows the peer, uptime and bytes |
| — | core `sha256.h`, `base64.h` | The hash for a certificate's fingerprint and a pin; base64 for PEM if the engine reads one itself |

## The main thread

The slice 2 rule holds unchanged: **the main thread does only what cannot be done
anywhere else** ([Net Slice 2, The main thread](Net-Slice-2-PRD.md#the-main-thread)).
For TLS that is less than it sounds, because the holder sees plaintext rings it already
had.

| on the main thread | what it is | cost |
|---|---|---|
| submitting with `tls` | the `NetTls` copied into the command with the host name: its strings, `roots`, `pins` and the identity's bytes in one block | one allocation, the size of what the caller gave (a few KB with private roots, under 300 bytes without) |
| `read`, `write` | as slice 2: a copy into or out of a plaintext ring | unchanged. A TLS stream costs the holder nothing more a byte |
| `net_conn_info`, `/net` | the TLS fields, written by the thread before the stream is handed over | a copy, when asked |

**What is the thread's**: loading `libssl` and the system's roots, every context and
credential, every handshake step, every record each way, every check, the close, every
log line. A blocking call on the net thread warns as before (`io_warn_blocking_on_thread`);
`dlopen` and the first root store load are both blocking file reads, and are allowed
once each, on the thread, marked as meant.

**What a handshake costs the thread** is CPU, a millisecond or two of it for a full
handshake with an RSA key, during which every other connection waits for its pass. That
is what the design accepted by putting TLS on one thread (net.md, Decided: "a net thread
on the queue"). The slice measures the thread's longest pass with 64 handshakes at once
and a busy stream beside them, and a frame's p99 meanwhile (W6). If the stream's
throughput falls by more than half during a burst of handshakes, Status says so and it
goes to review; a second thread for handshakes is the obvious answer and is not built
here.

## What is built

### TLS as a module of its own (T1)

**The backends live in a new module, `net_tls`, and `net` holds only the
seam** (Decided 1), as `idna` holds the seam and `idna_small` and `idna_full` the tables ([Net Slice
1, N11](Net-Slice-1-PRD.md#idna-the-tables-are-the-programs-choice-n11)). The design put
TLS in `net`. The reason to move it is slice 2's ship-size number: every program with a
CLI would carry the TLS code if it were in `net`, and kormake removes nothing a module
links. A program that wants TLS lists `net_tls`; one that asks for TLS without it gets
`Err::NoTls` and a log line naming the module, at the request's completion.

```
net_tls   the TLS filter: OpenSSL (Linux), SChannel (Windows); the contexts     deps: net, core, platform
net       NetTls on the requests, the filter seam, connections                  deps: core, platform, idna
```

- `net`'s side is a table of functions a backend fills (below), registered when
  `net_tls`'s engine module starts, or by `net_tls_attach(q)` for a tool's queue, and
  for the blocking twin by being linked (a static registration, as `idna_full`'s tables
  are found).
- Everything a caller names (`NetTls`, `NetTrust`, `NetIdentity`, the info's fields) is in
  `net.h`, so code that asks for TLS compiles whether or not the module is linked.
- What this changes in the design record is one line of its layer table and the
  sentence that TLS is `net`'s; the slice changes them (R15).

### What a caller says (T3, T6)

The design's `NetTls`, unchanged but for spelling out the identity:

```cpp
enum class NetTrust : u8 {
    System,        // the OS's roots
    SystemAnd,     // the OS's roots, and `roots`
    Only,          // `roots` alone: a private authority, a test's
#if KV_DEV || KV_DEBUG
    None,          // nothing checked: dev and debug only, a warning every connection
#endif
};
struct NetIdentity {                       // this end's certificate and key
    Span<const u8> pkcs12;                 // a PKCS#12 blob, with
    const char*    password = nullptr;     //   its password, or
    const char*    stored   = nullptr;     // the name of one the OS holds: a thumbprint in the
                                           //   Windows store "MY"; on Linux, not supported
};
struct NetTls {
    const char*    server_name = nullptr;  // null: the host connected to. SNI, and the name checked
    NetTrust       trust = NetTrust::System;
    Span<const u8> roots;                  // PEM, for SystemAnd and Only
    Span<const u8> pins;                   // SHA-256 of a SubjectPublicKeyInfo, 32 bytes each: the chain must hold one
    NetIdentity    identity;               // a client's for mutual TLS; a listener's always
    const char*    alpn = nullptr;         // protocols offered (client) or accepted (server), comma separated
    bool           require_peer = false;   // a listener's: a client must present a certificate chaining to `roots`
};

struct NetConnectRequest { ...; const NetTls* tls = nullptr; };   // null: plain TCP
struct NetListenRequest  { ...; const NetTls* tls = nullptr;  f64 handshake_seconds = 10.0; };
```

- **Copied at the request**, every span with it, so the caller's `NetTls` may go when the
  call returns. The thread keeps one context per distinct configuration (below), so a
  thousand connects with the same `NetTls` load roots once.
- **`server_name`** for a literal address: no SNI is sent (RFC 6066 forbids an address
  there), and the certificate is checked for that address in its IP entries.
- **`seconds`** on a connect covers the lookup, the race and the handshake together, as
  the design has it. `NetConnInfo` says how each part spent it.
- **TLS 1.2 is the floor**, 1.3 where both ends have it. No option lowers it.
- **No option skips the name check** but `None`. OpenSSL checks no name unless asked
  (`SSL_set1_host`); the engine always asks.

### The filter seam (T3, net)

The design's seam is "a stream that can start, read some, write some and close", with two
shapes: a filter between the engine's socket and the rings (SChannel, OpenSSL, and later
Android's `SSLEngine`), and a backend that owns the connection (Network.framework,
slice 5). This slice builds the first and leaves room for the second.

```cpp
// net_internal.h: what a TLS backend gives net. Every call on the net thread.
struct NetTlsOps {
    void* (*context)(const NetTls& tls, bool server, i32* err);   // one per configuration; cached by net
    void  (*context_free)(void* ctx);
    void* (*begin)(void* ctx, const char* ascii_name, const NetAddr& peer, i32* err);
    // The handshake and the records, as buffers: ciphertext in from the socket, out to it;
    // plaintext in from the holder's ring, out to it. Each returns what it used and made,
    // and whether it wants to read, to write, or is done; an error is one of Err's Tls* names.
    NetTlsStep (*step)(void* s, NetTlsIo& io);
    void  (*shut)(void* s);                                       // queue the close
    void  (*info)(void* s, NetConnInfo* out);
    void  (*end)(void* s);
};
```

- **`conn.cc` gains two ciphertext buffers a TLS connection**, one each way, of one
  record's size and its overhead (16 KiB and 256 bytes; SChannel's `cbMaximumMessage`
  where it says otherwise), allocated by the thread with the stream's rings and freed with
  them. `receive` reads the socket into the inbound ciphertext buffer and steps the
  filter, which writes plaintext into the ring's span; `send` steps the filter from the
  outbound ring's peek into the outbound ciphertext buffer, then sends that. A plain
  connection keeps the direct path it has: the filter is a branch on a pointer, not an
  indirection on every connection.
- **Backpressure stays honest.** At `in_limit` the filter is not stepped and the socket is
  not read, as now; `in_limit` and `out_limit` count plaintext, which is what the holder
  sees. A record is never half-handed to the ring: the ring has room for a record's
  plaintext or the step waits.
- **The handshake is a state of the connection** (`NetConnState::Handshake`, between
  `Connecting` and `Up`), served by the same pass and the same wait. The connect completes
  when it ends: the holder never has a stream whose handshake might still fail.
- **The race is not changed.** It races TCP connects; the winner then shakes hands. A
  handshake failure is the connect's failure, not a reason to try the next address: a
  certificate that is wrong at one address of a name is wrong for the name.
- **Splice is not changed**: it moves ring to ring, and each end's filter does its part.
  `splice(tls, plain)` terminates TLS and `splice(plain, tls)` originates it (T12).
- **Milestone 1 builds the seam with an identity filter** (copies bytes, does no TLS) that
  only tests register, and runs every `net` suite through it. A seam that changes no
  behaviour is shown so before a cipher is behind it.

### Contexts and roots (T2, T5)

- **One context per configuration**, kept by the thread in a small table keyed by the
  `NetTls`'s bytes (hashed, then compared). A context holds the trust store with the
  system's roots and any `roots` given, the identity, the ALPN list and the version
  floor. Contexts live until `net_detach`; there are a handful in any real program. The
  blocking twin has a table of its own, process-wide, under a lock held to find and to
  insert only.
- **Linux**: an `SSL_CTX` from `TLS_method()`, `SSL_CTX_set_default_verify_paths`, which
  reads `SSL_CERT_FILE` and `SSL_CERT_DIR` when set and the distribution's paths when not.
  **Decided 5**: if that leaves the store empty (OpenSSL built with another
  `OPENSSLDIR`, as the Steam runtime's can be), the bundle paths the distributions use are
  tried in order (`/etc/ssl/certs/ca-certificates.crt`, `/etc/pki/tls/certs/ca-bundle.crt`,
  `/etc/ssl/cert.pem`) and the one used is logged once. `roots` are added with
  `PEM_read_bio_X509` into the store.
- **Windows**: an `SCH_CREDENTIALS` credential (not `SCHANNEL_CRED`: TLS 1.3 needs the
  new one), with `SCH_CRED_MANUAL_CRED_VALIDATION`: SChannel shakes hands, and the engine
  checks the chain itself with `CertGetCertificateChain` and
  `CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL)` for the name. For `Only`,
  the chain is built by an engine of its own (`CertCreateCertificateChainEngine` with
  `hExclusiveRoot`, a store of `roots` alone); for `SystemAnd`, by the system's engine
  first and, when that finds no trusted root, by the `Only` engine (an untrusted root
  under one is checked again under the other, and the name and time checks are the
  same either way). One path for all three, and the checks are
  then the engine's to name, not SChannel's numbers to guess at.
- **Revocation** (Decided 3): not checked on either OS in this slice. OpenSSL does not
  check it unless given CRLs; SChannel does by default and may then fetch over the
  network in the middle of a handshake. Off on both, so the two behave alike and no
  handshake waits on a third host. Said in `net.h`. What comes after, a check that runs
  beside the connection instead of in front of it, is in
  [Revocation, later](#revocation-later).

### Loading OpenSSL (T2, Linux)

- **`dlopen("libssl.so.3", RTLD_NOW | RTLD_LOCAL)`** and `libcrypto.so.3` beside it, at the
  first TLS request's context, on the thread (or the blocking twin's caller). Never at
  init: a program that makes no TLS connection never maps it.
- **No OpenSSL header is needed to build**, and none is on this machine. `net_tls`
  declares the functions it uses as pointers (about forty: the `SSL_`, `SSL_CTX_`, `BIO_`,
  `X509_`, `PEM_`, `PKCS12_` and `ERR_` calls the filter makes) and the few constants
  behind OpenSSL's macros (`SSL_CTX_set_min_proto_version` is `SSL_CTX_ctrl` with 123,
  `SSL_set_tlsext_host_name` is `SSL_ctrl` with 55), which 3.x keeps as ABI. Each pointer
  is looked up once; one that is missing fails the load with `Err::NoTls` and a line
  naming the symbol.
- **OpenSSL 1.1 is not loaded** in this slice: Decided Dec 2 makes it the next step if a
  target turns up without 3. The names that differ between them (`SSL_get1_peer_certificate`
  is 3's, `SSL_get_peer_certificate` 1.1's) are kept in one table so that step is small.
- **The filter is OpenSSL with memory BIOs**: a `BIO_s_mem` each way, fed from and drained
  into `conn.cc`'s ciphertext buffers. OpenSSL never sees the socket.
- **A loader in `net_tls`, not in `platform`**: one user, so it stays where it is used
  (`os_library_open`, `os_library_symbol`, `os_library_close`, POSIX and Win32 halves).
  It moves to `platform` when a second module wants one.

### Errors (T4, core)

`Err` gains the design's names past `Own`, with words in `os_error_text` and names in
`os_error_name`:

| name | means | words |
|---|---|---|
| `NoTls` | no TLS here: the library missing (Linux), or `net_tls` not linked | "no TLS available" |
| `TlsUntrusted` | no path from the peer's certificate to a root trusted | "certificate not trusted" |
| `TlsExpired` | a certificate in the chain is expired or not yet valid | "certificate expired or not yet valid" |
| `TlsName` | the certificate is for another name | "certificate is for another name" |
| `TlsPin` | no key in the chain is one of the pins | "certificate key not pinned" |
| `TlsIdentity` | the peer refused this end's certificate, or wanted one and had none | "certificate refused by peer" |
| `TlsProtocol` | the peer is not speaking TLS, or broke it: a bad record, no version in common | "TLS protocol error" |
| `TlsTruncated` | the stream ended without TLS's close (Decided 2) | "connection ended without TLS close" |

- **Translated once, per backend**: OpenSSL's `X509_V_ERR_*` from `SSL_get_verify_result`
  and its alerts; SChannel's `SEC_E_*` and the chain's `CERT_TRUST_*` flags. Each backend
  has one table, and a test for each row on the OS it is for.
- **The log line says more than the name**: which certificate (its subject and SHA-256),
  what it was checked against, and the backend's own words (`ERR_error_string_n`,
  `FormatMessage`).

### A client's connection (T3, T5, T13)

`net_connect` with `tls`: lookup, race, then the handshake. The completion's `made` is
the stream, up and checked. A failure is one log line, as connects already have, with the
step that failed:

```
connect to example.com:443: TLS: certificate is for another name ([2606:4700::1]:443, wants example.com, has *.example.net; after 0.08 s)
```

`NetConnInfo` gains what the design lists:

```cpp
struct NetConnInfo { ...;
    f64  handshake_seconds = 0.0;
    u16  tls_version = 0;             // 0x0303 for 1.2, 0x0304 for 1.3; 0: not TLS
    char cipher[48] = {};             // "TLS_AES_128_GCM_SHA256"
    char alpn[32] = {};               // agreed, or empty
    u8   peer_sha256[32] = {};        // of the peer's certificate, DER
    char server_name[256] = {};       // sent as SNI and checked (ASCII)
};
```

The handle describes itself with the version:
`platform.stream#4:2 net tls1.3 example.com:443 [2606:4700::1], opened by updater`.

### Pins (T7)

A pin is the SHA-256 of a certificate's `SubjectPublicKeyInfo` (as HPKP had it, and as
`openssl x509 -pubkey | openssl pkey -pubin -outform der | sha256sum` prints it). The
check runs after the chain is verified, never instead of it, and passes if any
certificate in the verified chain has a pinned key: a leaf's, an intermediate's or the
root's. A pin is a narrowing, not a trust: a pinned key under `System` still needs a
path to a system root.

### Mutual TLS and the server side (T7, T8)

- **An identity** is a PKCS#12 blob and its password on both OSes (`PKCS12_parse`;
  `PFXImportCertStore` with `PKCS12_NO_PERSIST_KEY`, so the key never reaches the disk),
  or on Windows a thumbprint in the user's `MY` store, which is how a key that never
  leaves the OS is used. `stored` on Linux is `Err::NotSupported` with a log line.
- **A listener with `tls`** must have an identity; without one the listen completes Failed
  (`Err::Invalid`). With `require_peer` a client must present a certificate that chains to
  `roots`, checked as a client checks a server, but with no name: who it is is the
  certificate's fingerprint, in `NetConnInfo`, for the owner to judge.
- **An arrival is posted when its handshake ends.** Until then the connection is the
  thread's: no request, no completion, no handle. A failed handshake is a log line and a
  count (`NetStats::handshakes_failed`), and nothing on the owner's list.
- **Handshakes do not hold the listener up**: a client that connects and says nothing is
  closed at `handshake_seconds`. **Decided 6**: at most 32 handshakes under way a
  listener; past that the thread stops accepting, and the OS's backlog holds the rest,
  as `waiting` already does. Both counts are in `net_listener_info` and `/net`.
- **ALPN on a listener** is the list it accepts, in its order of preference; a client
  that offers none of them is refused (`TlsProtocol`), one that offers no ALPN at all is
  taken.
- **One identity a listener.** Choosing one by the client's SNI is not in this slice.

### The ends of a TLS stream (T10)

- **`shut_write`** sends TLS's `close_notify`, then shuts the socket's write side, and the
  stream still reads. TLS 1.3 makes each direction's close its own; on 1.2 both OpenSSL
  and SChannel keep reading after sending it, which the tests show on each.
- **The peer's `close_notify`** is the stream's end (`read` says -1), and the stream still
  takes writes, as a plain half-close does.
- **The socket's end without `close_notify`** is `Err::TlsTruncated`, the stream's error,
  so a body cut short by someone in the middle is never taken for a whole one. HTTP
  (slice 4) is the reason, and decides there what it makes of a server that does this
  after a `Content-Length` was met.
- **`close`** hands what is queued to the thread, which sends it, then `close_notify`, for
  the 5 seconds a plain close has. It does not wait for the peer's.

### The blocking twin (T5)

```cpp
bool net_connect_now(const char* host, u16 port, NetStream* out, f64 seconds, i32* err = nullptr,
                     const NetTls* tls = nullptr);
```

`NetStream` holds its socket and, when `tls` was given, a filter session and its two
buffers, and its `read`, `write_now`, `shut_write` and `close` go through it. Every
existing call compiles and behaves as before. The handshake runs on the caller's thread
inside `seconds`. Listeners stay on the queue: there is no blocking TLS listener.

### The scripted peer as a relay (T11)

`net_peer` gains **`relay(to)`**: it accepts, connects to `to`, and copies both ways,
with its faults applied in the middle: `cut_after N` either way, and a new one,
`flip_at N`, which inverts one byte. With a TLS listener of ours at one end and a TLS
client of ours at the other, `net_peer_every_split`'s shape runs a handshake and three
records cut at every byte and flipped at every byte. A recorded handshake cannot be
replayed (each side's random differs every time), so a relay is the way to put faults in
one.

**What the tests check**: every connect completes exactly once; its error is one of the
names above (`TlsProtocol` for a flip, `TlsTruncated` or `Reset` for a cut after the
handshake, the handshake's failure for a cut during it, and never `Done` with altered
bytes); no stream, context or buffer is left; the listener's failure count matches.

### Test certificates (T9)

A script, `modules/net_tls/tests/data/make-certs.sh`, made with the `openssl` command and
run by hand, writes the set the tests use, which is checked in with it (the tables in
slice 1 were made the same way: made, not written):

| file | what |
|---|---|
| `root.pem`, `root2.pem` | two test authorities |
| `inter.pem` | an intermediate under `root` |
| `server.p12`, `server-chain.p12` | `localhost`, `127.0.0.1` and `::1`, under `root` directly and through `inter`; ECDSA P-256 |
| `server-rsa.p12` | the same, RSA 2048: both key types on both OSes |
| `expired.p12`, `future.p12` | valid until 2020; valid from 2100 |
| `other-name.p12` | `other.test`, under `root` |
| `self.p12` | self-signed, under nothing |
| `client.p12`, `client-other.p12` | a client's identity under `root`, and one under `root2` |
| `pins.txt` | each key's SPKI SHA-256 |

Every good certificate is valid until 2125, so the set does not go stale under the tests.
The PKCS#12 files use AES and PBKDF2 (OpenSSL 3's default), which Windows 10 1709 and
later import. The script and its outputs are the tests' alone; no shipped program reads
them.

### Visible (T13, M1)

```
/net/conns/4       example.com:443 [2606:4700::1] tls1.3 TLS_AES_128_GCM_SHA256 http/1.1  up 12.4 s  in 1.2 MB  out 340 B  opened by updater
/net/listeners/1   ::1 port 8443 tls (require peer)  3 accepted, 0 waiting, 1 handshaking, 2 failed  opened by goldberg
/net/tls           backend openssl 3.5.5 (libssl.so.3), 2 contexts, roots from /etc/ssl/certs (147)
/net/stats         ... handshakes, handshakes_failed, handshake time (total, longest), bytes in records each way
```

`/net/tls` on Windows names SChannel and the OS build. `NetStats` gains the handshake
counts and times.

### sockit2m (W6)

- `tls bulk`: `stream bulk` with TLS on both ends (our listener, our client), against the
  plain row. Direct and engine mode.
- `tls handshakes`: connects a second with an ECDSA and with an RSA identity, full
  handshakes only.
- `tls burst`: 64 handshakes at once beside one `tls bulk` stream: the stream's
  throughput during the burst, the thread's longest pass, a frame's p99 and worst in
  engine mode. The number for [The main thread](#the-main-thread)'s rule of a half.
- `--compare` prints the TLS rows beside the plain ones.

## Out of scope

- **HTTP** (slice 4). **Apple and Android TLS** (slice 5).
- **Session resumption** and 0-RTT. Each connect is a full handshake; HTTP's pool is the
  first thing that would want resumption, and slice 4 measures whether it does.
- **Choosing a server identity by SNI**; more than one identity a listener.
- **Revocation** (Decided 3; [Revocation, later](#revocation-later)), **Certificate Transparency**, and the OS's own extra policies
  (Windows' certificate pinning rules for its own services).
- **PEM certificate and key files as an identity**: the design leaves them for when
  someone asks.
- **OpenSSL 1.1** (Decided Dec 2: the next step if needed).
- **Moving the CLI, `asset_live` or goldberg onto TLS.** goldberg to a devkit is the
  design's reason for mutual TLS, and goes on it once the CLI's move is settled at slice
  2's review. Nothing here depends on that settlement.
- **Local sockets with TLS**: slice 7's, if anything asks; a local socket is the user's
  own already.
- **A second thread for handshakes**: measured here, built if the numbers say so.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| T1 | `net_tls` a module of its own (Decided 1); a program without it carries no TLS code and gets `Err::NoTls` with the module named | P0 |
| T2 | OpenSSL 3 by `dlopen` at the first TLS context, no headers needed to build; `Err::NoTls` naming the library or the symbol; Decided 5's root fallbacks | P0 |
| T3 | The filter seam in `conn.cc`: ciphertext buffers, the `Handshake` state, plaintext limits; plain connections unchanged; proven first with an identity filter | P0 |
| T4 | `Err`'s TLS names with words and names; each backend's translation table, each row tested | P0 |
| T5 | A client's TLS connection on the queue and on `NetStream`: SNI, the name always checked (IP entries for a literal), TLS 1.2 floor, 1.3 where both ends have it | P0 |
| T6 | `NetTrust`: `System`, `SystemAnd`, `Only`; `None` only in dev and debug, a warning every connection | P0 |
| T7 | Pins; mutual TLS with PKCS#12, and a Windows stored identity | P0 |
| T8 | Listeners with TLS: arrivals after the handshake, `handshake_seconds`, at most 32 handshaking (Decided 6), `require_peer`, ALPN | P0 |
| T9 | The test certificates: the script and its checked-in outputs, valid until 2125; an engine tool replaces the script later (Decided 7) | P0 |
| T10 | The ends: `close_notify` on `shut_write` and `close`, the peer's as the end, `TlsTruncated` without it | P0 |
| T11 | `net_peer`'s relay with `cut_after` and `flip_at`; every cut and flip of a handshake and three records; a soak with TLS connects in it | P0 |
| T12 | `splice` between a TLS stream and a plain one, both ways | P1 |
| T13 | `NetConnInfo`'s TLS fields; the handle's description; `/net/tls`, the listeners' handshake counts, `NetStats` | P1 |
| M1 | No TLS work on the main thread, counted and shown once by `perf` | P0 |
| W6 | sockit2m's TLS scenarios and their numbers | P1 |
| W7 | SChannel on Windows: every test above, on Windows 11; Windows 10's TLS 1.2 by `KV_NET_TLS13=0` (Decided 8) | P0 |
| W8 | Interop by hand: our client against `openssl s_server` and a real host; `openssl s_client` and `curl` against our listener; Linux's client against Windows' listener and back | P0 |
| W1 | Every game's demo hashes and render-gate's pictures as they were | P0 |
| R15 | A module page for `net_tls`; `net`'s page and quick reference with its header; `docs/tasks.md` gains its lines; `docs/design/net.md` brought in line with what the review decides; `tools/doccheck.sh` reports nothing new | P0 |

## Milestones

1. **The seam, the errors and the certificates** (T3 with an identity filter, T4's names,
   T9, Decided 1's module with nothing in it): every `net` suite through the identity filter,
   thread and Inline. The certificate set made and checked in.
2. **OpenSSL, both ends** (T2, T5, T6 `System` and `Only`, T8 without `require_peer`): the
   loader, contexts, the filter, a client and a listener of ours talking; the name check;
   `NoTls` with the library renamed away. By hand: `example.com:443`, `openssl s_server`,
   `openssl s_client`, `curl`.
3. **Trust, pins, identities** (T6 `SystemAnd`, T7, T8 `require_peer`, ALPN): each
   failure name against its certificate.
4. **Ends, faults, splice, the twin** (T10, T11, T12, T5's `NetStream`): the relay and
   every cut and flip; the soak with TLS in it, ten minutes under each sanitizer.
5. **Visible and measured** (T13, W6, M1): `/net`, the counters, sockit2m's rows, the ship
   sizes with and without `net_tls`, the first context's cost (roots loaded) and a
   cached one's. **The burst number decides** whether the slice goes on as written or
   goes to review for a second thread.
6. **SChannel** (W7, W8's Windows half): the same tests on the Windows laptop, the two OSes
   talking to each other both ways, Windows 10's path by its switch.

**Verification.** `kormake test` on linux-debug, linux-dev and linux-ship after every
milestone, every suite (`ninja -k 0`). `net`, `net_tls` and `platform` under `--sanitize
address,undefined` and `--sanitize thread` after every milestone; OpenSSL is not
instrumented, so a report inside it is read, not suppressed. `--no-unity` in all three.
`tools/determinism-check.sh` and `tools/render-gate.sh linux` after milestone 1 (it
changes `conn.cc` and `os_error.h`) and at the end. On Windows, windows-debug, windows-dev
and windows-ship after milestone 6, every suite at the root.

## Decided

Dec 4, 2026, by the owner, on the first read. Each was proposed by the draft.

1. **TLS in a module of its own, `net_tls`**, not in `net`, which holds the seam. Slice 2's
   ship-size miss is the reason: a program with a CLI does not carry TLS code it never
   calls. The design record's layer table changes to say so. (A dead-code pass in
   kormake's ship builds would reach the same end for every module, and is its own piece
   of work.)
2. **A seventh name, `TlsTruncated`**, for a stream that ends without `close_notify`, so
   HTTP can tell a cut from a broken record.
3. **No revocation checking on either OS** in this slice, so they behave alike and no
   handshake fetches from a third host (Windows' default is to check). It is a gap in
   what "checked" means, and it is closed after slice 4 by a check that runs beside the
   connection, not in front of it, which becomes the default (the owner, Dec 4, on a
   second read): [Revocation, later](#revocation-later).
4. **`NetTls` is copied at the request**: one allocation on the main thread a TLS
   request, the size of what was given. Not a configuration registered once and named by
   a handle.
5. **Linux's root fallbacks** when OpenSSL's own paths give nothing, the one used logged
   once.
6. **32 handshakes at once a listener**, then no accepting until one ends.
7. **Test certificates checked in**, valid until 2125, made for now by a script with the
   `openssl` command. **Later, an engine tool makes them**: roots, intermediates and
   peer certificates, correctly formed, so that making test (or private-authority)
   certificates needs no OpenSSL. Not in this slice; when it exists the script is
   replaced by it and the set made again.
8. **Windows 10 is TLS 1.2 only**, as SChannel is there; the switch exists to test that
   path on Windows 11. Not run on a Windows 10 machine, as with the catch-up's wait.

Dec 4, 2026, by the owner, at milestone 5's review:

9. **A second thread for handshakes.** A connection's handshake runs on a thread of its
   own, started at the first TLS connection; the net thread hands it a connection whose
   socket is up and takes it back when the handshake has ended, to complete it and serve
   its stream. A burst of handshakes no longer holds the net thread. Inline does all of it
   at the pump, as before. Not decided here: a byte budget a pass for a TLS stream's own
   long passes, and `net`'s 17 KB against the CLI's move.

## Revocation, later

Dec 4, 2026, from the owner's idea on a second read of Decided 3. Not built in this slice:
the fetch is HTTP, which is slice 4's, so this is built after it, in a slice or a piece
of its own. Written here so that what this slice builds leaves room for it.

**A check beside the connection, not in front of it.** A blocking check adds a fetch from
a third host, 50 ms or more, to every first connection to a server. Instead the
handshake ends and the stream is the holder's as now, and the revocation check runs at
the same time; if it says revoked, the connection is shut down. Two verdicts on one
stream: the handshake's, which gates the connect's completion, and revocation's, which
can end the stream later. **This is the default** once built, not Off.

```cpp
enum class NetRevocation : u8 {
    Parallel,   // the default: reads and writes flow while the check runs
    GateWrites, // the handshake and reads go on; the outbound ring is not sent until the verdict
    Off,        // this slice's behaviour
};
struct NetTls { ...; NetRevocation revocation = NetRevocation::Parallel; };
```

- **The window is the cost, and the policy says who pays it.** Until the verdict, what
  the holder writes goes to a server whose key may be stolen, and a revoked key is that
  attacker. A program fetching public assets does not care; one sending a login token
  does, and says `GateWrites`: it waits for the verdict only when it has something to send
  before the answer comes.
- **What finishes a job waits for the verdict.** An HTTP `File` sink does not rename its
  file into place, and a `Memory` sink does not complete, until revocation has answered
  (or given up, below): a revoked server's body must not land whole and then be
  undeletable by a later kill. Slice 4 writes that rule; this is why it has it.
- **A staple first.** A server that staples an OCSP response is checked inline, in the
  handshake: no fetch, no third host, no window. Only without one is anything fetched.
- **OCSP and CRLs both.** OCSP is supported on purpose, though it is out of fashion on the
  public web (at least one large public authority has moved to CRLs alone: to be checked
  when this is built): a game's own servers and private authorities keep a responder
  long after browsers stop asking, and a game outlives fashions. CRL distribution points
  are in from the start too: larger, sharded, valid until their `nextUpdate`, and one
  fetch covers every server under that issuer.
- **A cache of what was learned**: by the issuer's key hash and the serial for OCSP, by the
  distribution point's URL for a CRL. Good until `nextUpdate`; revoked until the
  certificate expires. In the process first; on disk in the user's cache directory next,
  so a game's first connection after launch is covered too.
- **Revoked ends the stream at once**, not in order: what is unread is dropped, and the
  error is a new name, `Err::TlsRevoked`, with a log line naming the certificate and who
  said so.
- **A check that cannot answer lets the connection be**: no route to the responder, a
  captive portal, a firewall, a time-out. A log line and a count in `/net`, never an
  error, or the check becomes a way to break every connection.
- **Per OS.** Windows: `CertGetCertificateChain` with revocation checking, on the thread
  pool as the lookup's wait is; CryptoAPI fetches and keeps its own URL cache. Linux:
  OpenSSL parses OCSP responses and CRLs (`OCSP_*`, `X509_CRL_*` in libcrypto) and fetches
  nothing, so the engine fetches them.
- **Off the net thread's path, and never about itself.** The fetch is a plain HTTP request
  on the queue; it is never itself checked for revocation (it is plain HTTP, by design
  of OCSP and CRLs), or the check would loop.
- **Tested with a seam**, as lookups are: the test answers for the responder (good,
  revoked, silent, slow). The toy filter carries a serial number, so the kill and the
  gate are tested before OpenSSL is behind them.

What this slice leaves room for: `NetConnInfo` and `/net` gain a revocation state (not
checked, checking, good, revoked, gave up) in that slice; the seam's `step` and session
need nothing new, since the kill is net's (a failure on the stream) and the gate is net
holding the outbound ring.

## Open questions

- **Revocation's details** ([Revocation, later](#revocation-later)): the disk cache's
  place and size; how large a CRL a program will fetch; whether `GateWrites` should be
  the default for a request that carries `Authorization`.
- **The certificate tool** (Decided 7): its own record when it is taken up.

## Status

**Milestone 1, the seam, the errors and the certificates (T3, T4, T9, Decided 1): built on
Linux, Dec 4.**

- **The seam** (`korvid/net/tls_backend.h`, `net`'s `tls.cc` and `conn.cc`): a backend is a
  `NetTlsBackend` installed with `net_tls_use` (the shape of `idna_use`), public so that
  `net_tls` and a test can each be one; the draft had it internal, as `NetTlsOps`. A
  session's one call is `step` over a `NetTlsIo`: ciphertext in and out, plaintext in and
  out, `sock_end` and `shut`, and flags for the handshake's end, the peer's close and this
  end's. A connection with TLS has `cin` and `cout` of 16.5 KiB each, one block, made by
  the thread at the handshake; a plain one keeps its direct path, the filter a branch on a
  pointer. `NetConnState::Handshake` sits between `Connecting` and `Up`: the connect's
  completion, or a listener's arrival, comes when it ends.
- **Changed from the draft**: a record's plaintext is not held back until the ring has room
  for all of it. The filter gives what fits and keeps the rest itself, as OpenSSL does
  anyway; a ring's span at its wrap can be smaller than any record, so the draft's rule
  could have stopped a stream for good.
- **A failure in order** is new in `platform`: `io_stream_fail_in_order(s, err)`. A TLS
  error after good bytes (a truncation, a bad record) lets the holder read what came
  first, then -1 with the error; writes are refused at once. `io_stream_fail` stays as it
  was, at once, for a socket's error. Found by the truncation test: the plaintext before a
  cut was lost to the holder.
- **Found while testing**: the TLS path did not say its outbound ring was empty
  (`io_stream_out_idle`), so the holder's writes never woke the thread; and a splice or a
  serve that stopped at its round cap with plaintext still held in `cin` had no socket
  readiness to bring it back, since `cin` full asks the wait for nothing. Both fixed: the
  idle is said, and a loop stopped at its cap asks for another pass at once.
- **`NetTls` copied at the request** (Decided 4) into one block whose canonical bytes are
  also the context's key; the thread keeps one context for each distinct configuration,
  with the backend that made it, until detach. The copy is made before the request
  begins, so one the allocator refuses is a null handle and a log line, not a plain connect.
- **Listeners with TLS**: arrivals after the handshake, `handshake_seconds` (10 s),
  handshakes under way counted against `waiting` and at most 32 (Decided 6), a failure a
  log line and a count (`handshakes_failed` on the listener and in `NetStats`), the
  handshaking ones dropped with the listener. Whether a listener without an identity is
  refused is the backend's context to say (`Err::Invalid`), so a test's filter needs none.
- **Errors** (T4): `NoTls`, `TlsUntrusted`, `TlsExpired`, `TlsName`, `TlsPin`,
  `TlsIdentity`, `TlsProtocol`, `TlsTruncated` (Decided 2), at `Err::Own` + 2 to 9, with
  their words and names, in `os_error_test`'s table.
- **`net_tls`** exists, an engine module that installs nothing yet: a request with `tls`
  fails `Err::NoTls` with or without it until milestone 2. The design record's layer table
  has it.
- **Tests** (`tls_seam_test.cc`, thread and Inline): no backend is `NoTls` for a connect and
  a listen. A **toy filter** of the test's own (an eight-byte hello each way, records of at
  most 1,000 bytes XORed with 0x5A, a close record) stands where TLS will: our client and
  our listener, the arrival after the handshake, `NetConnInfo`'s fields and the handle's
  `tls1.3`, the `NetTls` overwritten by the caller after the call; 1 MB each way at once
  through 4 KiB queues, every byte checked, neither queue past its limit; each end's
  close read as the other's end, with an answer after it; one context for a repeated
  `NetTls`, another for a different ALPN. Against the scripted peer speaking toy by hand:
  a record then a cut is the record, then `TlsTruncated`; with the close record, the end
  and no error; an answer that is not toy and one cut short are `TlsProtocol`; silence is
  `TimedOut` at the connect's 0.3 s; a cancel mid-handshake. A listener's: something else
  sent, counted, nothing arrives; three silent clients with `waiting` 2, two shaking hands
  and the third in the backlog, all four closed and counted at 0.3 s; one dropped with the
  listener. Every session and context ended at the queue's free.
- **Every suite through the identity filter** (T3): `main.cc` runs every `net` suite a
  second time with `net_tls_every_connection` and a filter that copies bytes: lookups,
  names, connections, listeners, splice, the engine's, the soak under `KV_FUZZ_SECONDS`.
  915 checks, all passing, three runs in a row.
- **Splice, one queue a pass for both.** At first an 8 MB relay under Inline ran at about
  1,300 MB/s through the identity filter and 100 MB/s without it: the TLS path stepped
  `from`'s filter, which reads its socket, after every move of the splice loop (2 to 2.7 MB
  a pass), where the plain path reads `from` once a pass (64 KB, 128 passes; under Inline a
  pass is a pump). Giving plain the same refill made Inline fast for both but cost the
  thread: sockit2m's direct `stream splice` 2,020 MB/s against 2,210, a pass 720 us against
  265, A/B in turn on this laptop. So both move one queue a pass: the plain path is as it
  was, and a TLS `from` that moved anything asks for another pass at once, since what its
  filter holds wakes nothing. The relay test now says passes and KB a pass (about 64 for
  each); a second A/B with this was taken with the laptop loaded (load 4.5) and only its
  quiet pair reads: 1,984 against 2,040 MB/s. To measure again on a quiet machine.
- **Found by the soak under `--sanitize thread`, and older than this slice**: a holder's
  `IoQueue::close` sets its bit and then pokes, and the poke checked that the backend had
  not released the stream, then wrote into the `NetConn` (`conn_poke`). Between the two the
  net thread could see the close, release the stream and free the connection. Now the
  holder's poke marks the stream, which its own reference keeps alive, and the backend
  takes the mark (`io_stream_take_poke`, new in `platform`); `conn_poke` only wakes the
  thread. `IoStreamOps::poke` says what it may touch. The same shape remains on the read
  side, not fixed: `stream_describe` checks the backend is there, then `conn_describe`
  reads the connection. Only when a handle is described; noted for net's next look.
- **Verified**: every suite on linux-debug, linux-dev and linux-ship (`ninja -k 0`), before
  and after the two fixes above; `--no-unity` in all three; `core`, `platform` and `net`
  clean under `--sanitize thread` and `--sanitize address,undefined`; the soak, both runs
  (plain and through the identity filter), two minutes each half under each sanitizer, the
  race's seed under `thread` again: 5,556 connects and 791 MB read and checked under
  `thread`, 5,759 and 815 MB under `address,undefined`, nothing wrong, no report.
  `tools/determinism-check.sh` ok. `tools/render-gate.sh linux`: builds, tests,
  the gallery 10 of 10 within tolerance, sort checks and arcfire's demo clean; its one
  failed line is the missing shader baseline, as in slice 2 (no shader changed).
- **The certificates** (T9, Decided 7): `modules/net_tls/tests/data/make-certs.sh` (OpenSSL
  3.4 or later) and its set: two roots, an intermediate, servers for `localhost`,
  `127.0.0.1` and `::1` under the root, through the intermediate and with RSA 2048, one
  expired (2019 to 2020), one not yet valid (from 2100), one for `other.test`, one
  self-signed, a client under each root, `pins.txt`. Checked with `openssl verify`: each
  good one verifies, and each bad one fails with its own reason (expired, not yet valid,
  self-signed, no issuer, hostname mismatch). No test reads them before milestone 2.
- **Docs**: `net`'s page (TLS in How it works, Using it, the quick reference with
  `tls_backend.h`, Behaviour worth knowing), `platform`'s quick reference, a page for
  `net_tls`, `docs/tasks.md`, the design record's layer table and its Decided.

**Milestone 2, OpenSSL, both ends (T2, T5, T6, T8): built on Linux, Dec 4.**

- **The loader** (`net_tls`'s `src/linux/openssl.cc`): `libcrypto.so.3`, then `libssl.so.3`,
  with `dlopen` at the first TLS context, on the net thread, marked as a blocking call
  meant. 62 calls, each declared there and looked up once; the constants behind OpenSSL's
  macros written out (`SSL_CTX_set_min_proto_version` is `SSL_CTX_ctrl` 123,
  `SSL_set_tlsext_host_name` is `SSL_ctrl` 55, `SSL_CTX_add1_chain_cert` is 89). No OpenSSL
  header on this machine, and none is needed. A load that fails is tried again at the next
  context, so a test can rename the library away and back (`net_tls_library_names`). Not in
  `platform` (the PRD's "one user, so it stays where it is used").
- **Contexts**: TLS 1.2 the floor. `System` is OpenSSL's own paths when its file or directory
  is there (this machine: `/usr/lib/ssl/cert.pem` and `/usr/lib/ssl/certs`), the environment's
  when set, else the first distribution bundle that is (Decided 5); said once. `Only` is a
  store of the given roots alone; `SystemAnd` adds them to the system's (built, since it is
  the same path; tested in milestone 3). `None` in dev and debug: nothing verified, a
  warning on every connection. A listener's identity from PKCS#12 with its chain.
- **Refused, not ignored**: pins, `require_peer`, ALPN and a client's identity are milestone
  3's, and a context that asks for one is `Err::NotSupported` with a log line saying so. A
  listener with no identity is `Err::Invalid`; `Only` with no roots `Invalid`; roots that are
  not PEM, or a PKCS#12 blob the password does not open, `Err::Malformed`.
- **The filter**: two memory BIOs; the read BIO is fed while it holds less than 20 KiB, the
  write BIO taken from while `cout` has room, and the holder's plaintext written while the
  write BIO holds less than `cout` can take. `close_notify` is said sent only once the
  write BIO is empty, so net never shuts the socket before it. The socket's end with no
  `close_notify`, once everything before it is given out, is `TlsTruncated`.
- **The name is always checked**: a host name with `SSL_set1_host` and sent as SNI; an
  address (connected to by address, or a `server_name` that is one) against the
  certificate's IP entries, no SNI.
- **Errors**: a client's from `SSL_get_verify_result` (expired and not yet valid
  `TlsExpired`; host and IP mismatch `TlsName`; the rest `TlsUntrusted`), else from OpenSSL's
  error queue: the peer's alert about this end's certificate (bad, unsupported, revoked,
  expired, unknown, unknown CA, access denied, certificate required) `TlsIdentity`,
  anything else `TlsProtocol`. A log line in OpenSSL's words each time.
- **Found while testing**: on the thread, a stream stopped at 16,384 bytes. The read BIO had
  been held to 16 KiB, and a full record of 16 KiB of plaintext is larger than that as
  ciphertext: OpenSSL waited for the rest of a record that was never fed. The toy filter's
  records are 1 KB, so milestone 1 never saw it. The read BIO now takes 20 KiB, and
  `kNetTlsBuf` (each of `cin` and `cout`) is 18.5 KiB, past TLS 1.2's largest record
  (18,437 bytes), since SChannel decrypts in place and needs one whole in `cin`.
  Milestone 1's 16.5 KiB is superseded.
- **Tests** (`net_tls_tests`, thread and Inline, 157 checks): the library missing first,
  `NoTls` with its name in the log, then found. Our client and our listener with
  `server.p12` and the test root alone, by `localhost`, `127.0.0.1` and `::1`: TLS 1.3, the
  cipher, the peer's certificate's hash (none for the server's view of a client), the
  handle's `tls1.3`; 1 MB each way at once through 16 KiB queues, every byte checked,
  neither queue past its limit; a shut read as the end at the other end, which still
  answers; a close read as the end with no error. Through the intermediate, with RSA 2048,
  and with `server_name` `other.test` at `127.0.0.1`. Each that must fail, failing by its
  name, counted once by the listener and never seen by its owner: expired and not yet
  valid `TlsExpired`, `other.test` at `localhost` and at `127.0.0.1` `TlsName`, self-signed,
  the other root, and the system's roots `TlsUntrusted`. A plain client's HTTP request,
  counted; a TLS client to a plain-text answer, `TlsProtocol`. Each refusal above. Every
  `net` test unchanged (915 checks).
- **By hand, against OpenSSL's own tools and a real host**: `KV_NET_LIVE=1`:
  `example.com:443` by name with the system's roots, at `[2606:4700:10::6814:179a]`, TLS 1.3
  `TLS_AES_256_GCM_SHA384`, lookup 6 ms, connect 30 ms, handshake 30 ms, `HTTP/1.1 200` to a
  GET. `KV_TLS_SERVER`: our client to `openssl s_server -rev`, its line reversed, with 1.3
  and with `-tls1_2` (`ECDHE-ECDSA-AES256-GCM-SHA384`). `KV_TLS_LISTEN`: `openssl s_client`
  verifying our listener against the test root by name (1.3) and by address (`-tls1_2`), its
  line echoed by `splice(c, c)`; `curl --cacert` verified it (`ssl_verify_result` 0), sent
  its GET and was handed the GET back. On this machine a handshake between our two ends
  over loopback is 0.5 to 1.3 ms.
- **Verified**: every suite on linux-debug, linux-dev and linux-ship (`ninja -k 0`);
  `--no-unity` in all three; `platform`, `net` and `net_tls` clean under `--sanitize thread`
  and `--sanitize address,undefined` (OpenSSL is not instrumented; nothing was reported in
  or around it). `net_tls_tests` three times in a row.

**Milestone 3, trust, pins, identities (T6, T7, T8, ALPN): built on Linux, Dec 4.**

- **`SystemAnd`**: the system's roots and the given ones; with none given, the system's
  alone.
- **Pins** (T7): once the handshake verifies, the SHA-256 of each `SubjectPublicKeyInfo` in
  the verified chain (`SSL_get0_verified_chain`), leaf to root, against the pins; none
  found is `TlsPin` and the handshake is not up, so the connect fails. A length that is not
  a multiple of 32, or pins under `NetTrust::None`, is `Err::Invalid`. In TLS 1.3 the
  listener has finished its half when the client finds a pin missing, so it sees the
  connection cut without TLS's close (`TlsTruncated` in its log): OpenSSL has no way to
  send the fitting alert after the handshake.
- **A client's identity**: PKCS#12, as a listener's. `stored` is `Err::NotSupported` on Linux
  (milestone 6 has Windows' store).
- **`require_peer`** (T8): the listener's store is its `roots` alone, and a client must send a
  certificate that chains to it (`SSL_VERIFY_FAIL_IF_NO_PEER_CERT`); its name is not
  checked, and its hash is the listener's connection's `peer_sha256`. Without `roots`,
  `Err::Invalid`. **In TLS 1.3 the client learns of a refusal late**: its handshake ends
  before the listener judges its certificate, so the connect completes and the stream
  fails `TlsIdentity` at the first read (OpenSSL: "alert certificate required", "alert
  unknown ca"). The listener counts it and nobody's request sees it. A connect that fails
  outright in this case would need the client to wait a round trip for the listener's
  verdict, which TLS 1.3 does not give; the exit criterion holds with "or at the stream".
- **ALPN**: a client's list sent as offered; a listener picks its own first that the client
  offers, refuses a client that offers only others (the client's `TlsProtocol`, "alert no
  application protocol"), and takes one that offers none, with none agreed. A name past
  255 bytes is `Err::Invalid`. `NetConnInfo::alpn` at both ends.
- **Errors**: a listener's failure now reads the verify result too, so a client's
  certificate under another root is `TlsUntrusted` in its log; a client that sent none is
  "peer did not return a certificate", `TlsProtocol`. Only counted there: no request waits.
- **Tests** (`net_tls_tests`, 215 checks, thread and Inline, three runs): `SystemAnd` with
  the test root through the intermediate, and with nothing added (`TlsUntrusted`); a pin
  of the leaf, of the intermediate and of the root each passing, two of keys not in the
  chain `TlsPin`, then one of them with one that is; mutual TLS with `client.p12`, each end
  holding the other's certificate's hash, bytes across, ALPN `kv/2` agreed from a client
  that offered `kv/1,kv/2` to a listener of `kv/2,kv/1`, `kv/1` from one that offered it
  alone, none from one that offered none, `TlsProtocol` from one that offered `x/9`; a
  client with no identity and one under the other root, each `TlsIdentity` and counted once
  by the listener, nothing on its owner's list. Refusals: a 33-byte pin, `stored` on Linux,
  a client's identity whose password does not open it, `require_peer` with no roots, an
  ALPN name of 299 bytes. Every `net` test unchanged.
- **Verified**: every suite on linux-debug, linux-dev and linux-ship (`ninja -k 0`);
  `--no-unity` in all three; `net_tls` clean under `--sanitize thread` and `--sanitize
  address,undefined` (`net` did not change in this milestone).

**Milestone 4, ends, faults, splice, the twin (T5, T10, T11, T12): built on Linux, Dec 4.**

- **The blocking twin** (T5): `net_connect_now(host, port, &stream, seconds, &err, tls)`, the
  new last argument null by default, every existing call unchanged. `NetStream` gains an
  opaque TLS part (the session and `cin` and `cout`), and its `read`, `write_now`,
  `shut_write` and `close` step the same backend on the caller's thread with the socket's
  own blocking calls; `conn_info` gives TLS's fields. **Changed from the draft**: a TLS
  `NetStream` makes its own context at the connect and frees it at the close, rather than
  a process-wide cache under a lock. A cache would be alive at exit, and every suite's
  `mem_shutdown` would report it; the twin is for tools that connect a few times, and a
  context is well under a millisecond here. Under `net_tls_every_connection` the twin goes
  through the identity filter too, so `net`'s second run covers it.
- **Splice** (T12) needed nothing new: a TLS stream into a plain one and back terminates
  TLS, the other way round originates it, each end's filter doing its part. Tested both
  ways with 1 MB, every byte checked, and the ends carried through: the client's shut is
  TLS's close at the terminator, a plain end to the echo behind it, and TLS's close back.
- **The relay** (T11): `net_peer` gains `NetPeerOp::Relay` (`peer_relay(to)`), which accepts,
  connects on, and copies both ways with a half-close passed on; `cut_after` ends both
  sides there (with a reset if asked), and a new fault, `flip_at`, inverts one byte, both
  counted either way.
- **Every cut and every flip**: a TLS 1.3 handshake between our client and our listener
  through the relay, and three records each way (100, 300 and 600 bytes) with each end's
  close: about 6,150 bytes, a little more or less from run to run. On the thread, each
  byte once cut there and once flipped: 6,156 cuts, 36 clean (all that the client was sent
  had passed), 3,471 failed at the connect and 2,649 at the stream (`Reset` 2,797,
  `TlsProtocol` 1,921, `TlsTruncated` 1,402); 6,156 flips, 806 clean (the flip in the
  client's direction after the listener had sent everything and shut), 3,471 at the
  connect, 1,879 at the stream (`TlsProtocol` 5,346, and 4 `TimedOut`: a flipped length
  left the handshake waiting, and the connect's 0.5 s deadline ended it). **No connection
  ever gave other bytes than were sent, and none stalled.** Inline, every 7th byte, the
  same. 11.7 s on the thread, 2.9 s Inline; `KV_TLS_FAULT_STRIDE` sets the stride.
- **Found while writing it**: Inline runs a stream's close at a pump, and the first draft of
  the test stopped pumping before waiting for the relay, which then waited for ends that
  never came: 290 ms a case. The test pumps until the relay is done.
- **The TLS soak** (`net_tls`'s `soak_test.cc`, `KV_FUZZ_SECONDS`): sessions against an echo
  listener of ours (each connection spliced to itself) and a source listener (a pattern of
  up to 256 KB, then the close), a third of them through a relay with a random cut or
  flip; random writes, reads, shuts, closes, cancels (a sixth of the sessions end within a
  few milliseconds, mid-handshake), drains; queues of 4 KiB to 128 KiB. What must hold:
  every byte read is the next byte sent, every request completes exactly once, no queue
  passes its limit, nothing open at the end (closes with bytes queued are given net's 5 s
  to finish). 30 s on linux-dev: 790 MB read and checked, nothing wrong. **Ten minutes
  under each sanitizer**, the thread for six and Inline for four: under `thread`, 39,058
  connects (12,922 through a faulty relay), 64,171 handshakes, 4.6 GB read and checked,
  4,123 cancels, 9,760 drains; under `address,undefined`, 59,549 connects (19,970 through
  a faulty relay), 102,353 handshakes, 7.3 GB, 4,977 cancels, 14,925 drains. Nothing
  wrong, no report. (Connects outnumber completions by what drains dropped, as in slice
  2's soak.)
- **Tests** (`net_tls_tests`): splice both ways; the twin with 32 rounds of 16 KiB through an
  echo, its close read back as the end, `TlsName` and `NoTls` by name, plain as before.
  14,370 checks with the fault sweep, 18.5 s for the suite on linux-dev. Every `net` test
  unchanged (915 checks, the twin's cases through the identity filter included).
- **Verified**: every suite on linux-debug, linux-dev and linux-ship (`ninja -k 0`);
  `--no-unity` for `net`, `net_peer` and `net_tls` in all three; `net` and `net_tls` clean
  under `--sanitize thread` and `--sanitize address,undefined`, the fault sweep at every
  byte included; the ten-minute soaks above.

**Milestone 5, visible and measured (T13, W6, M1): built on Linux, Dec 4. The burst number
sends the slice back to review before milestone 6.**

- **`/net`** (T13): a connection's line gives its TLS version, cipher and ALPN
  (`localhost [[::1]:40321]  tls1.3 TLS_AES_256_GCM_SHA384 kv/1  up 0.0 s ...`); its own page
  adds the handshake's time, the name checked and the peer's certificate's SHA-256. A
  listener's line says `tls`, `(require peer)` when it does, and its handshakes under way
  and failed. `/net/tls` is new: `backend openssl, OpenSSL 3.5.5 27 Jan 2026 (libssl.so.3); the
  system's roots: /usr/lib/ssl/cert.pem and /usr/lib/ssl/certs` and the contexts held; the
  backend says it through a new `NetTlsBackend::describe`. `/net/stats` adds the handshakes,
  their average and longest time, the thread's longest pass, and the TLS steps. `NetStats`
  gains `handshake_seconds`, `handshake_longest`, `longest_pass`, `tls_steps`,
  `tls_steps_elsewhere`, `tls_contexts`. Tested in an engine with `net_tls`'s module
  (`net_tls`'s `engine_test.cc`), whose startup installs the backend.
- **M1**: the net thread marks itself (`thread_local`), and every filter step made off it
  while it runs is counted: 0 in every test and every sockit2m run on the thread, checked in
  `net_tls_tests` and in `/net/stats` ("0 of them off the net thread"). **Not done**: the
  `perf` run the PRD asks for once by hand. `kernel.perf_event_paranoid` is 4 on this
  machine, so `perf` needs root; it is the owner's to run, or the counter stands for it.
- **What a context costs** (`net_tls_tests`' log, linux-dev): the system's roots the first
  time, with `libcrypto` and `libssl` loaded, 6 to 7 ms; the system's roots again 2.3 to
  2.6 ms (the distribution's bundle, about 150 roots, read and parsed); the test root alone
  0.1 ms; a listener's identity from PKCS#12 0.8 ms. The queue's connections pay it once
  for each distinct `NetTls`; a blocking `NetStream` at each connect (M4's change).
- **Sizes, ship** (`size`, text bytes, against the parent of the slice, `963fd6d4`): `net`
  54,765 to 71,865, **+17,100**, the seam (the filter's path in `conn.cc`, the handshake,
  the copy and the contexts, the twin's TLS, `/net`'s lines), carried by every program that
  links `net`; `net_tls` 14,598, only in a program that names it (Decided 1 holds); `platform`
  +360; `hello` (which does not link `net`) 1,472,301 to 1,473,189, +888. The CLI's move onto
  `net` (slice 2, Decided 8) was already 72 KB against 40; this adds 17 more to it.
- **sockit2m** (W6): `tls bulk`, `tls splice`, `tls handshakes`, `tls handshakes rsa`, `tls
  burst`, its README's "What it found" with the rows. Linux-dev, 3 s a row, the laptop
  loaded by another session's build (load average 7 of 16 threads), so read for the shape.
  Engine mode at 60 Hz: TLS bulk 118.7 MB/s and splice 120.0, the same as plain streams (the
  tick and the flow mark bound them); the main thread 0.63 ms a tick in the queue's calls,
  frame p99 under a microsecond, the worst 1.8 ms; 955 handshakes a second with ECDSA and
  949 with RSA, both ends on the one thread. Direct: TLS bulk 685 MB/s each way and splice
  701, against plain streams' 2,967 and 1,927 (each byte is encrypted and decrypted at both
  ends, on one thread); 1,184 and 992 handshakes a second.
- **`tls burst`, the number this milestone decides on.** One TLS stream alone for half the
  run, then beside bursts of 64 handshakes at once. Engine mode: the stream holds its rate
  (14.7 MB/s alone, 15.3 beside, 105%), since the tick bounds it, and the frame does not
  notice (p99 under a microsecond, the worst 0.68 ms); but **the thread's longest pass is 20
  ms**, more than a frame, and no other connection is served during it. Direct mode: **the
  stream falls to 23% of its rate alone** (709 MB/s to 162), 15 to 19% in runs under a
  heavier load, where passes reached 70 to 85 ms. By [The main thread](#the-main-thread)'s
  rule, more than halved goes to review.
- **Why**: a pass serves every connection that is ready, and a handshake step is a
  millisecond or so of CPU at each end (here both ends are ours, on the one thread, so a
  game's client would see about half). 64 handshakes ready at once are one pass of 20 ms or
  more; and a TLS stream's pass is long in itself (9 to 10 ms on average in direct `tls bulk`,
  where plain streams' is a quarter of a millisecond), since its bytes are crypto on the
  same thread.

- **Verified**: every suite on linux-debug, linux-dev and linux-ship (`ninja -k 0`);
  `--no-unity` for `net`, `net_tls` and sockit2m in all three; `net` and `net_tls` clean under
  `--sanitize thread` and `--sanitize address,undefined`; sockit2m's TLS scenarios in debug,
  `--quick`, no errors and nothing live at exit.

**For review** (milestone 5): what to do about a pass that holds the thread.

- **A budget a pass for handshakes**, on the one thread: at most a few handshake steps (or
  a few milliseconds of them) a pass, the rest at once in the next, so the streams are
  served between. A pass is bounded, the burst takes as long overall, nothing new to
  start or stop. Not built or measured; the smallest change.
- **A second thread for handshakes**, as the PRD's "the obvious answer": the handshake
  states on a thread of their own, a connection handed to the net thread when it is up. A
  burst no longer touches the streams; a second thread and a hand-over to write and test.
- **Keep it as it is**: in an engine the stream's rate and the frame are untouched, and a
  burst of 64 at once is not what a game does; the long pass is the cost, in latency for
  other connections, of a burst. Direct mode is a tool's case.
- The same question for a TLS stream's own long passes (direct mode): a byte budget a pass
  for the filter, as splice has its one queue a pass.
- And, apart from the burst: `net`'s 17 KB in every program that links it, against the
  CLI's move.

**After milestone 5's review: handshakes on a thread of their own (Decided 9), built on
Linux, Dec 4.**

- **The thread** (`net`'s `conn.cc`): started at the first TLS connection while the net
  thread runs, a `NetWaker` and a wait of its own on its handshaking sockets and their
  deadlines. The net thread hands it a connection once its socket is up (a client's after
  the race, a listener's after the accept) and takes it back when the handshake has ended,
  up or failed, through two lists under a lock and each thread's wake. A connection in its
  hands is in none of the net thread's lists, and the net thread touches nothing of it but
  `abandon` (a cancel, the listener's close, a stop) and `hs_listener`; given up on, it is
  freed when it comes back. The handshake is split in two: `hs_step`, on whichever thread
  has the connection, which posts nothing; and `hs_finish`, on the net thread, which
  completes the connect or posts the arrival, counts and logs. `tls_serve` no longer writes
  the net thread's pass flags itself: the wake and "serve again" are its caller's. Inline
  does it all at the pump, as before; a thread that would not start leaves the handshakes on
  the net thread, with a warning.
- **Sessions start on the handshake thread too**: `tls_start` (`SSL_new`, the BIOs, the
  ciphertext buffers) is the handshake's first step, not the connect's or the accept's;
  `tls_server` says which end, since the handshake thread must not read `hs_listener`,
  which a listener's close changes.
- **Visible**: `NetStats` gains `handshake_thread`, `hs_passes`, `hs_busy_seconds`,
  `hs_longest_pass`; `/net/stats` a line for the thread. M1 holds: the thread marks itself
  one of net's own, and `tls_steps_elsewhere` stays 0.
- **Measured** (`tls burst`, dev, 4 s, the laptop at a load average of 5 to 6): in direct mode
  the stream keeps **79 to 84%** of its rate alone beside bursts of 64 handshakes (it was 15
  to 27%), at 1,050 to 1,120 handshakes a second; in engine mode 105%, frame p99 under a
  microsecond. The handshake thread's longest pass is 18 to 27 ms, a burst's 64 at both
  ends, and holds no stream up. The net thread's longest passes in a burst are 4 to 6 ms of
  connection churn (64 connects, 64 accepts, 128 TLS closes and frees: tens of microseconds
  each, on the thread that owns the stream), with outliers of 10 to 20 ms on the loaded
  machine that no work in the pass accounts for. The burst row now names both threads'
  longest pass.
- **Found while testing it, in the test**: a fault case's listener could still be shaking
  hands, now on its own thread, when the case ended; its arrival then crossed into the next
  case, which took it for its own server, and closing the real one sent a clean TLS close,
  so the client read an end in order with nothing before it. Each case now waits for its
  listener to have nothing handshaking or waiting, closing what arrives.
- **Found while testing it, in `net`, older than the thread**: a rare hang, twice in some
  fifty full runs, caught by a watchdog the suite now has (it exits saying where, after 20
  s without progress, since ptrace is closed on this machine) in the blocking twin's echo.
  The echo's stream held a round's 16 KB, decrypted, in its inbound queue, and the splice
  never moved it. With TLS, `tls_serve` goes both ways, so `splice_run`'s send to `to` also
  read and decrypted what had come in on `to`; when `to` is a splice's source too (an echo,
  `splice(c, c)`, or the other half of a relay), that plaintext landed in a source's queue
  in a round that had moved nothing, the loop ended, and the socket's readiness was spent:
  nothing would look again. Milestone 4's TLS splice had it; the thread's timing made it
  likelier. Now a source's queue grown by the send is progress: the loop goes on for an
  echo, and the other half of a relay is served again at once. The twin now runs 1,000
  rounds of 16 KB (it ran 32): without the fix one run in four stalled, at round 16 in the
  one caught; with it, 8 runs of 8 clean. A queue-only echo of 600 rounds of 16 KB is added
  too; it does not reach the race (both ends are the net thread's, served in one pass), and
  stays as a plain test of the echo.
- **Tests**: every `net` suite unchanged, through the identity filter included (915
  checks); `net_tls_tests` with the handshake thread in every case that runs on the thread.
- **Soaked**, ten minutes each, the four at once, with the fix: `net_tls`'s TLS soak under
  `--sanitize thread` 38,474 connects (12,906 through a faulty relay), 63,031 handshakes,
  4.5 GB read and checked; under `address,undefined` 68,585 connects (23,073 through a
  faulty relay), 115,036 handshakes, 8.6 GB. `net`'s soak, plain and through the identity
  filter: 26,378 connects and 3.6 GB under `thread`, 26,334 and 3.5 GB under
  `address,undefined`. Nothing wrong, no report. (An earlier ten minutes under `thread`, the
  thread in and the splice fix not yet: 25,708 connects, 4.8 GB, clean too.)
- **Verified**: every suite on linux-debug and linux-ship (`ninja -k 0`); on linux-dev every
  suite but two in the full run, `cli_tests` (its TCP test's port taken by another suite
  running at the same time, "address in use", then a crash in the test that went on without
  its engine) and `goldberg_tests` (its watch test's waits, under the load of every suite at
  once); neither links `net`, and both pass alone (3 and 2 runs). `--no-unity` for `net`,
  `net_tls` and sockit2m in all three; `net` and `net_tls` clean under both sanitizers;
  sockit2m's TLS rows in debug, `--quick`, no errors and nothing live at exit.

**Milestone 6, SChannel (W7, W8's Windows half): built on Windows 11, Dec 5**, in the
Windows catch-up (branch `windows-catchup-dec5`).

- **The backend** (`net_tls/src/windows/schannel.cc`): the seam's `NetTlsBackend` over
  SSPI, as designed above: `SCH_CREDENTIALS` with `SCH_USE_STRONG_CRYPTO`, manual
  validation on a client (`CertGetCertificateChain`, an exclusive-root engine for `Only`,
  the system's then that one for `SystemAnd`, and `CERT_CHAIN_POLICY_SSL` for the name,
  which reads IP entries for an address too), ALPN by `SECBUFFER_APPLICATION_PROTOCOLS`,
  `close_notify` by `SCHANNEL_SHUTDOWN`. The peer's certificate is checked as soon as
  SChannel has it, before this end's next flight, and a refusal goes as an alert in that
  flight's place. secur32, crypt32 and ncrypt are delay-loaded, so a program that never
  makes a TLS context does not load them. `/net/tls` says `backend schannel, SChannel,
  Windows 10.0.26300`.
- **Changed from the design**:
  - **A PKCS#12 key is persisted, then deleted.** With `PKCS12_NO_PERSIST_KEY` SChannel
    refuses the credential at both ends (`SEC_E_NO_CREDENTIALS` for a listener,
    `0x8009030d` for a client): it reads the key in another process (LSA), which cannot
    see an ephemeral one. The key is imported to the user's CNG store
    (`PKCS12_ALWAYS_CNG_KSP`) and deleted (`NCryptDeleteKey`) when the context is freed. A
    process killed in between leaves a key file in the user's profile.
  - **A Windows listener sends its leaf alone**, not the chain in its PKCS#12, unless the
    intermediates are in the machine's stores. So `roots` are split the way OpenSSL's store
    reads them: self-signed certificates are anchors, the rest are intermediates offered
    to the chain build. The `Only` and `SystemAnd` tests give `inter.pem` with the root on
    Windows.
  - **No certificate from a client under `require_peer`** is answered with
    `bad_certificate`; SChannel's client reads `certificate_required` (116) as a malformed
    message.
- **Windows 10's path** (`KV_NET_TLS13=0`, Decided 8): every test passes under TLS 1.2,
  with two differences, both SChannel's client and both in the tests:
  - SChannel's client has the server's certificate only once its handshake is done, after
    the server's Finished. A server certificate the client refuses is then an accepted
    stream at the listener, ended by the client's alert, where TLS 1.3 (and OpenSSL's 1.2)
    refuses it in the handshake. The client's error is the same.
  - A server's refusal of the client's certificate comes to SChannel's client as a token it
    cannot read (`SEC_E_INVALID_TOKEN`). After the client's second flight, when the server
    asked for a certificate (its CertificateRequest, read from the plaintext flight, since
    SChannel says nothing when the client has none to send) or the client has one, that
    is `TlsIdentity`.
- **Found in `net`, every OS**: `connect_seconds` subtracted the lookup twice, so the
  handshake's time (the rest) came out negative on a connect whose name took a lookup.
- **Found in `platform`, Windows**: a socket keeps the first completion port that waits on
  it, for life (`windows-port-notes.md`, Sockets). The handshake thread's waker took the
  socket first, and the net thread then could not wait on it: the connect hung. That
  waker now waits with `select` (`NetWaker::shares_sockets`).
- **Tests**: `net_tls_tests` 9,148 checks on windows-debug, the fault sweep at every byte
  in the thread's case and every seventh inline; under `KV_NET_TLS13=0` 8,788 the same way
  (1,440 at a stride of 97). The backend's name and words by OS; the refusal of a stored identity by a
  malformed thumbprint (`Invalid`) and an absent one (`NotFound`). **Not tested**: a
  stored identity used, which would import a key into the user's `MY` store.
- **First context's cost** (windows-debug): the system's roots 2.8 ms the first time and
  0.13 ms after (Windows keeps the stores open); the test root alone 9.5 ms (an engine of
  its own); a listener's identity from PKCS#12 17 ms (the key's import to CNG).
- **By hand** (W8's Windows half; Git for Windows' OpenSSL 3.5.9 and curl 8.23): our client
  to `openssl s_server -rev -tls1_3`, answered in reverse; `openssl s_client` to our
  listener in TLS 1.3 and 1.2, the chain checked to the test root and the line echoed;
  curl (on SChannel itself, with `--ssl-no-revoke`, since the test root has no CRL) to
  our listener, handshake done and its request echoed back. `example.com:443` live
  (`KV_NET_LIVE=1`): TLS 1.3 `TLS_AES_256_GCM_SHA384`, handshake 36 ms; under
  `KV_NET_TLS13=0` TLS 1.2 `TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256`, 60 ms. **Not done**:
  Linux's client against Windows' listener and back, which needs two machines, and this
  one is both.
- **Verified**: every suite on windows-debug, windows-dev and windows-ship (`ninja -k 0`),
  `net`, `net_tls`, `http` and `idna` among them now (the Windows root names them). Under
  the load of every suite at once, `platform_hid`'s "a window's own scale" (a window's size
  waited for) failed in dev twice and ship once, and `platform`'s io tasks and multicast
  and `goldberg`'s scripts once each; each passes alone. Not tried on Windows: the
  sanitizers, `--no-unity`, the ten-minute soaks.

