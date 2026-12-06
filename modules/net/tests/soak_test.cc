// The soak (net slice 2 M5, N20): a heavy test, run only with KV_FUZZ_SECONDS=N (the seed
// printed, KV_FUZZ_SEED to run one again). Random peers (an echo, a source, a sink, one that
// never reads; each maybe cut, reset or slow to accept) against random connects by address
// and by name, writes, reads, shuts, closes, cancels and drains, on the thread and Inline in
// turn. What must hold: every byte that arrives is the next byte of what was sent; no queue
// passes its limit; every request completes exactly once (nothing is pending once its owner
// drains, and no completion is seen twice); nothing is left open.
#include "korvid/net/net.h"
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/random.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <stdlib.h>
#include <string.h>

namespace {

using namespace kv;

enum class Kind : u8 { Echo, Source, Sink, Deaf };

struct Session {
    bool     live = false;
    Kind     kind = Kind::Echo;
    NetPeer* peer = nullptr;
    Handle   req, stream;
    int      owner = 0;      // its address is the owner
    u64      wrote = 0, read = 0;
    u32      in_limit = 0, out_limit = 0;
    bool     shut = false, ended = false;
    f64      until = 0.0;    // when it is closed, at the latest
};

constexpr u32 kSessions = 8;

struct Soak {
    TestCtx&   c;
    IoQueue    q;
    Rng        rng;
    Session    s[kSessions];
    u64        bytes = 0, connects = 0, completions = 0, cancels = 0, drains = 0, closes = 0, bad = 0;
    Array<u64> seen; // completed requests' handles: none twice

    explicit Soak(TestCtx& ctx, u64 seed) : c(ctx), rng(Rng::seeded(seed)) {}

    void complete(const IoCompletion& done) {
        for (u64 h : seen) if (h == done.request.bits) { ++bad; KV_CHECK(c, !"a request completed twice"); }
        seen.push(done.request.bits);
        if (seen.len > 4096) { memmove(seen.data, seen.data + 2048, (seen.len - 2048) * sizeof(u64)); seen.len -= 2048; }
        ++completions;
    }

    void start(Session& x) {
        x = Session{};
        x.kind = (Kind)rng.below(4);
        x.peer = mem_push<NetPeer>();
        if (!x.peer) return; // not live: the next turn starts it again
        NetPeerFaults f;
        if (rng.below(4) == 0) f.cut_after = 1 + rng.below(200000);
        f.reset = rng.below(2) == 0;
        if (rng.below(8) == 0) f.accept_after = rng.unit() * 0.2;
        NetPeerStep steps[2];
        u32 n = 0;
        u32 size = 1 + rng.below(1u << 20);
        if (x.kind == Kind::Echo) steps[n++] = peer_echo();
        else if (x.kind == Kind::Source) { steps[n++] = peer_source(size); steps[n++] = rng.below(2) ? peer_close() : peer_shut(); }
        else if (x.kind == Kind::Sink) steps[n++] = peer_sink(0);
        else f.never_reads = true;
        x.peer->start(steps, n, f);
        x.in_limit = 1024u << rng.below(8);
        x.out_limit = 1024u << rng.below(8);
        NetConnectRequest r;
        if (rng.below(3) == 0) { r.host = "localhost"; r.port = x.peer->port(); }
        else r.to = x.peer->at(rng.below(2) ? NetFamily::V4 : NetFamily::V6);
        r.in_limit = x.in_limit;
        r.out_limit = x.out_limit;
        r.seconds = 2.0;
        r.owner = &x.owner;
        x.req = net_connect(q, r);
        x.live = true;
        x.until = time_now() + rng.unit() * 2.0;
        ++connects;
    }

    void end(Session& x, bool drain) {
        if (drain) { q.drain(&x.owner); ++drains; }
        else {
            if (q.is_pending(x.req) && rng.below(2)) { q.cancel(x.req); ++cancels; }
            if (!x.stream.is_null()) { q.close(x.stream); ++closes; }
            q.drain(&x.owner); // what is left of it: a cancelled connect's completion
        }
        KV_CHECK(c, q.pending(&x.owner) == 0 && q.completions(&x.owner).len == 0);
        x.peer->finish(0.0);
        mem_free(x.peer);
        x.live = false;
    }

    void step(Session& x) {
        if (q.is_pending(x.req) && rng.below(8) == 0) { q.cancel(x.req); ++cancels; } // a connect still under way
        for (u32 i = 0; i < q.completions(&x.owner).len;) {
            IoCompletion done = q.completions(&x.owner)[i];
            q.reap(done.request);
            complete(done);
            if (done.request == x.req && done.status == IoStatus::Done) x.stream = done.made;
        }
        if (x.stream.is_null()) return;
        IoStreamInfo si;
        if (!q.stream_info(x.stream, &si)) return;
        if (si.in_high > x.in_limit || si.out_high > x.out_limit) { ++bad; KV_CHECK(c, !"a queue past its limit"); }
        // Write the pattern (an echo returns it; a sink checks it), in random pieces.
        if (!x.shut && (x.kind == Kind::Echo || x.kind == Kind::Sink || x.kind == Kind::Deaf) && rng.below(2)) {
            u8 buf[8192];
            u32 n = 1 + rng.below(sizeof buf);
            for (u32 i = 0; i < n; ++i) buf[i] = net_peer_pattern(x.wrote + i);
            if (q.write(x.stream, buf, n)) x.wrote += n;
        }
        // Read: the pattern, from 0, never past what an echo was sent.
        u8 buf[16384];
        i32 k;
        while ((k = q.read(x.stream, buf, 1 + rng.below(sizeof buf))) > 0) {
            for (i32 i = 0; i < k; ++i) if (buf[i] != net_peer_pattern(x.read + (u64)i)) { ++bad; KV_CHECK(c, !"a byte that is not the next one sent"); break; }
            x.read += (u64)k;
            bytes += (u64)k;
            if (x.kind == Kind::Echo && x.read > x.wrote) { ++bad; KV_CHECK(c, !"an echo of more than was sent"); }
        }
        if (k < 0) x.ended = true;
        if (!x.shut && rng.below(200) == 0) { q.shut_write(x.stream); x.shut = true; }
    }
};

void run(TestCtx& c, u64 seed, f64 seconds, NetBackend backend) {
    Soak k(c, seed);
    KV_CHECK(c, k.q.init(mem_general(), 16, IoBackend::Sync) && net_attach(k.q, nullptr, 32, backend));
    f64 end = time_now() + seconds;
    while (time_now() < end) {
        for (Session& x : k.s) {
            if (!x.live) { k.start(x); continue; }
            k.step(x);
            if (time_now() >= x.until || x.ended) k.end(x, k.rng.below(4) == 0);
        }
        k.q.pump();
        if (k.rng.below(4) == 0) time_sleep(0.0005);
    }
    for (Session& x : k.s) if (x.live) k.end(x, true);
    for (u32 i = 0; i < 50; ++i) { k.q.pump(); time_sleep(0.002); }
    NetStats st;
    KV_CHECK(c, k.q.pending() == 0 && net_stats(k.q, &st) && st.conns_open == 0);
    KV_INFO("test", "soak (%s, %.0f s): %llu connects, %llu completions, %llu bytes read and checked, %llu cancels, %llu closes, %llu drains; %llu wrong",
            backend == NetBackend::Inline ? "inline" : "thread", seconds, (unsigned long long)k.connects, (unsigned long long)k.completions,
            (unsigned long long)k.bytes, (unsigned long long)k.cancels, (unsigned long long)k.closes, (unsigned long long)k.drains,
            (unsigned long long)k.bad);
    k.seen.free();
    k.q.free();
}

} // namespace

void test_soak(TestCtx& c) {
    const char* secs = getenv("KV_FUZZ_SECONDS");
    if (!secs || atof(secs) <= 0.0) return;
    c.begin("soak");
    f64 seconds = atof(secs);
    const char* fixed = getenv("KV_FUZZ_SEED");
    u64 seed = fixed ? strtoull(fixed, nullptr, 10) : (u64)(time_now() * 1e6);
    KV_INFO("test", "soak: %.0f seconds, seed %llu (KV_FUZZ_SEED to run it again)", seconds, (unsigned long long)seed);
    run(c, seed, seconds * 0.6, NetBackend::Thread);
    run(c, seed + 1, seconds * 0.4, NetBackend::Inline);
}
