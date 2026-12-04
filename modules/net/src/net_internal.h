// Korvid net: what the provider, the thread and the module share (net.cc, module.cc).
#pragma once
#include "korvid/net/net.h"
#include "korvid/core/array.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/path.h"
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

enum class NetCmdKind : u8 { Lookup, Cancel, Connect, Nodelay };

// A connect as asked: the address and the stream's limits.
struct NetConnectCmd {
    NetAddr to;
    f64     deadline;
    u32     in_limit, out_limit;
    bool    nodelay;
    char    host[256];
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
};

enum class NetConnState : u8 {
    Connecting, // the OS's connect under way
    Up,         // the stream's two ends served
    Over,       // the socket closed (both ends said theirs, or a failure): waiting for the holder's close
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
    bool         in_end;         // the far end's end, handed to the stream
    bool         paused;         // `in` full: the socket not read until the holder makes room
    bool         shut_sent;      // this end's end, said to the peer
    bool         want_write;     // the kernel took less than was queued
    u8           ready;          // what the last wait found (kNetReadable, kNetWritable)
    u32          poked;          // atomic: the holder did something
    NetConnInfo  info;
};

struct NetCounters { // atomics: written by the thread or the main thread, read by either
    u64 passes, sleeps, busy_ns, main_wakes;
    u64 lookups, lookups_failed, lookups_cancelled, lookups_waiting, lookups_running;
    u64 connects, connects_failed, conns_open, bytes_in, bytes_out;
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
    Array<NetWaitItem> items;    // the next wait's, one a connection (conns' order)
    bool        wake_loop = false; // this pass gave the holder something: wake the main loop once
    // The main thread's own.
    Array<NetDone> collected;
    u64         next_seq = 0;
    u64         requests = 0, completed = 0;
    u32         stats_thread = 0; // atomic
    NetCounters stats{};
};

NetState* net_state(const IoQueue& q);

// Connections (conn.cc), on the thread (the pump's, Inline).
void net_give_work(NetState& s, bool from_main);
void net_conn_begin(NetState& s, Array<NetDone>& out, Handle h, const NetConnectCmd& c, const void* owner);
bool net_conn_cancel(NetState& s, Array<NetDone>& out, Handle h);
void net_conns_serve(NetState& s, Array<NetDone>& out, f64 now, bool all);
void net_conns_items(NetState& s);  // the next wait's items
f64  net_conns_deadline(const NetState& s); // the nearest, or -1
void net_conns_stop(NetState& s);   // the holder's thread: everything closed and released
void net_conn_nodelay(NetState& s, struct NetConn* c, bool on);
extern const IoStreamOps kNetStreamOps;

} // namespace kv
