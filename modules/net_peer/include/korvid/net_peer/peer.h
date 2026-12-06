// Korvid net: a scripted peer, for tests (net slice 2, N20; Decided 9). A listener in the
// process on a loopback port and a thread of its own that runs a script against each
// connection it takes: expect these bytes, send these in pieces of this size, wait, shut,
// close, reset. With faults: a delay before accepting, a cut after N bytes either way, a
// reset in place of a close, a peer that never reads. Only tests include it: it is public
// so the TLS and HTTP slices' tests use the same one.
//
//   NetPeerStep steps[] = {peer_expect("ping\n"), peer_send("pong\n", 1), peer_close()};
//   NetPeer p;
//   p.start(steps, 3);
//   ... net_connect to p.at(NetFamily::V4) ...
//   KV_CHECK(c, p.finish(5.0));                  // the script ran to its end; p.why if not
//
// Blocking and threaded, as a peer on another machine would be: it never touches a queue.
#pragma once
#include "korvid/core/types.h"
#include "korvid/core/os_thread.h"
#include "korvid/platform/net.h"

namespace kv {

struct IoQueue;

enum class NetPeerOp : u8 {
    Expect,   // read exactly `size` bytes and compare them with `data`
    Send,     // send `size` bytes of `data` in pieces of `piece` (0: whole), `seconds` apart; or with `split`, two pieces cut there
    Source,   // send `size` bytes of the pattern (net_peer_pattern), from `offset`
    Sink,     // read until the end, every byte checked against the pattern; `size` the count expected (0: any)
    Echo,     // send back what arrives, until the end (`size`: at most, 0: no limit)
    Wait,     // `seconds`
    Shut,     // shut_write: the end of what this side sends; reads go on
    Close,    // close in order (after what is queued)
    Reset,    // close with a reset (SO_LINGER 0): ECONNRESET at the far end
    ExpectEnd,// read until the end, which must come with nothing more
    Relay,    // connect to `to` and copy both ways until both ends end (net slice 3): the faults apply in the middle
    // An HTTP request's head (net slice 4), read to its blank line and kept in NetPeer::head:
    // `data` is lines, the first the request line exactly, then headers that must be there
    // ("Name: value", the name in any case) or must not ("!Name"), in any order.
    ExpectHead,
    // An HTTP request's body: `size` bytes, equal to `data` (or the pattern from `offset`
    // when `data` is null); with `piece` 1, chunked, its chunks' data equal to the same.
    ExpectBody,
    // The connection held until the far end ends it (or fails), `seconds` at most, what
    // arrives read and dropped: a peer that waits on a client that gives up (a time limit,
    // a cancel) is done when the client is, not when a Wait would be.
    Hold,
};

struct NetPeerStep {
    NetPeerOp   op;
    const void* data    = nullptr;
    u32         size    = 0;
    u32         piece   = 0;
    f64         seconds = 0.0;
    u64         offset  = 0;
    u32         split   = 0;
    NetAddr     to;               // Relay's far end
};

NetPeerStep peer_expect(const char* text);
NetPeerStep peer_send(const char* text, u32 piece = 0, f64 apart = 0.0);
NetPeerStep peer_source(u32 size, u64 offset = 0, u32 piece = 0);
NetPeerStep peer_sink(u32 expected = 0);
NetPeerStep peer_echo(u32 most = 0);
NetPeerStep peer_wait(f64 seconds);
NetPeerStep peer_hold(f64 most);
NetPeerStep peer_shut();
NetPeerStep peer_close();
NetPeerStep peer_reset();
NetPeerStep peer_expect_end();
// Between the far end that connected and `to`: TLS's faults are a relay's, since a recorded
// handshake cannot be replayed (each side's random differs every time).
NetPeerStep peer_relay(const NetAddr& to);
// An HTTP request's head: lines as ExpectHead says ("GET / HTTP/1.1\nHost: h\n!Expect").
NetPeerStep peer_expect_head(const char* lines);
// An HTTP request's body, `text` exactly; chunked when `chunked`.
NetPeerStep peer_expect_body(const char* text, bool chunked = false);
// One of `size` bytes of the pattern from `offset`.
NetPeerStep peer_expect_body_pattern(u32 size, u64 offset = 0, bool chunked = false);

// The byte at `at` of the pattern Source sends and Sink checks.
inline u8 net_peer_pattern(u64 at) { return (u8)((at * 131) ^ (at >> 9) ^ 0x3c); }

struct NetPeerFaults {
    f64 accept_after = 0.0; // a delay before the first accept
    u64 cut_after    = 0;   // close (or reset, with `reset`) once this many bytes have moved either way; 0: never
    bool reset       = false;
    bool never_reads = false; // takes the connection and reads nothing, ever: its window fills
    u64 flip_at      = 0;   // a Relay's: the byte at this place, counted from 1 either way, inverted; 0: never
};

struct NetPeer {
    NetListener   listener;
    NetPeerStep   steps[32];
    u32           count = 0;
    NetPeerFaults faults;
    u32           connections = 1; // how many it takes, each running the script
    OsThread      thread;
    bool          running = false;
    u32           done = 0;          // atomic: the thread has finished
    // What happened, read after finish().
    bool          ok = false;
    char          why[200] = {};
    u64           received = 0, sent = 0; // atomic: a test may watch them move
    u32           taken = 0;
    char          head[4096] = {}; // the last head ExpectHead read, NUL-ended
    u32           stop = 0;          // atomic: finish's, when its time is up

    // Listens on both loopback addresses at a port the OS picks, and runs the script on
    // its own thread for each of `connections` connections in turn.
    bool start(const NetPeerStep* script, u32 n, const NetPeerFaults& f = NetPeerFaults{}, u32 conns = 1);
    u16  port() const { return listener.port; }
    NetAddr at(NetFamily f) const { return net_addr_loopback(f, listener.port); }
    // Waits for the script to end (`seconds` at most: then it is stopped), and says
    // whether every step went as written. `why` says what did not.
    bool finish(f64 seconds);
    // The same, the queue pumped while it waits: where the client's connection moves only
    // when its queue is pumped (an Inline queue), its end reaches the script only so.
    bool finish(f64 seconds, IoQueue& q);
    // Ends the script where it is, at once, for a test that has what it needs from it (a
    // script whose last steps never come, by design). Nothing is said of how it went.
    void abandon();
};

// Runs `run(user, steps, count)` once for each place `bytes` can be cut in two (a Send of
// the first part, then of the rest), and once a byte at a time: the script a test builds
// around a Send of `bytes` sees every split of it. `at` is the index of that Send step in
// `steps`, which is rewritten for each run. False at the first run that returns false.
bool net_peer_every_split(NetPeerStep* steps, u32 count, u32 at, const char* bytes,
                          bool (*run)(void* user, const NetPeerStep* steps, u32 count), void* user);

} // namespace kv
