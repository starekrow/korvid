// Listeners (net slice 2 M5, N18): a listen is a request, its completion the listener and
// its port; a port in use is the completion's error; each connection, from either family,
// arrives as a completion on the owner's list with its stream; with `waiting` arrivals not
// taken the thread stops accepting and the OS's backlog holds the rest; closed, it takes no
// more and what it took stays; drain closes it. Each on the thread and Inline.
#include "korvid/net/net.h"
#include "korvid/core/format.h"
#include "korvid_abi/core/kv_handle.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace {

using namespace kv;

bool wait_for(IoQueue& q, Handle h, IoCompletion* out, f64 seconds = 5.0) {
    f64 end = time_now() + seconds;
    while (q.is_pending(h) && time_now() < end) { q.pump(); time_sleep(0.0005); }
    return q.take(h, out);
}

// Pumps until the owner has `n` completions, or the time runs out.
u32 arrivals(IoQueue& q, const void* owner, u32 n, f64 seconds = 3.0) {
    f64 end = time_now() + seconds;
    while (q.completions(owner).len < n && time_now() < end) { q.pump(); time_sleep(0.001); }
    return q.completions(owner).len;
}

void run(TestCtx& c, NetBackend backend) {
    const char* name = backend == NetBackend::Inline ? "inline" : "thread";
    IoQueue q;
    KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync) && net_attach(q, nullptr, 32, backend));
    int owner = 0;
    IoCompletion done;
    NetListenRequest r;
    r.owner = &owner;
    r.user = 77;
    r.waiting = 2;
    Handle lreq = net_listen(q, r);
    KV_CHECK(c, !lreq.is_null() && q.is_pending(lreq));
    KV_CHECK(c, arrivals(q, &owner, 1) == 1);
    done = q.completions(&owner)[0];
    q.reap(done.request);
    KV_CHECK(c, done.request == lreq && done.status == IoStatus::Done && done.user == 77 && !done.made.is_null());
    Handle listener = done.made;
    NetListenerInfo info;
    KV_CHECK(c, net_listener_info(q, listener, &info) && info.port && info.families && info.accepted == 0);
    char said[160];
    kv_handle_describe(listener.bits, said, sizeof said);
    KV_CHECK(c, strstr(said, "net.listener"));
    KV_INFO("test", "%s: %s", name, said);

    // The same port again: in use, known at the completion.
    NetListenRequest again;
    again.port = info.port;
    KV_CHECK(c, wait_for(q, net_listen(q, again), &done) && done.status == IoStatus::Failed && done.error == Err::AddrInUse);

    // A connection from each family: each a completion of the owner's, with its stream.
    NetSocket a, b;
    KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V4, info.port), &a, 2.0));
    KV_CHECK(c, (info.families & kNetV6) == 0 || net_connect_now(net_addr_loopback(NetFamily::V6, info.port), &b, 2.0));
    u32 want = (info.families & kNetV6) ? 2 : 1;
    KV_CHECK(c, arrivals(q, &owner, want) == want);
    Handle got[2];
    for (u32 i = 0; i < want; ++i) {
        IoCompletion k = q.completions(&owner)[0];
        q.reap(k.request);
        KV_CHECK(c, k.status == IoStatus::Done && k.user == 77 && !k.made.is_null());
        got[i] = k.made;
    }
    // The stream works both ways.
    KV_CHECK(c, a.write_now("hi", 2, 2.0));
    u8 buf[8];
    f64 until = time_now() + 3.0;
    i32 n = 0;
    Handle sa = Handle{};
    while (!n && time_now() < until) {
        q.pump();
        for (u32 i = 0; i < want && !n; ++i) if ((n = q.read(got[i], buf, sizeof buf)) > 0) sa = got[i];
        if (!n) time_sleep(0.001);
    }
    KV_CHECK(c, n == 2 && !memcmp(buf, "hi", 2) && q.write(sa, "ok", 2));
    until = time_now() + 3.0;
    n = 0;
    while (n < 2 && time_now() < until) { q.pump(); i32 k2 = a.read(buf + n, 2 - n); if (k2 > 0) n += k2; else time_sleep(0.001); }
    KV_CHECK(c, n == 2 && !memcmp(buf, "ok", 2));

    // Bounded: waiting 2. Five connect; two arrive and the thread stops; taking one lets the next in.
    NetSocket more[5];
    for (NetSocket& m : more) KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V4, info.port), &m, 2.0)); // the OS's backlog takes them
    KV_CHECK(c, arrivals(q, &owner, 2) == 2);
    until = time_now() + 0.3;
    while (time_now() < until) { q.pump(); time_sleep(0.002); }
    KV_CHECK(c, q.completions(&owner).len == 2 && net_listener_info(q, listener, &info) && info.waiting == 2);
    IoCompletion k = q.completions(&owner)[0];
    q.reap(k.request);
    q.close(k.made);
    KV_CHECK(c, arrivals(q, &owner, 2) == 2 && net_listener_info(q, listener, &info) && info.waiting == 2 && info.accepted == want + 3);
    while (q.completions(&owner).len) { k = q.completions(&owner)[0]; q.reap(k.request); q.close(k.made); arrivals(q, &owner, 1, 0.3); }
    KV_CHECK(c, net_listener_info(q, listener, &info) && info.accepted == want + 5 && info.waiting == 0);

    // Closed: stale at once, and nobody is taken any more; what was taken still works.
    net_close_listener(q, listener);
    KV_CHECK(c, !net_listener_info(q, listener, &info));
    for (u32 i = 0; i < 20; ++i) { q.pump(); time_sleep(0.002); }
    NetSocket late;
    i32 err = 0;
    KV_CHECK(c, !net_connect_now(net_addr_loopback(NetFamily::V4, info.port ? info.port : 1), &late, 1.0, &err));
    KV_CHECK(c, q.write(sa, "still", 5));
    until = time_now() + 3.0;
    n = 0;
    while (n < 5 && time_now() < until) { q.pump(); i32 k2 = a.read(buf + n, 5 - n); if (k2 > 0) n += k2; else time_sleep(0.001); }
    KV_CHECK(c, n == 5);
    for (u32 i = 0; i < want; ++i) q.close(got[i]);
    a.close(); b.close(); late.close();
    for (NetSocket& m : more) m.close();

    // drain: the owner's listener is closed with it.
    NetListenRequest r2;
    r2.owner = &owner;
    Handle l2req = net_listen(q, r2);
    KV_CHECK(c, wait_for(q, l2req, &done) && done.status == IoStatus::Done);
    NetListenerInfo i2;
    KV_CHECK(c, net_listener_info(q, done.made, &i2));
    q.drain(&owner);
    KV_CHECK(c, !net_listener_info(q, done.made, &i2));
    NetStats st;
    for (u32 i = 0; i < 20; ++i) { q.pump(); time_sleep(0.002); }
    KV_CHECK(c, net_stats(q, &st) && st.conns_open == 0);
    q.free();
}

} // namespace

void test_listen(TestCtx& c) {
    c.begin("listen");
    run(c, NetBackend::Thread);
    run(c, NetBackend::Inline);
}
