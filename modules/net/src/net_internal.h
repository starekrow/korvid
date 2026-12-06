// Korvid net: what the provider, the thread and the module share (net.cc, module.cc).
#pragma once
#include "korvid/net/net.h"
#include "korvid/net/guest.h"
#include "korvid/net/tls_backend.h"
#include "korvid/core/array.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/path.h"
#include "korvid/core/pool.h"
#include "korvid/platform/io_provider.h"

namespace kv {

// A lookup, from the request to its completion. The thread's from the inbox on.
struct NetLookup {
    Handle        h;
    PathBuf       host;      // as asked
    PathBuf       ascii;     // as looked up: idna's, or the literal
    u16           port;
    NetFamily     only;
    f64           deadline;
    Allocator*    alloc;
    IoPriority    priority;
    u64           seq;
    NetLookupJob* job;       // the platform's helper, while it runs
    bool          seam;      // answered by the test's seam: at ready_at
    f64           ready_at;
    NetAddrs      seam_out;
    i32           seam_err;
};

enum class NetCmdKind : u8 { Lookup, Cancel, Connect, Nodelay, Listen, CloseListen, Taken, Splice };

// ---- TLS (tls.cc) ------------------------------------------------------------------------
// A NetTls copied whole into one block on the main thread (Decided 4: one allocation): its
// spans and strings in a fixed order, which is also the key a context is found by.
struct NetTlsConfig {
    NetTls tls;     // its pointers into `bytes`
    bool   server;
    u64    hash;    // of everything below `server`'s
    u32    size;    // of `bytes`
    u8*    bytes;   // the canonical form: just past this record, in the same block
};
// The main thread's copy, or null when there is no TLS (`tls` null and not every
// connection's, net_tls_every_connection).
NetTlsConfig* net_tls_copy(const NetTls* tls, bool server);
void          net_tls_config_free(NetTlsConfig* cfg);
// On the thread: the context for `cfg`, made at its first use and kept until detach. Takes
// `cfg` (kept as the key, or freed). *kept: the NetTls it was made from, alive with it;
// *backend: the backend that made it, whose sessions it makes.
// Null with *err and a log line about `what`.
struct NetState;
void* net_tls_context(NetState& s, NetTlsConfig* cfg, const NetTls** kept, const NetTlsBackend** backend, const char* what, i32* err);
void  net_tls_contexts_free(NetState& s);
// Each way: at least TLS's largest record whole (2^14 of plaintext, 2,048 of expansion in
// 1.2, a 5-byte header: 18,437), since a backend that decrypts in place (SChannel) needs one
// in `cin` at once.
constexpr u32 kNetTlsBuf = 18 * 1024 + 512;
constexpr u32 kNetHandshakesAtOnce = 32;     // a listener's (Decided 6)

// A listen as asked.
struct NetListenCmd {
    u16      port;
    NetScope scope;
    NetAddr  at;
    u32      backlog, waiting, in_limit, out_limit;
    u64      user;
    NetTlsConfig* tls;      // the thread's to take
    f64      handshake_seconds;
};

// A connect as asked: the address (or a name: `to` has no family) and the stream's limits.
struct NetConnectCmd {
    NetAddr to;
    u16     port;
    f64     deadline;
    u32     in_limit, out_limit;
    bool    nodelay;
    u8      deny;           // kNetDeny*
    char    host[256];
    NetTlsConfig* tls;      // the thread's to take
};

// What the main thread asks of the thread.
struct NetCmd {
    NetCmdKind    kind;
    Handle        h;
    const void*   owner;
    NetLookup     lookup;
    NetConnectCmd connect;
    struct NetConn* conn; // Nodelay's: the stream's, alive while its holder has it
    bool          on;
    NetListenCmd  listen;
    struct NetConn* to;   // Splice's: `conn` is from
    struct NetListen* listener; // CloseListen's and Taken's: alive until the thread takes CloseListen
};

// What the thread finished, for the pump to complete. `made`: a stream for the pump to
// adopt as the completion's, the owner's.
struct NetDone {
    Handle      h;
    IoStatus    status;
    i32         error;
    IoBytes     bytes;
    IoStream*   made;
    const void* owner;
    struct NetListen* listener; // a listen's: the listener bound; an arrival's (no `h`): whose
    bool        arrival;        // a connection a listener took: the pump begins its request
    bool        gone;           // a listener the thread is done with: the pump frees it, after its arrivals
    u64         written;        // a splice's count
};

// A listener, the thread's from its bind to its free. What the main thread reads of it
// (`port`, `families`, `at`) is written before it is handed over; the counts are atomics.
struct NetListen {
    struct NetState* net;
    Handle      req;
    const void* owner;
    u64         user;
    NetListener l;
    u32         waiting_limit, in_limit, out_limit;
    u32         untaken;   // atomic: arrivals posted and not yet taken
    u64         accepted;  // atomic
    u32         poked;     // atomic: an arrival was taken: room to accept again
    u8          ready;     // what the last wait found
    bool        closed;    // the holder closed it: taken out of the thread's list in the next pass
    Handle      slot;      // the main thread's: its handle, once the pump has made it
    // TLS: the context its connections shake hands with, or null.
    void*       tls_ctx;
    const NetTlsBackend* tls_b;
    bool        require_peer;
    void*       tls_listener;       // a backend that owns the connection: its listener, in place of `l`'s sockets
    f64         handshake_seconds;
    u32         handshaking;        // atomic: accepted, the handshake under way (the thread writes)
    u64         handshakes_failed;  // atomic
};

// Connect by name's race (race.cc, RFC 8305): for the thread and the blocking twin alike.
constexpr u32 kNetRaceMost = 8;
enum : u8 { kRaceIdle, kRaceTrying, kRaceFailed, kRaceWon, kRaceDropped };
struct NetRace {
    NetAddr   addrs[kNetRaceMost];
    u32       count = 0, next = 0;  // addresses; attempts started
    f64       next_at = 0.0;        // when the next starts, if the earlier ones are still silent
    NetSocket socks[kNetRaceMost];
    i32       err[kNetRaceMost] = {};
    u8        state[kNetRaceMost] = {};
    bool      fake[kNetRaceMost] = {}; // the seam's attempt: no socket
    f64       fail_at[kNetRaceMost] = {}; // a fake's failure, -1: silent
    NetSeams  seams;
    void begin(const NetAddrs& found, f64 now, const NetSeams* s);
    // 1 won (*winner), -1 every address failed, 0 still racing.
    i32  step(f64 now, u32* winner);
    f64  next_time() const;               // the nearest time step() has work at, or -1
    void items(Array<NetWaitItem>& out) const;
    i32  last_error() const;
    void describe(char* out, u32 cap) const; // each address and what it said
    void close_all();
    void start_next(f64 now);
};

// A name as it is looked up: idna's ASCII form, or a literal as it is. False with *err and
// a log line in idna's words.
bool net_name_ascii(const char* host, PathBuf& ascii, i32* err);
// localhost or a name under it: the platform answers it.
bool net_is_localhost(const char* name);
// A lookup's helper has an answer (net_lookup_start's done): wakes the thread.
void net_lookup_answered(void* user);

enum class NetConnState : u8 {
    Resolving,  // the name's lookup under way
    Racing,     // connects to its addresses under way
    Connecting, // the OS's connect under way
    Handshake,  // TLS's handshake under way: the stream made, not yet the holder's
    Up,         // the stream's two ends served
    Over,       // the socket closed (both ends said theirs, or a failure): waiting for the holder's close
};

// A guest's connection (guest.h): the guest's record of it, which outlives the NetConn
// when the connect fails. The thread's (the guest's pass's).
struct NetGuestConn {
    struct NetState* net;
    struct NetConn*  conn;    // while it lives and the guest has not let go
    IoStream*        stream;  // once up: the guest holds it (io_stream_hold)
    i32              state;   // 0 connecting, 1 up, -1 failed
    i32              err;
    NetConnInfo      info;    // once up
    u32              guest;
};

// A connection, the thread's from its connect to its free. Its stream's `user`; what the
// main thread reads of it (`info`) is written before the stream is handed over.
struct NetConn {
    struct NetState* net;
    Handle       req;            // the connect, until it completes
    const void*  owner;
    NetSocket    sock;
    IoStream*    stream;
    NetConnState state;
    f64          started, deadline;
    f64          close_by;       // the holder closed: what is queued goes until then
    u32          in_limit, out_limit;
    bool         nodelay;
    u8           deny;           // kNetDeny*: classes dropped from the lookup's answer
    bool         in_end;         // the far end's end, handed to the stream
    bool         paused;         // `in` full: the socket not read until the holder makes room
    bool         shut_sent;      // this end's end, said to the peer
    bool         want_write;     // the kernel took less than was queued
    u8           ready;          // what the last wait found (kNetReadable, kNetWritable)
    u32          poked;          // the thread asks itself for another pass (serve_again); the holder's pokes are the stream's
    NetConnInfo  info;
    // By name: the lookup (the platform's helper, or the test's seam), then the race.
    PathBuf      ascii;
    u16          port;
    NetLookupJob* job;
    bool         seam_lookup;
    f64          seam_ready;
    NetAddrs     seam_out;
    i32          seam_err;
    NetRace      race;
    // A splice from this connection (to `splice_to`, maybe itself), and the one into it.
    struct NetConn* splice_to;
    struct NetConn* splice_from;
    Handle       splice_req;
    u64          spliced;
    bool         shut_after;
    // TLS: the backend's session between the socket and the rings, and the ciphertext each
    // way (kNetTlsBuf each, one block). Null `tls`: plain, served straight to and from the rings.
    const NetTls* tls_conf;      // the context's configuration, alive with it
    void*        tls_ctx;
    const NetTlsBackend* tls_b;  // the context's backend
    void*        tls;
    u8*          cin;            // ciphertext from the socket, from its start
    u8*          cout;           // ciphertext for the socket, from its start
    u32          cin_len, cout_len;
    bool         sock_end;       // the socket read its peer's end: TLS says whether that is the stream's
    bool         tls_up;         // the handshake ended
    bool         tls_shut_sent;  // this end's close is in `cout`, or sent
    NetListen*   hs_listener;    // accepted, shaking hands: whose arrival it becomes
    // A backend that owns the connection (tls_backend.h): no socket of net's, `tls` the whole
    // connection, stepped on the net thread whenever it wakes it. A client's tries the race's
    // addresses one at a time, from `race.next`.
    bool         owned;
    // The handshake thread's (Decided 9), while the connection is in its hands.
    u32          abandon;        // atomic: the net thread gave up on it (a cancel, its listener closed, a stop)
    bool         tls_server;     // its session is the listener's end (set at the accept; never changes)
    i32          hs_result;      // what the handshake came to: 1 up, -1 failed
    i32          hs_err;         // its error; with 1, the stream's, after what came before it
    f64          hs_at;          // when it ended
    NetGuestConn* gc;            // a guest's: its connect's end is told there, not posted
};

// A listener's handle, the main thread's: what it names, and whose.
struct NetListenSlot {
    NetListen*  l;
    const void* owner;
    u16         by;     // mem_owner() at the listen: the module that asked
};

// The main thread's record of a request out, or a stream it handed over: what /net lists.
struct NetRecord {
    Handle h;
    f64    began;
    f64    seconds;     // a request's deadline, from began; 0: none
    u16    by;          // mem_owner() when it was asked: the module
    char   what[120];
};

struct NetCounters { // atomics: written by the thread or the main thread, read by either
    u64 passes, sleeps, busy_ns, main_wakes;
    u64 lookups, lookups_failed, lookups_cancelled, lookups_waiting, lookups_running;
    u64 connects, connects_failed, conns_open, bytes_in, bytes_out;
    u64 listeners, accepted;
    u64 handshakes, handshakes_failed;
    u64 longest_pass_ns;            // the thread's longest pass
    u64 handshake_ns, handshake_longest_ns; // handshakes that ended: their time, together and the longest
    u64 tls_steps, tls_steps_elsewhere;     // M1: the filter's steps, and those made off the net thread while it runs
    u64 tls_contexts;               // made and not yet freed
    u64 hs_passes, hs_busy_ns, hs_longest_ns; // the handshake thread's
};

// The net thread's mark: true on it, false everywhere else (M1's check).
bool net_on_thread();
// A value into an atomic maximum.
void net_max(u64* at, u64 v);

// A TLS context the thread made, and the configuration it was made for (its key).
struct NetTlsContext {
    NetTlsConfig* cfg;
    void*         ctx;
    const NetTlsBackend* backend;  // its maker, which frees it
};

struct NetState {
    IoQueue*    q = nullptr;
    u32         provider = 0;
    Allocator*  storage = nullptr;
    u32         max_conns = 64;
    bool        threaded = true;  // Thread; false: Inline, or a thread that would not start
    bool        started = false;
    OsThread    thread;
    NetWaker    waker;
    OsMutex     lock;             // inbox, outbox, stop, seams
    Array<NetCmd>  inbox;         // main thread to thread
    Array<NetDone> outbox;        // thread to pump
    u32         outbox_count = 0; // atomic: outbox.len, for a pump that takes no lock when it is 0
    bool        stop = false;
    NetSeams    seams;
    u32         sleeping = 0;     // atomic: the thread is about to sleep or asleep
    u32         work = 0;         // atomic: given since the thread's pass began
    // The thread's own (the pump's, Inline).
    Array<NetCmd>    taken;
    Array<NetDone>   finished;
    Array<NetLookup> waiting, running;
    Array<NetConn*>  conns;
    Array<NetWaitItem> items;    // the next wait's
    Array<NetConn*>    item_conns; // whose each item is (null: a listener's, in item_listens)
    Array<NetListen*>  item_listens;
    Array<NetListen*>  listens;
    Array<NetTlsContext> tls_contexts; // one a configuration, until detach
    // The handshake thread (Decided 9), started at the first TLS connection while the net
    // thread runs. A connection in its hands is in `handshaking` and in none of the net
    // thread's lists, and the net thread touches nothing of it but `abandon` and `hs_listener`.
    OsThread         hs_thread;
    NetWaker         hs_waker;
    OsMutex          hs_lock;          // hs_inbox, hs_outbox, hs_stop
    Array<NetConn*>  hs_inbox, hs_outbox; // the net thread's to it; its back
    u32              hs_outbox_count = 0; // atomic: hs_outbox.len, read without the lock
    bool             hs_stop = false;
    bool             hs_started = false, hs_failed = false; // the net thread's: started; would not start (handshakes stay on the net thread)
    u32              hs_sleeping = 0, hs_work = 0; // atomic: as the net thread's `sleeping` and `work`
    Array<NetConn*>  hs_conns;         // the handshake thread's own
    Array<NetWaitItem> hs_items;       // its wait's
    Array<NetConn*>  hs_back;          // its, on the way back
    Array<NetConn*>  handshaking;      // the net thread's record of what is in the other's hands
    // The main thread's: listeners' handles ("net.listener"), and which arrivals are whose
    // until they are taken.
    Pool<NetListenSlot>* listen_pool = nullptr;
    u16         listen_kind = 0;
    struct Arrival { Handle req, listener; };
    Array<Arrival> arrivals;
    Array<NetRecord> open_requests; // begun, not completed
    Array<NetRecord> open_streams;  // handed over; a stale one is dropped when /net looks
    u64         pumps = 0, pumps_collected = 0; // M1: the pumps, and those that took the lock
    bool        wake_loop = false; // this pass gave the holder something: wake the main loop once
    // Guests (guest.h): added and removed by the main thread under `guest_lock`, which the
    // thread holds while it runs their passes, so a guest removed is never in one.
    OsMutex     guest_lock;
    NetGuest    guests[kNetGuests] = {};
    bool        guest_live[kNetGuests] = {};
    Array<NetDone>* pass_out = nullptr; // the pass's, while guests run in it: a guest's connect posts there
    NetSeams    pass_seams;
    // The main thread's own.
    Array<NetDone> collected;
    u64         next_seq = 0;
    u64         requests = 0, completed = 0;
    u32         stats_thread = 0; // atomic
    NetCounters stats{};
};

NetState* net_state(const IoQueue& q);
// /net in the CLI's tree (mount.cc).
void net_mount_list(struct CliContext& ctx, const char* dir, bool (*emit)(void* user, const char* name, const char* summary), void* user);
bool net_mount_describe(struct CliContext& ctx, const char* rel);
// /net's records (net.cc): a request begun, with what it is and its deadline.
void net_record_request(NetState& s, Handle h, const char* what, f64 seconds);
// The name of the module that asked, from a record's `by`.
const char* net_module_name(u16 by);

// Connections (conn.cc), on the thread (the pump's, Inline).
void net_give_work(NetState& s, bool from_main);
void net_conn_begin(NetState& s, Array<NetDone>& out, Handle h, const NetConnectCmd& c, const void* owner, const NetSeams& seams,
                    NetGuestConn* gc = nullptr);
// A guest's connection let go of (guest.cc): closed if up, dropped if its connect is under way.
void net_guest_conn_drop(NetState& s, NetGuestConn* gc);
// A request's connect as the thread takes it: false with a log line (`who` names the caller).
// `deny`'s classes dropped from `a`, with one log line naming what was dropped when any was.
// False when nothing is left: the connect is Err::Denied.
bool net_deny_filter(NetAddrs& a, u8 deny, const char* host, u16 port);
bool net_connect_cmd(const NetConnectRequest& req, NetConnectCmd* k, const char* who);
bool net_conn_cancel(NetState& s, Array<NetDone>& out, Handle h);
void net_conns_serve(NetState& s, Array<NetDone>& out, f64 now, bool all, const NetSeams& seams);
void net_conns_items(NetState& s);  // the next wait's items
f64  net_conns_deadline(const NetState& s); // the nearest, or -1
void net_conns_stop(NetState& s);   // the holder's thread: everything closed and released
void net_conn_nodelay(NetState& s, struct NetConn* c, bool on);
void net_splice_begin(NetState& s, Array<NetDone>& out, Handle h, struct NetConn* from, struct NetConn* to, bool shut_after);
bool net_splice_cancel(NetState& s, Array<NetDone>& out, Handle h);
Handle net_splice_op(void* user, IoQueue& q, const IoSpliceRequest& req, IoStream* from, IoStream* to);
// A connection a listener accepted: up at once, its stream made. Null (the socket closed)
// without memory.
struct NetConn* net_conn_accepted(NetState& s, Handle fd, const NetAddr& peer, NetListen* l);
// The next connection waiting at a listener of a backend that owns the connection, shaking
// hands; null when none waits (or without memory).
struct NetConn* net_conn_owned_accepted(NetState& s, NetListen* l);
// A listener's wake, from a backend that owns the connection: on any thread.
void net_listen_wake(void* user);
// Listeners (listen.cc), on the thread.
void net_listen_begin(NetState& s, Array<NetDone>& out, Handle h, const NetListenCmd& c, const void* owner);
void net_listens_serve(NetState& s, Array<NetDone>& out, bool all);
void net_listen_close(NetState& s, NetListen* l);
void net_listens_stop(NetState& s);
void net_listen_free(NetListen* l);
// A connection `l` accepted whose handshake ended (or one with none): an arrival for the pump.
void net_listen_arrival(NetState& s, Array<NetDone>& out, NetListen* l, struct NetConn* c);
// At its count of arrivals untaken and handshakes under way: accepting stops.
bool net_listen_full(NetListen* l);
// The listener is closing: its connections still shaking hands are dropped (conn.cc).
void net_conns_drop_handshakes(NetState& s, NetListen* l);
// The handshake thread (conn.cc): what came back, completed and listed again or freed, on
// the net thread; and its stop (net_conns_stop calls it first).
void net_hs_collect(NetState& s, Array<NetDone>& out);
void net_hs_stop(NetState& s);
// Marks the calling thread as one of net's own (M1's count).
void net_mark_thread();
extern const IoStreamOps kNetStreamOps;

} // namespace kv
