# net

Connections on the I/O queue ([the networking design](../../docs/design/net.md),
[Net Slice 2](../../docs/PRDs/Net-Slice-2-PRD.md)). One thread, started at the first
request, does everything about the network that takes time; a program asks with a request
on the queue it already reaps for files and is answered by a completion on its owner's
list. So far: name lookups and connections to an address. Connect by name, listeners and
splice come with the rest of the slice.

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
completes, and freed by it after the close. The thread receives straight into the
stream's inbound ring and sends straight from its outbound one; it serves a connection
when the last wait found its socket ready or the holder poked it (bytes into an empty
outbound queue, room in a full inbound one, `shut_write`, `close`), so an idle connection
costs a pass nothing but its place in the wait. Backpressure is real both ways: at
`in_limit` the thread stops reading the socket and TCP's window holds the peer; at
`out_limit` `write` says false and counts it. A `close` hands what is queued to the
thread, which sends it for 5 seconds at most. The thread writes a connection's log
lines: a failed connect at info, connected and closed at trace.

**Inline.** `NetBackend::Inline` has no thread: each pump does one pass of the thread's
work without waiting. For a test that wants an order; every test of the module runs both
ways.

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

**Connect to an address** and talk:

```cpp
NetConnectRequest r;
r.to = addr; r.owner = &state;          // or r.host = "127.0.0.1", r.port = 4000
state.connect = net_connect(*io, r);
// when it completes: state.stream = c.made; then each tick
io->write(state.stream, line, n);       // false: no room now (room() says how much)
i32 k = io->read(state.stream, buf, sizeof buf);   // bytes, 0 none yet, -1 the end
io->close(state.stream);                // what is queued still goes
```

**A tool's own queue**: `net_attach(q, nullptr)` after `q.init`, `net_detach(q)` before
`q.free()` (or let `free` stop it).

**A test that wants an answer of its own**: `net_set_seams(q, seams)` with an `answer`
function, called on the net thread with the ASCII name; `*after` holds the answer back as
a slow resolver would.

## Quick reference

Header `korvid/net/net.h`:

| name | kind | what |
|---|---|---|
| `net_module` | module | adds the provider to the platform's queue at startup; no thread until a request |
| `NetBackend` | enum | `Auto` (the thread), `Thread`, `Inline` (each pump does the thread's pass) |
| `net_attach(q, storage, max_conns, backend)`, `net_detach(q)`, `net_attached(q)` | functions | net on a tool's own queue; false if it is there already or the queue has no room for a provider |
| `NetLookupRequest` | record | `host` (copied; a name as people write it, or a literal), `port`, `only` (a family, or `None`), `seconds` (10), `alloc`, `priority`, `user`, `owner` |
| `net_lookup(q, req)`, `net_lookup_result(c, &addrs)` | functions | a lookup's request; its answer from a Done completion's bytes |
| `NetConnectRequest` | record | `host` (a literal address, for now) and `port`, or `to`; `seconds` (30), `in_limit`, `out_limit` (256 KiB each), `nodelay` (true), `priority`, `user`, `owner` (the stream's too) |
| `net_connect(q, req)` | function | a connect's request; its completion's `made` is the stream |
| `NetConnInfo`, `net_conn_info(q, stream, &info)` | record, function | `peer`, `local`, `lookup_seconds`, `connect_seconds`, `host` |
| `net_set_nodelay(q, stream, on)` | function | TCP_NODELAY, on unless the request said otherwise; done by the thread |
| `NetStats`, `net_stats(q, &stats)` | record, function | `thread`, `passes`, `sleeps`, `busy_seconds`, `main_wakes`, `lookups`, `lookups_failed`, `lookups_cancelled`, `lookups_waiting`, `lookups_running`, `connects`, `connects_failed`, `conns_open`, `bytes_in`, `bytes_out`, `requests`, `completed` |
| `NetSeams` (`answer`, `user`), `net_set_seams(q, seams)` | record, function | tests: a lookup's answer given by the test, on the net thread, held back `*after` seconds |

Header `korvid/net/peer.h`, for tests only (Decided 9 of the slice):

| name | kind | what |
|---|---|---|
| `NetPeer` | record | `start(steps, count, faults, connections)`, `finish(seconds)` (true when the script ran to its end), `port()`, `at(family)`, `why`, `received`, `sent`, `taken`, `done` |
| `NetPeerStep`, `NetPeerOp` | record, enum | `Expect`, `Send` (in pieces, or cut at `split`), `Source` and `Sink` (`net_peer_pattern`), `Echo`, `Wait`, `Shut`, `Close`, `Reset`, `ExpectEnd` |
| `peer_expect`, `peer_send`, `peer_source`, `peer_sink`, `peer_echo`, `peer_wait`, `peer_shut`, `peer_close`, `peer_reset`, `peer_expect_end` | functions | the steps |
| `NetPeerFaults` | record | `accept_after`, `cut_after` (bytes either way), `reset` (in place of a close), `never_reads` |
| `net_peer_every_split(steps, count, at, bytes, run, user)`, `net_peer_pattern(at)` | functions | a script run once for each place `bytes` can be cut in two and once a byte at a time; the pattern's byte |

## Behaviour worth knowing

- **Nothing completes inline**, a literal address included: its completion comes at a
  later pump, as a file's does.
- **A cancelled lookup completes Cancelled** at a later pump; the helper's answer, when it
  comes, is dropped. A lookup past its `seconds` is `Err::TimedOut`.
- **`drain(owner)` cancels the owner's lookups and waits them out**, which is short: a
  cancel ends a lookup at once.
- **The helpers are the platform's**: past 8 left waiting on a resolver that stopped
  answering, a lookup fails `Err::Busy` (`kNetLookupsLeft`).
- **No cache.** Two lookups of one name ask twice.
- **A stream is stale at `close`**, at once: `read` says -1 and `write` false. What was
  queued still goes, the thread's to send.
- **A connect cancelled as it completes** may complete Done instead: every request
  completes exactly once, Cancelled or not.
- **`drain(owner)` closes the owner's streams**, without waiting for what they had queued
  to be sent.

## Not in this module

- **The blocking lookup** for a tool: `net_lookup_now` in `platform` (`net.h`).
- **Sockets polled by their owner**: `NetSocket`, `NetListener` in `platform`.
- **Names beyond ASCII's tables**: link `idna_small` or `idna_full` beside it.

## Seen in

Nothing yet: the CLI, `asset_live` and goldberg move onto it later in net slice 2.

## See also

- [platform](../platform/README.md): the I/O queue, its providers and streams, sockets and
  the blocking lookup.
- [idna](../idna/README.md): what a name becomes before it is looked up.
