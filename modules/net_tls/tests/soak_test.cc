// The TLS soak (net slice 3 M4, T11): a heavy test, run only with KV_FUZZ_SECONDS=N (the
// seed printed, KV_FUZZ_SEED to run one again). Random TLS sessions against two listeners of
// ours, an echo (each connection spliced to itself) and a source (a pattern, then the
// close), directly or through a relay that cuts or flips a byte, with random writes, reads,
// shuts, closes, cancels and drains; on the thread and Inline in turn. What must hold: every
// byte that arrives is the next byte of what was sent, a fault notwithstanding (TLS's
// integrity: a fault may end a stream, never change it); every request completes exactly
// once; no queue passes its limit; nothing is open at the end.
#include "korvid/net_tls/module.h"
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/random.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <new>
#include <stdlib.h>
#include <string.h>

namespace {

using namespace kv;

u8 pat(u64 at) { return (u8)((at * 131) ^ (at >> 9) ^ 0x3c); }

IoBytes load(const char* name) {
    char rel[128], path[1200];
    format(rel, sizeof rel, "modules/net_tls/tests/data/%s", name);
    test_source_path(path, sizeof path, rel);
    IoBytes b;
    io_read_file(path, &b);
    return b;
}

enum class Kind : u8 { Echo, Source };

struct Session {
    bool     live = false;
    Kind     kind = Kind::Echo;
    NetPeer* relay = nullptr;
    Handle   req, stream;
    int      owner = 0;
    u64      wrote = 0, read = 0;
    u32      limit = 0;
    bool     shut = false, ended = false;
    f64      until = 0.0;
};

// What a listener of ours holds for one connection: the echo's splice, or the source's
// pattern still to write.
struct Served {
    Handle stream, splice;
    u64    total = 0, sent = 0;
    bool   source = false;
};

constexpr u32 kSessions = 8;

struct Soak {
    TestCtx&     c;
    IoQueue      q;
    Rng          rng;
    Session      s[kSessions];
    Handle       echo_l, source_l;
    u16          echo_port = 0, source_port = 0;
    int          echo_owner = 0, source_owner = 0;
    Array<Served> served;
    IoBytes      root, id;
    NetTls       trust;
    u64          bytes = 0, connects = 0, completions = 0, cancels = 0, drains = 0, closes = 0, relayed = 0, bad = 0, failed = 0;
    Array<u64>   seen;

    explicit Soak(TestCtx& ctx, u64 seed) : c(ctx), rng(Rng::seeded(seed)) {}

    void complete(const IoCompletion& done) {
        for (u64 h : seen) if (h == done.request.bits) { ++bad; KV_CHECK(c, !"a request completed twice"); }
        seen.push(done.request.bits);
        if (seen.len > 4096) { memmove(seen.data, seen.data + 2048, (seen.len - 2048) * sizeof(u64)); seen.len -= 2048; }
        ++completions;
    }

    Handle listen(int* owner, u16* port) {
        NetTls tls;
        tls.identity.pkcs12 = Span<const u8>((const u8*)id.data, (u32)id.size);
        tls.identity.password = "korvid-test";
        NetListenRequest r;
        r.tls = &tls;
        r.owner = owner;
        r.waiting = 32;
        r.handshake_seconds = 1.0;
        Handle h = net_listen(q, r);
        f64 until = time_now() + 5.0;
        while (q.is_pending(h) && time_now() < until) { q.pump(); time_sleep(0.0005); }
        IoCompletion done;
        if (!q.take(h, &done) || done.status != IoStatus::Done) return Handle{};
        NetListenerInfo li;
        net_listener_info(q, done.made, &li);
        *port = li.port;
        return done.made;
    }

    // The listeners' side: arrivals taken, the echo spliced, the source written; what is over closed.
    void tend() {
        while (q.completions(&echo_owner).len) {
            IoCompletion k = q.completions(&echo_owner)[0];
            q.reap(k.request);
            if (k.made.is_null()) { // a splice's end: its stream is done with
                for (u32 i = 0; i < served.len; ++i)
                    if (served[i].splice == k.request) { q.close(served[i].stream); served[i] = served.last(); served.pop(); break; }
                continue;
            }
            IoSpliceRequest sp;
            sp.from = sp.to = k.made;
            sp.owner = &echo_owner;
            Served v;
            v.stream = k.made;
            v.splice = q.splice(sp);
            if (v.splice.is_null()) q.close(k.made); else served.push(v);
        }
        while (q.completions(&source_owner).len) {
            IoCompletion k = q.completions(&source_owner)[0];
            q.reap(k.request);
            if (k.made.is_null()) continue;
            Served v;
            v.stream = k.made;
            v.source = true;
            v.total = rng.below(256 * 1024);
            served.push(v);
        }
        u8 buf[8192];
        for (u32 i = 0; i < served.len;) {
            Served& v = served[i];
            if (!v.source) { ++i; continue; }
            IoStreamInfo si;
            bool over = !q.stream_info(v.stream, &si) || si.closed || si.error;
            while (!over && v.sent < v.total) {
                u32 n = v.total - v.sent < sizeof buf ? (u32)(v.total - v.sent) : (u32)sizeof buf, room = q.room(v.stream);
                if (n > room) n = room;
                if (!n) break;
                for (u32 j = 0; j < n; ++j) buf[j] = pat(v.sent + j);
                if (!q.write(v.stream, buf, n)) break;
                v.sent += n;
            }
            if (over || v.sent == v.total) { q.close(v.stream); served[i] = served.last(); served.pop(); continue; }
            ++i;
        }
    }

    void start(Session& x) {
        x = Session{};
        x.kind = rng.below(3) == 0 ? Kind::Source : Kind::Echo;
        x.limit = 4096u << rng.below(6);
        u16 port = x.kind == Kind::Echo ? echo_port : source_port;
        if (rng.below(3) == 0) { // through a relay that cuts or flips
            NetPeerFaults f;
            if (rng.below(2)) f.cut_after = 1 + rng.below(20000); else f.flip_at = 1 + rng.below(20000);
            f.reset = rng.below(4) == 0;
            x.relay = new (mem_alloc(sizeof(NetPeer))) NetPeer{};
            NetPeerStep steps[1] = {peer_relay(net_addr_loopback(NetFamily::V4, port))};
            if (!x.relay->start(steps, 1, f)) { x.relay->~NetPeer(); mem_free(x.relay); x.relay = nullptr; return; }
            port = x.relay->port();
            ++relayed;
        }
        NetConnectRequest r;
        r.host = rng.below(2) ? "localhost" : "127.0.0.1";
        r.port = port;
        r.tls = &trust;
        r.seconds = 0.2 + 0.1 * rng.below(20);
        r.in_limit = r.out_limit = x.limit;
        r.owner = &x.owner;
        x.req = net_connect(q, r);
        x.live = true;
        x.until = time_now() + (rng.below(6) == 0 ? 0.0005 * rng.below(8) : 0.05 + 0.01 * rng.below(200)); // some end mid-handshake
        ++connects;
    }

    // Ends a session one of four ways: close, cancel while it connects, drain, or as it is.
    void end(Session& x, bool drain) {
        if (drain) { q.drain(&x.owner); ++drains; }
        else if (q.is_pending(x.req)) { q.cancel(x.req); ++cancels; }
        if (!x.stream.is_null()) { q.close(x.stream); ++closes; }
        f64 until = time_now() + 2.0;
        while (q.pending(&x.owner) && time_now() < until) { tend(); q.pump(); time_sleep(0.0002); }
        KV_CHECK(c, q.pending(&x.owner) == 0);
        while (q.completions(&x.owner).len) {
            IoCompletion k = q.completions(&x.owner)[0];
            q.reap(k.request);
            complete(k);
            if (!k.made.is_null()) q.close(k.made);
        }
        if (x.relay) {
            f64 wind = time_now() + 2.0;
            while (!atomic_load(&x.relay->done, MO_ACQUIRE) && time_now() < wind) { tend(); q.pump(); time_sleep(0.0002); }
            x.relay->finish(1.0);
            x.relay->~NetPeer();
            mem_free(x.relay);
        }
        x.live = false;
    }

    void step(Session& x) {
        if (x.stream.is_null()) {
            IoCompletion done;
            if (!q.take(x.req, &done)) return;
            complete(done);
            if (done.status != IoStatus::Done) { ++failed; x.ended = true; return; }
            x.stream = done.made;
        }
        u8 buf[6000];
        if (x.kind == Kind::Echo && !x.shut && rng.below(3) == 0) {
            u32 n = 1 + rng.below(sizeof buf), room = q.room(x.stream);
            if (n > room) n = room;
            for (u32 i = 0; i < n; ++i) buf[i] = pat(x.wrote + i);
            if (n && q.write(x.stream, buf, n)) x.wrote += n;
        }
        i32 k = q.read(x.stream, buf, 1 + rng.below(sizeof buf));
        for (i32 i = 0; i < k; ++i)
            if (buf[i] != pat(x.read + (u64)i)) { ++bad; KV_CHECK(c, !"a byte that was not sent"); break; }
        if (k > 0) { x.read += (u64)k; bytes += (u64)k; }
        if (x.kind == Kind::Echo) KV_CHECK(c, x.read <= x.wrote);
        IoStreamInfo si;
        if (q.stream_info(x.stream, &si)) KV_CHECK(c, si.in_high <= x.limit && si.out_high <= x.limit);
        if (k < 0) x.ended = true;
        if (x.kind == Kind::Echo && !x.shut && rng.below(300) == 0) { q.shut_write(x.stream); x.shut = true; }
    }
};

void run(TestCtx& c, u64 seed, f64 seconds, NetBackend backend) {
    Soak k(c, seed);
    KV_CHECK(c, k.q.init(mem_general(), 16, IoBackend::Sync) && net_attach(k.q, nullptr, 128, backend));
    k.root = load("root.pem");
    k.id = load("server.p12");
    k.trust.trust = NetTrust::Only;
    k.trust.roots = Span<const u8>((const u8*)k.root.data, (u32)k.root.size);
    k.echo_l = k.listen(&k.echo_owner, &k.echo_port);
    k.source_l = k.listen(&k.source_owner, &k.source_port);
    KV_CHECK(c, !k.echo_l.is_null() && !k.source_l.is_null());
    f64 end = time_now() + seconds;
    while (time_now() < end) {
        for (Session& x : k.s) {
            if (!x.live) { k.start(x); continue; }
            k.step(x);
            if (time_now() >= x.until || x.ended) k.end(x, k.rng.below(4) == 0);
        }
        k.tend();
        k.q.pump();
        if (k.rng.below(4) == 0) time_sleep(0.0005);
    }
    for (Session& x : k.s) if (x.live) k.end(x, true);
    net_close_listener(k.q, k.echo_l);
    net_close_listener(k.q, k.source_l);
    for (u32 i = 0; i < 200 && k.served.len; ++i) { k.tend(); k.q.pump(); time_sleep(0.002); }
    for (const Served& v : k.served) k.q.close(v.stream);
    for (u32 i = 0; i < 50; ++i) { k.q.pump(); time_sleep(0.002); }
    while (k.q.completions(&k.echo_owner).len) k.q.reap(k.q.completions(&k.echo_owner)[0].request);
    while (k.q.completions(&k.source_owner).len) { IoCompletion x = k.q.completions(&k.source_owner)[0]; k.q.reap(x.request); if (!x.made.is_null()) k.q.close(x.made); }
    // A stream closed with bytes queued keeps its socket for up to 5 s to send them (net's
    // kCloseFlush): every one gone by then.
    NetStats st;
    f64 until = time_now() + 6.0;
    while (net_stats(k.q, &st) && st.conns_open && time_now() < until) { k.q.pump(); time_sleep(0.002); }
    KV_CHECK(c, net_stats(k.q, &st) && st.conns_open == 0);
    if (st.conns_open) KV_ERROR("test", "tls soak: %llu connections still open", (unsigned long long)st.conns_open);
    KV_INFO("test", "tls soak (%s, %.0f s): %llu connects (%llu through a faulty relay, %llu failed), %llu completions, %llu handshakes, %llu bytes read and checked, "
                    "%llu cancels, %llu closes, %llu drains; %llu wrong",
            backend == NetBackend::Inline ? "inline" : "thread", seconds, (unsigned long long)k.connects, (unsigned long long)k.relayed,
            (unsigned long long)k.failed, (unsigned long long)k.completions, (unsigned long long)st.handshakes, (unsigned long long)k.bytes,
            (unsigned long long)k.cancels, (unsigned long long)k.closes, (unsigned long long)k.drains, (unsigned long long)k.bad);
    k.served.free();
    k.seen.free();
    k.root.free();
    k.id.free();
    k.q.free();
}

} // namespace

void test_tls_soak(TestCtx& c) {
    const char* secs = getenv("KV_FUZZ_SECONDS");
    if (!secs || atof(secs) <= 0.0 || !net_tls_os()) return;
    c.begin("tls soak");
    f64 seconds = atof(secs);
    const char* fixed = getenv("KV_FUZZ_SEED");
    u64 seed = fixed ? strtoull(fixed, nullptr, 10) : (u64)(time_now() * 1e6);
    KV_INFO("test", "tls soak: %.0f seconds, seed %llu (KV_FUZZ_SEED to run it again)", seconds, (unsigned long long)seed);
    net_tls_use(net_tls_os());
    run(c, seed, seconds * 0.6, NetBackend::Thread);
    run(c, seed + 1, seconds * 0.4, NetBackend::Inline);
    net_tls_use(nullptr);
}
