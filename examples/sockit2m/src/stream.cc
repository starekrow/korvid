// sockit2m: the socket scenarios again on the I/O queue's streams (net slice 2, W5). The same
// echo server on the same thread, the same clients, the same pattern; what moves the bytes is
// the net thread, and the main thread only copies them in and out of the streams' queues.
// What should change is not the throughput (a tick still moves what its queues hold) but the
// frame's cost: the time the main thread spends in the network's calls, which is timed here
// for both jobs, and its wakes of the net thread.
#include "torture.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/time.h"
#include "korvid/net/net.h"
#include "korvid/core/test.h"
#include <string.h>

namespace kv {

namespace {

constexpr u32 kIdleLimit   = 4 * 1024;    // an idle connection's, in `stream conns`
constexpr u32 kStreamFlowMark    = 256 * 1024;  // a client stops writing above this much unsent
constexpr u32 kStreamReadBuf     = 64 * 1024;

// The completions of one owner, each handed to fn.
template <class F> void reap_all(IoQueue& q, const void* owner, F&& fn) {
    for (u32 i = 0; i < q.completions(owner).len;) {
        IoCompletion c = q.completions(owner)[i];
        q.reap(c.request);
        fn(c);
    }
}

// A queue call, timed: what the main thread spends in the network's calls, and nothing of
// the test's own work (the pattern made and checked).
struct Timed {
    f64& sum;
    f64  t0;
    explicit Timed(f64& s) : sum(s), t0(time_now()) {}
    ~Timed() { sum += time_now() - t0; }
};
#define KV_TIMED(expr) ([&]() { Timed timed_(calls_seconds); return (expr); }())

} // namespace

namespace {

IoBytes test_cert(const char* name) {
    char rel[128], path[1200];
    format(rel, sizeof rel, "modules/net_tls/tests/data/%s", name);
    test_source_path(path, sizeof path, rel);
    IoBytes b;
    if (!io_read_file(path, &b)) KV_ERROR("sockit2m", "tls: no %s", path);
    return b;
}

} // namespace

bool StreamJob::begin(StreamMode m, u32 conns, f64 seconds, IoQueue* queue) {
    mode = m;
    n = conns;
    if (tls != StreamTls::None) {
        tls_root = test_cert("root.pem");
        tls_id = test_cert(tls == StreamTls::Rsa ? "server-rsa.p12" : "server.p12");
        if (!tls_root.data || !tls_id.data) return false;
        tls_client.trust = NetTrust::Only;
        tls_client.roots = Span<const u8>((const u8*)tls_root.data, (u32)tls_root.size);
        tls_server.identity.pkcs12 = Span<const u8>((const u8*)tls_id.data, (u32)tls_id.size);
        tls_server.identity.password = "korvid-test";
    }
    const NetTls* client_tls = tls != StreamTls::None ? &tls_client : nullptr;
    if (queue) q = queue;
    else {
        if (!own.init(mem_general(), 64, IoBackend::Sync) || !net_attach(own, nullptr, conns * 2 + 64)) return false;
        q = &own;
        owns = true;
    }
    net_stats(*q, &stats0);
    clients.alloc = servers.alloc = mem_general();
    clients.resize_fill(n, Client{});
    NetListenRequest lr;
    lr.owner = &servers;
    lr.waiting = 64;
    lr.backlog = 1024;
    lr.in_limit = lr.out_limit = m == StreamMode::Conns || m == StreamMode::Connect ? kIdleLimit : g_opt.queue_kb * 1024;
    lr.tls = tls != StreamTls::None ? &tls_server : nullptr;
    Handle lreq = net_listen(*q, lr);
    f64 deadline = time_now() + 5.0;
    while (listener.is_null() && time_now() < deadline) {
        pump_now();
        reap_all(*q, &servers, [&](const IoCompletion& c) { if (c.request == lreq && c.status == IoStatus::Done) listener = c.made; });
        if (listener.is_null()) time_sleep(0.0002);
    }
    NetListenerInfo li;
    if (listener.is_null() || !net_listener_info(*q, listener, &li)) { KV_ERROR("sockit2m", "stream: no listener"); return false; }
    port = li.port;
    if (m == StreamMode::Connect) { t0 = time_now(); until = t0 + seconds; return true; }
    if (m == StreamMode::Burst) n = 1;
    for (u32 i = 0; i < n; ++i) {
        NetConnectRequest r;
        r.to = net_addr_loopback(g_opt.v6 ? NetFamily::V6 : NetFamily::V4, port);
        r.owner = &clients;
        r.user = i;
        r.tls = client_tls;
        bool busy = m != StreamMode::Conns || i == 0;
        r.in_limit = r.out_limit = busy ? g_opt.queue_kb * 1024 : kIdleLimit;
        clients[i].req = net_connect(*q, r);
    }
    // Every connection made, and taken by the server, before the clock starts.
    u32 made = 0;
    deadline = time_now() + 10.0;
    while ((made < n || servers.len < n) && time_now() < deadline) {
        pump_now();
        reap_all(*q, &clients, [&](const IoCompletion& c) {
            if (c.status != IoStatus::Done) return;
            clients[(u32)c.user].s = c.made;
            ++made;
        });
        reap_all(*q, &servers, [&](const IoCompletion& c) {
            if (c.status != IoStatus::Done || c.made.is_null()) return;
            servers.push(Server{c.made, Handle{}});
            if (mode == StreamMode::Splice) {
                IoSpliceRequest sr;
                sr.from = sr.to = c.made;
                sr.owner = &servers;
                servers.last().splice = q->splice(sr); // the echo is the net thread's: no tick touches it
            }
        });
        if (made < n || servers.len < n) time_sleep(0.0002);
    }
    if (made < n || servers.len < n) { KV_ERROR("sockit2m", "stream: %u of %u connected, %u taken", made, n, servers.len); return false; }
    chunk = (u8*)mem_alloc((usize)g_opt.chunk_kb * 1024);
    if (!chunk) { KV_ERROR("sockit2m", "stream: no memory for a %u KB chunk", g_opt.chunk_kb); return false; }
    if (mode == StreamMode::Lines)
        for (Client& c : clients) {
            c.sent_at = (f64*)mem_alloc(sizeof(f64) * 4096);
            if (!c.sent_at) { KV_ERROR("sockit2m", "stream: no memory for the line times"); return false; }
        }
    t0 = time_now();
    until = t0 + seconds;
    t_split = t0 + seconds / 2.0;
    return true;
}

void StreamJob::step_queue() { if (owns) q->pump(); }

// Setup and teardown: the queue pumped here whoever owns it, since no frame runs meanwhile.
void StreamJob::pump_now() { q->pump(); }

bool StreamJob::done() const { return time_now() >= until; }

void StreamJob::step() {
    { Timed timed(calls_seconds); step_queue(); }
    ++steps;
    if (mode == StreamMode::Connect) { step_connects(); return; }
    if (mode == StreamMode::Burst) step_burst();
    static u8 buf[kStreamReadBuf];
    // The echo server, where the tick echoes: what fits back, read and written.
    if (mode != StreamMode::Splice)
        for (Server& sv : servers) {
            for (;;) {
                u32 room = KV_TIMED(q->room(sv.s));
                if (!room) break;
                i32 got = KV_TIMED(q->read(sv.s, buf, room < sizeof buf ? room : (u32)sizeof buf));
                if (got <= 0) break;
                if (!KV_TIMED(q->write(sv.s, buf, (u32)got))) { ++g_errors; failed = true; }
                echoed += (u64)got;
            }
        }
    bool sending = !done();
    for (u32 i = 0; i < n; ++i) {
        if (mode == StreamMode::Conns && i) continue; // the idle ones: open, and nothing else
        Client& c = clients[i];
        if (sending) send(c, i);
        // At most a queue's worth a step: with a peer that answers at once (a splice), reading
        // until nothing is left would never end the step.
        for (u32 taken = 0; taken < g_opt.queue_kb * 1024;) {
            i32 got = KV_TIMED(q->read(c.s, buf, sizeof buf));
            if (got <= 0) break;
            receive(c, i, buf, (u32)got);
            taken += (u32)got;
        }
    }
    if (!sending && t1 == 0.0) t1 = time_now();
}

void StreamJob::send(Client& c, u32 id) {
    if (mode == StreamMode::Lines) {
        char line[16];
        while (c.sent - c.acked < 2048 && KV_TIMED(q->unsent(c.s)) < kStreamFlowMark) {
            int len = format(line, sizeof line, "%llu\n", (unsigned long long)c.sent);
            if (!KV_TIMED(q->write(c.s, line, (u32)len))) break;
            c.sent_at[c.sent & 4095] = time_now();
            ++c.sent;
            tx += (u64)len;
        }
        return;
    }
    u32 size = g_opt.chunk_kb * 1024;
    while (q->unsent(c.s) < kStreamFlowMark && KV_TIMED(q->room(c.s)) >= size) {
        pattern_fill(chunk, id, c.sent, size);
        if (!KV_TIMED(q->write(c.s, chunk, size))) break;
        c.sent += size;
        tx += size;
    }
}

void StreamJob::receive(Client& c, u32 id, const u8* data, u32 len) {
    rx += len;
    if (mode == StreamMode::Lines) {
        for (u32 i = 0; i < len; ++i) {
            char ch = (char)data[i];
            if (ch >= '0' && ch <= '9') { c.line = c.line * 10 + (u64)(ch - '0'); c.parsing = true; continue; }
            if (ch != '\n' || !c.parsing || c.line != c.acked) { ++g_errors; failed = true; }
            f64 rtt = time_now() - c.sent_at[c.line & 4095];
            rtt_sum += rtt;
            if (rtt > rtt_max) rtt_max = rtt;
            ++round_trips;
            ++c.acked;
            c.line = 0;
            c.parsing = false;
        }
        return;
    }
    if (!pattern_check(data, id, c.acked, len)) { ++g_errors; failed = true; }
    c.acked += len;
    verified += len;
}

// `tls burst`'s second half: 64 handshakes at once, the next 64 when all of those are in;
// the server closes what it takes beyond the one busy stream.
void StreamJob::step_burst() {
    if (!split && time_now() >= t_split) { split = true; rx_split = rx; }
    reap_all(*q, &burst_owner, [&](const IoCompletion& c) {
        --in_flight;
        if (c.status == IoStatus::Done) { ++connects; q->close(c.made); } else { ++g_errors; failed = true; }
    });
    reap_all(*q, &servers, [&](const IoCompletion& c) { if (!c.made.is_null()) q->close(c.made); });
    if (!split || done() || in_flight) return;
    for (u32 i = 0; i < 64; ++i) {
        NetConnectRequest r;
        r.to = net_addr_loopback(g_opt.v6 ? NetFamily::V6 : NetFamily::V4, port);
        r.owner = &burst_owner;
        r.tls = &tls_client;
        r.in_limit = r.out_limit = kIdleLimit;
        if (net_connect(*q, r).is_null()) break;
        ++in_flight;
    }
    ++bursts;
}

// `stream connect`: up to 16 connects out at once, each closed as it completes, the server
// closing what it took.
void StreamJob::step_connects() {
    reap_all(*q, &clients, [&](const IoCompletion& c) {
        --in_flight;
        if (c.status == IoStatus::Done) { ++connects; q->close(c.made); } else { ++g_errors; failed = true; }
    });
    reap_all(*q, &servers, [&](const IoCompletion& c) { if (!c.made.is_null()) q->close(c.made); });
    while (!done() && in_flight < 16) {
        NetConnectRequest r;
        r.to = net_addr_loopback(g_opt.v6 ? NetFamily::V6 : NetFamily::V4, port);
        r.owner = &clients;
        r.in_limit = r.out_limit = kIdleLimit;
        r.tls = tls != StreamTls::None ? &tls_client : nullptr;
        if (net_connect(*q, r).is_null()) break;
        ++in_flight;
    }
    if (done() && t1 == 0.0) t1 = time_now();
}

void StreamJob::drain() {
    if (t1 == 0.0) t1 = time_now();
    f64 deadline = time_now() + 2.0;
    for (;;) {
        bool quiet = mode == StreamMode::Connect || mode == StreamMode::Burst ? in_flight == 0 : true;
        if (mode != StreamMode::Connect)
            for (u32 i = 0; i < n; ++i) if ((mode != StreamMode::Conns || i == 0) && clients[i].acked != clients[i].sent) quiet = false;
        if (quiet || time_now() > deadline) break;
        if (!owns) pump_now();
        step();
        time_sleep(0.0001);
    }
}

void StreamJob::end() {
    net_stats(*q, &stats1);
    for (Client& c : clients) {
        if (!c.s.is_null()) { IoStreamInfo si; if (q->stream_info(c.s, &si)) refused += si.refused; q->close(c.s); }
        if (c.sent_at) mem_free(c.sent_at);
    }
    for (Server& sv : servers) {
        if (!sv.splice.is_null()) q->cancel(sv.splice);
        q->close(sv.s);
    }
    if (!listener.is_null()) net_close_listener(*q, listener);
    q->drain(&clients);
    q->drain(&servers);
    q->drain(&burst_owner);
    tls_root.free();
    tls_id.free();
    clients.free();
    servers.free();
    if (chunk) mem_free(chunk);
    chunk = nullptr;
    if (owns) { net_detach(own); own.free(); owns = false; }
}

} // namespace kv
