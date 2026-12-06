# Networking: connections, names, TLS and HTTP, the way files are done

Dec 2, 2026 · draft, reviewed in part (see [Decided](#decided))

What the engine offers for the network, and how it sits beside the I/O queue. Nothing here
is built beyond what `korvid/platform/net.h` has today (loopback TCP, Unix-domain sockets,
waits). It is written before any code because it adds one external dependency on one OS
and one new thread, and each of those wanted a decision first. Both have one now.

**Principles:** [9. Minimize dependencies](../principles.md#9-minimize-dependencies-especially-from-outside)
is traded off in one place: TLS is the OS's, and on Linux the OS has none, so a system
library is loaded at run time ([TLS](#tls)).
[10. Say it once](../principles.md#10-say-it-once): a request, a completion, an owner, an
error and a blocking twin mean here what they mean in `io.h`.
[1. Deterministic behavior](../principles.md#1-deterministic-behavior): what arrives from
a network is outside the run, and stays outside the sim ([Replay](#replay)).
[5. Fail loudly, with names](../principles.md#5-fail-loudly-with-names): a failed
connection says which step failed, at which address, and why.

## The shape, and what it borrows from files

Files have two faces. The queue: submit any time, the work happens off the caller's
thread, the pump moves what finished onto the owner's completion list, the owner reaps.
And the blocking calls, for tools, startup and a `tool_task`, with `i32* err` last. The
network gets the same two faces, the same words, and the same types where they fit
(`IoStatus`, `IoPriority`, `IoBytes`, `Err`, `const void* owner`, `u64 user`).

| files | network |
|---|---|
| `IoQueue`, pumped once a frame | the same `IoQueue`: `net` is a provider on it ([Net Slice 2](../PRDs/Net-Slice-2-PRD.md)) |
| the ring does the reads | the net thread does the lookups, connects, handshakes and transfers |
| `read_file` → completion with `IoBytes` | `http` → completion with `IoBytes`, a file, or bytes sent on |
| `IoBackend::Sync` for a test that wants order | `NetBackend::Inline`: the pump does the net thread's pass itself |
| `IoMountCaps`: a stranger's sizes are its own word | `NetCaps`: a server's sizes are its own word |
| `io_read_file(path, &bytes, alloc, &err)` | `http_get_now(url, &bytes, seconds, alloc, &err)` |
| `io_copy_file` hashes as it streams | a download hashes as it streams, and can be held to a hash |
| a file written whole: temporary name, then rename | a download to a file: the same, so a reader never sees half of one |
| `os.file#3:1 C:/game/save.kbor, opened by save` | `platform.stream#4:2 net tls1.3 example.com:443 [2606:4700::1], opened by updater` |

What does not carry over: a file read has one answer, and a connection is a conversation.
So a connection is a stream: a handle of the queue's with two bounded byte queues, read
and written without waiting from a tick, as `NetSocket` is today. Requests and completions are for the things
that do have one answer: a lookup, a connect, an HTTP exchange.

## Three layers, three modules

```
http        requests, sinks, redirects, the connection pool      deps: net, inflate
net_tls     the OS's TLS behind net's streams                    deps: net
net         the net thread on the I/O queue, connections         deps: platform, idna
idna        a name as people write it, to the name DNS has       deps: core
platform    addresses, sockets (TCP, UDP), lookup, waits         deps: core (as now)
```

`platform` keeps its promise of no external library and no thread nobody asked for: the
CLI's transport and `kpack` are unchanged. A tool that wants a socket links `platform`. A
game that wants a lobby links `net`. Only what speaks TLS links `net_tls`, and only what
speaks HTTP links `http` ([Net Slice 3](../PRDs/Net-Slice-3-PRD.md#decided), Decided 1:
`net` holds the seam, a request's `NetTls` and the handshake's place in a connection;
`net_tls` the backends, so a program with a CLI carries none of them). `idna` is apart
because a tool that connects to an address should not carry it, and its Unicode tables
are apart from it again (`idna_small`, `idna_full`), linked by the program that wants
them ([Net Slice 1](../PRDs/Net-Slice-1-PRD.md#idna-the-tables-are-the-programs-choice-n11)).

`NetSocket` and `NetListener` stay as the primitive: one socket, polled by its owner. The
net thread is built on them, as the queue's reads are built on the blocking calls' OS
layer. They gain addresses and lose nothing.

## Addresses and names (platform)

`NetAddr` is plain data: a family, 16 bytes, a port, a scope. `net_addr_parse` reads
`127.0.0.1:80`, `[::1]:80`, `fe80::1%eth0` and a bare address; `net_addr_format` writes
the one form the engine logs. IPv4 and IPv6 are one type everywhere: `net_connect(addr)`,
`NetListener::open(addr)`, the peer of an accepted socket.

The gaps this layer fills in the OS's interface:

- **A listener on "any" hears both families, the same way on every OS.** Linux maps IPv4
  into an IPv6 socket by default, Windows does not, and the BSDs differ again. The engine
  always sets `IPV6_V6ONLY`, and `NetScope::Any` opens two sockets behind one listener.
  A peer's address is never a v4-mapped v6 one.
- **Lookup has a deadline and can be cancelled.** `getaddrinfo` blocks for as long as the
  resolver likes and cannot be stopped. `net_lookup_now(host, out, seconds, &err)` is the
  blocking call with a time. On the queue, lookups run in a lane of their own on the I/O
  queue's task workers (`IoQueue::run_task`), capped, so a resolver that has stopped
  answering holds a few workers and nothing else; a cancelled lookup completes Cancelled
  at once and its answer is dropped when it comes. Windows has a lookup that is truly
  async and cancellable (`GetAddrInfoExW`), used there.
- **No cache of the engine's.** `getaddrinfo` gives no lifetime for an answer, and every
  OS the engine runs on caches behind it. One cache, the OS's.
- **A literal address is not looked up**, and `localhost` is loopback without asking
  anyone, so a machine with no resolver still reaches itself.
- **`platform` takes a name in ASCII**, which is what DNS holds. A name with anything
  else fails with `Err::Invalid` and a log line that names it and points at `idna`,
  rather than going to a resolver in whatever encoding it arrived in. Names as people
  write them are the layer above's ([International names](#international-names-idna)),
  and `net` and `http` take them everywhere.
- **`TCP_NODELAY` is on.** The engine queues and flushes whole writes; Nagle on top of
  that only adds 40 ms to a line protocol. An option turns it off.
- **Half-close exists**: `shut_write()` says "no more from me" and keeps reading, and a
  socket that has read its peer's end still sends the answer.
- **What is already handled stays handled**: no `SIGPIPE`, close-on-exec, `EADDRINUSE`
  meaning the same on Windows.

**UDP** is in this layer too: `NetDatagram`, bound to a `NetAddr`, `send_to` and
`recv_from` without waiting, a standing watch like a socket's. It is what a game's own
netcode is written on. Joining a multicast group and sending a broadcast are options on
it, for finding a game on the local network. `net_interfaces` lists this machine's
addresses (`getifaddrs`, `GetAdaptersAddresses`), for a host that wants to say where it
can be reached.

## International names (idna)

A host may be written `bücher.example` or `例え.jp`. DNS, a certificate and a `Host` header
all hold the ASCII form (`xn--bcher-kva.example`), and turning one into the other is two
steps: Unicode's mapping and checks (UTS 46), then Punycode (RFC 3492). It is in from
the first slice that takes a name.

**The engine's own, not the OS's.** Every OS has an answer and no two agree: Windows'
`IdnToAscii` and Android's `java.net.IDN` follow the 2003 rules, glibc does it only when
libidn2 is installed, and Apple has no public call. Under the 2003 rules `faß.de` is
`fass.de`; under today's it is `xn--fa-hia.de`, a different host. A name must mean one
host on every platform, so the rules are written once, here.

```cpp
// `name` (UTF-8, any length) as DNS has it, in `out`. False with *err Err::Invalid and
// *why saying which label and which rule, in words fit for a log.
bool idna_from_utf8(const char* name, PathBuf& out, const char** why = nullptr, i32* err = nullptr);
// The other way, for showing a person. A label that does not decode cleanly stays as it is.
void idna_to_utf8(const char* name, PathBuf& out);
```

- **The rules**: UTS 46, nontransitional (ß and ς stay themselves, as every current
  browser has it), with the STD3 ASCII rules, the hyphen, bidi and joiner checks, and
  DNS's lengths (63 bytes a label, 253 a name). An ASCII name passes through lower-cased
  and checked; a label already `xn--` is decoded and checked, so a bad one is refused
  here and not by a server.
- **The tables are made, not written**: a script beside `modules/core/data/casefold.lua`
  reads `IdnaMappingTable.txt` and the normalization data (the mapping needs NFC, which
  the engine does not have: `utf8.h` says so) and writes an `.inl`. The same Unicode
  version as case folding, 16.0.0, moved together. A rough size is 40 to 60 KB of data;
  the slice measures it.
- **Held to Unicode's own test file**: `IdnaTestV2.txt` is the module's test, every line.
- **NFC stays inside `idna`** until something else needs it. If paths ever want
  normalization, it moves to core then, with its own record.
- **Where the ASCII form is used**: the lookup, the name sent in TLS and checked against
  the certificate, the `Host` header, the connection pool's key, `NO_PROXY` matching.
  One conversion, at the request, kept with it.
- **What is shown**: logs, handle descriptions and `/net` print the ASCII form, with the
  Unicode one beside it when they differ. Two names that look alike are different in
  ASCII, and the log is where someone finds out.
- **Not solved here**: look-alike names (a Cyrillic `а` in a Latin word). The rules above
  refuse mixed-direction and malformed labels, not confusable ones; that is a policy for
  whoever shows a name to a person and asks them to trust it.

In an HTTP URL only the host is treated this way. A path or a query with bytes outside
ASCII is percent-encoded as UTF-8 by the client; one already percent-encoded is left alone.

## Connections (net)

There is no queue of the network's own: `net` adds a provider to the I/O queue
([Decided](#decided)), and one thread. That thread sleeps in an exact wait on every socket it has
(`net_wait_many` and a `NetWaker`), and does
everything that takes time or CPU: connects, TLS handshakes and records, HTTP parsing,
writing a download to its file. The tick sees none of it. This is the I/O queue's
finding applied again: a pump's cost must not grow with the bytes moved, and sockit2m
showed sockets served from a tick are bound to what the kernel holds per tick.

```cpp
struct NetConnectRequest {
    const char* host     = nullptr;  // a name or a literal address; copied
    u16         port     = 0;
    const NetTls* tls    = nullptr;  // null: plain TCP
    f64         seconds  = 30.0;     // the lookup, every attempt and the handshake, together
    u32         in_limit = 256 * 1024, out_limit = 256 * 1024;
    IoPriority  priority = IoPriority::Normal;
    u64         user     = 0;
    const void* owner    = nullptr;
};
Handle net_connect(IoQueue& q, const NetConnectRequest& req); // a request; its completion's `made` is the stream
```

**Connect by name is one request with one deadline.** The OS gives the pieces (a lookup,
then a connect per address, each with its own idea of a timeout: about 2 minutes on Linux
for an address that drops packets). The queue does what RFC 8305 says: addresses
interleaved by family, IPv6 first, a new attempt every 250 ms while the earlier ones are
still silent, the first to connect wins and the rest are closed. A machine with a broken
IPv6 route connects in a quarter second instead of a minute. A failure's log line names
every address tried and what each said.

**A connection is a stream** (`platform.stream`), the queue's own handle with two bounded
queues between the tick and the net thread. The holder does not care what is at the far
end: a socket, a TLS session, a local socket or a pipe ([Local sockets](#local-sockets-net)).

```cpp
i32  IoQueue::read(Handle stream, void* buf, u32 cap);          // what has arrived; 0 none; -1 no more
bool IoQueue::write(Handle stream, const void* data, u32 size); // queued whole, or false: no room, or over
u32  IoQueue::room(Handle stream);    void IoQueue::shut_write(Handle stream);
void IoQueue::close(Handle stream);   bool IoQueue::stream_info(Handle stream, IoStreamInfo* out);
```

The same contract as `NetSocket`, so code moves from one to the other by changing a
type. Backpressure is real in both directions: when the inbound queue is at `in_limit`
the net thread stops reading that socket, and TCP's window tells the peer. Nothing is
buffered without bound, and nothing is dropped in silence.

Also here: `net_listen` (connections arrive as completions on the owner's list), `splice(from,
to)` which moves bytes from one connection to another on the net thread until the first
ends (a proxy, a relay, and what "stream a response to another socket" is made of), and
a connection as an `Alertable` source, so an entity is told when its connection has
something to read.

`NetConnInfo` is what a person debugging wants: the address that won, how long the
lookup, the connect and the handshake each took, bytes each way, and for TLS the
version, the cipher, the protocol agreed and the SHA-256 of the peer's certificate.

Blocking twins, for straight-line code: `net_connect_now(host, port, &stream, seconds,
&err)` gives a `NetStream`, a blocking stream with `read(buf, cap, seconds)` and
`write_now`, as `NetSocket` has; TLS goes behind it with no caller's code changed.

## Local sockets (net)

A connection to another program on this machine, by a name instead of an address. It is
what the CLI, goldberg and an editor talking to a running game should use where they can:
loopback TCP is open to every local process and every user, and a local socket is the
user's own. It is also how a program reaches a service that is already there (Discord's
IPC and an SSH agent are both a Unix-domain socket on POSIX and a named pipe on Windows).

Because a connection is the queue's stream, this is one more way to say where, on the two
requests that exist, and nothing else in the interface changes:

```cpp
enum class NetLocalName : u8 { Name, Native };
struct NetConnectRequest { ...; const char* local = nullptr; NetLocalName local_kind = NetLocalName::Name; };
struct NetListenRequest  { ...; const char* local = nullptr; NetLocalName local_kind = NetLocalName::Name; };
```

The completion's `made` is the same stream, or the same listener; `read`, `write`,
`room`, `shut_write`, `close`, `splice`, an `Alertable`, `drain(owner)` and `/net` are as
they are for TCP. There is no lookup and no race, and `seconds` is still the whole
connect. `NetConnInfo` has the name, and the peer's process id where the OS says it.

**It is an `AF_UNIX` stream socket on every OS**, Windows included (Windows 10 1803 and
later has them, by path). On the net thread it is a socket like the rest: the same wait,
the same half-close, the same code. This is what makes the two ends behave identically,
and it is why a named pipe is not the Windows half of this.

**`Name`** is a short name the platform places where only this user reaches it, so two
Korvid programs agree on it by saying the same word:

| OS | `Name` "korvid-cli" is |
|---|---|
| Linux | `$XDG_RUNTIME_DIR/korvid-cli`; without one, `/tmp/korvid-<uid>/korvid-cli`, the directory `0700` and checked to be this user's |
| macOS, iOS | `$TMPDIR/korvid-cli` (the user's own already) |
| Windows | the user's temporary directory, `korvid-cli` |
| Android | the app's cache directory |

A name too long for the OS once placed (107 bytes on Linux, 103 on macOS, 107 on
Windows) is the request's error, `ENAMETOOLONG`, with the full path in the log line.

**`Native`** is the OS's own name, for a peer somebody else made: a path, or on Windows
a path or a pipe's name (`\\.\pipe\...`, below). Linux's abstract namespace is not
offered on the queue: a name there has no permissions at all. `net_connect_unix_now`
keeps it, for D-Bus.

**The rules, the same everywhere:**

- **Who may connect: this user, on this machine.** The socket is made `0600` in a
  directory that is the user's; a listener also asks the OS who the peer is where it can
  (`SO_PEERCRED`, `LOCAL_PEERCRED`) and closes one that is another user's, with a log
  line. `Native` listens where it is told, with the same mode.
- **A name is in use only while somebody answers there.** A socket's file outlives the
  program that made it, and the OS then refuses the bind though nobody listens. So a
  listener takes a lock file beside the name first (`<name>.lock`, held while it
  listens): with the lock, a file left at the name is stale and is removed; without it,
  the completion's error is `EADDRINUSE`. The file is removed again at close. A crash
  leaves a file and no lock, which the next listener clears.
- **Nobody there** is `ECONNREFUSED`, whether there is no file or a stale one.
- **Backlog, backpressure, the end, a failure**: as TCP, since it is a socket.

**Descriptors do not go across** on the queue. `SCM_RIGHTS` is POSIX's, Windows has
nothing like it for a socket, and the nearest thing (duplicating a handle into the
peer's process) is a protocol between two programs, not a transport. `NetSocket`'s
`read_with` and `write_now_with` stay as they are, POSIX only, for D-Bus.

**The blocking twin** is `net_connect_local_now(name, kind, &stream, seconds, &err)`,
giving the same `NetStream`. (`net_connect_local` in `platform` already means "a port on
loopback"; one of the two gets another word when this is built.)

### Windows named pipes

A named pipe is only for a peer that is one: `Native` with a name under `\\.\pipe\`,
on Windows, built when something needs it. Behind the stream it is made to look as much
like the socket as it can:

| | Unix-domain socket | named pipe | behind the stream |
|---|---|---|---|
| who may connect | the file's mode and its directory | the default ACL lets other users in, and a pipe is reachable from other machines over SMB | a listener sets an ACL of this user alone and `PIPE_REJECT_REMOTE_CLIENTS` |
| name in use | the lock, above | `FILE_FLAG_FIRST_PIPE_INSTANCE` fails only while a server lives | `EADDRINUSE` in both |
| waiting connections | the kernel's backlog | one instance per connection; with none free a client is told `ERROR_PIPE_BUSY` | the listener keeps instances waiting; a connect told busy tries again until its deadline |
| the peer ends | a read of 0 | `ERROR_BROKEN_PIPE` once what was sent is read | `ended` |
| backpressure | the socket's buffer | an overlapped write that does not complete | `in_limit`, `out_limit`, as ever |
| the peer's process | `SO_PEERCRED`, `LOCAL_PEERPID` | `GetNamedPipeClientProcessId` | `NetConnInfo` |

What cannot be made the same:

- **Half-close.** A pipe has one close, for both directions. `shut_write` on a stream
  over a pipe does nothing but log a warning, once; a protocol that ends a request by
  shutting its side does not work over a pipe, on any engine.
- **It is not a socket**, so its readiness cannot be asked for as a socket's is. The net
  thread's wait on Windows is an I/O completion port since the catch-up (Dec 4, 2026; Net
  Slice 2's Status): the wake is a posted completion, and each socket's readiness arrives
  as one (`ProcessSocketNotifications`, Windows 11). A pipe joins the same port with
  overlapped reads and writes, whose completions arrive beside them, behind `NetWaker`
  and `net_wait_many`, which nothing above them sees past. That is for when the pipe is
  built. On Windows 10 the wait is `select`, which no pipe can join: a pipe there is its
  own question.

The Windows half of this section is from the documentation and from memory. None of it
has been built, and each row of the table is to be tested on Windows before it is relied
on.

## TLS

**The OS's, wherever there is one.** The reason is not only the trust roots. A TLS stack
compiled into a game is frozen on the day the game ships; the OS's is patched for as long
as the OS is. A vendored one would also be the largest piece of outside code in the
engine by a wide margin.

| OS | TLS | roots | notes |
|---|---|---|---|
| Windows | SChannel (SSPI) | the certificate store | TLS 1.3 on Windows 11; system DLLs only, as `ws2_32` is |
| macOS, iOS | Network.framework | the keychain and system trust | owns the socket; see below |
| Android | `javax.net.ssl.SSLEngine`, over JNI | the system store, and the app's network security config | the NDK has no TLS of its own |
| Linux | OpenSSL 3, loaded at run time | the distribution's store (`SSL_CTX_set_default_verify_paths`) | Linux has no OS TLS; see below |

**The seam is the stream, not the cipher.** SChannel, `SSLEngine` and OpenSSL with memory
BIOs are all the same thing: a transform that takes ciphertext and plaintext in buffers
and never touches a socket. On those three the engine's own socket, wait and deadline
carry the bytes and the TLS engine is a filter on the net thread. Apple's is the
exception: SecureTransport is that shape but stops at TLS 1.2 and is deprecated, and
Network.framework does TLS 1.3 but owns the connection, the lookup and its own queue. So
the internal interface is "a stream that can start, read some, write some and close",
with two implementations: socket plus filter, and `nw_connection` with its callbacks
ferried to the net thread as the Apple I/O ring's are. Everything above (queues,
deadlines, HTTP, splice) is written once.

As built (slice 5), the second implementation is the same backend seam with `owns` set:
net keeps the lookup, the deny filter and the address race, and asks the backend for one
`nw_connection` an address at a time (or an `nw_listener`); the session's step then moves
plaintext alone. One difference is Apple's and cannot be hidden: Network.framework's TLS
has no half-close (a final message reaches the peer only at the cancel), so `shut_write`
there is held and its end goes with the close, as a named pipe's has only the one close.
A stream cut without TLS's close is told apart by the context its end comes in (the
default final context, not TLS's) and fails `TlsTruncated`, but not always: in the fault
tests one cut in a few thousand still reads as an end in order (Dec 2026), to be looked at
again with the new event handling.

**Linux.** `libssl.so.3` is found with `dlopen` at the first TLS connect, not linked.
`platform` still links nothing, a program that never makes a TLS connection never loads
it, and a machine without it gets `Err::NoTls` with a log line that names the library
looked for. This is the one external dependency in the design, and it is decided
([Decided](#decided)): right for now, and behind the stream seam, so another answer
later changes one file. The other choices, and why
not: a vendored TLS (owns a security-critical upgrade treadmill, and must find and parse
each distribution's root store itself); GnuTLS or NSS (less often installed than OpenSSL,
no better otherwise); the kernel's kTLS (records only, the handshake still needs a
library).

**Android.** `SSLEngine` driven over JNI from C++, with no Java of the engine's own: the
app's VM, or in a program under adb's shell one the first context makes. The checks are
the engine's, in the handshake. A listener reads the client's hello itself first, to
refuse an ALPN offer with nothing in common (Conscrypt would leave ALPN out) and a server
name that is not ASCII (Conscrypt hands it to JNI unchecked, which CheckJNI aborts on).
What cannot be made the same: **no half-close**, since the engine answers a peer's close
with its own; a close ends both ways, and a write after it fails `Err::Pipe`.
`NetTrust::None` (it would need a Java class) and a stored identity (`KeyChain` wants an
activity) fail `NotSupported`. Built Dec 6, 2026 ([Android notes](android-port-notes.md#tls-the-sslengine-over-jni)).

**What a caller says**, and nothing more:

```cpp
struct NetTls {
    const char*     server_name = nullptr;      // null: the host connected to. Sent as SNI and checked against the certificate
    NetTrust        trust = NetTrust::System;   // System, SystemAnd (roots below as well), Only (those roots alone)
    Span<const u8>  roots;                      // PEM, for SystemAnd and Only: a private authority, a test's
    Span<const u8>  pins;                       // SHA-256 of a public key, 32 bytes each: the chain must hold one
    NetIdentity     identity;                   // this end's certificate and key, for mutual TLS
    const char*     alpn = nullptr;             // protocols offered, comma separated
};
```

- **Verification cannot be turned off in a ship build.** `NetTrust::None` exists in dev
  and debug, logs a warning every connection, and does not compile into ship. A test
  that needs its own authority says `Only` with its root, which is also how a game talks
  to a server with a private authority.
- **The name is always checked.** OpenSSL does not check it unless asked; the engine asks.
- **TLS 1.2 is the floor**, 1.3 where the OS has it. No option lowers it.
- **A failure says which check failed**: `Err::TlsUntrusted` (no path to a root),
  `TlsExpired`, `TlsName` (the certificate is someone else's), `TlsPin`, `TlsIdentity`
  (the server refused ours), `TlsProtocol`. Each OS reports these differently, and
  SChannel in particular reports them as numbers; they are translated once. None of
  them is an errno, and neither is a name that does not resolve (`getaddrinfo` has its
  own numbers). `Err` is errno values today, so it gains names of the engine's own,
  numbered above any OS's range, with words in `os_error_text` like the rest:
  `NoName`, `NoTls` and the six above, and `TlsTruncated` for a stream that ends without
  TLS's close ([Net Slice 3](../PRDs/Net-Slice-3-PRD.md#decided), Decided 2).
- **A stream that ends without TLS's close is an error**, not an end, so a body cut short
  by someone in the middle is not mistaken for a whole one.

**Mutual TLS.** `NetIdentity` is a PKCS#12 blob and its password, which is the one form
all four backends import natively (`PFXImportCertStore`, `SecPKCS12Import`, Android's
`KeyStore`, `PKCS12_parse`), or the name of an identity the OS already holds (a
thumbprint in the Windows store, a keychain label, an Android `KeyChain` alias), which
is how a key that never leaves a secure store is used. Separate PEM files for
certificate and key are easy on OpenSSL and awkward everywhere else; they come later if
asked for.

**Server side.** A listener may take a `NetTls` with an identity and, for mutual TLS, the
roots a client's certificate must chain to. Every backend can do it. It is in the first
TLS slice on Linux and Windows because the tests need a peer, and because goldberg
pushing to a devkit is exactly a mutually authenticated link between two Korvid
programs.

## HTTP/1.1 client (http)

```cpp
struct HttpRequest {
    const char*  method = "GET";
    const char*  url    = nullptr;                // http or https; copied
    Span<const HttpHeader> headers;               // sent as given, after the engine's own
    HttpBody     body;                            // none, memory (copied), a file by path, or a connection read to its end
    HttpSink     sink;                            // where the response's body goes (below)
    HttpTimes    times;                           // connect 30 s, first byte 60 s, stall 30 s, total none
    u8           redirects = 5;                   // followed at most; 0: the 3xx is the answer
    const u8*    sha256 = nullptr;                // 32 bytes the body must hash to, or the request fails
    const NetTls* tls = nullptr;                  // null: the system's roots
    Allocator*   alloc = nullptr;
    IoPriority   priority = IoPriority::Normal;
    u64 user = 0;  const void* owner = nullptr;
};
```

| sink | the body goes | the completion has |
|---|---|---|
| `Memory` (the default) | into `alloc`, up to `max_bytes` (16 MB unless said) | `bytes`, NUL-ended as a file's are |
| `File` | to a path, written beside itself and renamed when whole, on a file thread of http's | the size and the SHA-256 |
| `Conn` | into another connection's outbound queue, at that connection's pace | the count |
| `Chunks` | onto a bounded list the owner drains each tick (`http_read`) | the count |
| `Discard` | nowhere: counted, and hashed when asked | the count |

A slow consumer of `Conn` or `Chunks` slows the download: the net thread stops reading.
A `File` sink's writes, hash, `fsync` and rename, and a file body's reads, are a thread of
http's own, handed 64 KiB blocks by the net thread: an `fsync` or the hash of a large patch
in the net thread's pass would stall every other connection ([Net Slice
4](../PRDs/Net-Slice-4-PRD.md#decided), Decided 2).
The blocking twins are `http_get_now`, `http_download_now` (to a file) and `http_each_now`
(each piece to a function, as `io_read_each`).

**A status is an answer, not a failure.** A 404 completes `Done` with `code` 404;
`Failed` means no answer was had (no route, a bad certificate, a broken body) and
`error` says why. `ok()` is "Done and 2xx", or a resumed download landed (a 416 that
says the part was the whole). With a `File` sink a response that is not
2xx never touches the file: its body goes to memory, capped small, so the server's
explanation can be logged.

What "correct" covers, each with a test that feeds the response a byte at a time and
split at every boundary:

- **Framing**: `Content-Length`, chunked (with extensions and trailers), and
  read-to-close; none for `HEAD`, 1xx, 204 and 304; interim 1xx responses skipped. A
  message with both a length and chunking, two different lengths, or a bare line feed in
  its head is refused (`Err::Malformed`), since those are how responses are smuggled.
- **Limits** (`NetCaps`): head 64 KB, 100 headers, the sink's `max_bytes`, and a ratio
  for compressed bodies. A `Content-Length` larger than the cap fails before a byte is
  allocated.
- **Reuse**: connections kept per scheme, host, port and TLS settings, six a host, closed
  after 90 s idle. A reused connection that turns out dead is retried once on a fresh
  one, and only for a request that is safe to send twice (`GET`, `HEAD`, `PUT`,
  `DELETE`, or one the caller marks).
- **Redirects**: 301, 302, 303, 307, 308 with the method rules each has; `Authorization`
  and anything the caller marked private dropped when the host changes; https to http
  refused unless asked for. The completion has the final URL.
- **Encodings**: `gzip` and `deflate` asked for and decoded by the `inflate` module,
  through a 32 KiB window (`InflateWindow`). The hash is of the body as delivered, and a
  request with a hash, a `Range` or a `File` sink asks for no coding, so the same file
  hashes the same whatever the server does ([Net Slice
  4](../PRDs/Net-Slice-4-PRD.md#decided), Decided 4).
- **Resume**: a `File` sink with `resume` keeps its partial file, asks for the rest with
  `Range` and `If-Range` on the validator it saved, and starts over cleanly if the
  server sends the whole thing or the file changed.
- **Sending**: a body of known size has a `Content-Length`, one read from a connection is
  chunked; `Expect: 100-continue` for bodies past 1 MB so a refusal costs no upload.
- **A connection as a body or a sink** is lent to the request until its completion, as a
  splice's streams are: the net thread holds it and moves its bytes itself, and the
  owner's read or write that way says nothing meanwhile; its backend wakes the net thread
  too ([Net Slice 4](../PRDs/Net-Slice-4-PRD.md#decided), Decided 15).
- **Proxies**: `HTTPS_PROXY`, `HTTP_PROXY` and `NO_PROXY`, the OS's setting on Windows
  and Apple, or one given in code; `CONNECT` for https. Automatic configuration scripts
  are not run.

## What else belongs

What the request did not list, and I would put in:

| what | why | where |
|---|---|---|
| UDP, multicast, the machine's interfaces | a game's own netcode and finding a LAN game are the first things a game wants | platform |
| Local sockets by name | the CLI and the tools talking to a running game without a port any local process can reach; services that are only there | net |
| Connect by name, raced across families, one deadline | the largest single gap in the OS's interface | net |
| Deadlines and cancel on every request | the OS's defaults are minutes, and differ | all |
| Server-side TLS and listeners on the queue | tests need a peer; goldberg to a devkit | net |
| Certificate pins, private roots | a game talking to its own servers | net |
| Downloads that resume, verify a hash and land whole | patchers, DLC, mods: the main use of HTTP in a game | http |
| Proxies | a tool behind a studio's or a school's proxy otherwise does not work at all | http |
| Reachability: online, metered, changed | do not start a 2 GB download on a phone's data plan; reconnect when Wi-Fi goes | net |
| Everything visible | `ls /net` in the CLI lists connections and requests; handles describe themselves; counters | net, cli |
| A wire log | `--net-log` writes each connection's timeline and HTTP heads, bodies never, secrets (`Authorization`, cookies) struck out | net |
| A scripted peer and faults for tests | a server in the process that sends exactly these bytes in exactly these pieces; delay, loss, a cut at byte N | net tests |
| sockit2m scenarios | TLS loopback throughput, handshake cost, a download with a sim running: frame p99 is the number | example |

**Reachability** is a small record and an event: whether there is a route, whether it is
metered, and a `NetChanged` event when the answer changes (`nw_path_monitor`, Android's
`ConnectivityManager`, Windows' Network List Manager, and on Linux NetworkManager over
the engine's own D-Bus client). It is advice: a connect is still the only proof.

What I would leave out, by decision rather than oversight:

- **HTTP/2 and HTTP/3.** A correct HTTP/1.1 with reuse serves a game's needs; HTTP/2 is a
  second framing layer and HPACK. ALPN is in `NetTls` so the door is open.
- **WebSocket** in the first pass, though it is the first thing to add: it is an HTTP/1.1
  upgrade that hands back the connection, which the design allows (a 101 completes with
  the `net.conn`), and it is how a browser-based tool would talk to a running game.
- **An HTTP server.** `listen` and a parser shared with the client would make a small one
  possible; nothing needs it yet.
- **A cookie jar, a cache, authentication schemes.** Headers go out as given and come
  back as received. `base64.h` is there for Basic.
- **Game netcode** (reliability over UDP, rollback, lobbies, NAT traversal). A module of
  its own on `NetDatagram`, with its own record.
- **mDNS / DNS-SD.** Each OS has a different service for it; multicast UDP covers LAN
  discovery between Korvid programs.

## Replay

What a connection reads comes from outside the run, as an `Alertable`'s does
([handles](handles.md#alerts)), and the same rule holds: `net.conn` handles are not
hashed, components that hold one are cosmetic, and a sim system that reads one fails
`engine_init`. A game that feeds the sim from the network turns what it read into input
events, which the loop records. That is the netcode module's design to make, and the
reason it must go through events rather than reading a connection from a sim system.

## Platform notes

- **Android**: a program that links `net` needs `android.permission.INTERNET`;
  `toolchain-android` adds it to the manifest when the module is in the link.
- **iOS**: reaching the local network shows a permission prompt and needs
  `NSLocalNetworkUsageDescription`. Plain connections by name should also go through
  Network.framework there, since BSD sockets do not bring up a VPN or the cellular radio
  on demand.
- **macOS**: a sandboxed app needs the `network.client` entitlement (and `network.server`
  to listen).
- **Windows**: a listener open to `Any` raises the firewall's prompt. Loopback does not,
  and neither does a local socket. The net thread's wait there is a completion port, and
  its wake is not a socket ([Windows named pipes](#windows-named-pipes)). Windows 10 has
  no way to bring a socket to a port that is documented: there the wait is `select` and
  the wake a UDP socket on loopback, which raises no prompt either.

## Slices

1. **Addresses and names** (platform, idna): `NetAddr`, IPv6, two-family listeners,
   connect to any address, `net_lookup_now`, UDP, interfaces; `idna` with its tables and
   Unicode's test file. All five OSes; no new dependency.
2. **The net thread on the I/O queue** (platform, net): a provider seam and streams on
   `IoQueue`, the net thread, `Inline` for tests, connect by name with the race,
   listeners, splice, the scripted peer, `/net`. The CLI's TCP transport was to move
   onto it within agreed numbers, then `asset_live` and goldberg; the numbers were missed,
   and they stay on `NetSocket` (Dec 6, below).
3. **TLS** on Linux and Windows, client and server, trust options, pins, mutual TLS.
4. **HTTP**: the client, sinks, the pool, redirects, encodings, resume, proxies.
5. **TLS on Apple and Android**, as a catch-up slice of its own; each is a different
   backend shape (Network.framework's ownership, JNI). Both are built, Dec 6, 2026: Apple's
   (macOS and iOS) and Android's.
6. **Reachability**, then WebSocket.
7. **Local sockets** (platform, net): `local` on `net_connect` and `net_listen`, `Name`
   and `Native`, the lock and the stale file, the peer's user checked, the blocking twin,
   the scripted peer over one; a sockit2m scenario against loopback TCP. The CLI and
   goldberg stay on `NetSocket` (Dec 6), so offering them over a local socket is their own
   work on the platform's Unix-domain sockets, not this slice's. `AF_UNIX` on all five
   OSes. Numbered as written, not as built: it needs only slice 2, so it can go before
   TLS, and its Windows half goes with or after the Windows catch-up. Named pipes are not
   in it; they are a piece of their own on Windows when a peer needs one.

## Decided

Dec 2, 2026, by the owner, on the first read.

- **OpenSSL by `dlopen` on Linux**, for now. If a Linux target turns up without OpenSSL 3
  (an older Steam runtime has 1.1), loading 1.1 as well is the next step, since the calls
  used are nearly the same.
- **A net thread on the queue.** The alternative was doing the net work in the pump under a byte
  budget, as the synchronous I/O backend does: no thread, and handshakes (a few
  milliseconds of CPU each) and download writes in the frame. `Inline` stays, for tests.
  (First written "a thread per queue", of a `NetQueue`; there is no `NetQueue` since
  Net Slice 2's review, below.)
- **International names from the start**, the engine's own
  ([International names](#international-names-idna)). The first draft refused anything
  but ASCII.
- **The CLI's transport moves onto the queue**, almost certainly, in the slice that
  builds the queue. `cli.pump` keeps its shape (accept, read, run, flush, in phase
  Input); the listener and its sessions become the queue's, and a session's dropped
  lines are the outbound queue's refusals, as now. What it buys: the CLI over IPv6, a
  devkit's CLI behind mutual TLS with nothing new in `cli`, and its sessions in `/net`
  with everything else. What it costs: `cli` depends on `net`, so every program with a
  CLI links the queue, its thread (started at the first request, not at init) and
  `idna`'s tables. The slice measures that against a program that has none. The
  "almost" is that number.
  `asset_live` and goldberg hold polled sockets too and follow the CLI. The D-Bus
  client does not: it has a thread of its own and an exact wait already (KR49), and is
  the reason `NetSocket` stays public.
  (Not so: the number came in at 71.8 KB against 40 KB, and the CLI stays. Dec 6, below.)
- **The tables are the program's choice** (the same day, at the review of
  [Net Slice 1](../PRDs/Net-Slice-1-PRD.md)): none, a small exact list, or the full
  tables. Where this record says `idna`'s tables above, read "whichever the program
  linked". The slices are `Net-Slice-N-PRD.md`, a series of their own.

Dec 3, 2026, at the review of [Net Slice 2](../PRDs/Net-Slice-2-PRD.md#decided):

- **One queue.** No `NetQueue`: `IoQueue` is the abstraction, and the network is a
  provider under it, with streams of the queue's own.
- **A stream is the queue's, not `net`'s**: its holder does not care what is behind it.
- **Nothing on the main thread that does not have to be there**: the slice's PRD lists
  what stays and what each costs.
- **A queued lookup's `getaddrinfo` runs on a helper of the platform's**
  (`net_lookup_start`), not on the task workers.

Dec 3, 2026, by the owner, on local sockets:

- **A local socket is `AF_UNIX` on every OS, Windows too**, behind the queue's stream:
  both ends ours behave identically because both are the same thing.
- **A named pipe is `Native` on Windows only**, for a peer that is one, built when
  something needs it, with no half-close.
- **Descriptors stay off the queue**, on `NetSocket` for D-Bus.
- **A slice of its own** ([Slices](#slices), 7).

Dec 4, 2026, at the review of [Net Slice 3](../PRDs/Net-Slice-3-PRD.md#decided):

- **TLS is a module of its own**, `net_tls`; `net` holds the seam (the layer table above).
- **`TlsTruncated`** is the seventh TLS name.
- **Revocation is not checked in that slice**, on either OS; a check beside the connection,
  not in front of it, comes after HTTP and becomes the default
  ([Revocation, later](../PRDs/Net-Slice-3-PRD.md#revocation-later)).
- **Test certificates** are made with the `openssl` command for now; an engine tool that
  makes roots and peer certificates replaces it later.

Dec 6, 2026, by the owner, on Net Slice 2's numbers:

- **The CLI and `asset_live` stay on `NetSocket`**, and goldberg with them, since it was
  to follow the CLI. On the queue, `hello` ship grew 71.8 KB against the 40 KB agreed
  ([Net Slice 2](../PRDs/Net-Slice-2-PRD.md#decided), Decided 12). A program with a CLI
  links no `net`, no net thread and no `idna`. The CLI's sessions in `/net`, or the CLI
  behind TLS, is work in `cli` if it is wanted; it listens on both families already.

## Open questions

None of the first draft's are left. What the slices will raise goes here.

- **Does the CLI's default become a local socket**, with `--cli-port` for another
  machine? Since the CLI stays on `NetSocket` (Dec 6), it would be on the platform's
  Unix-domain sockets, not slice 7's; the default is a question for when that is built.
