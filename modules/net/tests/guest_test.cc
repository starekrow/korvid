// A guest on the net thread (net slice 4, H14): a guest of the test's holds connections on
// the thread, talks to the scripted peer by peek, take, read and write, and closes them; a
// connect refused, and one closed while it is under way; every guest pass on the net
// thread (or the pump's, Inline) and none after the guest is removed. Each on the thread
// and Inline, and (main.cc) through the identity TLS filter.
#include "korvid/net/guest.h"
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/log.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace kv { bool net_on_thread(); }

namespace {

using namespace kv;

// The test's guest: one exchange a connection, its state the pass's alone.
struct Guest {
    IoQueue*      q = nullptr;
    u32           id = 0;
    NetAddr       to;
    const char*   host = nullptr; // by name, at to's port
    bool          threaded = true;
    // What the main thread asks (atomics), and what the pass did.
    u32           go = 0;        // atomic: start the exchange
    u32           close_early = 0; // atomic: close the connection while it connects
    u32           refused = 0;   // atomic: connect to a port nobody listens on
    NetGuestConn* conn = nullptr;
    u32           sent = 0;
    char          got[64] = {};
    u32           got_n = 0;
    u32           result = 0;    // atomic: 1 the exchange went as written, 2 it failed as expected, 3 something else
    i32           err = 0;
    u64           passes = 0;    // atomic
    u32           off_thread = 0; // atomic: passes not on the net thread when it runs
    u32           removed = 0;   // atomic: the test removed it; a pass after this is wrong
    u32           after_remove = 0; // atomic
};

void guest_pass(void* user, f64) {
    Guest& g = *(Guest*)user;
    atomic_add_fetch(&g.passes, (u64)1, MO_RELAXED);
    if (g.threaded && !net_on_thread()) atomic_add_fetch(&g.off_thread, 1u, MO_RELAXED);
    if (atomic_load(&g.removed, MO_ACQUIRE)) atomic_add_fetch(&g.after_remove, 1u, MO_RELAXED);
    if (atomic_exchange(&g.go, 0u, MO_ACQ_REL)) {
        NetConnectRequest r;
        if (g.host) { r.host = g.host; r.port = g.to.port; }
        else r.to = g.to;
        r.seconds = 5.0;
        if (atomic_load(&g.refused, MO_ACQUIRE)) {
            NetListener spare; // a port that was listened on and is not now: refused
            spare.open(0, NetScope::Loopback);
            r.to = net_addr_loopback(NetFamily::V4, spare.port);
            spare.close();
        }
        g.conn = net_guest_connect(*g.q, g.id, r);
        g.sent = g.got_n = 0;
        if (g.conn && atomic_load(&g.close_early, MO_ACQUIRE)) {
            i32 st = net_guest_state(g.conn);
            net_guest_close(g.conn); // under way (or, on loopback, perhaps up already): dropped either way
            g.conn = nullptr;
            atomic_store(&g.result, st <= 0 ? 2u : 1u, MO_RELEASE);
        }
    }
    if (!g.conn) return;
    i32 err = 0;
    i32 st = net_guest_state(g.conn, &err);
    if (st == 0) return;
    if (st < 0) {
        g.err = err;
        net_guest_close(g.conn);
        g.conn = nullptr;
        atomic_store(&g.result, 2u, MO_RELEASE);
        return;
    }
    const char ping[] = "ping\n";
    if (g.sent < 5 && net_guest_write(g.conn, ping, 5)) g.sent = 5;
    const u8* d = nullptr;
    while (u32 n = net_guest_peek(g.conn, &d)) {
        u32 k = n < sizeof g.got - 1 - g.got_n ? n : (u32)sizeof g.got - 1 - g.got_n;
        memcpy(g.got + g.got_n, d, k);
        g.got_n += k;
        net_guest_take(g.conn, k);
        if (!k) break;
    }
    if (net_guest_read(g.conn, nullptr, 0) < 0) { // the peer's end
        NetConnInfo info;
        bool ok = net_guest_info(g.conn, &info) && info.peer.port == g.to.port && !strcmp(g.got, "pong\n") && !net_guest_error(g.conn);
        net_guest_close(g.conn);
        g.conn = nullptr;
        atomic_store(&g.result, ok ? 1u : 3u, MO_RELEASE);
    }
}

f64 guest_deadline(void*) { return -1.0; }

void guest_stop(void* user) {
    Guest& g = *(Guest*)user;
    if (g.conn) net_guest_close(g.conn);
    g.conn = nullptr;
}

u32 wait_result(IoQueue& q, Guest& g, f64 seconds = 5.0) {
    f64 end = time_now() + seconds;
    while (!atomic_load(&g.result, MO_ACQUIRE) && time_now() < end) { q.pump(); time_sleep(0.0002); }
    return atomic_exchange(&g.result, 0u, MO_ACQ_REL);
}

void run(TestCtx& c, NetBackend backend, const char* name) {
    c.begin(name);
    IoQueue q;
    KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync) && net_attach(q, nullptr, 16, backend));
    Guest g;
    g.q = &q;
    g.threaded = backend != NetBackend::Inline;
    NetGuest desc;
    desc.name = "test";
    desc.user = &g;
    desc.pass = guest_pass;
    desc.deadline = guest_deadline;
    desc.stop = guest_stop;
    g.id = net_guest_add(q, desc);
    KV_CHECK(c, g.id != 0);
    NetGuest more[kNetGuests];
    u32 extra = 0;
    for (u32 i = 1; i < kNetGuests; ++i) { more[i].name = "spare"; if (net_guest_add(q, more[i])) ++extra; }
    KV_CHECK(c, extra == kNetGuests - 1 && !net_guest_add(q, desc)); // four at most
    for (u32 i = 0; i < extra; ++i) net_guest_remove(q, g.id + 1 + i);

    // An exchange, twice, on both families: the guest connects, writes, reads, closes.
    // By name too: localhost, which the platform answers at once, wakes nothing (a guest's
    // connection begun after the pass served the others is served in the next, at once).
    const NetFamily fams[] = {NetFamily::V4, NetFamily::V6, NetFamily::None};
    for (NetFamily f : fams) {
        NetPeerStep steps[] = {peer_expect("ping\n"), peer_send("po", 1, 0.01), peer_send("ng\n"), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 4));
        g.to = p.at(f == NetFamily::None ? NetFamily::V4 : f);
        g.host = f == NetFamily::None ? "localhost" : nullptr;
        atomic_store(&g.go, 1u, MO_RELEASE);
        net_guest_start(q);
        KV_CHECK(c, wait_result(q, g, 2.0) == 1);
        g.host = nullptr;
        KV_CHECK(c, p.finish(5.0));
        if (!p.ok) KV_ERROR("test", "%s: peer: %s", name, p.why);
    }
    // Refused: the state says so, with the error.
    atomic_store(&g.refused, 1u, MO_RELEASE);
    atomic_store(&g.go, 1u, MO_RELEASE);
    net_guest_start(q);
    KV_CHECK(c, wait_result(q, g) == 2 && g.err == Err::Refused);
    atomic_store(&g.refused, 0u, MO_RELEASE);
    // Closed while it connects: dropped, and the peer sees a connection end (or none).
    {
        NetPeerStep steps[] = {peer_expect_end()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 1));
        g.to = p.at(NetFamily::V4);
        atomic_store(&g.close_early, 1u, MO_RELEASE);
        atomic_store(&g.go, 1u, MO_RELEASE);
        net_guest_start(q);
        KV_CHECK(c, wait_result(q, g) != 0);
        atomic_store(&g.close_early, 0u, MO_RELEASE);
        p.finish(1.0); // the connect may never have reached it
    }
    KV_CHECK(c, atomic_load(&g.passes, MO_RELAXED) > 0 && atomic_load(&g.off_thread, MO_RELAXED) == 0);
    // Removed: no pass after.
    net_guest_remove(q, g.id);
    atomic_store(&g.removed, 1u, MO_RELEASE);
    net_guest_start(q);
    for (int i = 0; i < 20; ++i) { q.pump(); time_sleep(0.001); }
    KV_CHECK(c, atomic_load(&g.after_remove, MO_RELAXED) == 0);
    // A guest holding a connection at detach is told to close it.
    {
        Guest h;
        h.q = &q;
        h.threaded = g.threaded;
        NetGuest d2 = desc;
        d2.user = &h;
        h.id = net_guest_add(q, d2);
        NetPeerStep steps[] = {peer_expect("ping\n"), peer_wait(0.5)};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 2));
        h.to = p.at(NetFamily::V4);
        atomic_store(&h.go, 1u, MO_RELEASE);
        net_guest_start(q);
        f64 end = time_now() + 5.0;
        while (time_now() < end && atomic_load(&p.received, MO_RELAXED) < 5) { q.pump(); time_sleep(0.0002); }
        KV_CHECK(c, atomic_load(&p.received, MO_RELAXED) == 5);
        net_detach(q); // the guest's stop closes it
        KV_CHECK(c, !h.conn);
        p.finish(2.0);
    }
    q.free();
}

} // namespace

void test_guest(TestCtx& c) {
    run(c, NetBackend::Thread, "net guest (thread)");
    run(c, NetBackend::Inline, "net guest (inline)");
}
