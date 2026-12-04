# net

Connections on the I/O queue ([the networking design](../../docs/design/net.md),
[Net Slice 2](../../docs/PRDs/Net-Slice-2-PRD.md)). One thread, started at the first
request, does everything about the network that takes time; a program asks with a request
on the queue it already reaps for files and is answered by a completion on its owner's
list. So far: name lookups. Connections, listeners and splice come with the rest of the
slice.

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
| `NetStats`, `net_stats(q, &stats)` | record, function | `thread`, `passes`, `sleeps`, `busy_seconds`, `main_wakes`, `lookups`, `lookups_failed`, `lookups_cancelled`, `lookups_waiting`, `lookups_running`, `requests`, `completed` |
| `NetSeams` (`answer`, `user`), `net_set_seams(q, seams)` | record, function | tests: a lookup's answer given by the test, on the net thread, held back `*after` seconds |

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
