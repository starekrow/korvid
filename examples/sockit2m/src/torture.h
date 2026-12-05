// sockit2m: the jobs, shared by the module's systems and the direct loop. A job
// is stepped: FsJob submits reads up to the depth and reaps what the queue has finished,
// SockJob runs the echo server and the clients one round. Neither blocks; whoever steps
// them decides the cadence (a tick, a frame, a tight loop).
#pragma once
#include "korvid/core/array.h"
#include "korvid/platform/io.h"
#include "korvid/platform/net.h"
#include "korvid/net/net.h"

namespace kv {

struct Options {
    const char* dir      = nullptr;
    u32  files    = 256;
    u32  size_kb  = 1024;
    u32  inflight = 64;
    u32  conns    = 8;
    u32  chunk_kb = 64;
    u32  queue_kb = 256;     // --queue: each busy stream's queue limits, both ways; 16 at 1 MB outgrow the cache
    f64  seconds  = 3.0;
    f64  tick_hz  = 60.0;
    i64  budget_kb = -1;     // the queue's bytes per pump; -1: the queue's default, 0: unlimited
    f64  frame_ms = 0.0;     // pacing for the idle scenario; 0: one tick's worth
    bool quick    = false;
    bool keep     = false;
    bool direct   = false;  // the tight loop instead of the engine
    bool compare  = false;  // both
    bool v6       = false;  // the socket and datagram scenarios over ::1 instead of 127.0.0.1
    const char* only = nullptr; // --only NAME: the scenarios whose names begin so, alone (for strace and the like)
    IoBackend io  = IoBackend::Auto; // --io: the queue's backend in both modes (the platform's, in engine mode)
};
extern Options g_opt;
extern char    g_work_dir[512];
extern u32     g_errors; // data that came back wrong, drops, failures: anything that must be zero

// The data pattern: a byte for any (stream, offset), cheap enough to verify at line rate.
// The byte needs only the offset's low 21 bits, so it repeats every 2 MB: g_pattern holds
// one period (pattern_init, at startup), and filling or checking is a copy or a compare
// with a constant added, which the compiler does 16 bytes at a time.
constexpr u32 kPatternPeriod = 1u << 21;
extern u8 g_pattern[kPatternPeriod];
void pattern_init();
inline u8 pattern(u32 stream, u64 off) { return (u8)(g_pattern[(u32)off & (kPatternPeriod - 1)] + stream * 29u + 11u); }
// `n` bytes of the pattern from `off`.
inline void pattern_fill(u8* __restrict d, u32 stream, u64 off, u32 n) {
    const u8* __restrict t = g_pattern;
    u8 add = (u8)(stream * 29u + 11u);
    while (n) {
        u32 at = (u32)off & (kPatternPeriod - 1);
        u32 k = kPatternPeriod - at < n ? kPatternPeriod - at : n;
        for (u32 i = 0; i < k; ++i) d[i] = (u8)(t[at + i] + add);
        d += k; off += k; n -= k;
    }
}
// Whether `n` bytes from `off` are the pattern. The differences are or'd with no exit in
// the loop, so it vectorizes as the fill does.
inline bool pattern_check(const u8* d, u32 stream, u64 off, u32 n) {
    const u8* t = g_pattern;
    u8 add = (u8)(stream * 29u + 11u);
    while (n) {
        u32 at = (u32)off & (kPatternPeriod - 1);
        u32 k = kPatternPeriod - at < n ? kPatternPeriod - at : n;
        u8 diff = 0;
        for (u32 i = 0; i < k; ++i) diff |= (u8)(d[i] ^ (u8)(t[at + i] + add));
        if (diff) return false;
        d += k; off += k; n -= k;
    }
    return true;
}

// How long one step of a loop took, as a log2 histogram of microseconds.
struct PumpClock {
    u64 counts[32] = {};
    u64 total = 0;
    f64 worst_ms = 0.0, sum_ms = 0.0;
    void add(f64 ms);
    f64  percentile_ms(f64 p) const; // the upper edge of the bucket the percentile falls in
    f64  avg_ms() const { return total ? sum_ms / (f64)total : 0.0; }
};

// The working set on disk.
bool make_work_dir();
void file_path(char* out, usize cap, u32 i);
bool write_working_set(f64* mb_per_s);
bool evict_working_set();
void remove_working_set();

// What the working set needs from the OS, one source per OS (src/posix/, src/win32/).
// A new directory from a template ending "XXXXXX", replaced in place; *err on failure.
bool workset_make_unique_dir(char* path, i32* err);
// The working set's writes on the disk, not only in the cache.
void workset_flush();

// One pass over the working set through a queue with at most `inflight` reads out.
struct FsJob {
    IoQueue*   q     = nullptr; // the platform's, or one of its own
    IoQueue    own;
    bool       owns  = false;
    Allocator* alloc = nullptr; // where the file data lands
    Array<f64> submitted_at;    // by entry slot
    u32  inflight_max = 64;
    IoPriority priority = IoPriority::Normal;
    u32  next = 0, completed = 0, in_flight = 0;
    u64  bytes = 0;
    f64  lat_sum = 0.0, lat_max = 0.0;
    u32  pumps = 0;
    f64  t0 = 0.0, t1 = 0.0;
    bool failed = false;

    // A null queue makes one of its own on `backend`; otherwise `backend` is ignored.
    bool begin(IoQueue* queue, IoBackend backend, Allocator* data_alloc, u32 inflight, IoPriority prio = IoPriority::Normal);
    bool done() const { return completed == g_opt.files; }
    void submit();            // reads up to the depth
    void reap();              // what the queue has finished
    void step() { submit(); q->pump(); ++pumps; reap(); } // the direct loop's round
    f64  seconds() const { return t1 - t0; }
    f64  mb_per_s() const { return seconds() > 0 ? (f64)bytes / 1048576.0 / seconds() : 0.0; }
    void end();
};

// Bulk mode: each client streams its pattern as chunks; the server echoes; the client
// checks the echo byte by byte against where it expects to be in the stream.
// Line mode: each client sends "N\n" with a sequence number and times the echo.
struct SockJob {
    bool lines = false;
    NetListener listener;
    struct Server { NetSocket sock; } servers[64];
    struct Client {
        NetSocket sock;
        u64 sent = 0, acked = 0;  // bulk: bytes; lines: messages
        u64 line_in_progress = 0; // lines: the number being parsed
        bool parsing = false;
        f64 sent_at[4096];        // lines: by sequence & 4095
    } clients[64];
    u32 n = 0, server_count = 0;
    u8* chunk = nullptr;
    Allocator* alloc = nullptr;
    u64 tx = 0, rx = 0, echoed = 0, verified = 0, round_trips = 0;
    f64 rtt_sum = 0.0, rtt_max = 0.0;
    f64 t0 = 0.0, t1 = 0.0, until = 0.0;
    u32 steps = 0;
    bool failed = false;

    f64 calls_seconds = 0.0; // the main thread's time in this job's step: its sockets' calls
    bool begin(u32 conns, bool line_mode, f64 seconds, Allocator* a);
    bool done() const;
    void step();
    void stop();   // the clock stops now; what is in flight may still land
    void drain();  // steps until every client has its echoes back (bounded)
    f64  seconds() const { return t1 - t0; }
    void end();

private:
    void client_send(Client& c, u32 id);
    void client_receive(Client& c, u32 id, const u8* data, u32 len);
};

// The same scenarios on the I/O queue's streams, the net thread moving the bytes (net slice
// 2, W5). Bulk and Lines are SockJob's; Splice is Bulk with the echo the net thread's own
// (splice(s, s)); Conns holds `n` connections open with one busy; Connect opens and closes
// connections as fast as they complete, 16 at a time. A null queue makes one of its own with
// net attached (the direct loop); otherwise the platform's, net's engine module attached.
//
// With `tls` (net slice 3, W6) every connection is TLS, both ends ours, with the test
// certificates of modules/net_tls/tests/data: an ECDSA or an RSA key. Burst is one TLS
// stream as Bulk, alone for the first half and then beside bursts of 64 handshakes at once.
enum class StreamMode : u8 { Bulk, Lines, Splice, Conns, Connect, Burst };
enum class StreamTls : u8 { None, Ecdsa, Rsa };
struct StreamJob {
    struct Client {
        Handle s, req;
        u64 sent = 0, acked = 0, line = 0;
        bool parsing = false;
        f64* sent_at = nullptr; // Lines: by sequence & 4095
    };
    struct Server { Handle s, splice; };
    StreamMode mode = StreamMode::Bulk;
    StreamTls  tls = StreamTls::None;
    IoQueue*   q = nullptr;
    IoQueue    own;
    bool       owns = false;
    Handle     listener;
    u16        port = 0;
    Array<Client> clients;
    Array<Server> servers;
    u32 n = 0, in_flight = 0;
    u8* chunk = nullptr;
    u64 tx = 0, rx = 0, echoed = 0, verified = 0, round_trips = 0, connects = 0, refused = 0;
    f64 rtt_sum = 0.0, rtt_max = 0.0;
    f64 t0 = 0.0, t1 = 0.0, until = 0.0;
    f64 calls_seconds = 0.0; // the main thread's time in this job's step: the queue's calls
    u32 steps = 0;
    bool failed = false;
    NetStats stats0, stats1; // the net thread's, at the start and the end
    // TLS's settings, from the test certificates, while the job runs.
    IoBytes  tls_root, tls_id;
    NetTls   tls_client, tls_server;
    // Burst: the second half's bursts, and the first half's numbers to read them against.
    int      burst_owner = 0;
    f64      t_split = 0.0;
    u64      rx_split = 0, bursts = 0;
    bool     split = false;

    bool begin(StreamMode m, u32 conns, f64 seconds, IoQueue* queue);
    bool done() const;
    void step();
    void drain();
    f64  seconds() const { return t1 - t0; }
    void end();

private:
    void step_queue();
    void pump_now();
    void step_connects();
    void step_burst();
    void send(Client& c, u32 id);
    void receive(Client& c, u32 id, const u8* data, u32 len);
};

// Datagrams: each client sends datagrams of kNetDatagramSafe bytes, numbered and filled with
// its pattern; one socket echoes each back to where it came from; the client checks every
// byte of what returns. A datagram that does not return is lost, which is counted and is
// not an error (it is UDP); one that returns wrong is.
struct DgramJob {
    NetDatagram server;
    struct Client {
        NetDatagram sock;
        u64 sent = 0, back = 0, lost = 0;
        f64 heard_at = 0.0;       // when the last echo came, to tell a stall from a wait
        f64 sent_at[1024];        // by sequence & 1023
    } clients[64];
    NetAddr to;                   // the echo socket's address
    u32 n = 0;
    u64 tx = 0, rx = 0, echoed = 0, verified = 0, lost = 0, refused_sends = 0;
    f64 rtt_sum = 0.0, rtt_max = 0.0;
    f64 t0 = 0.0, t1 = 0.0, until = 0.0;
    u32 steps = 0;
    bool failed = false;

    bool begin(u32 conns, f64 seconds);
    bool done() const;
    void step();
    void drain();  // steps until every client has its echoes back, or they are given up as lost (bounded)
    f64  seconds() const { return t1 - t0; }
    void end();
};

} // namespace kv
