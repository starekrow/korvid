// Korvid net: connections on the I/O queue (docs/design/net.md, net slice 2). One thread,
// started at the first request, does everything about the network that takes time: name
// lookups, and (as the slice goes on) connects, accepts, every send and receive. A program
// asks with a request on the queue it already reaps for files and gets a completion on its
// owner's list; the main thread's part is to say what it wants, copy its own bytes, and
// learn what finished (the slice's PRD, "The main thread").
//
// The engine module adds itself to the platform's queue (platform_io). A tool with a queue
// of its own attaches it: net_attach(q, ...), net_detach(q) before q.free().
//
//   NetLookupRequest r; r.host = "example.com"; r.port = 443; r.owner = &state;
//   Handle h = net_lookup(*io, r);
//   ...                                            // a later tick, from the owner's list:
//   NetAddrs a; if (c.request == h && net_lookup_result(c, &a)) use(a);  c.bytes.free();
//
// Nothing here blocks the caller. The blocking calls a tool waits on are the platform's
// (net_lookup_now, net_connect_now: net.h there).
#pragma once
#include "korvid/core/module.h"
#include "korvid/platform/io.h"
#include "korvid/platform/net.h"

namespace kv {

struct Engine;

KV_MODULE_DECLARE(net_module);

// Thread: the net thread, started at the first request. Inline: no thread; each pump does
// one pass of the thread's work without waiting, for a test that wants an order. Auto is
// Thread.
enum class NetBackend : u8 { Auto, Thread, Inline };

// The net module's provider on a tool's own queue: `storage` for its lists, at most
// `max_conns` connections and listeners at once. False if the queue has no room for
// another provider, or the queue has net already. net_detach stops the thread, closes
// what is open and completes Cancelled what is out; IoQueue::free does the same.
bool net_attach(IoQueue& q, Allocator* storage, u32 max_conns = 64, NetBackend b = NetBackend::Auto);
void net_detach(IoQueue& q);
bool net_attached(const IoQueue& q);

// ---- Lookup (N15) ---------------------------------------------------------------------------
// A name's addresses, without the tick waiting. The name is converted by idna on the net
// thread (a name as people write it, `bücher.example`, is looked up as the name DNS has);
// a refusal is a completion, Failed with idna's error, and a log line in idna's words. A
// literal address and `localhost` never reach a resolver. The OS's resolver runs on a
// helper of the platform's (net_lookup_start); at most 4 at once, the rest waiting in
// priority order. No cache. A lookup cancelled completes Cancelled at the next pump.
struct NetLookupRequest {
    const char* host     = nullptr;          // copied
    u16         port     = 0;                // every address is given it
    NetFamily   only     = NetFamily::None;  // one family's addresses, or None for both
    f64         seconds  = 10.0;             // then Err::TimedOut
    Allocator*  alloc    = nullptr;          // the answer's bytes; null: general
    IoPriority  priority = IoPriority::Normal;
    u64         user     = 0;
    const void* owner    = nullptr;
};
// The request's handle; null with a log line when there is no host or the provider holds
// as many requests as it may.
Handle net_lookup(IoQueue& q, const NetLookupRequest& req);
// A lookup's answer from its completion (Done): the addresses in the OS's order. False
// for a completion that is not a lookup's Done. The bytes are still the taker's to free.
bool   net_lookup_result(const IoCompletion& c, NetAddrs* out);

// ---- TLS (net slice 3) -----------------------------------------------------------------------
// What a caller says about a secure connection, on a connect or a listen (`tls`), and
// nothing more: the OS's TLS does the rest (net_tls: OpenSSL on Linux, SChannel on
// Windows). Null `tls` is plain TCP. A request copies its NetTls, every span with it, so the
// caller's may go when the call returns. TLS 1.2 is the floor, 1.3 where both ends have it;
// nothing lowers it. The name is always checked. A program that asks for TLS names net_tls
// in its deps; without it the request fails Err::NoTls with a log line that says so.
// Revocation is not checked yet, on any OS (net slice 3, Decided 3); a check beside the
// connection comes after HTTP (that PRD's "Revocation, later").
enum class NetTrust : u8 {
    System,      // the OS's roots
    SystemAnd,   // the OS's roots, and `roots`
    Only,        // `roots` alone: a private authority, a test's
#if KV_DEV
    None,        // nothing checked, a warning on every connection: dev and debug only, never in ship
#endif
};
// This end's certificate and key: a client's for mutual TLS, a listener's always.
struct NetIdentity {
    Span<const u8> pkcs12;              // a PKCS#12 blob, with
    const char*    password = nullptr;  //   its password; or
    const char*    stored   = nullptr;  // one the OS holds: a thumbprint in Windows' "MY" store. Not on Linux
};
struct NetTls {
    const char*    server_name = nullptr;  // null: the host connected to. Sent as SNI and checked; never sent for an address
    NetTrust       trust = NetTrust::System;
    Span<const u8> roots;                  // PEM, for SystemAnd and Only
    Span<const u8> pins;                   // SHA-256 of a SubjectPublicKeyInfo, 32 bytes each: the verified chain must hold one
    NetIdentity    identity;
    const char*    alpn = nullptr;         // protocols offered (a client) or accepted, in order (a listener); comma separated
    bool           require_peer = false;   // a listener's: a client must present a certificate chaining to `roots`
};
// Which TLS backend is installed ("openssl", "schannel"), or null: none (net_tls not linked).
const char* net_tls_backend_name();

// ---- Connections (N16, N17) ---------------------------------------------------------------
// A connection is a stream of the queue's (io.h: read, write, room, unsent, shut_write,
// close, stream_info): the completion's `made`. Both its queues are made by the net thread
// before the connect completes, at 4 KiB each to grow to their limits as they fill (an idle
// connection holds 8 KiB), and freed by it after the close; every send and receive is the
// thread's. A write past what the stream holds now and has on offer is refused, and asks
// for more, which the thread offers a moment later; room() says what fits now, and asks for
// the whole limit when short of it, so a caller that waits for room sees it grow. Backpressure both ways: at `in_limit` the thread stops reading the
// socket and TCP's window tells the peer; at `out_limit` write says false. A close hands
// what is queued to the thread, which sends it for 5 seconds at most.
// Address classes a connect may refuse (`deny`), and what net_addr_classes says of one.
constexpr u8 kNetDenyLoopback  = 1u << 0; // 127.0.0.0/8, 0.0.0.0/8, ::1, ::
constexpr u8 kNetDenyPrivate   = 1u << 1; // RFC 1918 (10/8, 172.16/12, 192.168/16), fc00::/7
constexpr u8 kNetDenyLinkLocal = 1u << 2; // 169.254.0.0/16, fe80::/10
constexpr u8 kNetDenyLocal     = kNetDenyLoopback | kNetDenyPrivate | kNetDenyLinkLocal;
// The kNetDeny classes `a` is in: none for a public address. An IPv4 address mapped into
// IPv6 (::ffff:a.b.c.d) is the IPv4 one's.
u8 net_addr_classes(const NetAddr& a);

struct NetConnectRequest {
    const char* host     = nullptr;   // a name or a literal address; copied
    u16         port     = 0;
    NetAddr     to;                   // or an address, when its family is set
    f64         seconds  = 30.0;      // the whole connect: then Err::TimedOut
    u32         in_limit = 256 * 1024, out_limit = 256 * 1024;
    bool        nodelay  = true;
    const NetTls* tls    = nullptr;   // null: plain TCP. Copied. The handshake is inside `seconds`
    u8          deny     = 0;         // kNetDeny*: addresses of these classes are dropped from the
                                      //   lookup's answer (or refuse a literal) before the race;
                                      //   nothing left is Err::Denied, with a log line
    IoPriority  priority = IoPriority::Normal;
    u64         user     = 0;
    const void* owner    = nullptr;   // the request's, and its stream's: drain closes it
};
// The request's handle; null with a log line for no host, no port, or a provider at its count.
//
// By name: `idna` and the lookup on the thread, then RFC 8305's race: the addresses
// interleaved by family, IPv6 first; the first attempt at once, another every 250 ms
// while the earlier ones are silent; one that fails outright starts the next at once; the
// first to connect wins and the rest are closed. At most 8 addresses. One deadline for
// all of it: the OS's own never ends a connect. A failure is one log line naming each
// address and what it said; the completion's error is the last attempt's, Err::TimedOut
// at the deadline, or the lookup's. A cancel closes every attempt.
//
// With `tls`, the winner then shakes hands, on a thread of its own (started at the first TLS
// connection; Inline at the pump), and the connect completes when that ends: the holder
// never has a stream whose handshake might still fail, and a burst of handshakes does not
// hold the other connections up. A handshake's failure is the
// connect's (one of Err's Tls names, or NoTls), not a reason to try the next address. The
// stream's limits count plaintext, which is what the holder reads and writes.
Handle net_connect(IoQueue& q, const NetConnectRequest& req);

// What only a socket can say (stream_info has the rest): where it went and from where,
// and how long the lookup and the connect each took.
struct NetConnInfo {
    NetAddr peer, local;
    f64     lookup_seconds = 0.0, connect_seconds = 0.0;
    char    host[256] = {};  // as asked, or the address
    // TLS's, when the connection has it (tls_version 0: plain).
    f64     handshake_seconds = 0.0;
    u16     tls_version = 0;        // 0x0303 for 1.2, 0x0304 for 1.3
    char    cipher[48] = {};        // "TLS_AES_128_GCM_SHA256"
    char    alpn[32] = {};          // the protocol agreed, or empty
    u8      peer_sha256[32] = {};   // of the peer's certificate (DER); zero without one
    char    server_name[256] = {};  // sent as SNI and checked (ASCII); empty for an address
};
bool net_conn_info(IoQueue& q, Handle stream, NetConnInfo* out);
// TCP_NODELAY, which a connection has unless its request said otherwise.
void net_set_nodelay(IoQueue& q, Handle stream, bool on);

// ---- Listeners (N18) ---------------------------------------------------------------------
// A listener is a request, bound on the net thread (Decided 7): its completion's `made` is
// the listener's handle ("net.listener"), and its info has the port and the families; a
// port in use is the completion's error, known a pump later, not at the call. Then each
// connection arrives as a completion of its own on the listener's owner's list: `made` its
// stream, `user` the listener's. Bounded: with `waiting` connections accepted and not yet
// taken (reaped) the thread stops accepting, and the OS's backlog holds the rest.
//
// With `tls`, a connection arrives when its handshake has ended; until then it is the
// thread's and nobody's request. A failed handshake is a log line and a count, nothing on
// the owner's list; one not done in `handshake_seconds` is closed. At most 32 shake hands
// at once (net slice 3, Decided 6), and those count against `waiting` too.
struct NetListenRequest {
    u16         port     = 0;                    // 0: the OS picks (the info says which)
    NetScope    scope    = NetScope::Loopback;   // both families at one port
    NetAddr     at;                              // or exactly this address, when its family is set
    u32         backlog  = 64;                   // the OS's
    u32         waiting  = 16;                   // accepted and not yet taken, at which the thread stops accepting
    u32         in_limit = 256 * 1024, out_limit = 256 * 1024; // each connection's stream
    const NetTls* tls    = nullptr;              // null: plain TCP. Copied
    f64         handshake_seconds = 10.0;        // a connection's handshake, then it is closed
    u64         user     = 0;                    // the listener's request's, and each connection's
    const void* owner    = nullptr;              // the listener's and its connections': drain closes them
};
Handle net_listen(IoQueue& q, const NetListenRequest& req);
struct NetListenerInfo {
    u16     port = 0;
    u8      families = 0;    // kNetV4, kNetV6
    NetAddr at[2];           // where each family's socket is bound
    u64     accepted = 0;    // so far (with TLS: whose handshake ended)
    u32     waiting = 0;     // accepted, not yet taken
    u32     handshaking = 0; // TLS: accepted, the handshake under way
    u64     handshakes_failed = 0;
};
bool net_listener_info(IoQueue& q, Handle listener, NetListenerInfo* out);
// The listener closed: no more connections; those accepted stay their owner's. The handle
// is stale at once.
void net_close_listener(IoQueue& q, Handle listener);

// ---- What the thread has done (M1, N21) ------------------------------------------------------
struct NetStats {
    bool thread       = false; // the net thread is running
    u64  passes       = 0;     // the thread's passes (the pump's, Inline)
    u64  sleeps       = 0;     // times it slept
    f64  busy_seconds = 0.0;   // time in its passes, not asleep
    u64  main_wakes   = 0;     // the main thread's wakes of it: at most one a sleep
    u64  lookups = 0, lookups_failed = 0, lookups_cancelled = 0, lookups_waiting = 0, lookups_running = 0;
    u64  connects = 0, connects_failed = 0, conns_open = 0;
    u64  listeners = 0, accepted = 0;
    u64  handshakes = 0, handshakes_failed = 0;  // TLS, both ends
    f64  handshake_seconds = 0.0, handshake_longest = 0.0; // the handshakes that ended: their time together, the longest
    f64  longest_pass = 0.0;   // the thread's longest pass (Inline: the pump's), seconds
    u64  tls_steps = 0;        // the TLS filter's steps
    u64  tls_steps_elsewhere = 0; // of those, made off the net thread while it runs: 0, or the main thread did TLS work (M1)
    u64  tls_contexts = 0;     // TLS contexts held: one for each distinct NetTls
    bool handshake_thread = false;  // the handshake thread is running (Decided 9: started at the first TLS connection)
    u64  hs_passes = 0;        // its passes
    f64  hs_busy_seconds = 0.0, hs_longest_pass = 0.0; // its time in them, and its longest
    u64  bytes_in = 0, bytes_out = 0;   // moved by the thread
    u64  requests     = 0;     // begun
    u64  completed    = 0;     // completed through the pump
};
bool net_stats(const IoQueue& q, NetStats* out);

// ---- Connect by name, for code that waits (N16, Decided 4) ------------------------------------
// The same idna, lookup and race on the caller's thread, with no queue and no net thread:
// for straight-line code and tools. A NetStream means what NetSocket's blocking calls
// mean, `ended` included; with `tls` its handshake runs on the caller's thread inside
// `seconds`, and its records go through the installed backend (net_tls) on every read and
// write, with nothing changed for the caller (net slice 3). Not a queue's stream: no queue,
// no thread, read by the thread that waits on it. Blocking: a dev or debug build warns when
// a paced loop's system makes the call. Not to be copied: it owns its TLS session.
struct NetStreamTls; // connect_now.cc: the backend's session and context, and the ciphertext each way
struct NetStream {
    NetSocket     sock;
    NetStreamTls* tls = nullptr;  // null: plain TCP
    bool    is_open() const;
    bool    ended() const;        // the peer's end was read (with TLS: its close)
    i32     error() const;        // why it is over, by name; 0 for an end in order
    // Bytes; 0 when the time ran out; -1 when no more will come (seconds < 0: as long as it takes).
    i32     read(void* buf, u32 cap, f64 seconds = -1.0);
    bool    write_now(const void* data, u32 size, f64 seconds = -1.0);
    bool    shut_write(f64 seconds = -1.0); // with TLS, its close first
    // With TLS, its close is sent if the kernel takes it at once; then the socket closes.
    void    close();
    NetAddr peer() const { return sock.peer; }
    NetAddr local() const { return sock.local; }
    // peer and local, and TLS's fields once the handshake has ended.
    void    conn_info(NetConnInfo* out) const;
};
// False with *err (Err::NoName, Refused, TimedOut, Invalid, idna's NotSupported; with `tls`,
// NoTls and the Tls names) and one log line naming what was tried. `tls` is copied.
// `deny` as NetConnectRequest's.
bool net_connect_now(const char* host, u16 port, NetStream* out, f64 seconds, i32* err = nullptr, const NetTls* tls = nullptr, u8 deny = 0);

// ---- For tests (N20) -------------------------------------------------------------------------
// A lookup's answer given by the test, in place of the platform's helper: `answer` is
// called on the net thread with the ASCII name and returns 0 with *out filled, or an
// error; *after (0 by default) holds the answer back that many seconds, as a slow
// resolver would. Null: the platform's again.
//
// `attempt` is asked before each connect of a race: 0 connects for real; Err::TimedOut
// makes the address silent (never answers: loopback cannot drop packets); another error
// fails the attempt with it after *after seconds.
struct NetSeams {
    i32  (*answer)(void* user, const char* host, u16 port, NetFamily only, NetAddrs* out, f64* after) = nullptr;
    i32  (*attempt)(void* user, const NetAddr& to, f64* after) = nullptr;
    void* user = nullptr;
};
void net_set_seams(IoQueue& q, const NetSeams& seams);

} // namespace kv
