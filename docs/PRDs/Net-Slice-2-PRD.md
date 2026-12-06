# Net Slice 2 — The net thread, on the I/O queue

Dec 3, 2026 · reviewed Dec 3 (see Decided) · milestones 1 to 6 built on Linux; milestones 7 and 8 not built: the CLI and `asset_live` stay on `NetSocket` (Decided 12, Dec 6)

## Goal and exit criteria

The second slice of the networking design ([docs/design/net.md](../design/net.md), slice 2
of its six), and a change to that design: **there is no `NetQueue`.** The I/O queue is the
one queue. It gains a seam through which another module supplies a kind of request, and
a **stream**: a handle with two bounded byte queues that its holder reads and writes
without waiting, whatever is at the far end. A new module, `net`, plugs into both with
one thread that does everything about a connection that takes time: lookups, connects,
accepts, every send and receive.

A program asks for a connection by name and gets a completion on the list it already
reaps for files; the completion has a stream. It listens, and each connection arrives the
same way. Then the three things in the engine that poll a socket from a tick today (the
CLI, `asset_live`, goldberg) move onto it, with the cost of that measured first. (They
did not: the cost was measured and they stay on `NetSocket`, Decided 12.)

No TLS and no HTTP: slices 3 and 4, both written on this. No external dependency.
[Net Slice 1](Net-Slice-1-PRD.md) is what this stands on.

It is done when:

- Every test `IoQueue` has passes unchanged, and a provider written in a test (requests
  that complete from another thread) completes onto owners' lists, is cancelled, and is
  drained, as a task is (Q1).
- A stream served by a test's own backend moves 64 MB each way, every byte checked,
  with neither queue past its limit, under `--sanitize thread` (Q2).
- A program that links `net` and never makes a request has no net thread (N13).
- With a connection streaming at loopback's rate, **the main thread makes no system call
  for it but the wake** (Main thread, below), shown by a count and once by `strace`.
- `net_lookup` of a real name completes with its addresses without the tick having
  waited; a name that is not ASCII goes through `idna`, and one the linked tables refuse
  fails with `idna`'s words in the log (N15).
- `net_connect` to `localhost` reaches a listener on `::1`, and on `127.0.0.1` when
  nothing holds `::1`. With the first address silent, the connection is made on the
  second about 250 ms later. With every address silent, it fails at `seconds` with
  `Err::TimedOut` and one log line naming each address and what it said (N16).
- A peer that stops reading stops the sender at `out_limit`; a tick that stops reading
  stops the peer through TCP's window; nothing is dropped. A peer's half-close is read
  as the end and still answered (N17).
- A listener hands each connection to its owner as a completion, from both families, and
  stops accepting while its owner is not taking them (N18).
- `splice(a, b)` moves a stream to another with no tick involved (N19).
- The scripted peer sends a given answer in every split of its bytes and with each
  fault, and every request still completes exactly once (N20).
- `ls /net` lists connections, listeners and requests (N21).
- The cost of `cli` depending on `net` is in Status (W3); and, within the numbers
  agreed (Decided 8), the CLI, then `asset_live` and goldberg, are on the queue (W3, W4).
  The first half met; the second withdrawn by Decided 12.
- sockit2m has the stream scenarios, and its README their numbers (W5).

## What the code has

Checked Dec 3 on `network` (797ab52b).

| ID | Where | What is there now |
|---|---|---|
| Q1 | platform `io.cc`, `io_task.cc`, `io_internal.h` | The seam exists and is private. A task shows its whole shape: `run_task` makes an `IoEntry` (a name, owner, user, priority; `in_flight`), counts it with `io_owner_took`; workers finish on their own threads onto a list under a lock; `pump()` calls `io_tasks_complete`, which ends each with `io_complete(q, c)` ("every backend ends a request here"); `cancel` branches on `e->task`; `set_wake` wakes a sleeping loop. The pool of entries is touched by the main thread only. `take` and `reap` find a completion by its request's entry: one completion a request |
| Q1 | `IoQueue::init(storage, max_in_flight, backend)` | One pool, sized at init, for reads, writes, stats and tasks together: "queue full" is one limit for all of them |
| Q1 | `IoQueue::drain(owner)` | Cancels the owner's requests and pumps, sleeping 0.2 ms a turn, until none is out |
| Q2 | — | No stream. `NetSocket` is the only thing read and written without waiting, and its owner makes the system calls |
| N12 | platform `net.h` | `net_wait(sock, want_write, waker, seconds)`: one socket and one waker. Nothing waits on many sockets but the platform's watch thread, which is the loop's |
| N13 | — | No `net` module |
| N15 | platform `net_lookup.cc` | `net_lookup_now`: blocking, a helper thread a call, 8 left behind at most. The task workers exist only once something calls `start_tasks` (krome does; the platform does not) |
| N16 | platform `net_tcp.cc`, `net_now.cc` | `net_connect(addr, &sock)` without waiting, `link()`, `net_connect_now(addr, ...)`. One address at a time; nothing takes a name |
| N17 | platform `NetSocket` | Polled by its owner: `recv`, `send` and `flush` are the owner's system calls, from a tick. sockit2m: 120 MB/s each way for 8 connections at 60 Hz, exactly the flow mark times the rate |
| N18 | platform `NetListener` | `accept()` asked by the owner each tick: a system call a family, every tick, whether or not anyone came. Backlog 8 |
| N22 | platform `alert.h` | `Alertable::source` is an OS handle |
| W3 | cli `module.cc` | A `NetListener`, 16 `Session`s each with a `NetSocket`; phase Input accepts, reads, runs, flushes, then restates its watch (`watch_sockets`) every pump. `deps = { "core", "platform" }` |
| W4 | asset_live `module.cc`; goldberg `goldberg.cc` | One polled `NetSocket`; a `NetListener` and a `NetSocket` a program |
| W5 | sockit2m | `sockets bulk`, `sockets lines`, `datagrams`: all polled |

## The main thread

The rule for this slice, from the review: **the main thread does only what cannot be
done anywhere else.** For a connection that is three things: saying what is wanted,
copying its own bytes in and out, and learning what finished. Everything else is the
net thread's.

**What stays, and what each costs.**

| on the main thread | what it is | cost |
|---|---|---|
| submitting a request | an entry in the queue's pool (which only the main thread may touch), a copy of the request and its host name, a push onto the thread's inbox | no system call but the wake; no allocation past the name's copy |
| `read`, `write` on a stream | a `memcpy` between the caller's buffer and the stream's queue, and two atomics | the bytes copied. No lock, no system call but the wake, never an allocation |
| the wake | one write to the thread's `NetWaker` | **at most one a time the thread sleeps**: the thread says when it is going to sleep, and only the first submit or write after that makes the call. A tick that writes 100 pieces to 16 streams makes one |
| the pump's collection | what the thread finished since the last pump, moved onto owners' lists: one short lock to take the list, then a push each | proportional to completions, not to bytes or to connections. With nothing finished: one atomic read |
| a handle for a new stream | a slot in the stream pool, made at the pump with the completion | one slot |
| `close`, `shut_write`, `cancel` | a flag and a post to the thread | the handle is stale at once; the flush and the OS's close are the thread's |
| `info`, `/net`, a handle's description | a copy of counters the thread keeps as atomics | only when asked |
| an alert | one atomic read for each `Alertable` that names a stream, in phase Input | as an OS handle's today |

**What leaves the main thread**, against the polled sockets of today:

- every `recv`, `send`, `accept`, `connect`, `shutdown` and `close`;
- asking how a connect went (`link()`), and the retry of one that failed;
- restating a watch every pump (`watch_sockets`), which goes altogether;
- a listener's `socket`, `bind` and `listen`: `net_listen` is a request;
- **`idna_from_utf8`**: the name is converted on the net thread, and a refusal is a
  completion. It is table lookups and a normalization, microseconds, but it does not
  need the tick;
- every allocation for a connection: both queues are made by the thread before the
  connect completes, and freed by it after the close;
- a lookup's answer: its addresses are written into the completion's `bytes` by the
  thread;
- every log line about a connection's life (connected, failed and why, closed): written
  by the thread;
- splice, entire.

**What must be decided to keep it so.**

- **A stream's queues never grow from the tick.** A queue that grew on `write` would
  allocate on the main thread and would have to be resized under the thread's feet.
  They are allocated by the thread: whole at their limits, or the inbound one in steps
  as it fills. Which is the slice's to measure (memory held by 16 idle CLI sessions,
  each way), decide, and write into Status (Decided 6).
- **The pump takes one lock, briefly**, as it does for tasks: the thread appends
  finished records to a list, the pump swaps the list out. If that lock ever shows in
  a frame it becomes a lock-free list; a few completions a frame should not.
- **`drain(owner)` is the exception, and it is a shutdown's.** It waits on the main
  thread, as it does for files. For the net thread it is short: a cancel closes the
  attempts at once, and the owner's streams are closed without waiting for their
  flush.
- **`Inline` is all of it on the main thread**, by definition: the pump does the
  thread's pass. It is for tests that want an order. A dev or debug build says so,
  once, if an engine's queue is given it.
- **A blocking call on the net thread is a bug of the same kind**: one slow call there
  stalls every connection. The thread carries the tick's `BlockingCall` warning.

**What stays on the main thread because it is the main thread's**: a CLI command reads
and writes engine state, so it runs in phase Input as now, and so does cutting a
session's bytes into lines. `IoQueue`'s own pump (the ring's submit, the budget) is
not changed by this slice.

**Measured** (W5, and by hand): the main thread's time in the queue's calls per frame
with 16 streams busy, against the polled sockets; the wakes a second; and one run of a
streaming scenario under `strace -f -c`, the main thread's column showing the wake and
nothing else of the network's.

## What is built

### A provider on the queue (Q1, platform)

What `io_task.cc` does from inside, another module may do from outside. A new header,
`korvid/platform/io_provider.h`.

```cpp
struct IoProvider {
    const char* name = "";                                   // "net": logs, a request's description
    void*       user = nullptr;
    u32         requests = 64;                               // how many it may have out: the pool grows by this
    void (*pump)(void* user, IoQueue& q) = nullptr;          // main thread, each pump: call io_provider_complete for what finished
    bool (*cancel)(void* user, Handle request) = nullptr;    // main thread: it completes Cancelled at a later pump
    void (*owner_gone)(void* user, const void* owner) = nullptr; // drain's: close what it holds for the owner
    void (*stop)(void* user) = nullptr;                      // IoQueue::free's: before the pool goes
};
u32    io_provider_add(IoQueue& q, const IoProvider& p);     // an id; 0: no room (8 at most)
Handle io_provider_begin(IoQueue& q, u32 provider, const char* what, IoPriority priority, u64 user, const void* owner);
void   io_provider_complete(IoQueue& q, const IoCompletion& c); // main thread only: from `pump`
```

- **Everything else is the queue's as it stands**: the handle, the owner's list, `take`,
  `completions`, `reap`, `pending(owner)`, `is_pending`, `cancel`, `drain`. A caller
  cannot tell a provider's request from a task.
- **The byte budget, `max_in_flight`'s admission and the idle pump do not apply**, as
  they do not to tasks. A provider's requests have their own count in the pool, so a
  burst of file reads cannot refuse a connect and a storm of connects cannot refuse a
  read.
- **One completion a request.** A listener's connections each get a request of their
  own, begun by the provider's `pump` as it reports them.
- **`IoCompletion` gains one field**, `Handle made`: what the request brought into
  being (a stream, a listener). A lookup's addresses are its `bytes`. A file's
  completion is 8 bytes larger and otherwise as it was.
- **`IoQueue::pending()`** counts providers' requests, so a tool's loop that asks
  whether anything is out still gets the truth.
- **The wake** is `set_wake`'s: a provider calls the same function a worker does.
- `IoTasks` is not rewritten as a provider in this slice. It could be, and whether it
  should is a note for Status once the seam has two users.

### Streams (Q2, platform)

A stream is a handle of the queue's (`platform.stream`) over two byte queues, each with
one writer and one reader: the holder on one side, a backend on the other.

```cpp
i32  IoQueue::read(Handle stream, void* buf, u32 cap);          // bytes; 0 none yet; -1 no more will come
bool IoQueue::write(Handle stream, const void* data, u32 size); // queued whole, or false: no room, or over
u32  IoQueue::room(Handle stream) const;      u32 IoQueue::unsent(Handle stream) const;
void IoQueue::shut_write(Handle stream);      void IoQueue::close(Handle stream);
bool IoQueue::stream_info(Handle stream, IoStreamInfo* out) const;
Handle IoQueue::splice(const IoSpliceRequest& req);             // N19
```

- **`NetSocket`'s contract, word for word**, slice 1's finding 11 included: `read` says
  -1 at the far end's end and the stream still takes writes; it is over once both ends
  have said theirs, or on a failure. Code moves from a `NetSocket` to a stream by
  changing a type.
- **`write` is all or nothing.** False is a refusal the caller sees, counted
  (`refused`). Nothing is dropped in silence and nothing is queued past `out_limit`.
- **Backpressure both ways.** At `in_limit` the backend stops filling, and for a socket
  TCP's window tells the peer. At `out_limit` `write` says false and `room()` says what
  will fit.
- **`close` gives the backend what is queued**, to send for at most 5 seconds; the
  handle is stale at once.
- **`IoStreamInfo`** is what any stream can say: open, ended, closed, the error, bytes
  each way, both limits and high-water marks, `refused`. What only a socket can say is
  `net`'s (`net_conn_info`, N17).
- **It does not matter to the holder what is at the far end.** This slice has one
  backend, `net`'s sockets. TLS in slice 3 is a filter behind the same handle. A
  child's pipes and a file read front to back are streams when something asks for
  them; neither is built here.
- **Not a stream**: a datagram socket (it has boundaries), a file that is sought in.
- **A backend's side** is in `io_provider.h`: make a stream's object with its limits,
  fill and drain its queues from the backend's thread, mark it ended or failed, and
  release it after the holder closes. `platform` starts no thread for any of it.
- **A sim system may not hold one.** Stream handles are not hashed and a component that
  holds one is cosmetic, as the design's Replay section has it. What `engine_init` can
  check is the slice's to find.

### A wait on many sockets (N12, platform)

```cpp
struct NetWaitItem { Handle fd; bool want_read, want_write; u8 got; }; // got: kNetReadable | kNetWritable
i32 net_wait_many(NetWaitItem* items, u32 count, NetWaker* waker, f64 seconds, bool* woken = nullptr);
```

`poll` on POSIX, `WSAPoll` on Windows, over the array as given; `net_wait` becomes a
call of it with one item. Measured at 16, 256 and 1,024 connections with one busy (W5).
`epoll` and `kqueue` are the answer if 256 idle connections show in the thread's time.

### The module and its thread (N13)

A new engine module, `modules/net`, `deps = { "core", "platform", "idna" }`. Header
`korvid/net/net.h`. Its init adds a provider to the platform's queue; nothing else
happens until a request.

```cpp
enum class NetBackend : u8 { Auto, Thread, Inline };
bool net_attach(IoQueue& q, Allocator* storage, u32 max_conns = 64, NetBackend b = NetBackend::Auto); // a tool's own queue
void net_detach(IoQueue& q);
```

- **The thread starts at the first request** and ends at detach or the queue's `free`.
- **It sleeps in `net_wait_many`** on every socket it has, its waker, and the nearest
  deadline; it is woken by the main thread only as [The main thread](#the-main-thread)
  says.
- **It wakes the loop** when a request finishes or the first bytes land in an empty
  inbound queue. A stream that keeps arriving wakes once, not a segment.
- **`Inline`**: no thread; the provider's `pump` does one pass, never waiting. The whole
  suite runs under both.

### Lookup (N15)

```cpp
struct NetLookupRequest {
    const char* host = nullptr;  u16 port = 0;        // copied
    NetFamily   only = NetFamily::None;
    f64         seconds = 10.0;
    Allocator*  alloc = nullptr;                      // the answer's bytes
    IoPriority  priority = IoPriority::Normal;  u64 user = 0;  const void* owner = nullptr;
};
Handle net_lookup(IoQueue& q, const NetLookupRequest& req);
bool   net_lookup_result(const IoCompletion& c, NetAddrs* out);
```

- **The name is converted by `idna` on the net thread.** The ASCII form is what is
  kept, logged and looked up. A refusal is a completion (Failed, `idna`'s error) with a
  log line in `idna`'s words: one path for every failure.
- **A literal and `localhost`** never reach a resolver.
- **A cancelled lookup completes Cancelled** at the next pump; its answer is dropped
  when it comes.
- **At most 4 at once**; the rest wait in priority order. No cache.
- **The blocking `getaddrinfo` runs on a helper thread of the platform's**, not on the
  net thread and not on a task worker. The platform gains `net_lookup_start` (answered
  on the helper, cancellable), which `net_lookup_now` becomes a call of; on Windows it
  is `GetAddrInfoExW` (Decided 5).

### Connect by name (N16)

```cpp
struct NetConnectRequest {
    const char* host     = nullptr;   // a name or a literal address; copied
    u16         port     = 0;
    NetAddr     to;                   // or an address, when its family is set
    f64         seconds  = 30.0;      // the lookup and every attempt, together
    u32         in_limit = 256 * 1024, out_limit = 256 * 1024;
    bool        nodelay  = true;
    IoPriority  priority = IoPriority::Normal;  u64 user = 0;  const void* owner = nullptr;
};
Handle net_connect(IoQueue& q, const NetConnectRequest& req);  // the completion's `made` is the stream
```

No `tls` field yet: slice 3 adds it with a default.

- **One deadline** for the whole of it. The OS's own is never what ends a connect.
- **The race is RFC 8305's**: addresses interleaved by family, IPv6 first; the first
  attempt at once, another every 250 ms while the earlier ones are silent; an attempt
  that fails outright starts the next at once; the first to connect wins and the rest
  are closed. At most 8 addresses.
- **A failure names everything**: one log line with each address and what it said. The
  completion's `error` is the last attempt's, `Err::TimedOut` at the deadline, or the
  lookup's.
- **Cancel** closes every attempt.

**The blocking twin**, for straight-line code and tools: the same `idna`, lookup and
race on the caller's thread, with no queue and no net thread, giving a blocking stream.

```cpp
struct NetStream {                    // a connection for code that waits; plain TCP in this slice
    bool is_open() const;  bool ended() const;  i32 error() const;
    i32  read(void* buf, u32 cap, f64 seconds = -1.0);          // bytes; 0 the time ran out; -1 no more will come
    bool write_now(const void* data, u32 size, f64 seconds = -1.0);
    void shut_write();  void close();
    NetAddr peer() const, local() const;
};
bool net_connect_now(const char* host, u16 port, NetStream* out, f64 seconds, i32* err = nullptr);
```

`NetStream` means what `NetSocket`'s blocking calls mean, `ended` included, and holds a
`NetSocket` today. It is its own type so that slice 3 puts TLS behind it and no caller's
code changes (Decided 4). It is not an `IoQueue` stream: it has no queue and no thread,
and is read by the thread that waits on it.

### Connections (N17)

A connection is a stream. What `net` adds:

- `bool net_conn_info(IoQueue& q, Handle stream, NetConnInfo* out)`: the address that
  won and this end's, and how long the lookup and the connect each took. TLS's fields
  come with TLS.
- **The handle describes itself**: `platform.stream#4:2 net example.com:443
  [2606:4700::1], opened by updater`.
- `net_set_nodelay(q, stream, on)`.

### Listeners (N18)

```cpp
struct NetListenRequest {
    u16 port = 0;  NetScope scope = NetScope::Loopback;   // or `at`, when its family is set
    NetAddr at;
    u32 backlog = 64, waiting = 16;   // the OS's; accepted and not yet taken, at which the thread stops accepting
    u32 in_limit = 256 * 1024, out_limit = 256 * 1024;
    u64 user = 0;  const void* owner = nullptr;
};
Handle net_listen(IoQueue& q, const NetListenRequest& req);   // completes with the listener and its port
bool   net_listener_info(IoQueue& q, Handle listener, NetListenerInfo* out);
void   net_close_listener(IoQueue& q, Handle listener);
```

- **A request, bound on the net thread.** The completion says the port (`made` is the
  listener; its info has the port and the families) or the error: a port in use is
  known a pump later, not at the call (Decided 7).
- **Each connection arrives as a completion** on the listener's owner's list, `made`
  its stream, `user` the listener's.
- **Bounded**: with `waiting` connections accepted and untaken the thread stops
  accepting, and the OS's backlog holds the rest.
- `NetListener::open` takes a backlog (default 8, as now): what slice 1 left for this.

### Splice (N19)

`splice({from, to, shut_after = true, owner, user})`: everything `from` receives is
written to `to`, by their backend, until `from` ends; then the request completes with
the count in `written`. `from`'s `read` and `to`'s `write` are refused from the holder
while it runs. The pace is `to`'s. `splice(c, c)` is an echo. In this slice both must
be `net`'s; two backends meeting is for the slice that has two.

### The scripted peer, and faults (N20)

A header for tests, `korvid/net_peer/peer.h` (Decided 9), used here and by the TLS and HTTP
slices.

- **A peer in the process** on a loopback port, run from a script: `expect` these
  bytes, `send` these in pieces of these sizes, `wait`, `close`, `reset`, `shut`.
  `send_every_split(bytes)` runs a case once for each place the bytes can be cut in
  two, and once a byte at a time.
- **Faults**: a delay before accepting, a cut after byte N either way, a reset in place
  of a close, a peer that never reads.
- **Seams the thread has for tests alone**: a lookup's answer given by the test, "this
  address is silent", "this one refuses after t". Loopback cannot drop packets.
- **A soak** as a heavy test (`KV_FUZZ_SECONDS`): random scripts and faults against
  random connects, writes, cancels, closes and drains. Every request completes exactly
  once, every byte that arrives is the next byte sent, no queue passes its limit,
  nothing is left allocated.
- **A stream backend of the test's own** (two threads and no socket) is what tests Q2
  before `net` exists, and stays as the platform's test of it.

### Visible (N21)

A mount, `/net`, in the `net` module:

```
/net/conns/4       example.com:443 [2606:4700::1]  up 12.4 s  in 1.2 MB  out 340 B  opened by updater
/net/listeners/1   127.0.0.1 and ::1 port 4000  3 accepted, 0 waiting  opened by cli
/net/requests/9    connect api.example.com:443  0.31 s of 30  trying 2 of 4
/net/stats         the thread's wakes, passes and time; the main thread's wakes of it; lookups, connects, bytes; refusals
```

Nothing is writable. No wire log: `--net-log` comes with HTTP.

### A stream that alerts (N22)

`Alertable::source` may name a stream; its entity gets `Alerted` while the stream has
something unread. The stream is the platform's own kind, so nothing crosses a module
to do it.

### The CLI on the queue (W3)

The design left this "almost certainly", the almost being a number. Two steps.

**Measured first**, by a branch of `cli` not merged until the numbers are in:

| what | how |
|---|---|
| bytes | `hello`, ship, with `cli` as it is and with `cli` on `net`: text and data. Today 1,454,109 and 27,992 |
| threads | a running `hello --cli-port N`, and one without the flag, each way |
| the main thread's time | the CLI system's, with 16 sessions quiet and with one streaming, each way |
| system calls on the main thread | the same two cases, counted, each way |
| idle wakeups | a tool asleep with the listener open and one session connected, each way |
| a line's round trip | sockit2m `sockets lines` against `stream lines`. Today one tick |
| memory | 16 sessions connected and idle |

**The move goes ahead if** (Decided 8) the ship build grows by no more than 40 KB, there
is no net thread without `--cli-port`, the idle wakeups are no more, a line's round trip
is no worse than a tick, and the main thread's time with a session streaming is less.
Any one missed and it comes back to review with the table.

**Then** `cli.pump` keeps its shape (phase Input: take what was accepted,
read, run, write):

- The listener is `net_listen`, `waiting` 16; a session holds a stream where it held a
  `NetSocket`. `in_limit` 128 KiB (a line is 64 KiB at most), `out_limit` 64 KiB as
  now. A dropped line is `write` saying false, counted and said (`!dropped`) as now.
- `watch_sockets` goes. Stdin's session and its watch are unchanged.
- The port is logged when the listen completes, at the first pump, not in `init`.
- With no `--cli-port`: no request, no thread.
- `module.lua` gains `net`: every program with a CLI links `net` and `idna` (13.8 KB of
  code for `idna`, measured in slice 1) and no table.

### asset_live and goldberg (W4)

After the CLI, and only if it moved. asset_live's connect becomes `net_connect` to
`127.0.0.1` and its watched waker goes. goldberg's `host.listen` is `net_listen`, with
the port file written when it completes. The D-Bus client and `tool`'s straight-line
calls do not move: they are why `NetSocket` stays public.

### sockit2m (W5)

- `stream bulk`, `stream lines`: the socket scenarios on streams, beside the polled
  ones. What a tick moves is still its queues' limits times the tick rate; what should
  change is the frame's cost. Frame p99 and worst, **and the main thread's time and
  system calls in the network's calls**, are the numbers.
- `stream splice`: the echo server is `splice(c, c)`. Throughput against direct mode's.
- `stream conns`: 16, 256 and 1,024 open and one busy, the thread's time a pass.
- `stream connect`: connects a second.
- `--compare` prints the polled and the stream rows together.

## Out of scope

- **TLS** (slice 3) and **HTTP** (slice 4).
- **Streams over anything but `net`'s sockets**: files, a child's pipes, splice across
  two backends.
- **`IoTasks` rewritten as a provider.**
- **Datagrams on the queue**; **Unix-domain sockets on the queue**.
- **Reachability, proxies, WebSocket, the wire log, a lookup cache.**
- **More than one net thread.**
- **The I/O queue's own main-thread work** (the ring's submit, the mounts' watch): as
  it is.
- **macOS, iOS and Android**: the catch-up, as slice 1's.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| Q1 | `io_provider.h`: a provider's requests complete, cancel and drain as a task's; their own count in the pool; `IoCompletion::made`; every existing `IoQueue` test unchanged | P0 |
| Q2 | Streams: `read`, `write`, `room`, `shut_write`, `close`, `stream_info`; bounded both ways; `NetSocket`'s contract; one writer and one reader a queue with no lock | P0 |
| M1 | The main thread's part is the table's and no more: no system call but the wake, at most one wake a sleep, no allocation on `read` or `write`, a pump proportional to completions; counted in dev and debug and shown in `/net/stats` | P0 |
| N12 | `net_wait_many`; `net_wait` a call of it; measured at 16, 256 and 1,024 | P0 |
| N13 | Module `net`; a provider on the platform's queue; the thread started at the first request; `Inline`; `net_attach` for a tool's queue | P0 |
| N15 | `net_lookup`: `idna` on the thread, cancellable, 4 at once; `net_lookup_start` in the platform, `net_lookup_now` a call of it | P0 |
| N16 | `net_connect` by name: one deadline, RFC 8305's race, a failure that names every address; `net_connect_now(host, ...)` giving a `NetStream` | P0 |
| N17 | A connection is a stream; `net_conn_info`; a description that names the peer | P0 |
| N18 | `net_listen`: connections as completions, bounded; a backlog on `NetListener::open` | P0 |
| N20 | The scripted peer, the faults, the seams, the soak, the test's own stream backend | P0 |
| N21 | `/net`; counters | P1 |
| N19 | `splice` | P1 |
| N22 | A stream as an `Alertable` source | P1 |
| W3 | The CLI's cost on the queue measured; then, within Decided 8's numbers, the CLI on it with every test passing (the move withdrawn: Decided 12) | P0, P1 |
| W4 | asset_live and goldberg on the queue (withdrawn: Decided 12) | P2 |
| W5 | sockit2m's stream scenarios and their numbers | P1 |
| W1 | Every game's demo hashes and render-gate's pictures as they were | P0 |
| R14 | Module pages and quick references change with their headers (platform's, cli's; a new page for `net`); `docs/tasks.md` gains its lines; `docs/design/net.md` is brought in line with Decided below; `tools/doccheck.sh` reports nothing new | P0 |

## Milestones

1. **The seam and the stream** (Q1, Q2, N12): in `platform` alone, with no `net`. A
   provider and a stream backend written in the tests prove both. Every existing I/O
   test passes untouched. `net_wait_many`.
2. **The thread and lookups** (N13, N15, M1's counters): the module, the provider, the
   thread, `Inline`, the seam for a lookup's answer.
3. **Connections** (N17, N16 by address, N20's peer): connect to an address, the
   stream's two ends on the thread, backpressure, half-close, close.
4. **Connect by name** (N16): the race, the deadline, the log line, the blocking twin.
5. **Listeners, splice, alerts** (N18, N19, N22); then the soak, which wants all of it.
6. **Visible and measured** (N21, W5, M1, W3's table). The numbers decide milestone 7
   (Decided 8): within them, go on; outside, **stop for review**.
7. **The CLI moves** (W3). Not built: Decided 12.
8. **asset_live and goldberg move** (W4). Not built: Decided 12.

**Verification.** `kormake test` on linux-debug, linux-dev and linux-ship after every
milestone, every suite (`ninja -k 0`). `platform`, `net` and `cli` under `--sanitize
address,undefined` and under `--sanitize thread` after every milestone from the first:
this slice is a thread and lock-free queues. The soak ten minutes under each after
milestone 5 and again after 7. `--no-unity` in all three configurations.
`tools/determinism-check.sh` and `tools/render-gate.sh linux` after milestone 1 (it
changes `io.cc`, which every game links) and after 7 and 8.

By hand, once, into Status: a connect by name to a real host of both families; the
same with IPv6 routed to nowhere, to see the quarter second; `strace -f -c` of a
streaming run, the main thread's calls; `nc` and `nc -N` against a CLI on the queue
over both loopback addresses; goldberg's watch and a dev build reloading through it.

The Win32 half of `net_wait_many` is written and not built. Nothing else in this slice
has an OS half of its own.

## Decided

Dec 3, 2026, at review. The first three in the first pass, the rest in the second.

1. **One queue.** No `NetQueue`: `IoQueue` is the abstraction, and the network is a
   provider under it. The design's "a thread per queue" becomes "a net thread on the
   queue".
2. **A stream is the queue's, not `net`'s.** The holder of a handle does not care
   whether a socket, a TLS session or a pipe is behind it.
3. **Nothing on the main thread that does not have to be there.** [The main
   thread](#the-main-thread) is the list, and M1 holds the slice to it.
4. **`net_connect_now(host, ...)` gives a blocking stream**, `NetStream`, not a
   `NetSocket`: TLS goes behind it in slice 3 with no signature changed. The draft had
   a `NetSocket`.
5. **A queued lookup's `getaddrinfo` runs on a helper thread of the platform's**,
   through a `net_lookup_start` that does not wait. Not a lane on the task workers, as
   the design had it: the platform starts no workers unless asked, and a lookup would
   have held a worker and a helper both.
6. **How a stream's queues are allocated is measured, then decided**: whole at their
   limits, or the inbound one in steps. By the net thread either way.
7. **`net_listen` is a request.** The bind is off the main thread and the port is known
   a pump later; the CLI's log line and goldberg's port file wait for the completion.
8. **The CLI moves if the numbers hold**: no more than 40 KB in ship, no thread without
   `--cli-port`, no more idle wakeups, a round trip no worse than a tick, less
   main-thread time with a session streaming. Otherwise back to review.
9. **The scripted peer is a public header of `net`'s** that only tests include.
10. **`drain(owner)` closes the owner's streams and listeners**, through the provider's
    `owner_gone`. An owner that drains is going away.
11. **A Windows catch-up comes before slice 3.** After this slice two slices of Win32
    code are written and never compiled, and SChannel cannot be written blind.

Dec 6, 2026, by the owner, on milestone 6's numbers:

12. **The CLI and `asset_live` stay on `NetSocket`.** The lighter weight wins: on the
    queue, `hello` ship grew 71,818 bytes against Decided 8's 40 KB, even with the
    scripted peer out of the library, and a line's round trip within one program took two
    ticks. Milestones 7 and 8 are not built, and the `cli-on-net` branch is not merged.
    goldberg's move was to follow the CLI's (W4: "only if it moved"), so goldberg stays
    polled too. What the move would have bought goes with it: the CLI's sessions in
    `/net`, and a devkit's CLI behind TLS with nothing new in `cli`. Either, if wanted, is
    now work in `cli` on its own socket. (IPv6 is not lost: `NetListener` has listened on
    both families since Net Slice 1.)

## Status

**Milestone 1, the seam and the stream (Q1, Q2, N12): built on Linux, Dec 3.**

- `korvid/platform/io_provider.h`: `IoProvider`, `io_provider_add`, `io_provider_remove`
  (not in the draft: `net_detach` needs it; what is still out completes Cancelled),
  `io_provider_begin`, `io_provider_complete`, `io_provider_wake` (set_wake's function,
  read under a lock of its own so a provider's thread sees the pair together). An entry
  carries its provider's id; `cancel` asks the provider; `drain` closes the owner's
  streams and calls each provider's `owner_gone` whether or not a request is out.
- **The pool**: reserved at init for `max_in_flight` and 8 providers of at most 4,096
  requests each (address space, committed as used), and held to each share by count:
  the queue's own requests by `max_in_flight` as before, a provider's by its `requests`,
  completed and unreaped included. `capacity()` is the sum.
- **Streams**: one block a stream (both rings whole at their limits, Decided 6 still to
  be measured), shared by refcount between the holder's handle and the backend. Each
  ring's positions only grow; a side that waits raises a flag and looks once more, and
  the other side pokes only when it sees the flag: a write is a copy, a load, a store and
  a load; a read the same. A backend's poke never runs after it released the stream.
  `IoQueue::close` makes the handle stale at once; the memory goes with whichever side is
  last.
- `net_wait_many` on POSIX (`poll`, the items past 64 from a block of their own) and,
  written and not built, Win32 (`WSAPoll`; the waker does not open there, as before).
  `net_wait` is a call of it.
- Tests (`io_provider_test.cc`): a provider on its own thread whose requests complete
  onto owners' lists, refuse past its count without refusing reads, cancel, drain and
  are cancelled by `io_provider_remove`; a dropped completion's stream released; 64 MB
  each way through 4 KiB and 16 KiB queues in random pieces, every byte checked, neither
  queue past its limit (`in_high`, `out_high`), refusals counted; a failure read at once;
  `net_wait_many` over three sockets, a waker and 200 items. Every existing test
  unchanged. `platform_tests` clean under `--sanitize thread` and
  `--sanitize address,undefined`.
- Verified: every suite on linux-debug, linux-dev and linux-ship (`ninja -k 0`);
  `--no-unity` in all three; `tools/determinism-check.sh` ok (rocks in every
  configuration, arcfire's recordings); `tools/render-gate.sh linux`: the gallery within
  tolerance, sort checks and arcfire's demo clean. Its one failed line is the missing
  baseline (`--baseline` at main was not run before the slice); no shader changed.

**Milestone 2, the thread and lookups (N13, N15, M1's counters): built on Linux, Dec 3.**

- **`modules/net`**, `deps = { "core", "platform", "idna" }`, header `korvid/net/net.h`:
  the engine module attaches to the platform's queue at startup and does nothing else;
  `net_attach`, `net_detach`, `net_attached` for a tool's queue. No thread until the first
  request (`NetStats::thread` says so, and the test checks it before and after).
- **The thread** sleeps in `net_wait_many` on its `NetWaker` and the nearest deadline. The
  main thread pushes onto an inbox under a lock; the thread posts onto an outbox under
  the same lock; the pump reads an atomic count first and takes no lock when it is 0. The
  thread says it is going to sleep, then looks at a `work` counter once more; the main
  thread and a lookup's helper add to `work` and wake it only if it said so. In the test,
  19 wakes from the main thread over 24 sleeps: never more than one a sleep.
- **A blocking call on the thread warns**: `io_warn_blocking_on_thread(name)` and
  `io_blocking_meant(on)`, new in `platform` (io.h), mark a thread as one that must not
  block, paced loop or not; the thread's own sleep is meant. Tested by a seam that makes a
  blocking call on it.
- **Lookups** (`net_lookup`, `net_lookup_result`): `idna` on the thread (a literal skips it,
  since an IPv6 literal is not a name), a refusal Failed with `idna`'s error and its words
  in the log; a literal and `localhost` answered by the platform without a resolver or the
  test's seam; at most 4 at once, the rest started highest priority first; cancel,
  deadline (`Err::TimedOut`), drain. The answer is a `NetAddrs` in the completion's bytes,
  allocated by the thread from the request's allocator.
- **`net_lookup_start`, `net_lookup_take`, `net_lookup_cancel`** in `platform` (Decided 5):
  the helper calls `done(user)` under its lock, so a cancel that returned has seen to it
  that `done` is never called. `net_lookup_now` is a call of it, its checks and log lines
  as they were; every existing lookup test passes unchanged, and one more tests the three
  directly. Windows: `GetAddrInfoExW` with its event waited on by the thread pool
  (`RegisterWaitForSingleObject`), written and not built.
- **The seam for tests** (N20's first part): `net_set_seams` with an `answer` called on the
  net thread with the ASCII name, which may hold its answer back.
- **Counters** (`net_stats`): passes, sleeps, time busy, the main thread's wakes, lookups
  by outcome, waiting and running. `/net/stats` shows them in milestone 6.
- **Measured** by the test, on this machine: a lookup answered after 0.3 s completes at
  0.302 s while the longest pump meanwhile is 3 µs on the thread (8 µs Inline).
  `example.com` through the OS's resolver: 4 addresses, the first IPv6.
- **Docs**: `modules/net/README.md`; platform's page for the lookup and the blocking
  warning; `docs/tasks.md`; `docs/design/net.md` brought in line with Decided 1 to 3 and 5
  (no `NetQueue`; a connection is the queue's stream).
- Verified: every suite on linux-debug, linux-dev and linux-ship; `--no-unity` in all
  three; `net_tests` and `platform_tests` clean under `--sanitize thread` and
  `--sanitize address,undefined`; `net_tests` eight times in a row.

**Milestone 3, connections (N17, N16 by address, N20's peer): built on Linux, Dec 3.**

- **`net_connect`** to an address (`to`, or a literal `host`; a name is refused with a log
  line until milestone 4), `NetConnectRequest` as drafted; `net_conn_info`,
  `net_set_nodelay` (a command to the thread: the main thread makes no system call for
  it). The completion's `made` is a stream adopted at the pump as the request's owner's,
  so `drain(owner)` closes it.
- **The two ends on the thread** (`conn.cc`): a connection is served when the last wait
  found its socket ready or the holder poked it, so an idle one costs nothing a pass but
  its item in `net_wait_many`. It receives straight into the inbound ring
  (`io_stream_in_span`, `io_stream_in_commit`, new in `io_provider.h`) and sends straight
  from the outbound one with `NetSocket::send_some` (new: one send past the socket's own
  queue). At `in_limit` it stops reading and leaves POLLIN out of the wait until a read
  makes room. The loop is woken when the first bytes land in an empty inbound queue, at
  the end, or at a failure: once a pass.
- **The ends**: a peer's half-close is the stream's end and the stream still takes
  writes; `shut_write` is sent once what was queued is; both ends said, the socket is
  closed and the stream stays the holder's until it closes. A failure is the stream's
  error (`Err::Reset` for a reset). `close` hands what is queued to the thread, which
  sends it for 5 seconds at most, then closes and releases.
- **The scripted peer**, `korvid/net_peer/peer.h` (Decided 9): expect, send (in pieces, or cut
  at a point), source and sink of a pattern, echo, wait, shut, close, reset, expect the
  end; faults `accept_after`, `cut_after`, `reset`, `never_reads`;
  `net_peer_every_split`. `NetSocket::close_reset` is new in `platform` for it. It is in
  the module's library, not a test's, so the TLS and HTTP slices' tests can use it;
  whether its code reaches a ship binary that links `net` is milestone 6's to measure.
- **Tests** (`conn_test.cc`, thread and Inline): an echo to the peer on `127.0.0.1` and
  `::1`, the handle's description (`platform.stream#0:1 net 127.0.0.1:33535`); 64 MB in
  and 64 MB out through 64 KiB queues, every byte checked, `in_high` and `out_high` within
  the limits; a peer that never reads stops the sender at `out_limit` with every refusal
  counted and `bytes_out + out_queued` equal to what was taken; a tick that does not read
  for half a second holds the queue at `in_limit` and the peer at 2.7 MB of 16 (the
  kernel's buffers), then all 16 MB arrive in order; the half-close answered; a reset; a
  close with 1 MB queued, all of it received; refused, deadline (192.0.2.1 at 0.3 s),
  cancel, drain; a two-line reply in each of its 17 splits and a byte at a time.
- **Measured** by the test on this machine, through 64 KiB queues: 64 MB in at about
  1.1 GB/s and out at about 450 MB/s on the thread; 290 and 330 MB/s Inline.
- Clean under `--sanitize thread` and `--sanitize address,undefined` (UBSan found a
  `memcpy` of an empty script from null, fixed). Every suite on linux-debug, linux-dev
  and linux-ship; `--no-unity` in all three.

**Milestone 4, connect by name (N16): built on Linux, Dec 3.**

- **`net_connect` by name**: `idna` on the thread (a literal skips it), the lookup on the
  platform's helper or the test's seam, then the race (`race.cc`, a `NetRace` the thread
  and the blocking twin share): interleaved by family, IPv6 first, the first attempt at
  once, another every 250 ms while the earlier ones are silent, the next at once after an
  outright failure, the first up wins and the rest are closed; 8 addresses at most. One
  deadline for all of it. A failure is one log line naming each address and what it said,
  and the completion's error is the last attempt's, `Err::TimedOut`, or the lookup's.
  A cancel closes every attempt. A connect's lookup does not take one of `net_lookup`'s
  4 slots.
- **`NetStream` and `net_connect_now(host, port, ...)`** (Decided 4), in `net` since `idna`
  is: the same name conversion, `net_lookup_now` and the race on the caller's thread,
  waiting in `net_wait_many`. `NetStream` holds a `NetSocket` and forwards its blocking
  calls.
- **The seam for attempts** (N20): `NetSeams::attempt`, asked before each connect of a
  race: silent, or failing after a time.
- **Tests** (`name_test.cc`, thread and Inline): `localhost` with both families listening
  reaches `::1`; with only `127.0.0.1` listening it reaches it in 1 to 2 ms (the refusal
  at `::1` starts the next at once); `::1` silent, `127.0.0.1` wins after 0.252 s; both
  silent, `Err::TimedOut` at 0.60 s with the line
  `connect to both.test:9: timed out ([::1]:9 no answer, 127.0.0.1:9 no answer; after 0.60 s)`;
  a cancel during the race; refused at both (`Err::Refused`), no such name, a name `idna`
  refuses. The blocking twin: an echo over `localhost`, the end, refusals.
- **By hand**: `KV_NET_LIVE=1 net_tests` connects to `example.com:80` by name on the queue:
  `[2606:4700:10::ac42:93f3]:80`, the lookup 1 ms, the connect 24 ms. The case of IPv6
  routed to nowhere, to see the quarter second on a real network, is not done: it needs a
  blackhole route, which this machine's user cannot add; the seam's case stands for it.
- Clean under both sanitizers; every suite on linux-debug, linux-dev and linux-ship;
  `--no-unity` in all three.

**Milestone 5, first part: listeners and alerts (N18, N22): built on Linux, Dec 3.**

- **`net_listen`** as drafted (Decided 7): bound on the thread, its completion's `made` a
  `net.listener` handle; `Err::AddrInUse` at the completion. Each accepted connection is
  a connection of `conn.cc`'s, up at once with its stream, posted as an arrival; the pump
  begins a request for it and completes it onto the listener's owner's list, `user` the
  listener's. A listener the thread is done with is freed by the pump after any arrival
  posted before it, so the pump never reads a listener freed under it.
- **Bounded**: the provider learns when a completion of its own is taken through a new
  `IoProvider::taken` (called as a reap, a take or a drain's drop destroys the entry),
  which `net` turns into the listener's count of arrivals not yet taken; at `waiting` the
  thread leaves its sockets out of the wait. `NetListener::backlog` (8 as before) is new
  in `platform`, set before `open`.
- **`net_close_listener`**, `net_listener_info`; `drain(owner)` closes the owner's listeners
  through `owner_gone` (Decided 10).
- **Alerts** (N22): `Alertable::source` may be a stream; the alerts system asks
  `io_stream_unread` (bytes, or an end or failure not yet read: one look at the ring) and
  does not hand it to the OS's watch. The `net` engine module states the platform queue's
  wake at startup, so the thread's wake reaches a loop asleep in `platform_wait`.
- **Tests**: `listen_test.cc` (thread and Inline): the listener's completion and port, its
  description (`net.listener#0:1 IPv4 and IPv6 port 37259, 0 accepted, 0 waiting`), a port
  in use, a connection from each family, a reply both ways, `waiting` 2 holding five
  connects at two until one is taken, close, drain. `engine_test.cc`: the module in an
  engine with no thread until a request; a stream's entity alerted as a level, the end
  alerted until read, nothing after close; a loop asleep 0.299 s until the thread's wake.
- **Found**: an engine with the platform module and any module whose ktable has an
  `Alertable` and a handler of `Alerted` leaves 3 allocations (160 bytes) at
  `mem_shutdown`, with or without `net`. It is older than this slice (`platform_tests`
  never calls `mem_shutdown`, so its own alert test never showed it); `net_tests` reports
  it and passes. Not chased here.
- Clean under both sanitizers; every suite on linux-debug, linux-dev and linux-ship;
  `--no-unity` in all three.

**Milestone 5, second part: splice and the soak (N19, N20): built on Linux, Dec 3.**

- **`IoQueue::splice(IoSpliceRequest)`** in `platform`, routed to the backend through a new
  `IoStreamOps::splice`: both streams must be one backend's. While it runs the backend is
  `from`'s reader and `to`'s writer (`io_stream_splice_move`), and the holder's read of
  `from` says 0 and its write to `to` false; every holder read of a ring position the
  backend may now write became an atomic load. At `from`'s end, `to` is shut
  (`shut_after`) and the request completes with `written`. A cancel, or the holder closing
  either, ends it Cancelled; a failure of either ends it Failed.
- **Found and fixed while testing**: the thread's splice loop stopped when a move found
  `to` full, though the send after it might empty `to`; then `from` stayed full and paused
  and nothing woke either (1 run in 5 hung with 4 to 6 MB of 8 relayed). It goes on while
  either side moves now: 30 runs of 30.
- **Tests** (`splice_test.cc`, thread and Inline): `splice(c, c)` echoes 256 KiB and shuts;
  `splice(a, b)` relays 8 MB, every byte checked at b's peer, with a second splice of
  either refused; a cancel mid-way, after which the holder reads again. 8 MB relayed in
  5 to 7 ms on the thread (1.1 to 1.6 GB/s), 80 ms Inline.
- **The soak** (`soak_test.cc`, `KV_FUZZ_SECONDS`, seed printed, `KV_FUZZ_SEED`): random
  peers (echo, source, sink, deaf; cut, reset, slow to accept) against random connects by
  address and by name, writes, reads, shuts, closes, cancels and drains, the thread then
  Inline. Ten minutes under each sanitizer: under `thread`, 13,963 connects, 1.96 GB read
  and every byte checked, 4,313 cancels, 9,669 closes, 3,488 drains, nothing wrong; under
  `address,undefined`, 14,091 connects, 1.97 GB, nothing wrong. (Connects and completions
  seen differ by the few a drain dropped, which is what drain does.) Listeners and splice
  are not in it yet.
- **Not explained**: in the full run before this commit, one `asset_tests` check failed
  once on linux-dev, with every suite running in parallel and another session's tests on
  the machine; its line was not kept. 50 runs after, alone and under load, all passed.
  `asset` links `platform`, whose queue this slice changed, so it is noted here.
- Clean under both sanitizers; every other suite on linux-debug, linux-dev and
  linux-ship; `--no-unity` in all three.

**Renamed, Dec 3, at the owner's word**: `idna_to_ascii` is `idna_from_utf8` and
`idna_to_unicode` is `idna_to_utf8`, in the code and every living document. The function
takes a name as UTF-8 and gives its IDNA form; the old name said only what the common
case gives back. [Net Slice 1](Net-Slice-1-PRD.md) keeps the names it was built with.

**Milestone 6, visible and measured (N21, W5, M1, N12, W3's table): built on Linux, Dec 3.
The numbers send milestone 7 back to review.**

- **`/net`** (N21), the `net` module's mount: `conns/`, `listeners/`, `requests/`, `stats`, as
  drafted, nothing writable. The main thread keeps records of what it asked and was
  handed (with `mem_owner()` for "opened by"), the rest are the thread's atomics. `stats`
  has M1's counters: the thread's passes, sleeps and time, the main thread's wakes of it,
  its pumps and how many of them took the lock. Tested in `engine_test.cc`.
- **The engine module** has `korvid/net/module.h` (an engine module's generated list wants
  it) and attaches with 1,024 requests out at once, since 64 refused 256 connects.
- **sockit2m** (W5): `StreamJob` in `src/stream.cc`; `stream bulk`, `stream lines`, `stream
  splice`, `stream conns 16/256/1024`, `stream connect`; `--compare` prints them beside the
  polled rows; `--only NAME` runs one scenario. Both jobs time only the network's own calls
  on the main thread (the pattern's making and checking left out), per tick in engine mode.
  Its README has the numbers; the ones that matter here, engine mode at 60 Hz:

  | | polled sockets | streams |
  |---|---|---|
  | bulk, each way | 120 MB/s | 331 MB/s |
  | main thread in the network's calls | 1.2 ms a tick for 2 MB | 1.6 ms a tick for 5.5 MB |
  | a line's round trip, client and echo in one tick | 16.6 ms (one tick) | 32.3 ms (two ticks) |
  | main thread's socket calls, 2 s of bulk (`strace -f`) | 10,488 `recvfrom`, 1,904 `sendto` | none: 130 eventfd writes (wakes), else files and logs |

- **N12**: the net thread's time a pass with one connection busy: 12, 46 and 94 µs at 16,
  256 and 1,024 open (engine mode). 256 idle connections do show in it: by the PRD's own
  rule `epoll` (and `kqueue`) is the answer, and is not built here.
- **Decided 6** (how a stream's queues are allocated) has its measurement: whole at their
  limits, 15 idle CLI sessions hold 2.8 MB, all of it resident, against 8 KB polled. The
  inbound queue in steps, as it fills, is the better choice for sessions that mostly
  wait. Not changed yet: it is the review's to decide. Also seen: 1 MB queues each way
  for `stream connect`'s accepted streams cost a `munmap` of 110 µs a connection.
- **W3, measured on a branch** (`cli-on-net`, not merged, as the PRD says): `cli` on `net`,
  sessions on streams, the listener a request whose port is logged at its completion, a
  `cat` frame past the stream's room held in the session and sent as room comes. Every
  `cli_tests` check passes on it (the tests now list `net_module` and pump the queue).
  The table, `hello` dev and ship on this laptop, the parent commit against the branch:

  | what | cli as it is | cli on net | Decided 8 |
  |---|---|---|---|
  | `hello` ship, text and data | 1,469,589 and 27,992 | 1,548,687 and 28,384 | **+79,490 bytes: missed (40 KB)** |
  | threads, no `--cli-port` | 28 | 28, and a kernel io_uring worker (`iou-wrk`) the parent run did not show; no net thread | held |
  | threads, `--cli-port` and a session | 28 | 30: the net thread, and `iou-wrk` | |
  | wakeups, one quiet session (whole process, context switches/s) | 123 | 123 | held, but `hello` draws every frame: it is not asleep, so this says little; a tool that sleeps would |
  | a line's round trip, a client outside the program (`pwd`, median and p90) | 16.66, 16.76 ms | 16.74, 17.27 ms | held |
  | a line's round trip, sockit2m (client and echo in one tick) | one tick | two ticks | missed by this measure: the second tick is the echo's hop through the thread when both ends are ticked |
  | memory, 15 idle sessions (16 with stdin) | +8 KB | +2,800 KB resident | (no number agreed) |
  | main thread CPU, 15 quiet sessions | 1.2% | 1.2% | |
  | main thread CPU, one session streaming `help` | 76.2% for 602 answers/s | 2.2% for 1,114 answers/s | held: far less |
  | main thread's socket calls, 4 s of one session streaming | 1,082 `accept4`, 483 `recvfrom`, 257 `sendto` | no `accept4` or `recvfrom`; 16 `sendto`, the platform's own (also in the other column) | |

  Of the 79 KB, about 65 KB is whole new symbols: the thread's pass, pump and provider
  about 22 KB, connections 12.5 KB, `idna` 9 KB, listeners 7 KB, the scripted test peer
  about 5 KB (in the library, so linked though no program uses it), the race 3 KB, `/net`
  2.6 KB, lookups 2.4 KB, splice 1.9 KB. The parent itself is 15 KB larger than the PRD's
  1,454,109: what milestones 1 and 2 added to `platform` (the provider seam, streams,
  `net_lookup_start`), which every program links.
- **So milestone 7 does not go ahead** (and, from Decided 12, will not): the ship build
  grows by about twice what was agreed, and the sockit2m round trip is two ticks. What
  could change the first: the peer out of the library (a module of its own, or test
  sources), the CLI's `net` without lookups, connect, race and splice (it only listens),
  or a dead-code pass in ship builds: kormake does none today (no `-ffunction-sections` or
  `--gc-sections` in linux-ship's `build.ninja`), and with a module built as one unity
  object, whatever is linked of it is all of it. Back to review with this table.
- Verified: every suite on linux-debug, linux-dev and linux-ship; `--no-unity` in all three;
  `net_tests` and `platform_tests` clean under both sanitizers; sockit2m builds in all
  three and its debug `--quick` run is clean.
- **Not explained**: in the first run of this milestone's verification, `goldberg_tests`
  crashed once on linux-dev (exit 139), with the branch's build running on the same
  machine. Thirteen runs after, three of them under load, passed, and so did
  `kormake test` of goldberg under `--sanitize thread` and `address,undefined`. With the
  `asset_tests` failure in milestone 5's run, that is two one-off failures in programs
  that use the platform's queue, in full runs under load. And in this milestone's second
  run, `asset_tests` failed one check once more, on linux-ship (the line was filtered out
  of the run's log). Three full ship runs after, every suite rerun together, passed, as
  did 40 runs alone, 48 eight at a time and 8 beside 20 busy loops. `asset`'s reload
  and font tests wait about two seconds for an asset to settle, a bound a loaded machine
  could miss; that is a guess, not a finding. Three one-off failures in full runs, none
  reproduced: worth a run of `asset_tests` and `goldberg_tests` for hours before the
  slice is merged.

**After milestone 6: the queues grow (Decided 6, decided Dec 3 by the owner).**

- A stream's queues start at 4 KiB (or their limit, if less) and double as they fill, up
  to their limits, both ways. The inbound one is grown by its writer, the backend: what is
  queued is copied into the bigger buffer at the same positions and the buffer swapped in;
  the holder's read counts itself in and out of a buffer, and one swapped out is freed by
  the backend once no read can be in it. The outbound one's writer is the holder, which may
  not allocate (M1): the backend puts a bigger buffer on offer while the holder writes
  (`io_stream_tend`, which the backend calls as it serves the stream), and a write that
  does not fit takes the offer, copies what is queued, and leaves the old buffer for the
  backend to free. A refused write says what it needed, and the next offer holds it.
  `IoStreamInfo` gains `in_cap` and `out_cap`.
- **What changes for a holder**: a write past `room()` that the limit would have taken is
  refused while the queue grows, and asks for what it needed; it goes once the backend has
  offered it, a moment later. `room()` is still what fits now, so a write within it is
  never refused; short of the limit it asks for the whole limit, once. Two first tries
  were wrong, and sockit2m showed it: with `room()` counting only what was held and on
  offer, `stream bulk` (which waits for a 64 KiB chunk's room) never wrote, never asked,
  and moved nothing; with `room()` counting up to the limit, the echo that reads what
  `room()` says fits and writes it back had writes refused, and dropped bytes (sockit2m's
  data errors). Shrinking an idle queue back is not built.
- **Found while testing it**, under `--sanitize thread`: the backend could read the
  outbound queue's size just as the holder took the last offer, and offer one no bigger
  than what the queue had become. That offer stood in the way of any other and was
  refused by every write: the queue stopped growing at 32 KiB with writes refused for ever.
  An offer no bigger than the queue, or short of what was asked, is now taken back.
- **Found while measuring it**: with the buffers separate blocks, their bytes started 8
  bytes past a 16-byte boundary, and sockit2m's `stream splice` fell from 490 MB/s to
  170 (stream bulk from 320 to 250): the copies in and out of a queue ran at a third of
  their speed. A buffer's bytes now start on a cache line (a 64-byte header, allocated
  64-aligned), and the rows are back: engine mode bulk 297 to 312 MB/s, splice 491 to
  503, lines 166,571 a second; direct mode as at milestone 6. Found by an A/B of the two
  binaries run in turn, after experiments ruled out the growth itself (every queue
  started at its limit), the read's count and `room()`.
- **The memory line again**, `hello` dev on the `cli-on-net` branch with this applied:
  15 idle sessions add 280 KB resident (288 KB once a buffer's bytes start on a cache
  line, below), against 2,800 KB with whole queues and 8 KB for the polled CLI. The other rows held: a line's round trip 16.49 ms median, 17.43 p90; the
  main thread at 0.8% with 15 quiet sessions and 1.8% with one streaming (1,086 answers a
  second); 30 threads with `--cli-port` and a session.
- Tested: the 64 MB each way stream test again with 1 MiB limits and a holder that often
  stops reading, both queues growing as the two threads use them (to 1 MiB in, 256 KiB to
  1 MiB out across runs), every byte checked; a 1 MB write into a fresh connection refused
  once and taken a moment later. Clean under both sanitizers.

**The peer out of the library, and what this machine can carry (Dec 4).**

- The scripted peer is a module of its own, `net_peer`, named only in `net`'s `test_deps`;
  its header is `korvid/net_peer/peer.h`. `hello` ship, the parent against `cli-on-net`
  rebased on it: text 1,472,085 against 1,543,511, data 27,992 against 28,384. **+71,818
  bytes: still missed (40 KB).** The peer was 5.2 KB of it; the parent is 2.5 KB larger
  than at milestone 6, what the growing queues added to `platform`.
- **The ceiling**, raw loopback TCP in C on this laptop (Ryzen 7 7840U, 16 threads; no
  Korvid; 2 s runs, ±20% between runs): one direction, a writer and a reader thread each,
  1.5 GB/s with 64 KB calls and 2.2 GB/s with 256 KB on one connection, 22 to 25 GB/s
  over 8. The echo sockit2m runs (client sends and reads back, server echoes), a thread
  for each end and direction: 1.1 GB/s each way on one connection, 8.3 GB/s on 8. **The
  same echo on one thread with `poll`**, which is the net thread's case, since it makes
  every socket call for both ends: 3.1 GB/s each way on one connection (64 KB calls) and
  2.5 GB/s on 8; four kernel copies a byte each way, the thread's whole time.
- **`stream bulk` direct**, ship: 759 MB/s each way on one connection, 687 on 8 (the
  README's 744 was dev; dev and ship agree). What bounds it is sockit2m's own work, not
  `net`: the main thread is busy the whole run (226,075 pumps of 13.2 us in 3 s) and
  spends 0.002 ms a pump in the queue's calls; the rest is making the pattern a byte at a
  time and checking it a byte at a time (`receive`'s loop breaks at the first wrong byte,
  so it is not vectorized). With both turned off for a run (not committed): 2,745 MB/s
  each way on one connection, 90% of the one-thread ceiling, and 1,324 on 8, 54%.
- **The 8-connection gap is the queues' size.** 1 MB each way for 16 streams is 32 MB of
  rings that every byte passes through twice, past the 16 MB L3. With 256 KB queues: 2,427
  MB/s on 2 connections and 2,342 on 8, about 95% of the ceiling; 128 KB is 2,213 and
  2,009, 1 MB 1,738 and 1,427. Nothing changed for it: sockit2m's 1 MB is the polled
  sockets' `out_limit`, kept so the rows compare, and a program sets its own limits.
- So `net` moves what one thread can, within a few percent, when its queues fit the cache.
  Past one thread's ceiling the answer is more threads, which the design leaves for later.
- **sockit2m fixed to match** (decided Dec 4 by the owner): the pattern is a 2 MB table
  (one period of it: the byte depends on the offset's low 21 bits), filled and checked 16
  bytes at a time, and the stream queues are 256 KB by default (`--queue KB`). Direct
  mode, dev, 8 connections: stream bulk 2,967 MB/s each way (ship 2,829 to 3,563 across
  runs; 1,940 with 1 MB queues), polled sockets 2,388,
  splice 1,927, every byte checked. Engine mode: stream bulk and splice 120 MB/s, the same
  as the polled sockets. The 331 and 510 of milestone 6 were the slow pattern's: filling
  a chunk took long enough that the net thread drained some of `unsent` while the client
  still wrote in the same tick, so the client wrote past its 256 KB flow mark. Now it
  reaches the mark in microseconds, and a tick moves the mark times eight times 60.
- Verified with the peer moved: every suite on linux-debug and linux-ship, `--no-unity` in
  all three, `net_tests` and `platform_tests` under both sanitizers, sockit2m in all three
  and its debug `--quick` clean. On linux-dev `platform_hid_tests` failed 2 of 337 checks
  in the full run and 1 in one of the next five runs alone; 52 runs after passed. Nothing
  on this branch touches it (it talks to the desktop's X server); noted, not chased.

**The Windows catch-up (Decided 11): built Dec 4, for net slices 1 and 2.**

Windows 11 (26200), MSVC 14.51, the development laptop. The Win32 halves of both slices
compiled for the first time; what they needed is below, and what Windows does differently
is in `docs/design/windows-port-notes.md` ("Sockets").

- **The wait is a completion port, and so is the waker** (the owner's call, Dec 4: the
  catch-up first built it as `select` with a loopback UDP socket for the wake, and said
  the port could wait for pipes). `NetWaker` is an I/O completion port; `wake()` posts a
  completion to it, so a wake is no socket and no port number. A wait given a waker
  sleeps in `ProcessSocketNotifications`, Winsock's documented way to have a socket's
  readiness arrive at a port as a completion. The seam stays poll's, the items stated
  afresh at each wait: a wait empties the port of what an earlier wait left, registers
  each item that wants something again (one-shot, level-triggered, keyed by the socket's
  number) and sleeps, all but the emptying in one call. Reading asks for `IN` and
  `HANGUP` (a peer's end is not `IN`), writing for `OUT`; an error answers either. An
  item that wants neither is not registered, so a reset on a paused connection is heard
  when it next wants something.
- **Windows 10 has no such call** (it came with Windows 11 and Server 2022), and keeps the
  wait the catch-up first built (the owner's call again, Dec 4: a thread by default, at
  the cost of a socket). There a waker is a UDP socket on 127.0.0.1 connected to its own
  port, and the wait is `select` with it in the read set: the net thread starts and
  sleeps as exactly as with the port. Which one a waker is is decided when it opens, by
  whether ws2_32 has the call. `KV_NET_WAIT=select` in the environment chooses `select`
  on Windows 11, and every suite was run that way; not run on a Windows 10 machine. The
  other way to a port there is the undocumented AFD poll that `select` itself is made
  of; not built.
- **A wait with no waker is still `select`**, over sets made to the count (Winsock's
  `fd_set` is a count and an array): the blocking twins and `connect_now` wait that way.
  A socket belongs to one port at a time, so a wait with no waker cannot borrow one. Not
  `WSAPoll` as first written: `WSAPoll` reports a socket whose peer has sent its end as
  hung up at once and for good, whatever was asked, so a connection still sending after
  its peer's end (slice 1's N4) would end every wait.
- **What the port did not simplify.** The socket watch (`wake_watch_win32.cc`) stays on
  `WSAPoll` with a socket of its own for its wake: it is engine slice 12's and must run
  on Windows 10, so a port there would be a second path, not a simpler one, and a socket
  it watched could then be in no waker's wait. The lookup's event and the file watch
  wait on things that are not sockets and already complete on the thread pool.
- **The lookup** (`GetAddrInfoExW`, overlapped, its event on the thread pool) worked as
  written. It had no place for a test's resolver, so no lookup test ran against it:
  `net_lookup_seam` now stands there too, on the thread pool, and a seamed lookup given
  up on is left behind and counted as POSIX's helper is. `net_lookup_test.cc` runs whole.
- **A port another socket holds alone** is `WSAEACCES` to a bind that asked to share, not
  `WSAEADDRINUSE`: both are `EADDRINUSE` now, as net.h says.
- **The socket watch's thread stopped** (`wake_watch_win32.cc`, from slice 12) when a
  watched socket was closed while it was in `WSAPoll`: the call fails whole with
  `WSAENOTSOCK`, where `poll` marks the one descriptor. It reads its list again. About
  one run of `platform_tests` in two showed it.
- **`SIO_UDP_CONNRESET`** is in `mswsock.h`. `__builtin_bswap32` in the D-Bus wire format
  (engine slice 14, compiled on every OS) is written out.
- **Tests.** `net_unix_test.cc`'s Windows half tests the waker and `net_wait` over a TCP
  pair, the peer's end included. `dbus_conn_test.cc` tests the refusal there. The name
  tests give a refusal 5 seconds (Windows takes about 2 to say so) and the race with
  nothing on `::1` 0.6 s (there `::1` has not answered when 127.0.0.1 is started, a
  quarter second in). `test_source_path` takes either separator: cl names an included
  header with backslashes, and the idna suites could not find their data files.
- **Verified** on windows-debug, windows-dev and windows-ship, with the port: `net_tests`
  395 checks, `cli_tests` 126, `platform_tests` 4,368 (4,354 in ship), all passing
  (`idna_tests` 81, `idna_small_tests` 26 and `idna_full_tests` 38 passed before the
  port and are not touched by it). `net_tests` and `platform_tests` six more times each
  in dev. `--no-unity` builds of `platform` and `net` in dev. sockit2m built in all
  three; `--quick --compare` in dev: every scenario, 0 errors, nothing live at exit. The
  same again with `KV_NET_WAIT=select`, Windows 10's wait: the three suites in all three
  configurations with the same results, `net_tests` four more times in dev, sockit2m
  `--quick --compare` in dev. `net wait many` gained the port's cases: a socket named a
  hundred times in one wait, and a socket closed unread whose number the next may get.
- **`io tree, a watched archive`** (engine slice 16) failed 3 checks on Windows through
  all of the above, and was not this work's: `MoveFileEx` will not replace a file that
  is open, and a mounted archive is. `io_rename` now asks by handle with POSIX semantics
  when it is refused (`docs/design/windows-port-notes.md`), and the suite passes whole.
- **By hand**: `KV_NET_LIVE=1 net_tests`: `example.com` through Windows' resolver, 4
  addresses in 0.031 s, the first IPv6, and a connect to it on port 80 over IPv6 in
  0.030 s.
- **sockit2m, dev, `--quick`, engine mode at 60 Hz**: sockets bulk 122 MB/s each way,
  stream bulk 118, stream splice 120 (the flow mark times eight times the tick rate, as
  on Linux), with `select` and with the port alike; direct: sockets bulk 213 MB/s, stream
  bulk 160, stream lines 1.6 million a second with `select`, and 1,061, 1,319 and 3.9
  million in a later run with the port. The polled sockets do not use the wait at all and
  rose as much, so the laptop differed between the runs and the two waits are not
  compared by these. Datagrams lose 33 at the start of a run in both modes, where Linux loses none:
  64 of 1,200 bytes out at once is more than Windows' default 64 KB receive buffer holds.
  One-second runs on a laptop: for the shape, not for the table.

**Left open on Windows.**

- `net_tests` ends with 3 allocations (160 bytes) live, from its engine test: a small map
  and two pointer arrays of the general allocator's. No other suite reports any, and
  sockit2m's engine mode ends with none. Not found.
- The first run raised the firewall's prompt (the tests open sockets to every interface),
  and one multicast send failed while it was up; not seen in the 14 runs after.
- A wait's time is rounded up to the system's tick: 50 ms asked is about 62 ms.
- The rest of the tree had not been built on Windows since before engine slice 14. It
  builds again (Dec 4): `kimc` stopped at one size conversion and was all that held the
  build back, and `kvbinlink` wanted MSVC's names for `S_ISREG`, `S_ISDIR` and
  `strtok_r` (it had never compiled there, so its revision stays). `kormake build` and
  `kormake test` at the root pass in debug, dev and ship, 44 suites. One goldberg test
  (`a watch with a small share`) ran 3,000 `cp`s from its converter's script, two minutes
  of starting processes on Windows against the minute a run is given: the script writes
  its outputs itself now, and the cook is 17 seconds.

**The macOS catch-up: built Dec 5, for net slices 1 to 4.**

macOS 27.2, Apple clang, the M3 Max. The posix halves built there for the first time with no
change to compile; three things Darwin does differently needed code, and are in
`docs/design/macos-port-notes.md` ("Sockets"): a `close()` waits for a thread polling the
socket, so the socket watch waits in `kevent` on Apple; `poll` tells one entry of a socket
named twice, so `net_wait_many` polls each socket once there; and `IP_ADD_MEMBERSHIP`
ignores an `ip_mreqn`'s index, so a group is joined with `MCAST_JOIN_GROUP`. Verified in
macos-dev: `platform_tests` 4,467 checks, `net_tests` 1,135, `http_tests` 1,155 (six runs
alone; one priority check failed twice under load, likely a race in the test itself,
`docs/flakes.md`), every other suite as it was; the three suites the same in macos-debug and
macos-ship (4,453 platform checks there). Every program builds for the iOS Simulator. Not run:
a device, sockit2m's numbers, a live lookup.
