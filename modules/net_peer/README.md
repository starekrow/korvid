# net_peer

For tests: a scripted peer ([Net Slice 2](../../docs/PRDs/Net-Slice-2-PRD.md), N20 and
Decided 9). A listener on both loopback addresses and a thread of its own that runs a
script against each connection it takes: expect these bytes, send these in pieces of this
size, wait, shut, close, reset. With faults: a delay before accepting, a cut after N bytes
either way, a reset in place of a close, a peer that never reads.

**A relay** (net slice 3) stands between two ends of the engine's own, with its faults in
the middle: it accepts, connects on to `to`, and copies both ways, a half-close passed on,
cutting after `cut_after` bytes or inverting the byte at `flip_at`. It is how a TLS
handshake gets a fault in it: a recorded one cannot be replayed, since each side's random
differs every time.

It is blocking and threaded, as a peer on another machine would be, and its script never
touches a queue: it is written on the platform's `NetSocket`, so it tests [net](../net/README.md)
without sharing its code. It is a module apart from `net` so that no program links it; a
module's tests name it in `test_deps`, as `net`'s do.

```cpp
NetPeerStep steps[] = {peer_expect("ping\n"), peer_send("pong\n", 1), peer_close()};
NetPeer p;
p.start(steps, 3);
// ... net_connect to p.at(NetFamily::V4) ...
KV_CHECK(c, p.finish(5.0));                  // the script ran to its end; p.why if not
```

**A test that waits on its peer waits on its client too.** A script's last step usually
waits for the client to do something: hang up, give up, cancel. Two things keep a suite
from sitting out the time limits it wrote down:

- `peer_hold(most)`, not `peer_wait`, where the script holds a connection for a client that
  will give up. It ends when the far end does, `most` seconds at the latest.
- `finish(seconds, q)`, where the client's queue is Inline: its connection moves, and its
  end reaches the script, only while that queue is pumped, and this pumps it while it
  waits.

`abandon()` ends a script whose last steps never come by design, saying nothing of it.

## API

Header `korvid/net_peer/peer.h`:

| name | kind | what |
|---|---|---|
| `NetPeer` | record | `start(steps, count, faults, connections)`, `finish(seconds)` (true when the script ran to its end), `finish(seconds, q)` (the same, pumping `q` while it waits), `abandon()` (the script stopped where it is, no verdict), `port()`, `at(family)`, `why`, `received`, `sent`, `taken`, `done` |
| `NetPeerStep`, `NetPeerOp` | record, enum | `Expect`, `Send` (in pieces, or cut at `split`), `Source` and `Sink` (`net_peer_pattern`), `Echo`, `Wait`, `Hold` (until the far end ends, `seconds` at most, what arrives dropped), `Shut`, `Close`, `Reset`, `ExpectEnd`, `Relay` (to `to`); `ExpectHead` (an HTTP request's head: the request line, headers that must be there or must not, kept in `NetPeer::head`) and `ExpectBody` (its body by length or chunked) |
| `peer_expect`, `peer_send`, `peer_source`, `peer_sink`, `peer_echo`, `peer_wait`, `peer_hold(most)`, `peer_shut`, `peer_close`, `peer_reset`, `peer_expect_end`, `peer_relay(to)`, `peer_expect_head(lines)`, `peer_expect_body(text, chunked)`, `peer_expect_body_pattern(size, offset, chunked)` | functions | the steps |
| `NetPeerFaults` | record | `accept_after`, `cut_after` (bytes either way), `reset` (in place of a close), `never_reads`, `flip_at` (a relay's: the byte at this place, from 1, inverted) |
| `net_peer_every_split(steps, count, at, bytes, run, user)`, `net_peer_pattern(at)` | functions | a script run once for each place `bytes` can be cut in two and once a byte at a time; the pattern's byte |

