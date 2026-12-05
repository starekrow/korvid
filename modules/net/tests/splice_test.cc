// Splice (net slice 2 M5, N19): splice(c, c) is an echo; splice(a, b) relays everything a
// receives to b until a ends, then shuts b, and completes with the count; while it runs the
// holder's read of a says 0 and its write to b false; a cancel ends it and gives both back.
// No tick is involved in moving a byte. Each on the thread and Inline.
#include "korvid/net/net.h"
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace {

using namespace kv;

bool wait_for(IoQueue& q, Handle h, IoCompletion* out, f64 seconds = 10.0) {
    f64 end = time_now() + seconds;
    while (q.is_pending(h) && time_now() < end) { q.pump(); time_sleep(0.0005); }
    return q.take(h, out);
}

Handle open(IoQueue& q, const NetAddr& to) {
    NetConnectRequest r;
    r.to = to;
    r.in_limit = r.out_limit = 64 * 1024;
    IoCompletion done;
    Handle h = net_connect(q, r);
    if (!wait_for(q, h, &done) || done.status != IoStatus::Done) return Handle{};
    return done.made;
}

bool finish(IoQueue& q, NetPeer& p, f64 seconds = 10.0) {
    f64 until = time_now() + seconds;
    while (!atomic_load(&p.done, MO_ACQUIRE) && time_now() < until) { q.pump(); time_sleep(0.0005); }
    bool ok = p.finish(0.5);
    if (!ok) KV_INFO("test", "the peer: %s", p.why);
    return ok;
}

void run(TestCtx& c, NetBackend backend) {
    const char* name = backend == NetBackend::Inline ? "inline" : "thread";
    IoQueue q;
    KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync) && net_attach(q, nullptr, 16, backend));
    IoCompletion done;

    // An echo: what the peer sends comes back, then the end both ways.
    {
        const u32 total = 256 * 1024;
        NetPeer peer;
        NetPeerStep steps[] = {peer_source(total), peer_shut(), peer_sink(total)};
        KV_CHECK(c, peer.start(steps, 3));
        Handle s = open(q, peer.at(NetFamily::V4));
        IoSpliceRequest r;
        r.from = r.to = s;
        Handle h = q.splice(r);
        KV_CHECK(c, !h.is_null());
        u8 b[16];
        KV_CHECK(c, q.read(s, b, sizeof b) == 0 && !q.write(s, "x", 1)); // the splice's, while it runs
        KV_CHECK(c, wait_for(q, h, &done) && done.status == IoStatus::Done && done.written == total);
        KV_CHECK(c, finish(q, peer));
        IoStreamInfo si;
        KV_CHECK(c, q.stream_info(s, &si) && si.shut && si.bytes_out == total);
        q.close(s);
    }
    // A relay, a to b: 8 MB, every byte checked at b's end, then b shut.
    {
        const u32 total = 8u << 20;
        NetPeer pa, pb;
        NetPeerStep sa[] = {peer_source(total), peer_close()};
        NetPeerStep sb[] = {peer_sink(total), peer_close()};
        KV_CHECK(c, pa.start(sa, 2) && pb.start(sb, 2));
        Handle a = open(q, pa.at(NetFamily::V4)), b = open(q, pb.at(NetFamily::V6));
        KV_CHECK(c, !a.is_null() && !b.is_null());
        IoSpliceRequest r;
        r.from = a;
        r.to = b;
        NetStats st0;
        net_stats(q, &st0);
        f64 t0 = time_now();
        Handle h = q.splice(r);
        // A second splice of either is refused.
        IoSpliceRequest again;
        again.from = a;
        again.to = a;
        KV_CHECK(c, !h.is_null() && q.splice(again).is_null());
        bool relayed = wait_for(q, h, &done, 10.0) && done.status == IoStatus::Done && done.written == total;
        if (!relayed) {
            IoStreamInfo ia, ib;
            q.stream_info(a, &ia);
            q.stream_info(b, &ib);
            KV_INFO("test", "%s: stalled: a in %u queued (high %u), %llu read, ended %d; b out %u queued, %llu sent; peer a sent %llu, peer b got %llu",
                    name, ia.in_queued, ia.in_high, (unsigned long long)ia.bytes_in, ia.ended, ib.out_queued, (unsigned long long)ib.bytes_out,
                    (unsigned long long)atomic_load(&pa.sent, MO_RELAXED), (unsigned long long)atomic_load(&pb.received, MO_RELAXED));
        }
        KV_CHECK(c, relayed);
        f64 took = time_now() - t0;
        KV_CHECK(c, finish(q, pb) && finish(q, pa));
        NetStats st1;
        net_stats(q, &st1);
        u64 passes = st1.passes - st0.passes;
        KV_INFO("test", "%s: a splice moved 8 MB in %.3f s (%.0f MB/s), through queues of 64 KiB: %llu passes, %.0f KB a pass", name, took,
                8.0 / took, (unsigned long long)passes, passes ? 8192.0 / (f64)passes : 0.0);
        // Over: the holder's own again. a has its end to read; b took no write of the holder's.
        u8 x[4];
        KV_CHECK(c, q.read(a, x, sizeof x) == -1);
        q.close(a);
        q.close(b);
    }
    // A cancel: Cancelled, and the holder reads again.
    {
        NetPeer peer;
        NetPeerStep steps[] = {peer_send("before"), peer_wait(0.3), peer_send("after"), peer_expect_end()};
        KV_CHECK(c, peer.start(steps, 4));
        Handle s = open(q, peer.at(NetFamily::V4));
        NetPeer sink;
        NetPeerStep ss[] = {peer_expect("before"), peer_expect_end()};
        KV_CHECK(c, sink.start(ss, 2));
        Handle t = open(q, sink.at(NetFamily::V4));
        IoSpliceRequest r;
        r.from = s;
        r.to = t;
        Handle h = q.splice(r);
        f64 until = time_now() + 0.15;
        while (time_now() < until) { q.pump(); time_sleep(0.001); }
        KV_CHECK(c, q.cancel(h) && wait_for(q, h, &done) && done.status == IoStatus::Cancelled && done.written == 6);
        u8 b[16] = {};
        u32 got = 0;
        until = time_now() + 3.0;
        while (got < 5 && time_now() < until) { q.pump(); i32 k = q.read(s, b + got, sizeof b - got); if (k > 0) got += (u32)k; else time_sleep(0.001); }
        KV_CHECK(c, got == 5 && !memcmp(b, "after", 5));
        q.shut_write(s);
        q.shut_write(t);
        KV_CHECK(c, finish(q, peer) && finish(q, sink));
        q.close(s);
        q.close(t);
    }
    NetStats st;
    for (u32 i = 0; i < 20; ++i) { q.pump(); time_sleep(0.002); }
    KV_CHECK(c, net_stats(q, &st) && st.conns_open == 0);
    q.free();
}

} // namespace

void test_splice(TestCtx& c) {
    c.begin("splice");
    run(c, NetBackend::Thread);
    run(c, NetBackend::Inline);
}
