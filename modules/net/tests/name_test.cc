// Connect by name (net slice 2 M4, N16): `localhost` reaches a listener on ::1, and on
// 127.0.0.1 when nothing holds ::1; with the first address silent the second wins about
// 250 ms later; with every address silent it fails at its deadline, Err::TimedOut, one log
// line naming each; a refusal and a lookup's failure are the completion's error; a cancel
// closes every attempt. The blocking twin, net_connect_now, on the caller's thread. Silence
// is the test's seam: loopback cannot drop packets.
#include "korvid/net/net.h"
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <stdlib.h>
#include <string.h>

namespace {

using namespace kv;

// The seams' state: which families are silent, and the port `both.test` answers with.
struct Seam {
    bool silent_v6 = false, silent_v4 = false;
    u32  attempts = 0;
};

i32 answer(void*, const char* host, u16 port, NetFamily, NetAddrs* out, f64*) {
    *out = NetAddrs{};
    if (!strcmp(host, "both.test")) {
        out->at[out->count++] = net_addr_loopback(NetFamily::V4, port); // the resolver's order: v4 first
        out->at[out->count++] = net_addr_loopback(NetFamily::V6, port);
        return 0;
    }
    return Err::NoName;
}

i32 attempt(void* user, const NetAddr& to, f64*) {
    Seam& s = *(Seam*)user;
    ++s.attempts;
    if (to.family == NetFamily::V6 && s.silent_v6) return Err::TimedOut;
    if (to.family == NetFamily::V4 && s.silent_v4) return Err::TimedOut;
    return 0;
}

bool wait_for(IoQueue& q, Handle h, IoCompletion* out, f64 seconds = 5.0) {
    f64 end = time_now() + seconds;
    while (q.is_pending(h) && time_now() < end) { q.pump(); time_sleep(0.0005); }
    return q.take(h, out);
}

Handle connect(IoQueue& q, const char* host, u16 port, f64 seconds = 5.0) {
    NetConnectRequest r;
    r.host = host;
    r.port = port;
    r.seconds = seconds;
    return net_connect(q, r);
}

void run(TestCtx& c, NetBackend backend) {
    const char* name = backend == NetBackend::Inline ? "inline" : "thread";
    IoQueue q;
    KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync) && net_attach(q, nullptr, 16, backend));
    Seam seam;
    NetSeams seams;
    seams.answer = answer;
    seams.attempt = attempt;
    seams.user = &seam;
    net_set_seams(q, seams);
    IoCompletion done;
    NetConnInfo info;

    // localhost, with both families listening: ::1, first, at once.
    {
        NetPeer peer;
        NetPeerStep steps[] = {peer_expect_end()};
        KV_CHECK(c, peer.start(steps, 1));
        KV_CHECK(c, wait_for(q, connect(q, "localhost", peer.port()), &done) && done.status == IoStatus::Done);
        KV_CHECK(c, net_conn_info(q, done.made, &info) && info.peer.family == NetFamily::V6 && info.connect_seconds < 0.2);
        q.close(done.made);
        f64 until = time_now() + 5.0;
        while (!atomic_load(&peer.done, MO_ACQUIRE) && time_now() < until) { q.pump(); time_sleep(0.001); }
        KV_CHECK(c, peer.finish(1.0));
    }
    // Nothing on ::1: refused at once there, so 127.0.0.1 at once, not 250 ms later. Windows
    // tries a refused connect again for about 2 seconds before it says so (platform's
    // net.h), so there ::1 has not answered when the race's quarter second starts 127.0.0.1.
    {
        NetListener only4;
        NetAddr at = net_addr_loopback(NetFamily::V4, 0);
        KV_CHECK(c, only4.open(at));
        f64 t0 = time_now();
        KV_CHECK(c, wait_for(q, connect(q, "localhost", only4.port), &done) && done.status == IoStatus::Done);
        f64 took = time_now() - t0;
#if defined(_WIN32)
        const f64 soon = 0.6;
#else
        const f64 soon = 0.2;
#endif
        KV_CHECK(c, net_conn_info(q, done.made, &info) && info.peer.family == NetFamily::V4 && took < soon);
        KV_INFO("test", "%s: localhost with nothing on ::1: 127.0.0.1 in %.3f s", name, took);
        q.close(done.made);
        Handle fd = only4.accept(1.0);
        net_close(fd);
        only4.close();
    }
    // The first address silent: the second wins about 250 ms later.
    {
        NetPeer peer;
        NetPeerStep steps[] = {peer_expect_end()};
        KV_CHECK(c, peer.start(steps, 1));
        seam.silent_v6 = true;
        f64 t0 = time_now();
        KV_CHECK(c, wait_for(q, connect(q, "both.test", peer.port()), &done) && done.status == IoStatus::Done);
        f64 took = time_now() - t0;
        KV_CHECK(c, net_conn_info(q, done.made, &info) && info.peer.family == NetFamily::V4);
        KV_CHECK(c, took >= 0.24 && took < 0.6 && info.connect_seconds >= 0.24);
        KV_INFO("test", "%s: ::1 silent: 127.0.0.1 after %.3f s", name, took);
        q.close(done.made);
        seam.silent_v6 = false;
        f64 until = time_now() + 5.0;
        while (!atomic_load(&peer.done, MO_ACQUIRE) && time_now() < until) { q.pump(); time_sleep(0.001); }
        KV_CHECK(c, peer.finish(1.0));
    }
    // Every address silent: Err::TimedOut at the deadline.
    {
        seam.silent_v6 = seam.silent_v4 = true;
        f64 t0 = time_now();
        KV_CHECK(c, wait_for(q, connect(q, "both.test", 9, 0.6), &done) && done.status == IoStatus::Failed && done.error == Err::TimedOut);
        f64 took = time_now() - t0;
        KV_CHECK(c, took >= 0.59 && took < 1.2);
        // A cancel while both are silent: Cancelled, every attempt closed.
        Handle h = connect(q, "both.test", 9, 10.0);
        f64 until = time_now() + 0.4;
        while (time_now() < until) { q.pump(); time_sleep(0.002); }
        KV_CHECK(c, q.cancel(h) && wait_for(q, h, &done) && done.status == IoStatus::Cancelled);
        seam.silent_v6 = seam.silent_v4 = false;
    }
    // Nobody listening at either: the last attempt's refusal. A name with no address: the lookup's.
    {
        NetListener l;
        KV_CHECK(c, l.open(0));
        u16 port = l.port;
        l.close();
        KV_CHECK(c, wait_for(q, connect(q, "both.test", port), &done) && done.status == IoStatus::Failed && done.error == Err::Refused);
        KV_CHECK(c, wait_for(q, connect(q, "nowhere.test", port), &done) && done.status == IoStatus::Failed && done.error == Err::NoName);
        KV_CHECK(c, wait_for(q, connect(q, "b\xC3\xBC" "cher.test", port), &done) && done.status == IoStatus::Failed && done.error == Err::NotSupported);
    }
    NetStats st;
    KV_CHECK(c, net_stats(q, &st) && st.conns_open == 0);
    q.free();
}

} // namespace

void test_names(TestCtx& c) {
    c.begin("names");
    run(c, NetBackend::Thread);
    run(c, NetBackend::Inline);
    // The blocking twin: localhost, an echo, the end.
    NetPeer peer;
    NetPeerStep steps[] = {peer_echo(), peer_close()};
    KV_CHECK(c, peer.start(steps, 2));
    NetStream s;
    i32 err = 0;
    KV_CHECK(c, net_connect_now("localhost", peer.port(), &s, 2.0, &err) && s.is_open() && s.peer().family == NetFamily::V6);
    u8 got[8] = {};
    KV_CHECK(c, s.write_now("ping", 4, 2.0) && s.read(got, 4, 2.0) == 4 && !memcmp(got, "ping", 4));
    KV_CHECK(c, s.shut_write(2.0) && s.read(got, sizeof got, 2.0) == -1 && s.ended() && s.error() == 0);
    s.close();
    KV_CHECK(c, peer.finish(2.0));
    // Refused at both addresses; a name that does not exist; one idna refuses. Five seconds:
    // a refusal is at once on POSIX and about 2 seconds coming on Windows.
    NetListener l;
    KV_CHECK(c, l.open(0));
    u16 port = l.port;
    l.close();
    KV_CHECK(c, !net_connect_now("localhost", port, &s, 5.0, &err) && err == Err::Refused && !s.is_open());
    KV_CHECK(c, !net_connect_now("a b", port, &s, 2.0, &err) && err == Err::Invalid);
    KV_CHECK(c, !net_connect_now("127.0.0.1", port, &s, 5.0, &err) && err == Err::Refused);

    // By hand (KV_NET_LIVE=1): a real host of both families, by name, on the queue. Logged,
    // not judged: the machine may be offline, or have one family.
    if (const char* live = getenv("KV_NET_LIVE"); live && *live == '1') {
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync) && net_attach(q, nullptr));
        IoCompletion done;
        NetConnectRequest r;
        r.host = "example.com";
        r.port = 80;
        r.seconds = 10.0;
        Handle h = net_connect(q, r);
        if (wait_for(q, h, &done, 12.0) && done.status == IoStatus::Done) {
            NetConnInfo info;
            net_conn_info(q, done.made, &info);
            char text[kNetAddrText];
            net_addr_format(info.peer, text, sizeof text);
            KV_INFO("test", "live: example.com:80 by %s, lookup %.3f s, connect %.3f s", text, info.lookup_seconds, info.connect_seconds);
            q.close(done.made);
        } else KV_INFO("test", "live: example.com:80: %s", os_error_text(done.error));
        q.free();
    }
}
