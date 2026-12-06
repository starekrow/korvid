// sockit2m: the jobs, the working set, and the module whose systems step the jobs
// inside the engine's tick.
#include "korvid/core/path.h"
#include "torture.h"
#include "korvid/core/os_error.h"
#include "korvid/sockit2m/module.h"
#include "korvid/core/format.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/time.h"
#include "korvid/platform/paths.h"
#include <errno.h>
#include "korvid/math/scalar.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace kv {

Options g_opt;
char    g_work_dir[512];
u32     g_errors = 0;
u8      g_pattern[kPatternPeriod];

void pattern_init() {
    for (u32 y = 0; y < kPatternPeriod; ++y) g_pattern[y] = (u8)(y ^ (y >> 7) ^ (y >> 13));
}

// ---- the pump clock -----------------------------------------------------------------------------

void PumpClock::add(f64 ms) {
    ++total; sum_ms += ms;
    if (ms > worst_ms) worst_ms = ms;
    f64 us = ms * 1e3;
    u32 b = us < 1.0 ? 0 : (u32)kv::ceil(kv::log2(us));
    if (b > 31) b = 31;
    ++counts[b];
}

f64 PumpClock::percentile_ms(f64 p) const {
    u64 want = (u64)kv::ceil(p * (f64)total), seen = 0;
    if (want == 0) want = 1;
    for (u32 b = 0; b < 32; ++b) { seen += counts[b]; if (seen >= want) return (f64)(1ull << b) / 1e3; }
    return worst_ms;
}

// ---- the working set ----------------------------------------------------------------------------
// Setup is plain C I/O: the engine reads, it does not write, and the write number is the
// disk's, not the queue's.

bool make_work_dir() {
    LocalPath base;
    if (g_opt.dir) base.setf("%s", g_opt.dir);
    else if (platform_exe_dir(base)) {
        usize n = base.len();
        if (n > 1 && (base.c_str()[n - 1] == '/' || base.c_str()[n - 1] == '\\')) base.truncate((u32)n - 1); // joined with '/' below
    } else {
        base.setf(".");
    }
    format(g_work_dir, sizeof g_work_dir, "%s/sockit2m-XXXXXX", base.c_str());
    i32 err = 0;
    if (!workset_make_unique_dir(g_work_dir, &err)) { KV_ERROR("sockit2m", "cannot create a working directory under '%s': %s", base.c_str(), os_error_text(err)); return false; }
    return true;
}

void file_path(char* out, usize cap, u32 i) { format(out, cap, "%s/f%04u.bin", g_work_dir, i); }

bool write_working_set(f64* mb_per_s) {
    usize size = (usize)g_opt.size_kb * 1024;
    u8* buf = (u8*)mem_alloc(size);
    if (!buf) { KV_ERROR("sockit2m", "no memory for a %u KB file", g_opt.size_kb); return false; }
    f64 t0 = time_now();
    for (u32 i = 0; i < g_opt.files; ++i) {
        pattern_fill(buf, i, 0, (u32)size);
        char path[600];
        file_path(path, sizeof path, i);
        FILE* f = fopen(path, "wb");
        if (!f || fwrite(buf, 1, size, f) != size) { KV_ERROR("sockit2m", "cannot write '%s': %s", path, os_error_text(errno)); if (f) fclose(f); mem_free(buf); return false; }
        fclose(f);
    }
    workset_flush(); // what the disk took, not what the page cache took
    f64 s = time_now() - t0;
    mem_free(buf);
    *mb_per_s = (f64)g_opt.files * (f64)size / 1048576.0 / s;
    return true;
}

// ---- files -----------------------------------------------------------------------------------------

bool FsJob::begin(IoQueue* queue, IoBackend backend, Allocator* data_alloc, u32 inflight, IoPriority prio) {
    if (queue) { q = queue; owns = false; }
    else {
        if (!own.init(nullptr, g_opt.files + 16, backend)) return false;
        q = &own; owns = true;
    }
    if (g_opt.budget_kb >= 0) q->budget.bytes_per_pump = (usize)g_opt.budget_kb * 1024;
    alloc = data_alloc;
    inflight_max = inflight;
    priority = prio;
    if (data_alloc) submitted_at.alloc = data_alloc;
    submitted_at.resize_fill(q->capacity(), 0.0);
    t0 = time_now();
    return true;
}

void FsJob::submit() {
    while (next < g_opt.files && in_flight < inflight_max) {
        char path[600];
        file_path(path, sizeof path, next);
        IoRequest r; r.path = path; r.user = next; r.alloc = alloc; r.priority = priority;
        Handle h = q->read_file(r);
        if (h.is_null()) { failed = true; ++g_errors; return; }
        submitted_at[h.index()] = time_now();
        ++next; ++in_flight;
    }
}

void FsJob::reap() {
    f64 now = time_now();
    usize size = (usize)g_opt.size_kb * 1024;
    Span<const IoCompletion> cs = q->completions();
    for (u32 i = 0; i < cs.len;) {
        IoCompletion c = cs[i];
        if (c.user >= g_opt.files || submitted_at[c.request.index()] == 0.0) { ++i; continue; } // not ours
        if (c.status != IoStatus::Done || c.bytes.size != size) {
            KV_ERROR("sockit2m", "file %llu: status %u size %llu", (unsigned long long)c.user, (u32)c.status, (unsigned long long)c.bytes.size);
            failed = true; ++g_errors;
        } else {
            const u8* d = (const u8*)c.bytes.data;
            u32 stream = (u32)c.user;
            for (usize off = 0; off < size; off += 4093) if (d[off] != pattern(stream, off)) { ++g_errors; failed = true; break; }
            if (d[size - 1] != pattern(stream, size - 1)) { ++g_errors; failed = true; }
            bytes += size;
        }
        f64 lat = now - submitted_at[c.request.index()];
        lat_sum += lat; if (lat > lat_max) lat_max = lat;
        submitted_at[c.request.index()] = 0.0;
        c.bytes.free();
        q->reap(c.request);
        ++completed; --in_flight;
        cs = q->completions();
    }
    if (done() && t1 == 0.0) t1 = time_now();
}

void FsJob::end() {
    if (owns) own.free();
    submitted_at.free();
}

// ---- sockets ------------------------------------------------------------------------------------------

constexpr u32 kServerBuf = 64 * 1024;
constexpr u32 kOutLimit  = 1024 * 1024; // queued bytes a socket may hold before writes are refused
constexpr u32 kFlowMark  = 256 * 1024;  // a client stops writing above this much queued

// A socket call, timed, as StreamJob times the queue's: the network's calls alone.
#define KV_SOCK_TIMED(expr) ([&]() { f64 t_ = time_now(); auto r_ = (expr); calls_seconds += time_now() - t_; return r_; }())

bool SockJob::begin(u32 conns, bool line_mode, f64 seconds, Allocator* a) {
    lines = line_mode;
    alloc = a;
    n = conns > 64 ? 64 : conns;
    if (!listener.open(0)) return false;
    chunk = (u8*)alloc_in(alloc ? alloc : mem_general(), (usize)g_opt.chunk_kb * 1024);
    if (!chunk) { KV_ERROR("sockit2m", "no memory for a %u KB chunk", g_opt.chunk_kb); return false; }
    for (u32 i = 0; i < n; ++i) {
        clients[i] = Client{};
        clients[i].sock.out.alloc = alloc;
        clients[i].sock.out_limit = kOutLimit;
        // The listener hears both loopback addresses: --v6 picks which one the torture runs over.
        if (!net_connect(net_addr_loopback(g_opt.v6 ? NetFamily::V6 : NetFamily::V4, listener.port), &clients[i].sock)) return false;
    }
    // Accept them all before the clock starts.
    f64 deadline = time_now() + 2.0;
    while (server_count < n && time_now() < deadline) {
        Handle fd = listener.accept();
        if (!os_handle_open(fd)) { time_sleep(0.0005); continue; }
        servers[server_count].sock.out.alloc = alloc;
        servers[server_count].sock.out_limit = kOutLimit;
        servers[server_count++].sock.adopt(fd);
    }
    if (server_count < n) { KV_ERROR("sockit2m", "only %u of %u connections accepted", server_count, n); return false; }
    t0 = time_now();
    until = t0 + seconds;
    return true;
}

bool SockJob::done() const { return time_now() >= until; }
void SockJob::stop() { until = time_now(); }

void SockJob::client_send(Client& c, u32 id) {
    if (lines) {
        // Keep up to 2048 lines outstanding; the ring of send times is twice that.
        char buf[16];
        while (c.sent - c.acked < 2048 && c.sock.out.len < kFlowMark) {
            int len = format(buf, sizeof buf, "%llu\n", (unsigned long long)c.sent);
            if (!KV_SOCK_TIMED(c.sock.write(buf, (u32)len))) break;
            c.sent_at[c.sent & 4095] = time_now();
            ++c.sent; tx += (u64)len;
        }
        return;
    }
    u32 size = g_opt.chunk_kb * 1024;
    while (c.sock.out.len < kFlowMark) {
        pattern_fill(chunk, id, c.sent, size);
        if (!KV_SOCK_TIMED(c.sock.write(chunk, size))) break;
        c.sent += size; tx += size;
    }
}

void SockJob::client_receive(Client& c, u32 id, const u8* data, u32 len) {
    rx += len;
    if (lines) {
        for (u32 i = 0; i < len; ++i) {
            char ch = (char)data[i];
            if (ch >= '0' && ch <= '9') { c.line_in_progress = c.line_in_progress * 10 + (u64)(ch - '0'); c.parsing = true; continue; }
            if (ch != '\n') { ++g_errors; failed = true; continue; }
            if (!c.parsing || c.line_in_progress != c.acked) { ++g_errors; failed = true; }
            f64 rtt = time_now() - c.sent_at[c.line_in_progress & 4095];
            rtt_sum += rtt; if (rtt > rtt_max) rtt_max = rtt;
            ++round_trips; ++c.acked;
            c.line_in_progress = 0; c.parsing = false;
        }
        return;
    }
    if (!pattern_check(data, id, c.acked, len)) { ++g_errors; failed = true; }
    c.acked += len; verified += len;
}

void SockJob::step() {
    u8 buf[kServerBuf];
    ++steps;
    for (u32 i = 0; i < server_count; ++i) {
        NetSocket& s = servers[i].sock;
        // Backpressure: do not read more than can be queued back.
        while (s.out.len < kFlowMark) {
            i32 got = KV_SOCK_TIMED(s.read(buf, sizeof buf));
            if (got <= 0) break;
            if (!KV_SOCK_TIMED(s.write(buf, (u32)got))) { ++g_errors; failed = true; }
            echoed += (u64)got;
        }
        { f64 t_ = time_now(); s.flush(); calls_seconds += time_now() - t_; }
    }
    bool sending = !done();
    for (u32 i = 0; i < n; ++i) {
        Client& c = clients[i];
        if (sending) client_send(c, i);
        for (u32 taken = 0; taken < kOutLimit;) { // at most a queue's worth a step, as StreamJob
            i32 got = KV_SOCK_TIMED(c.sock.read(buf, sizeof buf));
            if (got <= 0) break;
            client_receive(c, i, buf, (u32)got);
            taken += (u32)got;
        }
        { f64 t_ = time_now(); c.sock.flush(); calls_seconds += time_now() - t_; }
    }
    if (!sending && t1 == 0.0) t1 = time_now();
}

void SockJob::drain() {
    if (t1 == 0.0) t1 = time_now(); // the clock stops here if no round saw the stop
    f64 deadline = time_now() + 1.0;
    for (;;) {
        bool quiet = true;
        for (u32 i = 0; i < n; ++i) if (clients[i].acked != clients[i].sent) quiet = false;
        if (quiet || time_now() > deadline) break;
        step();
    }
}

void SockJob::end() {
    u64 drops = 0;
    for (u32 i = 0; i < n; ++i) { drops += clients[i].sock.dropped; clients[i].sock.close(); clients[i].sock.out.free(); }
    for (u32 i = 0; i < server_count; ++i) { drops += servers[i].sock.dropped; servers[i].sock.close(); servers[i].sock.out.free(); }
    if (drops) { KV_ERROR("sockit2m", "%llu bytes dropped at the queues", (unsigned long long)drops); ++g_errors; }
    listener.close();
    free_in(alloc ? alloc : mem_general(), chunk, g_opt.chunk_kb * 1024);
    chunk = nullptr;
}

// ---- datagrams ------------------------------------------------------------------------------------------

constexpr u32 kDgramSize   = kNetDatagramSafe;
constexpr u32 kDgramHead   = 12;   // the client's number and the datagram's, before the pattern
// Sent and not yet back, all clients together: past it, they wait. What one socket's receive
// buffer holds at the OS's default (Linux: 208 KB, which is about 90 of these with the
// kernel's own bookkeeping for each): more out at once is more lost, since nothing here
// queues and a datagram the buffer has no room for is gone.
constexpr u32 kDgramOut    = 64;
constexpr f64 kDgramStall  = 0.25; // nothing back for this long with a full window: those are lost

namespace {

void dgram_fill(u8* d, u32 client, u64 seq) {
    memcpy(d, &client, 4);
    memcpy(d + 4, &seq, 8);
    pattern_fill(d + kDgramHead, client, seq * kDgramSize + kDgramHead, kDgramSize - kDgramHead);
}

} // namespace

bool DgramJob::begin(u32 conns, f64 seconds) {
    n = conns > 64 ? 64 : conns;
    const NetFamily f = g_opt.v6 ? NetFamily::V6 : NetFamily::V4;
    if (!server.open(0)) return false; // both families, as a game's port would be
    to = net_addr_loopback(f, server.port);
    for (u32 i = 0; i < n; ++i) {
        clients[i].sent = clients[i].back = clients[i].lost = 0;
        if (!clients[i].sock.open(net_addr_loopback(f, 0))) return false;
    }
    t0 = time_now();
    until = t0 + seconds;
    for (u32 i = 0; i < n; ++i) clients[i].heard_at = t0;
    return true;
}

bool DgramJob::done() const { return time_now() >= until; }

void DgramJob::step() {
    u8 buf[kDgramSize + 64];
    u32 size = 0;
    NetAddr from;
    ++steps;
    // The echo: everything waiting, back to where it came from.
    while (server.recv_from(buf, sizeof buf, &size, &from)) {
        if (server.send_to(from, buf, size)) ++echoed;
    }
    bool sending = !done();
    f64 now = time_now();
    const u32 window = kDgramOut / n ? kDgramOut / n : 1;
    for (u32 i = 0; i < n; ++i) {
        Client& c = clients[i];
        while (c.sock.recv_from(buf, sizeof buf, &size, &from)) {
            u32 who = 0;
            u64 seq = 0;
            bool ok = size == kDgramSize;
            if (ok) { memcpy(&who, buf, 4); memcpy(&seq, buf + 4, 8); ok = who == i && seq < c.sent; }
            ok = ok && pattern_check(buf + kDgramHead, i, seq * kDgramSize + kDgramHead, kDgramSize - kDgramHead);
            if (!ok) { ++g_errors; failed = true; continue; }
            f64 rtt = now - c.sent_at[seq & 1023];
            rtt_sum += rtt; if (rtt > rtt_max) rtt_max = rtt;
            ++c.back; rx += size; verified += size;
            if (c.back + c.lost > c.sent) c.lost = c.sent - c.back; // one given up as lost came back late
            c.heard_at = now;
        }
        // A window that stays full with nothing coming back: what is out is lost, and the client goes on.
        if (c.sent - c.back - c.lost >= window && now - c.heard_at > kDgramStall) { c.lost = c.sent - c.back; c.heard_at = now; }
        while (sending && c.sent - c.back - c.lost < window) {
            dgram_fill(buf, i, c.sent);
            if (!c.sock.send_to(to, buf, kDgramSize)) { ++refused_sends; break; } // the kernel takes no more now: next round
            c.sent_at[c.sent & 1023] = now;
            ++c.sent; tx += kDgramSize;
        }
    }
    if (!sending && t1 == 0.0) t1 = time_now();
}

void DgramJob::drain() {
    if (t1 == 0.0) t1 = time_now();
    f64 deadline = time_now() + 0.5;
    for (;;) {
        bool quiet = true;
        for (u32 i = 0; i < n; ++i) if (clients[i].back + clients[i].lost != clients[i].sent) quiet = false;
        if (quiet || time_now() > deadline) break;
        step();
    }
    for (u32 i = 0; i < n; ++i) lost += clients[i].sent - clients[i].back;
}

void DgramJob::end() {
    u64 cut = server.truncated;
    for (u32 i = 0; i < n; ++i) { cut += clients[i].sock.truncated; clients[i].sock.close(); }
    if (cut) { KV_ERROR("sockit2m", "%llu datagrams cut to the buffer", (unsigned long long)cut); ++g_errors; }
    server.close();
}

// ---- the module -----------------------------------------------------------------------------------------

namespace {

struct Sockit2m {
    FsJob*     fs   = nullptr;
    SockJob*   sock = nullptr;
    DgramJob*  dgram = nullptr;
    StreamJob* stream = nullptr;
    Allocator* general = nullptr;
    u64        ticks = 0;
};

bool sockit2m_startup(Engine&, ModuleInstance& self) {
    Sockit2m* s = arena_push<Sockit2m>(self.arena);
    if (!s) return false;
    s->general = &self.general;
    self.set_state(s);
    return true;
}

// Phase Input: the sockets, one round per tick, the way a CLI or a game's net code runs.
void sockit2m_sockets(TickContext& ctx) {
    Sockit2m& s = ctx.state_as<Sockit2m>();
    ++s.ticks;
    if (s.sock) s.sock->step();
    if (s.dgram) s.dgram->step();
    if (s.stream) s.stream->step();
}

// Phase PreSim, after the platform pumped the queue this frame: reap what landed and
// keep the depth full, the way asset.pump does.
void sockit2m_files(TickContext& ctx) {
    Sockit2m& s = ctx.state_as<Sockit2m>();
    if (!s.fs) return;
    s.fs->reap();
    s.fs->submit();
}

constinit const SystemDesc k_systems[] = {
    {.name = "sockit2m.sockets", .phase = Phase::Input,  .fn = sockit2m_sockets, .main_thread = true},
    {.name = "sockit2m.files",   .phase = Phase::PreSim, .fn = sockit2m_files,   .main_thread = true},
};

} // namespace

KV_MODULE_DEFINE(sockit2m_module) = {
    .name    = "sockit2m",
    .systems = k_systems,
    .startup = sockit2m_startup,
    .memory  = {.reserve = 64 * 1024},
};

void sockit2m_set_jobs(Engine& e, FsJob* fs, SockJob* sock) {
    Sockit2m* s = engine_module_state_as<Sockit2m>(e, "sockit2m");
    if (!s) return;
    s->fs = fs;
    s->sock = sock;
}

void sockit2m_set_stream(Engine& e, StreamJob* stream) {
    if (Sockit2m* s = engine_module_state_as<Sockit2m>(e, "sockit2m")) s->stream = stream;
}

void sockit2m_set_datagrams(Engine& e, DgramJob* dgram) {
    if (Sockit2m* s = engine_module_state_as<Sockit2m>(e, "sockit2m")) s->dgram = dgram;
}

Allocator* sockit2m_allocator(Engine& e) {
    Sockit2m* s = engine_module_state_as<Sockit2m>(e, "sockit2m");
    return s ? s->general : mem_general();
}

} // namespace kv
