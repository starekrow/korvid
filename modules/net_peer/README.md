# net_peer

For tests: a scripted peer ([Net Slice 2](../../docs/PRDs/Net-Slice-2-PRD.md), N20 and
Decided 9). A listener on both loopback addresses and a thread of its own that runs a
script against each connection it takes: expect these bytes, send these in pieces of this
size, wait, shut, close, reset. With faults: a delay before accepting, a cut after N bytes
either way, a reset in place of a close, a peer that never reads.

It is blocking and threaded, as a peer on another machine would be, and never touches a
queue: it is written on the platform's `NetSocket`, so it tests [net](../net/README.md)
without sharing its code. It is a module apart from `net` so that no program links it; a
module's tests name it in `test_deps`, as `net`'s do.

```cpp
NetPeerStep steps[] = {peer_expect("ping\n"), peer_send("pong\n", 1), peer_close()};
NetPeer p;
p.start(steps, 3);
// ... net_connect to p.at(NetFamily::V4) ...
KV_CHECK(c, p.finish(5.0));                  // the script ran to its end; p.why if not
```

## API

Header `korvid/net_peer/peer.h`:

| name | kind | what |
|---|---|---|
| `NetPeer` | record | `start(steps, count, faults, connections)`, `finish(seconds)` (true when the script ran to its end), `port()`, `at(family)`, `why`, `received`, `sent`, `taken`, `done` |
| `NetPeerStep`, `NetPeerOp` | record, enum | `Expect`, `Send` (in pieces, or cut at `split`), `Source` and `Sink` (`net_peer_pattern`), `Echo`, `Wait`, `Shut`, `Close`, `Reset`, `ExpectEnd` |
| `peer_expect`, `peer_send`, `peer_source`, `peer_sink`, `peer_echo`, `peer_wait`, `peer_shut`, `peer_close`, `peer_reset`, `peer_expect_end` | functions | the steps |
| `NetPeerFaults` | record | `accept_after`, `cut_after` (bytes either way), `reset` (in place of a close), `never_reads` |
| `net_peer_every_split(steps, count, at, bytes, run, user)`, `net_peer_pattern(at)` | functions | a script run once for each place `bytes` can be cut in two and once a byte at a time; the pattern's byte |

