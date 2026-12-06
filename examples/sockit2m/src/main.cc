// sockit2m: sock it to me. An I/O torture test the way the engine does I/O:
// nothing blocks, everything is pumped. It writes a working set of files, reads it back
// through the I/O queue on io_uring (cold, then hot) and on the synchronous path with a
// bounded number of requests in flight, blasts loopback TCP through the non-blocking
// sockets with an echo server on the same thread (bulk chunks, then CLI-sized lines),
// and then does the file reads and the socket echo at the same time. Every byte that
// comes back is checked against the pattern that went out.
//
// By default the jobs run inside the engine: the platform module owns the queue and
// pumps it once per frame, "sockit2m.sockets" steps the sockets once per tick in phase
// Input, "sockit2m.files" reaps and refills in PreSim, the frame loop is platform_pump
// plus engine_frame on real time with a fixed tick clock, and the file data lands in the
// module's allocator. That is what a game gets. With --direct the same jobs run in a tight
// loop over the primitives, which is what the primitives can do; --compare prints both.
//
// The numbers: throughput, request latency, message rate and round trip, and how long one
// frame (or one loop step) takes at worst and at the 99th percentile, which is the number
// that says whether the sim would have hitched.
//
//   sockit2m [--dir PATH] [--files N] [--size KB] [--inflight N] [--conns N]
//                    [--chunk KB] [--queue KB] [--seconds S] [--tick-hz N] [--budget KB] [--frame-ms N]
//                    [--quick] [--keep] [--v6] [--direct | --compare] [--only NAME]
//   sockit2m --to PORT [--every MS] [--count N] [--line TEXT]
//
// --to is the lines scenario's twin against another program's CLI (remote.cc), and runs
// nothing else: no working set, no engine.
//
// The working set goes next to the executable unless --dir says otherwise (/tmp is often
// a tmpfs, which would measure memory, not a disk). Files are left behind with --keep.
//
// What it shows: the kernel does work at submission in proportion to the bytes (page cache
// allocation; on a hot cache the whole read), so the queue's byte budget per pump is what
// keeps a frame flat; "both, no budget" lifts it (--budget 0) to show the 30 ms frames
// come back. Cold reads meet the disk and complete asynchronously, which is the case the
// queue is built for. Inside the engine the sockets move once per tick, so their
// throughput is what the kernel buffers hold times the tick rate: --tick-hz shows the
// dependence. The idle scenario flags every read IoPriority::Idle and paces frames at
// --frame-ms (one tick by default): the reads go only through the Work cycle (engine_work,
// the platform's io_idle unit) in the time each frame has left, so the frame stays at its
// budget while the disk is kept busy.
#include "korvid/net_tls/module.h"
#include "remote.h"
#include "torture.h"
#include "korvid/sockit2m/module.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/time.h"
#include "korvid/platform/module.h"
#include <stdlib.h>
#include <string.h>

using namespace kv;

namespace {

// ---- the report ---------------------------------------------------------------------------------
struct Row { char mode[8]; char name[24]; char what[96]; char numbers[64]; char note[400]; };
Row g_rows[64];
u32 g_row_count = 0;
const char* g_mode = "engine";

// Whether a scenario runs: all of them, or those --only names.
bool wanted(const char* name) { return !g_opt.only || strncmp(name, g_opt.only, strlen(g_opt.only)) == 0; }

void report(const char* name, const char* what, const char* numbers, const char* note) {
    if (g_row_count >= KV_COUNTOF(g_rows)) return;
    Row& r = g_rows[g_row_count++];
    format(r.mode, sizeof r.mode, "%s", g_mode);
    format(r.name, sizeof r.name, "%s", name);
    format(r.what, sizeof r.what, "%s", what);
    format(r.numbers, sizeof r.numbers, "%s", numbers);
    format(r.note, sizeof r.note, "%s", note);
}

// The jobs' memory, counted: every block a job asks for (file data the queue reads into, a
// socket's queue, the chunk) goes through this to the allocator behind it (the module's in
// engine mode, the general one in a direct loop), so a scenario can say whether it gave
// back all it took. Counting the whole process instead would also count whatever the
// engine's own threads take meanwhile (the platform's D-Bus connection grows its buffers
// on its thread, some time after startup), which is theirs and is given back at shutdown:
// the count at exit, below, is the one that covers everything.
struct JobMemory {
    Allocator view;            // first: the allocator the jobs are handed
    Allocator* behind = nullptr;
    i64 allocs = 0, bytes = 0; // live; changed from whichever thread allocates (a queue's worker reads into its own block)
};
JobMemory g_jobs;

void* jobs_alloc(Allocator* a, usize size, u32 align) {
    JobMemory* j = (JobMemory*)a;
    void* p = j->behind->alloc(j->behind, size, align);
    if (p) { atomic_add_fetch(&j->allocs, 1, MO_RELAXED); atomic_add_fetch(&j->bytes, (i64)size, MO_RELAXED); }
    return p;
}

void jobs_free(Allocator* a, void* p, usize size) {
    JobMemory* j = (JobMemory*)a;
    if (!p) return;
    j->behind->free(j->behind, p, size);
    atomic_sub_fetch(&j->allocs, 1, MO_RELAXED);
    atomic_sub_fetch(&j->bytes, (i64)size, MO_RELAXED);
}

Allocator* jobs_allocator(Allocator* behind) {
    g_jobs.view.alloc = jobs_alloc;
    g_jobs.view.free = jobs_free;
    g_jobs.view.name = "sockit2m jobs";
    g_jobs.behind = behind;
    return &g_jobs.view;
}

// After a scenario: its jobs have given back all they took. With no engine up (the setup,
// a direct loop) nothing else in the process allocates, and the whole of it is held to
// where it stood before as well.
MemStats g_base;
bool g_engine_up = false;
bool mem_settled(const char* what) {
    bool ok = true;
    i64 allocs = atomic_load(&g_jobs.allocs, MO_RELAXED), bytes = atomic_load(&g_jobs.bytes, MO_RELAXED);
    if (allocs || bytes) {
        KV_ERROR("sockit2m", "%s: %lld allocations, %lld bytes of the jobs' still live", what, (long long)allocs, (long long)bytes);
        ok = false;
    }
    MemStats s = mem_stats();
    if (!g_engine_up && (s.live_allocs != g_base.live_allocs || s.live_bytes != g_base.live_bytes)) {
        KV_ERROR("sockit2m", "%s: %lld allocations, %lld bytes still live", what,
                 (long long)s.live_allocs - (long long)g_base.live_allocs, (long long)s.live_bytes - (long long)g_base.live_bytes);
        ok = false;
    }
    if (!ok) ++g_errors;
    return ok;
}

// ---- the driver: who steps the jobs ----------------------------------------------------------------
// Direct: the job's own step in a tight loop. Engine: platform_pump and engine_frame on
// real time; the module's systems step the jobs at tick and frame rate.

struct Driver {
    Engine* e = nullptr; // null: direct
    u64 ticks_before = 0;
    f64 pace_s = 0.0;     // > 0: frames are paced to this period, idle work in the slack
    f64 idle_s = 0.0;     // what the paced frames spent on idle work
    u64 paced_frames = 0;
    DgramJob* dgram = nullptr; // the datagram echo, while its scenario runs

    IoQueue*   queue() { return e ? platform_io(*e) : nullptr; }
    Allocator* alloc() { return jobs_allocator(e ? sockit2m_allocator(*e) : mem_general()); }
    const char* step_name() const { return e ? "frame" : "pump"; }

    void begin(FsJob* fs, SockJob* sock) {
        if (e) { sockit2m_set_jobs(*e, fs, sock); ticks_before = e->clock.tick_count; }
        idle_s = 0.0; paced_frames = 0;
    }
    // One round; returns how long it took in ms.
    f64 step(FsJob* fs, SockJob* sock) {
        f64 t = time_now();
        if (e) {
            static f64 prev = 0.0;
            f64 now = time_now();
            f64 dt = prev > 0.0 ? now - prev : 0.0;
            prev = now;
            platform_pump(*e);
            engine_frame(*e, dt);
            if (pace_s > 0.0) { // a frame with a deadline: idle work in the slack, then wait for it
                f64 slack = pace_s - (time_now() - t) - 0.0005;
                if (slack > 0.0) idle_s += engine_work(*e, slack);
                f64 busy = (time_now() - t) * 1e3; // the frame's work, idle included; the wait is not work
                f64 left = pace_s - (time_now() - t);
                if (left > 0.0) time_sleep(left);
                ++paced_frames;
                return busy;
            }
        } else {
            if (fs) fs->step();
            if (sock) sock->step();
            if (dgram) dgram->step();
        }
        return (time_now() - t) * 1e3;
    }
    void finish(FsJob* fs, SockJob* sock) {
        if (!e) return;
        sockit2m_set_jobs(*e, nullptr, nullptr);
        KV_UNUSED(fs); KV_UNUSED(sock);
    }
    u64 ticks() const { return e ? e->clock.tick_count - ticks_before : 0; }
};

f64 g_fs_solo_mbs = 0.0, g_sock_solo_mbs = 0.0;

void clock_note(char* out, usize cap, const Driver& d, const PumpClock& clock) {
    if (d.e)
        format(out, cap, "%llu frames, %llu ticks; frame avg %.1f us, p99 <= %.3f ms, worst %.2f ms",
                 (unsigned long long)clock.total, (unsigned long long)d.ticks(), clock.avg_ms() * 1e3, clock.percentile_ms(0.99), clock.worst_ms);
    else
        format(out, cap, "%llu pumps; pump avg %.1f us, p99 <= %.3f ms, worst %.2f ms",
                 (unsigned long long)clock.total, clock.avg_ms() * 1e3, clock.percentile_ms(0.99), clock.worst_ms);
}

// The main thread's time in a job's network calls, in ms: a tick's in engine mode (the job
// steps once a tick, and an unpaced loop runs frames with no tick between), a pump's direct.
f64 calls_per(const Driver& d, const PumpClock& clock, f64 seconds) {
    u64 n = d.e ? d.ticks() : clock.total;
    return n ? seconds * 1e3 / (f64)n : 0.0;
}

void scenario_fs_read(Driver& d, IoBackend backend, const char* name, bool cold) {
    if (!wanted(name)) return;
    // The engine's queue chose its backend at startup (--io); only the direct mode adds the sync row.
    FsJob fs;
    PumpClock clock;
    if (cold && !evict_working_set()) KV_WARN("sockit2m", "could not evict the working set; the cold pass may be warm");
    if (!fs.begin(d.queue(), backend, d.alloc(), g_opt.inflight)) { report(name, "could not start", "", "FAILED"); ++g_errors; return; }
    d.begin(&fs, nullptr);
    while (!fs.done()) clock.add(d.step(&fs, nullptr));
    d.finish(&fs, nullptr);
    char what[96], numbers[64], note[400], cn[160];
    format(what, sizeof what, "%u MB in %u files, %u in flight, %s, %s cache", g_opt.files * g_opt.size_kb / 1024, g_opt.files, g_opt.inflight, fs.q->backend_name(), cold ? "cold" : "hot");
    format(numbers, sizeof numbers, "%8.1f MB/s %8.0f files/s", fs.mb_per_s(), (f64)g_opt.files / fs.seconds());
    clock_note(cn, sizeof cn, d, clock);
    format(note, sizeof note, "latency avg %.2f ms, max %.2f ms; %s%s", fs.lat_sum / g_opt.files * 1e3, fs.lat_max * 1e3, cn, fs.failed ? "; DATA ERRORS" : "");
    report(name, what, numbers, note);
    if (backend == g_opt.io && !cold) g_fs_solo_mbs = fs.mb_per_s();
    fs.end();
    mem_settled(name);
}

void scenario_sockets(Driver& d, bool lines, const char* name) {
    if (!wanted(name)) return;
    SockJob sj;
    PumpClock clock;
    f64 seconds = g_opt.quick ? 1.0 : g_opt.seconds;
    u32 conns = lines ? (g_opt.conns < 4 ? g_opt.conns : 4) : g_opt.conns;
    if (!sj.begin(conns, lines, seconds, d.alloc())) { report(name, "could not start", "", "FAILED"); ++g_errors; sj.end(); return; }
    d.begin(nullptr, &sj);
    while (!sj.done()) clock.add(d.step(nullptr, &sj));
    d.finish(nullptr, &sj);
    sj.drain();
    char what[96], numbers[64], note[400], cn[160];
    f64 s = sj.seconds();
    clock_note(cn, sizeof cn, d, clock);
    if (lines) {
        format(what, sizeof what, "%u conns%s, \"N\\n\" lines echoed, %.0f s", conns, g_opt.v6 ? " over ::1" : "", seconds);
        format(numbers, sizeof numbers, "%8.0f lines/s %7.1f MB/s", (f64)sj.round_trips / s, (f64)(sj.tx + sj.rx) / 1048576.0 / s);
        format(note, sizeof note, "%llu round trips, rtt avg %.3f ms, max %.2f ms; main thread %.3f ms/%s in the sockets' calls; %s%s",
                 (unsigned long long)sj.round_trips, sj.round_trips ? sj.rtt_sum / (f64)sj.round_trips * 1e3 : 0.0, sj.rtt_max * 1e3,
                 calls_per(d, clock, sj.calls_seconds), d.e ? "tick" : "pump", cn, sj.failed ? "; DATA ERRORS" : "");
    } else {
        format(what, sizeof what, "%u conns%s x %u KB chunks echoed, %.0f s", conns, g_opt.v6 ? " over ::1" : "", g_opt.chunk_kb, seconds);
        format(numbers, sizeof numbers, "%8.1f MB/s out %7.1f MB/s back", (f64)sj.tx / 1048576.0 / s, (f64)sj.rx / 1048576.0 / s);
        format(note, sizeof note, "%llu MB verified byte for byte; main thread %.3f ms/%s in the sockets' calls; %s%s", (unsigned long long)(sj.verified / 1048576),
               calls_per(d, clock, sj.calls_seconds), d.e ? "tick" : "pump", cn, sj.failed ? "; DATA ERRORS" : "");
        g_sock_solo_mbs = (f64)sj.rx / 1048576.0 / s;
    }
    report(name, what, numbers, note);
    sj.end();
    mem_settled(name);
}

// The socket scenarios on the I/O queue's streams (net slice 2, W5): the net thread moves the
// bytes; the numbers to read against the polled rows are the frame's and the main thread's
// time in the network's calls.
void scenario_streams(Driver& d, StreamMode mode, u32 conns, const char* name, StreamTls tls = StreamTls::None) {
    if (!wanted(name)) return;
    StreamJob sj;
    sj.tls = tls;
    PumpClock clock;
    f64 seconds = g_opt.quick ? 1.0 : g_opt.seconds;
    if (!sj.begin(mode, conns, seconds, d.queue())) { report(name, "could not start", "", "FAILED"); ++g_errors; sj.end(); return; }
    if (d.e) sockit2m_set_stream(*d.e, &sj);
    d.begin(nullptr, nullptr);
    while (!sj.done()) {
        if (d.e) clock.add(d.step(nullptr, nullptr));
        else { f64 t = time_now(); sj.step(); clock.add((time_now() - t) * 1e3); }
    }
    if (d.e) sockit2m_set_stream(*d.e, nullptr);
    d.finish(nullptr, nullptr);
    sj.drain();
    sj.end();
    char what[96], numbers[64], note[400], cn[160];
    f64 s = sj.seconds();
    clock_note(cn, sizeof cn, d, clock);
    const NetStats& a = sj.stats0;
    const NetStats& b = sj.stats1;
    u64 passes = b.passes - a.passes, wakes = b.main_wakes - a.main_wakes, sleeps = b.sleeps - a.sleeps;
    f64 busy = b.busy_seconds - a.busy_seconds;
    char main[200];
    format(main, sizeof main, "main thread %.3f ms/%s in the queue's calls; %.0f wakes/s of the net thread (%llu sleeps); thread %.1f us/pass, %llu passes",
           calls_per(d, clock, sj.calls_seconds), d.e ? "tick" : "pump", (f64)wakes / s, (unsigned long long)sleeps,
           passes ? busy * 1e6 / (f64)passes : 0.0, (unsigned long long)passes);
    if (mode == StreamMode::Lines) {
        format(what, sizeof what, "%u streams%s, \"N\\n\" lines echoed, %.0f s", conns, g_opt.v6 ? " over ::1" : "", seconds);
        format(numbers, sizeof numbers, "%8.0f lines/s %7.1f MB/s", (f64)sj.round_trips / s, (f64)(sj.tx + sj.rx) / 1048576.0 / s);
        format(note, sizeof note, "rtt avg %.3f ms, max %.2f ms; %s; %s%s", sj.round_trips ? sj.rtt_sum / (f64)sj.round_trips * 1e3 : 0.0, sj.rtt_max * 1e3,
               main, cn, sj.failed ? "; DATA ERRORS" : "");
    } else if (mode == StreamMode::Connect) {
        format(what, sizeof what, "connects and closes%s, 16 at a time%s, %.0f s", tls == StreamTls::Rsa ? ", TLS with RSA 2048" : tls != StreamTls::None ? ", TLS with ECDSA P-256" : "",
               g_opt.v6 ? " over ::1" : "", seconds);
        format(numbers, sizeof numbers, "%8.0f %s/s", (f64)sj.connects / s, tls != StreamTls::None ? "handshakes" : "connects");
        format(note, sizeof note, "%llu connects; thread's longest pass %.2f ms; %s; %s%s", (unsigned long long)sj.connects, b.longest_pass * 1e3, main, cn,
               sj.failed ? "; ERRORS" : "");
    } else if (mode == StreamMode::Burst) {
        f64 alone = sj.t_split - sj.t0, beside = sj.t1 - sj.t_split;
        f64 mb_alone = alone > 0.0 ? (f64)sj.rx_split / 1048576.0 / alone : 0.0, mb_beside = beside > 0.0 ? (f64)(sj.rx - sj.rx_split) / 1048576.0 / beside : 0.0;
        format(what, sizeof what, "1 TLS stream, then beside bursts of 64 handshakes, %.0f s", seconds);
        format(numbers, sizeof numbers, "%7.1f MB/s, %7.1f in bursts", mb_alone, mb_beside);
        format(note, sizeof note, "the stream at %.0f%% of alone; %.0f handshakes/s in %llu bursts; the net thread's longest pass %.2f ms, the handshake thread's %.2f ms; %s; %s%s",
               mb_alone > 0.0 ? 100.0 * mb_beside / mb_alone : 0.0, beside > 0.0 ? (f64)sj.connects / beside : 0.0, (unsigned long long)sj.bursts,
               b.longest_pass * 1e3, b.hs_longest_pass * 1e3, main, cn, sj.failed ? "; DATA ERRORS" : "");
    } else {
        format(what, sizeof what, "%u %sstreams%s%s x %u KB chunks echoed%s, %.0f s", conns, tls != StreamTls::None ? "TLS " : "", mode == StreamMode::Conns ? " (one busy)" : "",
               g_opt.v6 ? " over ::1" : "", g_opt.chunk_kb, mode == StreamMode::Splice ? " by splice" : "", seconds);
        format(numbers, sizeof numbers, "%8.1f MB/s out %7.1f MB/s back", (f64)sj.tx / 1048576.0 / s, (f64)sj.rx / 1048576.0 / s);
        format(note, sizeof note, "%llu MB verified; %llu writes refused; %s; %s%s", (unsigned long long)(sj.verified / 1048576),
               (unsigned long long)sj.refused, main, cn, sj.failed ? "; DATA ERRORS" : "");
    }
    report(name, what, numbers, note);
    mem_settled(name);
}

// An echo over UDP at the size that crosses the internet whole: what a game's netcode sends.
void scenario_datagrams(Driver& d, const char* name) {
    if (!wanted(name)) return;
    static DgramJob dj; // its clients' rings of send times are large for a stack
    dj = DgramJob{};
    PumpClock clock;
    f64 seconds = g_opt.quick ? 1.0 : g_opt.seconds;
    if (!dj.begin(g_opt.conns, seconds)) { report(name, "could not start", "", "FAILED"); ++g_errors; dj.end(); return; }
    d.dgram = &dj;
    if (d.e) sockit2m_set_datagrams(*d.e, &dj);
    d.begin(nullptr, nullptr);
    while (!dj.done()) clock.add(d.step(nullptr, nullptr));
    d.finish(nullptr, nullptr);
    if (d.e) sockit2m_set_datagrams(*d.e, nullptr);
    d.dgram = nullptr;
    dj.drain();
    char what[96], numbers[64], note[400], cn[160];
    f64 s = dj.seconds();
    u64 sent = dj.tx / kNetDatagramSafe, back = dj.rx / kNetDatagramSafe;
    clock_note(cn, sizeof cn, d, clock);
    format(what, sizeof what, "%u sockets%s, %u-byte datagrams echoed, %.0f s", dj.n, g_opt.v6 ? " over ::1" : "", kNetDatagramSafe, seconds);
    format(numbers, sizeof numbers, "%8.0f dgrams/s %7.1f MB/s", (f64)back / s, (f64)dj.rx / 1048576.0 / s);
    format(note, sizeof note, "%llu sent, %llu back and verified, %llu lost, %llu sends the kernel would not take; rtt avg %.3f ms, max %.2f ms; %s%s",
             (unsigned long long)sent, (unsigned long long)back, (unsigned long long)dj.lost, (unsigned long long)dj.refused_sends,
             back ? dj.rtt_sum / (f64)back * 1e3 : 0.0, dj.rtt_max * 1e3, cn, dj.failed ? "; DATA ERRORS" : "");
    report(name, what, numbers, note);
    if (!back) { KV_ERROR("sockit2m", "no datagram came back"); ++g_errors; }
    dj.end();
    mem_settled(name);
}

// Files and sockets together, for as long as the file pass takes.
void scenario_both(Driver& d, u32 inflight, const char* name) {
    if (!wanted(name)) return;
    FsJob fs;
    SockJob sj;
    PumpClock clock;
    if (!fs.begin(d.queue(), g_opt.io, d.alloc(), inflight) || !sj.begin(g_opt.conns, false, 3600.0, d.alloc())) {
        report(name, "could not start", "", "FAILED"); ++g_errors; fs.end(); sj.end(); return;
    }
    d.begin(&fs, &sj);
    while (!fs.done()) clock.add(d.step(&fs, &sj));
    sj.stop();
    d.step(&fs, &sj); // one more round so the sockets see the stop
    d.finish(&fs, &sj);
    sj.drain();
    f64 s = sj.seconds();
    f64 fs_mbs = fs.mb_per_s(), sock_mbs = s > 0 ? (f64)sj.rx / 1048576.0 / s : 0.0;
    char what[96], numbers[64], note[400], cn[160];
    clock_note(cn, sizeof cn, d, clock);
    usize budget = fs.q->budget.bytes_per_pump;
    if (budget) format(what, sizeof what, "reads (%s, %u in flight, %llu MB/pump) + %u echo conns", fs.q->backend_name(), inflight, (unsigned long long)(budget >> 20), g_opt.conns);
    else        format(what, sizeof what, "reads (%s, %u in flight, no budget) + %u echo conns", fs.q->backend_name(), inflight, g_opt.conns);
    format(numbers, sizeof numbers, "%8.1f MB/s files %6.1f MB/s sock", fs_mbs, sock_mbs);
    format(note, sizeof note, "files at %.0f%% of solo, sockets at %.0f%% of solo; file latency avg %.2f ms, max %.2f ms; %s%s",
             g_fs_solo_mbs > 0 ? 100.0 * fs_mbs / g_fs_solo_mbs : 0.0, g_sock_solo_mbs > 0 ? 100.0 * sock_mbs / g_sock_solo_mbs : 0.0,
             fs.lat_sum / g_opt.files * 1e3, fs.lat_max * 1e3, cn, fs.failed || sj.failed ? "; DATA ERRORS" : "");
    report(name, what, numbers, note);
    fs.end();
    sj.end();
    mem_settled(name);
}

// Every read at idle priority, frames paced: the disk is served only from the slack.
void scenario_idle(Driver& d, bool cold, const char* name) {
    if (!wanted(name)) return;
    if (!d.e) return;
    FsJob fs;
    PumpClock clock;
    if (cold && !evict_working_set()) KV_WARN("sockit2m", "could not evict the working set; the cold pass may be warm");
    if (!fs.begin(d.queue(), g_opt.io, d.alloc(), g_opt.files, IoPriority::Idle)) { report(name, "could not start", "", "FAILED"); ++g_errors; return; }
    IoQueue* q = d.queue();
    u64 idle_calls0 = q->idle_calls, idle_bytes0 = q->idle_bytes;
    f64 period = g_opt.frame_ms > 0.0 ? g_opt.frame_ms * 1e-3 : 1.0 / g_opt.tick_hz;
    d.pace_s = period;
    d.begin(&fs, nullptr);
    while (!fs.done()) clock.add(d.step(&fs, nullptr));
    d.finish(&fs, nullptr);
    d.pace_s = 0.0;
    char what[96], numbers[64], note[400];
    format(what, sizeof what, "%u MB idle-priority reads, frames paced at %.1f ms, %s cache", g_opt.files * g_opt.size_kb / 1024, period * 1e3, cold ? "cold" : "hot");
    format(numbers, sizeof numbers, "%8.1f MB/s %8.0f files/s", fs.mb_per_s(), (f64)g_opt.files / fs.seconds());
    format(note, sizeof note, "latency avg %.2f ms, max %.2f ms; %llu frames, idle %.2f ms/frame in %llu calls, %llu MB admitted idle; frame worst %.2f ms of work incl. idle%s",
             fs.lat_sum / g_opt.files * 1e3, fs.lat_max * 1e3, (unsigned long long)d.paced_frames,
             d.paced_frames ? d.idle_s / (f64)d.paced_frames * 1e3 : 0.0, (unsigned long long)(q->idle_calls - idle_calls0),
             (unsigned long long)((q->idle_bytes - idle_bytes0) >> 20), clock.worst_ms, fs.failed ? "; DATA ERRORS" : "");
    report(name, what, numbers, note);
    fs.end();
    mem_settled(name);
}

void run_all(Driver& d) {
    scenario_fs_read(d, g_opt.io, "fs read cold", true);
    scenario_fs_read(d, g_opt.io, "fs read hot", false);
    if (!d.e && g_opt.io != IoBackend::Sync) scenario_fs_read(d, IoBackend::Sync, "fs read sync", false);
    scenario_sockets(d, false, "sockets bulk");
    scenario_sockets(d, true, "sockets lines");
    scenario_streams(d, StreamMode::Bulk, g_opt.conns, "stream bulk");
    scenario_streams(d, StreamMode::Lines, g_opt.conns < 4 ? g_opt.conns : 4, "stream lines");
    scenario_streams(d, StreamMode::Splice, g_opt.conns, "stream splice");
    scenario_streams(d, StreamMode::Conns, 16, "stream conns 16");
    scenario_streams(d, StreamMode::Conns, 256, "stream conns 256");
    if (!g_opt.quick) scenario_streams(d, StreamMode::Conns, 1024, "stream conns 1024");
    scenario_streams(d, StreamMode::Connect, 0, "stream connect");
    scenario_streams(d, StreamMode::Bulk, g_opt.conns, "tls bulk", StreamTls::Ecdsa);
    scenario_streams(d, StreamMode::Splice, g_opt.conns, "tls splice", StreamTls::Ecdsa);
    scenario_streams(d, StreamMode::Connect, 0, "tls handshakes", StreamTls::Ecdsa);
    scenario_streams(d, StreamMode::Connect, 0, "tls handshakes rsa", StreamTls::Rsa);
    scenario_streams(d, StreamMode::Burst, 1, "tls burst", StreamTls::Ecdsa);
    scenario_datagrams(d, "datagrams");
    scenario_both(d, g_opt.inflight, "both");
    if (g_opt.budget_kb != 0) { // the same with the byte budget lifted: what the budget buys
        i64 saved = g_opt.budget_kb;
        g_opt.budget_kb = 0;
        scenario_both(d, g_opt.inflight, "both, no budget");
        g_opt.budget_kb = saved;
    }
    scenario_idle(d, true, "idle reads cold");
    scenario_idle(d, false, "idle reads hot");
}

bool run_engine_mode() {
    g_mode = "engine";
    Engine e;
    e.clock.tick_dt = 1.0 / g_opt.tick_hz;
    PlatformMounts mounts;
    mounts.io_backend = g_opt.io; // the platform's queue on the backend asked for
    platform_configure_mounts(mounts);
    LogLevel was = log_level();
    log_set_level(LogLevel::Warn); // the schedule log, once, is enough
    bool ok = engine_init(e, kv_module_list());
    log_set_level(was);
    if (!ok) { KV_ERROR("sockit2m", "engine_init failed"); return false; }
    IoQueue* q = platform_io(e);
    if (!q) { KV_ERROR("sockit2m", "no platform queue"); engine_shutdown(e); return false; }
    print("engine: platform queue on %s, tick %.0f Hz, up to %u ticks per frame\n", q->backend_name(), g_opt.tick_hz, e.clock.max_ticks_per_frame);
    g_engine_up = true; // its threads allocate as they please: each scenario answers for the jobs' memory alone
    Driver d; d.e = &e;
    run_all(d);
    engine_shutdown(e);
    g_engine_up = false;
    return true;
}

void run_direct_mode() {
    g_mode = "direct";
    net_tls_use(net_tls_os()); // no engine here to install it: the tls scenarios' backend
    g_base = mem_stats();
    Driver d;
    run_all(d);
}

} // namespace

int main(int argc, char** argv) {
    RemoteOptions remote;
    bool to = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--to") == 0 && i + 1 < argc) { remote.port = (u16)atoi(argv[++i]); to = true; }
        else if (strcmp(argv[i], "--every") == 0 && i + 1 < argc) remote.every_ms = atof(argv[++i]);
        else if (strcmp(argv[i], "--count") == 0 && i + 1 < argc) remote.count = (u32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--line") == 0 && i + 1 < argc) remote.line = argv[++i];
    }
    if (to) {
        if (!remote.port || !remote.count) { print_err("usage: %s --to PORT [--every MS] [--count N] [--line TEXT]\n", argv[0]); return 2; }
        int code = run_remote(remote);
        names_shutdown();
        mem_shutdown();
        return code;
    }
    pattern_init();
    Options& o = g_opt;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) o.dir = argv[++i];
        else if (strcmp(argv[i], "--files") == 0 && i + 1 < argc) o.files = (u32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) o.size_kb = (u32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--inflight") == 0 && i + 1 < argc) o.inflight = (u32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--conns") == 0 && i + 1 < argc) o.conns = (u32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--chunk") == 0 && i + 1 < argc) o.chunk_kb = (u32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--queue") == 0 && i + 1 < argc) o.queue_kb = (u32)atoi(argv[++i]);
        else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) o.seconds = atof(argv[++i]);
        else if (strcmp(argv[i], "--tick-hz") == 0 && i + 1 < argc) o.tick_hz = atof(argv[++i]);
        else if (strcmp(argv[i], "--budget") == 0 && i + 1 < argc) o.budget_kb = atoll(argv[++i]);
        else if (strcmp(argv[i], "--frame-ms") == 0 && i + 1 < argc) o.frame_ms = atof(argv[++i]);
        else if (strcmp(argv[i], "--quick") == 0) o.quick = true;
        else if (strcmp(argv[i], "--keep") == 0) o.keep = true;
        else if (strcmp(argv[i], "--v6") == 0) o.v6 = true;
        else if (strcmp(argv[i], "--direct") == 0) o.direct = true;
        else if (strcmp(argv[i], "--compare") == 0) o.compare = true;
        else if (strcmp(argv[i], "--only") == 0 && i + 1 < argc) o.only = argv[++i];
        else if (strcmp(argv[i], "--io") == 0 && i + 1 < argc && !strcmp(argv[i + 1], "sync")) { o.io = IoBackend::Sync; ++i; }
        else if (strcmp(argv[i], "--io") == 0 && i + 1 < argc && (!strcmp(argv[i + 1], "ring") || !strcmp(argv[i + 1], "uring"))) { o.io = IoBackend::Ring; ++i; }
        else { print_err("usage: %s [--dir PATH] [--files N] [--size KB] [--inflight N] [--conns N] [--chunk KB] [--queue KB] [--seconds S] [--tick-hz N] [--budget KB] [--frame-ms N] [--io sync|ring] [--quick] [--keep] [--v6] [--direct | --compare] [--only NAME]\n", argv[0]); return 2; }
    }
    if (o.quick) { o.files = o.files > 32 ? 32 : o.files; o.size_kb = o.size_kb > 256 ? 256 : o.size_kb; }
    if (o.files < 1) o.files = 1;
    if (o.size_kb < 1) o.size_kb = 1;
    if (o.inflight < 1) o.inflight = 1;
    if (o.conns < 1) o.conns = 1;
    if (o.conns > 64) o.conns = 64;
    if (o.chunk_kb < 1) o.chunk_kb = 1;
    if (o.queue_kb < o.chunk_kb) o.queue_kb = o.chunk_kb; // a chunk must fit
    if (o.tick_hz < 1.0) o.tick_hz = 1.0;
    if (!make_work_dir()) return 1;
    print("sockit2m: %u files x %u KB = %u MB in %s, %u reads in flight, %u connections, %u KB chunks, %.0f s per socket run%s\n",
           o.files, o.size_kb, o.files * o.size_kb / 1024, g_work_dir, o.inflight, o.conns, o.chunk_kb, o.quick ? 1.0 : o.seconds, o.quick ? ", quick" : "");

    g_base = mem_stats();
    f64 write_mbs = 0.0;
    if (!write_working_set(&write_mbs)) { remove_working_set(); return 1; }
    char what[96], numbers[64];
    format(what, sizeof what, "%u files x %u KB, fwrite then sync", o.files, o.size_kb);
    format(numbers, sizeof numbers, "%8.1f MB/s", write_mbs);
    g_mode = "setup";
    report("fs write", what, numbers, "synchronous; the disk's write number");
    mem_settled("fs write");

    if (!o.direct) run_engine_mode();
    if (o.direct || o.compare) run_direct_mode();

    print("\n%-7s %-16s %-62s %-34s %s\n", "mode", "scenario", "what", "numbers", "notes");
    for (u32 i = 0; i < g_row_count; ++i) {
        const Row& r = g_rows[i];
        print("%-7s %-16s %-62s %-34s %s\n", r.mode, r.name, r.what, r.numbers, r.note);
    }
    if (!o.keep) remove_working_set();
    else print("\nworking set kept in %s\n", g_work_dir);
    // Everything, the engine's included, with every thread of its gone: nothing is live.
    MemStats s = mem_stats();
    if (s.live_allocs || s.live_bytes) { KV_ERROR("sockit2m", "memory still live at exit"); ++g_errors; }
    print("\n%s: %u errors; memory at exit: %llu live allocations, %llu bytes\n", g_errors ? "FAILED" : "ok", g_errors,
           (unsigned long long)s.live_allocs, (unsigned long long)s.live_bytes);
    names_shutdown();
    mem_shutdown();
    return g_errors ? 1 : 0;
}
