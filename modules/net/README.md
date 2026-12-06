# net

Connections on the I/O queue ([the networking design](../../docs/design/net.md),
[Net Slice 2](../../docs/PRDs/Net-Slice-2-PRD.md)). One thread, started at the first
request, does everything about the network that takes time; a program asks with a request
on the queue it already reaps for files and is answered by a completion on its owner's
list: name lookups, connections by name or address, listeners, and splice.

## How it works

`net` is a provider on the platform's `IoQueue` (`korvid/platform/io_provider.h`): the
engine module adds it at startup, and a tool with a queue of its own calls `net_attach`. A
request (`net_lookup`) is an entry of the queue's, with a handle, an owner, `take`,
`cancel` and `drain` like a file read; nothing tells it from one.

**The thread.** None until the first request, so a program that links `net` and never asks
has no thread. Then one, which sleeps in `net_wait_many` on its sockets and a `NetWaker`
until the nearest deadline. The main thread and it meet in three places:

- **The inbox**: the main thread's requests and cancels, pushed under a lock. Submitting
  copies the request and its host name; nothing else is allocated, and no system call is
  made but the wake.
- **The outbox**: what the thread finished, pushed under the same lock. The pump reads an
  atomic count first, so a pump with nothing finished takes no lock; otherwise it swaps
  the list out and completes each onto its owner's list.
- **The wake**: the thread says it is going to sleep, then looks once more for work given
  meanwhile; whoever gives it work (the main thread, a lookup's helper) wakes it only if
  it said so. A sleep is ended by one wake at most, however much arrives.

The thread is marked as one that must not block: a blocking call made on it warns in a dev
or debug build (`io_warn_blocking_on_thread`), since one slow call there stalls every
connection.

**Lookups.** The name is converted by `idna` on the thread, so `bücher.example` is looked
up as `xn--bcher-kva.example`, and a name the linked tables refuse is a completion, Failed
with `idna`'s error and a log line in its words. A literal address and `localhost` never
reach a resolver. The OS's resolver runs on a helper of the platform's
(`net_lookup_start`), never on the net thread; at most 4 at once, the rest waiting in
priority order. The answer is the completion's `bytes`, a `NetAddrs`, which
`net_lookup_result` reads.

**Connections.** `net_connect` is a request whose completion's `made` is a stream of the
queue's (`IoQueue::read`, `write`, `room`, `unsent`, `shut_write`, `close`, `stream_info`),
with `NetSocket`'s contract. Both of its queues are made by the thread before the connect
completes, and freed by it after the close. Each starts at 4 KiB and doubles as it fills, up
to its limit, so an idle connection holds 8 KiB whatever its limits: the inbound one grown
by the thread, the outbound one by the holder's write from a buffer the thread puts on
offer, so the write still allocates nothing. A write bigger than what the stream holds and
has on offer is refused and asks for enough, and goes once the thread has offered it, a
moment later. `room()` says what fits now, and asks for the whole limit when it is short
of it, so a caller that waits for room sees it grow. The thread receives straight into the
stream's inbound ring and sends straight from its outbound one; it serves a connection
when the last wait found its socket ready or the holder poked it (bytes into an empty
outbound queue, room in a full inbound one, `shut_write`, `close`), so an idle connection
costs a pass nothing but its place in the wait. Backpressure is real both ways: at
`in_limit` the thread stops reading the socket and TCP's window holds the peer; at
`out_limit` `write` says false and counts it. A `close` hands what is queued to the
thread, which sends it for 5 seconds at most. The thread writes a connection's log
lines: a failed connect at info, connected and closed at trace.

**Connect by name** is one request with one deadline: `idna` and the lookup on the thread,
then RFC 8305's race. The addresses are interleaved by family, IPv6 first; the first
attempt starts at once and another every 250 ms while the earlier ones are silent; one
that fails outright starts the next at once; the first to connect wins and the rest are
closed. So `localhost` reaches a listener on `::1`, and `127.0.0.1` at once when nothing
holds `::1`; a machine whose IPv6 goes nowhere connects a quarter second late, not a
minute. A failure is one log line naming every address and what it said:

```
net: connect to both.test:9: timed out ([::1]:9 no answer, 127.0.0.1:9 no answer; after 0.60 s)
```

**Refusing address classes.** A connect's `deny` names classes of address it may not
reach: `kNetDenyLoopback`, `kNetDenyPrivate` (RFC 1918 and `fc00::/7`) and
`kNetDenyLinkLocal`, or `kNetDenyLocal` for all three. They are dropped from the lookup's
answer before the race, so a name that resolves to `127.0.0.1` is caught as the literal
is, and an IPv4 address mapped into IPv6 counts as the IPv4 one. Nothing left is
`Err::Denied`, with a log line naming what was dropped. `net_addr_classes(a)` says which
classes an address is in. http's redirect guard is made of it.

**The blocking twin**, `net_connect_now(host, port, &stream, seconds)`, runs the same
`idna`, lookup and race on the caller's thread, with no queue and no thread, and gives a
`NetStream`: what `NetSocket`'s blocking calls are, in a type of its own so that TLS goes
behind it in slice 3 with no caller's code changed.

**Listeners.** `net_listen` is a request too, bound on the thread: its completion's `made` is
the listener (`net.listener`), and a port in use is its error, a pump later. Each connection
it accepts is a completion of its own on the listener's owner's list, `made` its stream and
`user` the listener's. With `waiting` of them accepted and not yet taken (reaped), the
thread leaves the listener's sockets out of its wait and the OS's backlog holds the rest;
taking one lets the next in. `net_close_listener` makes the handle stale at once; what it
accepted stays its owner's.

**Splice.** `IoQueue::splice({from, to})` on two of `net`'s streams moves everything `from`
receives to `to` on the thread, with no tick involved, until `from` ends; then `to` is shut
(`shut_after`) and the request completes with the count. While it runs the thread is
`from`'s reader and `to`'s writer, and the holder's `read` of one says 0 and its `write` to
the other false. `splice(c, c)` is an echo. A cancel, or a close of either, ends it.

**In an engine** the module states the platform queue's wake (`PlatformWatch::add(queue)`),
so a loop asleep in `platform_wait` is woken by the thread when a request finishes or bytes
arrive. A stream named by an `Alertable` alerts its entity while it has something unread.

**`/net`** in the CLI's tree lists what the thread has: `conns/` (each stream: the peer,
how long it has been up, bytes each way, the module that opened it), `listeners/`,
`requests/` (what is out, how long of its deadline), and `stats` (the thread's passes,
sleeps and time; the main thread's wakes of it and its pumps, and how many of those found
anything to collect; lookups, connects, bytes, refusals). Nothing is writable. The main
thread keeps the records it reads; the rest are the thread's atomics.

**TLS** (net slice 3). A connect or a listen with `tls` set has a filter between its socket
and its stream's rings: the socket fills a ciphertext buffer, the filter turns it into
plaintext in the inbound ring and the outbound ring's plaintext into ciphertext, all on
the thread. The handshake is a state of the connection after the connect: a connect
completes when the handshake ends, and a listener's connection arrives only then, so a
holder never has a stream whose handshake might still fail. **Handshakes have a thread of
their own** (net slice 3, Decided 9), started at the first TLS connection: the net thread
hands it a connection whose socket is up and takes it back when the handshake has ended,
so a burst of handshakes (a millisecond or so of CPU each) does not hold the streams up.
While a connection is in its hands the net thread touches none of it: a cancel, or its
listener's close, marks it given up, and it is freed when it comes back. Inline does the
handshakes at the pump with everything else. The filter is a backend's
(`korvid/net/tls_backend.h`), installed by [net_tls](../net_tls/README.md); without it a
request with `tls` fails `Err::NoTls`. A request copies its `NetTls`; the thread keeps one
backend context for each distinct one.

With TLS, `/net/conns` gives each connection's version, cipher and ALPN, and its own page
the handshake's time, the name checked and the peer's certificate's hash; a listener says
its handshakes under way and failed; `/net/tls` names the backend, its library and where
the system's roots came from, and the contexts held; `/net/stats` adds the handshakes, their
times, the thread's longest pass, and the TLS steps made off the net thread, which must be
none (the slice's M1).

**Guests** (net slice 4). Another module's work runs on the net thread through
`korvid/net/guest.h`: a guest's `pass` runs once a pass of the thread's, after the thread's
connections are served, and it holds connections there that the main thread never sees.
A guest's connection is made as `net_connect` makes one (idna, the lookup, the race, TLS
on the handshake thread), and the guest is its stream's holder, on the thread, by
pointer: `net_guest_read`, `net_guest_peek` and `net_guest_take`, `net_guest_write`. Its
connect's end is the guest's to see (`net_guest_state`), not a completion. HTTP is the
guest ([http](../http/README.md)); at most four. The thread holds a lock while guests run, so
`net_guest_remove` returns only once no pass of that guest is under way, and net's detach
calls each guest's `stop` before it frees the connections they hold. A guest's connection
can be handed over (`net_guest_hand_over`): from then on it is an ordinary connection, its
stream a handle of the owner's, as `net_connect`'s would be.

**Inline.** `NetBackend::Inline` has no thread: each pump does one pass of the thread's
work without waiting. For a test that wants an order; every test of the module runs both
ways. It is also what the module does where the thread cannot start, and a warning says
so once.

## Using it

**Look up a name** without the tick waiting:

```cpp
NetLookupRequest r;
r.host = "example.com"; r.port = 443; r.owner = &state;
state.lookup = net_lookup(*platform_io(engine), r);
// a later tick, from the owner's list:
for (u32 i = 0; i < io->completions(&state).len; ++i) {
    IoCompletion c = io->completions(&state)[i];
    if (c.request != state.lookup) continue;
    io->reap(c.request);
    NetAddrs a;
    if (net_lookup_result(c, &a)) use(a); else KV_WARN("game", "lookup: %s", os_error_text(c.error));
    c.bytes.free();
}
```

**Connect** and talk:

```cpp
NetConnectRequest r;
r.host = "example.com"; r.port = 443; r.owner = &state;   // or r.to = an address
state.connect = net_connect(*io, r);
// when it completes: state.stream = c.made; then each tick
io->write(state.stream, line, n);       // false: no room now (room() says how much)
i32 k = io->read(state.stream, buf, sizeof buf);   // bytes, 0 none yet, -1 the end
io->close(state.stream);                // what is queued still goes
```

**Connect from straight-line code**, waiting (with `&tls` last for TLS, on the caller's thread):

```cpp
NetStream s; i32 err;
if (!net_connect_now("localhost", port, &s, 5.0, &err)) return fail(err);
s.write_now(request, n, 5.0);
i32 k = s.read(buf, sizeof buf, 5.0);    // bytes; 0 the time ran out; -1 the end
s.close();
```

**Listen**, and take each connection as it comes:

```cpp
NetListenRequest r;
r.port = 4000; r.owner = &state;
state.listen = net_listen(*io, r);     // its completion: made is the listener, or AddrInUse
// each tick, from the owner's list: the listener's completion, then one per connection
//     if (c.request != state.listen && c.status == IoStatus::Done) add_session(c.made);
```

**Ask for TLS** (with [net_tls](../net_tls/README.md) linked; on Linux now):

```cpp
NetTls tls;                    // the system's roots; the name is always checked
NetConnectRequest r;
r.host = "example.com"; r.port = 443; r.tls = &tls; r.owner = &state;
state.connect = net_connect(*io, r);   // completes once the handshake has ended
```

**A tool's own queue**: `net_attach(q, nullptr)` after `q.init`, `net_detach(q)` before
`q.free()` (or let `free` stop it).

**A test that wants an answer of its own**: `net_set_seams(q, seams)` with an `answer`
function, called on the net thread with the ASCII name (`*after` holds the answer back as
a slow resolver would), and an `attempt` function asked before each connect of a race
(`Err::TimedOut` makes the address silent; another error fails it after `*after`).

## Quick reference

Header `korvid/net/net.h`:

| name | kind | what |
|---|---|---|
| `net_module` (`korvid/net/module.h`) | module | adds the provider to the platform's queue at startup (1,024 requests out at once); no thread until a request; mounts `/net` |
| `NetBackend` | enum | `Auto` (the thread), `Thread`, `Inline` (each pump does the thread's pass) |
| `net_attach(q, storage, max_conns, backend)`, `net_detach(q)`, `net_attached(q)` | functions | net on a tool's own queue; false if it is there already or the queue has no room for a provider |
| `NetLookupRequest` | record | `host` (copied; a name as people write it, or a literal), `port`, `only` (a family, or `None`), `seconds` (10), `alloc`, `priority`, `user`, `owner` |
| `net_lookup(q, req)`, `net_lookup_result(c, &addrs)` | functions | a lookup's request; its answer from a Done completion's bytes |
| `NetConnectRequest` | record | `host` (a name or a literal) and `port`, or `to`; `seconds` (30: the lookup, every attempt and the handshake), `in_limit`, `out_limit` (256 KiB each), `nodelay` (true), `tls` (null: plain; copied), `priority`, `user`, `owner` (the stream's too) |
| `net_connect(q, req)` | function | a connect's request, by name with RFC 8305's race; its completion's `made` is the stream |
| `NetConnectRequest::deny`, `kNetDenyLoopback`, `kNetDenyPrivate`, `kNetDenyLinkLocal`, `kNetDenyLocal` | field, constants | address classes dropped from a connect's answer; none left is `Err::Denied` |
| `net_addr_classes(a)` | function | the `kNetDeny` classes an address is in; 0 for a public one |
| `NetStream`, `net_connect_now(host, port, &stream, seconds, &err, tls, deny)` | record, function | connect by name, waiting, on the caller's thread, with TLS when `tls` is given (its handshake inside `seconds`) and `deny` as a connect's: `is_open()`, `ended()`, `error()`, `read(buf, cap, seconds)`, `write_now(data, size, seconds)`, `shut_write(seconds)`, `close()`, `peer()`, `local()`, `conn_info(&info)`, `sock`, `tls` |
| `NetConnInfo`, `net_conn_info(q, stream, &info)` | record, function | `peer`, `local`, `lookup_seconds`, `connect_seconds`, `host`; TLS's `handshake_seconds`, `tls_version`, `cipher`, `alpn`, `peer_sha256`, `server_name` |
| `net_set_nodelay(q, stream, on)` | function | TCP_NODELAY, on unless the request said otherwise; done by the thread |
| `NetListenRequest` | record | `port` (0: the OS picks) and `scope`, or `at`; `backlog` (64), `waiting` (16), `in_limit`, `out_limit` (each connection's), `tls` (copied), `handshake_seconds` (10), `user`, `owner` |
| `net_listen(q, req)`, `net_close_listener(q, listener)` | functions | a listen's request (its `made` is the listener); closed, stale at once |
| `NetListenerInfo`, `net_listener_info(q, listener, &info)` | record, function | `port`, `families`, `at[2]`, `accepted`, `waiting`, `handshaking`, `handshakes_failed` |
| `NetStats`, `net_stats(q, &stats)` | record, function | `thread`, `passes`, `sleeps`, `busy_seconds`, `main_wakes`, `lookups`, `lookups_failed`, `lookups_cancelled`, `lookups_waiting`, `lookups_running`, `connects`, `connects_failed`, `conns_open`, `listeners`, `accepted`, `handshakes`, `handshakes_failed`, `handshake_seconds`, `handshake_longest`, `longest_pass`, `tls_steps`, `tls_steps_elsewhere`, `tls_contexts`, `handshake_thread`, `hs_passes`, `hs_busy_seconds`, `hs_longest_pass`, `bytes_in`, `bytes_out`, `requests`, `completed` |
| `NetTls`, `NetTrust`, `NetIdentity` | records, enum | what a caller says about TLS: `server_name`, `trust` (`System`, `SystemAnd`, `Only`; `None` in dev and debug only), `roots` (PEM), `pins` (SPKI SHA-256), `identity` (`pkcs12` and `password`, or `stored`), `alpn`, `require_peer` |
| `net_tls_backend_name()` | function | the TLS backend installed ("openssl", "schannel"), or null |
| `NetSeams` (`answer`, `attempt`, `user`), `net_set_seams(q, seams)` | record, function | tests: a lookup's answer given by the test, on the net thread, held back `*after` seconds; an address made silent, or failing after a time |

Header `korvid/net/tls_backend.h`, for a TLS backend (net_tls) and tests:

| name | kind | what |
|---|---|---|
| `NetTlsBackend` | record | `name`; `context(tls, server, &err)`, `context_free`, `begin(ctx, name, peer, server, &err)`, `step(session, io, &flags)`, `info(session, &info)`, `end(session)`, `describe(out, cap)` (for `/net/tls`) |
| `NetTlsIo` | record | one step's buffers: `cin`, `cout` (ciphertext), `pin`, `pout` (plaintext), each with its length and what was used or made; `sock_end`, `shut` |
| `kNetTlsUp`, `kNetTlsPeerEnd`, `kNetTlsShutSent` | constants | what a step says: the handshake ended, the peer's close came, this end's close is out |
| `net_tls_use(backend)`, `net_tls_backend()` | functions | install a backend (net_tls's startup; null: none), and the one installed |
| `net_tls_every_connection(on)`, `net_tls_every_connection()` | functions | tests: every connection and listener through the installed filter |

Header `korvid/net/guest.h`, for a module whose work runs on the net thread (http) and tests:

| name | kind | what |
|---|---|---|
| `NetGuest`, `kNetGuests` | record, constant | `name`, `user`, `pass(user, now)`, `deadline(user)` (the nearest time it has work at, or -1), `stop(user)`; four a queue |
| `net_guest_add(q, g)`, `net_guest_remove(q, id)` | functions | its id (0: no room); its passes stopped, once the one under way ends |
| `net_guest_start(q)`, `net_guest_wake(q)` | functions | a pass soon: the main thread's, which starts the net thread; any thread's once it runs |
| `NetGuestConn`, `net_guest_connect(q, id, req)` | record, function | a connection the guest holds: `req` as `net_connect`'s, from the guest's pass |
| `net_guest_state(c, &err)`, `net_guest_info(c, &info)` | functions | 0 connecting, 1 up, -1 failed; its `NetConnInfo` once up |
| `net_guest_read`, `net_guest_peek(c, &data)`, `net_guest_take(c, n)`, `net_guest_write`, `net_guest_room`, `net_guest_unsent`, `net_guest_shut`, `net_guest_error` | functions | the stream's holder's calls, by pointer, on the thread; a peek's run is good until the pass returns |
| `net_guest_close(c)` | function | what is queued sent, then closed; a connect under way dropped |
| `net_guest_hand_over(c)` | function | the connection let go of as an ordinary one (a 101, a `CONNECT`'s 2xx): its stream, for the main thread to adopt (`io_stream_adopt`, then `io_stream_unhold`); what is unread stays in it |

The scripted peer the tests talk to is a module of its own, [net_peer](../net_peer/README.md),
so no program links it.

## Behaviour worth knowing

- **Nothing completes inline**, a literal address included: its completion comes at a
  later pump, as a file's does.
- **A cancelled lookup completes Cancelled** at a later pump; the helper's answer, when it
  comes, is dropped. A lookup past its `seconds` is `Err::TimedOut`.
- **`drain(owner)` cancels the owner's lookups and waits them out**, which is short: a
  cancel ends a lookup at once.
- **A connect's lookup does not wait for a lookup's slot**: the 4 at once are `net_lookup`'s.
- **At most 8 addresses race**; the rest of a long answer is not tried.
- **The helpers are the platform's**: past 8 left waiting on a resolver that stopped
  answering, a lookup fails `Err::Busy` (`kNetLookupsLeft`).
- **No cache.** Two lookups of one name ask twice.
- **A stream is stale at `close`**, at once: `read` says -1 and `write` false. What was
  queued still goes, the thread's to send.
- **A connect cancelled as it completes** may complete Done instead: every request
  completes exactly once, Cancelled or not.
- **`drain(owner)` closes the owner's streams and listeners**, without waiting for what they
  had queued to be sent.
- **A splice's pace is `to`'s**: `from` is read only as fast as `to` sends.
- **The soak** (`KV_FUZZ_SECONDS=N net_tests`) runs random peers, faults, connects, writes,
  cancels, closes and drains, checking every byte and every completion; the seed is printed
  and `KV_FUZZ_SEED` runs one again.
- **A TLS error after good bytes fails the stream in order**: the holder reads what came
  first, then -1 with the error (`Err::TlsTruncated` for a cut with no TLS close). A socket's
  error is at once, as on a plain stream.
- **A TLS listener's connections shaking hands count against `waiting`**, and at most 32 at
  once shake hands; one not done in `handshake_seconds` is closed and counted, never seen by
  the owner. Closing the listener drops them.
- **Every test of the module runs twice**: as written, then with every connection through
  an identity filter (`net_tls_every_connection`), which must change nothing.
- **A listener's connections are requests of the provider's**: with many accepted and never
  reaped, the provider's count (connections and listeners, and 64 more) refuses the next,
  which is closed at once.

## Not in this module

- **The blocking lookup** for a tool: `net_lookup_now` in `platform` (`net.h`); a connect
  to one address, waiting: `net_connect_now(addr, &sock, ...)` there too.
- **Sockets polled by their owner**: `NetSocket`, `NetListener` in `platform`.
- **Names beyond ASCII's tables**: link `idna_small` or `idna_full` beside it.
- **TLS itself**: [net_tls](../net_tls/README.md), which installs the OS's backend.

## Seen in

- [sockit2m](../../examples/sockit2m/README.md): `stream bulk`, `stream lines`, `stream splice`,
  `stream conns`, `stream connect`, beside the polled sockets' scenarios.

## See also

- [platform](../platform/README.md): the I/O queue, its providers and streams, sockets and
  the blocking lookup.
- [idna](../idna/README.md): what a name becomes before it is looked up.
