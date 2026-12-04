// Korvid net: what the provider, the thread and the module share (net.cc, module.cc).
#pragma once
#include "korvid/net/net.h"
#include "korvid/core/array.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/path.h"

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

enum class NetCmdKind : u8 { Lookup, Cancel };

// What the main thread asks of the thread.
struct NetCmd {
    NetCmdKind kind;
    Handle     h;
    NetLookup  lookup;
};

// What the thread finished, for the pump to complete.
struct NetDone {
    Handle   h;
    IoStatus status;
    i32      error;
    IoBytes  bytes;
};

struct NetCounters { // atomics: written by the thread or the main thread, read by either
    u64 passes, sleeps, busy_ns, main_wakes;
    u64 lookups, lookups_failed, lookups_cancelled, lookups_waiting, lookups_running;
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
    // The main thread's own.
    Array<NetDone> collected;
    u64         next_seq = 0;
    u64         requests = 0, completed = 0;
    u32         stats_thread = 0; // atomic
    NetCounters stats{};
};

NetState* net_state(const IoQueue& q);

} // namespace kv
