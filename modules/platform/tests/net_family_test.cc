// Sockets of both families (net.h, net slice 1 N2, N3, N4): a listener's two sockets at one
// port, a connect to an address, who each end is, a family left out, a connect that ends at
// its deadline, and half-close. Each case that has a family runs over 127.0.0.1 and ::1.
#include "korvid/platform/net.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace {

using namespace kv;

// Whether this machine has IPv6 on loopback at all: where it does not, the IPv6 halves say
// so once and are left out, and the IPv4-alone case is the machine's own.
bool have_v6() {
    static int have = -1;
    if (have < 0) {
        NetListener l;
        have = l.open(net_addr_loopback(NetFamily::V6, 0)) ? 1 : 0;
        l.close();
        if (!have) KV_INFO("test", "no IPv6 on loopback here: the ::1 cases are left out");
    }
    return have == 1;
}

// The server's end of a connection made to `l` from `client`, and who the listener says it is.
bool accept_one(NetListener& l, NetSocket* server, NetAddr* peer) {
    Handle fd = l.accept(peer);
    for (u32 i = 0; i < 2000 && !os_handle_open(fd); ++i) { time_sleep(0.001); fd = l.accept(peer); }
    if (!os_handle_open(fd)) return false;
    server->adopt(fd);
    return true;
}

// `text` from one end to the other.
bool sends(NetSocket& from, NetSocket& to, const char* text) {
    u32 n = (u32)strlen(text), got = 0;
    char buf[64];
    if (!from.write_now(text, n, 2.0)) return false;
    while (got < n) {
        i32 k = to.read(buf + got, n - got, 2.0);
        if (k <= 0) return false;
        got += (u32)k;
    }
    return memcmp(buf, text, n) == 0;
}

void one_family(TestCtx& c, NetFamily f) {
    // Exactly one address: one socket, of its family.
    NetListener l;
    i32 err = 0;
    KV_CHECK(c, l.open(net_addr_loopback(f, 0), &err) && l.is_open() && l.port != 0);
    const u32 i = f == NetFamily::V4 ? 0 : 1;
    KV_CHECK(c, l.families == (f == NetFamily::V4 ? kNetV4 : kNetV6) && os_handle_open(l.fds[i]) && !os_handle_open(l.fds[i ^ 1]));
    const NetAddr at = net_addr_loopback(f, l.port);

    // Without waiting: Connecting, then Up; the far end is known from the start, this one once up.
    NetSocket client, server;
    KV_CHECK(c, net_connect(at, &client, &err) && net_addr_equal(client.peer, at));
    NetAddr who;
    KV_CHECK(c, accept_one(l, &server, &who));
    for (u32 k = 0; k < 2000 && client.link() == NetLink::Connecting; ++k) time_sleep(0.001);
    KV_CHECK(c, client.link() == NetLink::Up && client.local.family == f && client.local.port != 0 && client.local.is_loopback());
    // The listener says where it came from, and the adopted socket agrees: each end's
    // `peer` is the other's `local`.
    KV_CHECK(c, who.family == f && net_addr_equal(who, client.local) && net_addr_equal(server.peer, client.local));
    KV_CHECK(c, net_addr_equal(server.local, at) && net_addr_equal(client.peer, server.local));
    KV_CHECK(c, sends(client, server, "over\n") && sends(server, client, "and back\n"));
#if KV_DEV
    char want[kNetAddrText + 40], text[kNetAddrText];
    net_addr_format(at, text, sizeof text);
    format(want, sizeof want, "to %s", text); // a handle says what it is, by the address as the engine writes it
    OsHandleInfo info;
    KV_CHECK(c, os_handle_info(client.fd, &info) && !strcmp(info.what, want));
    net_addr_format(client.local, text, sizeof text);
    format(want, sizeof want, "accepted on :%u from %s", l.port, text);
    KV_CHECK(c, os_handle_info(server.fd, &info) && !strcmp(info.what, want));
#endif
    client.close();
    server.close();
    KV_CHECK(c, client.peer.family == NetFamily::None && client.local.family == NetFamily::None);

    // Waiting: up, or refused with the reason once nobody listens.
    KV_CHECK(c, net_connect_now(at, &client, 5.0, &err) && client.link_state == NetLink::Up && client.local.family == f);
    KV_CHECK(c, accept_one(l, &server, nullptr) && sends(client, server, "now\n"));

    // TCP_NODELAY: on from adopt, and changed when asked.
    KV_CHECK(c, server.set_nodelay(false) && server.set_nodelay(true) && sends(server, client, "still\n"));

    // Half-close: what was queued is sent first, the peer reads it and then the end, and
    // this end still hears what the peer sent after.
    KV_CHECK(c, client.write_str("last words") && client.pending() == 10);
    KV_CHECK(c, client.shut_write(2.0) && client.shut && client.pending() == 0 && client.is_open());
    KV_CHECK(c, client.shut_write(2.0)); // said once: again is nothing more
    KV_CHECK(c, server.write_now("heard after the shut\n", 21, 2.0)); // sent after: it still arrives
    char buf[64];
    u32 got = 0;
    for (i32 k; got < 10 && (k = server.read(buf + got, 10 - got, 2.0)) > 0;) got += (u32)k;
    KV_CHECK(c, got == 10 && !memcmp(buf, "last words", 10));
    KV_CHECK(c, server.read(buf, sizeof buf, 2.0) == -1 && server.error == 0); // the end, in order
    got = 0;
    for (i32 k; got < 21 && (k = client.read(buf + got, 21 - got, 2.0)) > 0;) got += (u32)k;
    KV_CHECK(c, got == 21 && !memcmp(buf, "heard after the shut\n", 21));
    // A write after it is refused, as after close(); a dev or debug build says so once.
    KV_CHECK(c, !client.write_str("more") && !client.write_now("more", 4, 0.1) && client.pending() == 0 && client.warned == (KV_DEV != 0));
    // The answer: the end has been read, and the socket that read it still sends, queued
    // or now. It is open, and every read says the end again.
    KV_CHECK(c, server.ended && !server.closed && server.is_open() && !server.warned);
    KV_CHECK(c, server.read(buf, sizeof buf) == -1 && server.read(buf, sizeof buf, 0.01) == -1 && server.error == 0);
    KV_CHECK(c, server.write_str("the ") && server.pending() == 4 && server.write_now("answer\n", 7, 2.0) && server.pending() == 0);
    got = 0;
    for (i32 k; got < 11 && (k = client.read(buf + got, 11 - got, 2.0)) > 0;) got += (u32)k;
    KV_CHECK(c, got == 11 && !memcmp(buf, "the answer\n", 11) && client.is_open());
    // Then its own end. Both have said it: each is over, in order, whichever it heard second.
    KV_CHECK(c, server.write_str("bye") && server.shut_write(2.0) && server.shut && server.closed && !server.is_open() && server.error == 0);
    got = 0;
    for (i32 k; got < 3 && (k = client.read(buf + got, 3 - got, 2.0)) > 0;) got += (u32)k;
    KV_CHECK(c, got == 3 && client.read(buf, sizeof buf, 2.0) == -1 && client.ended && client.closed && !client.is_open() && client.error == 0);
    KV_CHECK(c, !server.write_str("late") && !server.shut_write(0.0) && server.warned == (KV_DEV != 0));
    client.close();
    server.close();
    NetSocket never;
    KV_CHECK(c, !never.shut_write(0.0) && !never.set_nodelay(true));

    u16 dead = l.port;
    l.close();
    KV_CHECK(c, !l.is_open() && l.families == 0 && l.port == 0);
    err = 0;
    KV_CHECK(c, !net_connect_now(net_addr_loopback(f, dead), &client, 10.0, &err) && err == Err::Refused && client.error == Err::Refused && !client.is_open());
}

void both_families(TestCtx& c) {
    // One listener, one port, a socket for each family; each connection says where it came from.
    NetListener l;
    i32 err = 0;
    KV_CHECK(c, l.open(0, NetScope::Loopback, &err) && l.port != 0);
    KV_CHECK(c, l.families == (kNetV4 | kNetV6) && os_handle_open(l.fds[0]) && os_handle_open(l.fds[1]) && l.fds[0] != l.fds[1]);
    NetSocket c4, c6, s4, s6;
    NetAddr from4, from6;
    KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V4, l.port), &c4, 5.0, &err));
    KV_CHECK(c, accept_one(l, &s4, &from4) && from4.family == NetFamily::V4 && net_addr_equal(from4, c4.local));
    KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V6, l.port), &c6, 5.0, &err));
    KV_CHECK(c, accept_one(l, &s6, &from6) && from6.family == NetFamily::V6 && net_addr_equal(from6, c6.local) && from6.is_loopback());
    KV_CHECK(c, sends(c4, s4, "four\n") && sends(c6, s6, "six\n") && sends(s6, c6, "six back\n"));
    c4.close(); c6.close(); s4.close(); s6.close();

    // Neither family waits on the other: with connections waiting on both, accepts take
    // them in turn.
    NetSocket in4[3], in6[3];
    for (u32 i = 0; i < 3; ++i) {
        KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V4, l.port), &in4[i], 5.0));
        KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V6, l.port), &in6[i], 5.0));
    }
    time_sleep(0.02);
    u32 order = 0, n4 = 0, n6 = 0;
    for (u32 i = 0; i < 6; ++i) {
        NetAddr who;
        Handle fd = l.accept(&who);
        if (!os_handle_open(fd)) break;
        order = order << 1 | (who.family == NetFamily::V6 ? 1u : 0u);
        (who.family == NetFamily::V6 ? n6 : n4)++;
        net_close(fd);
    }
    KV_CHECK(c, n4 == 3 && n6 == 3 && (order == 0b010101u || order == 0b101010u));
    KV_CHECK(c, !os_handle_open(l.accept())); // nobody left, on either
    for (u32 i = 0; i < 3; ++i) { in4[i].close(); in6[i].close(); }

    // A port taken in one family is a port taken: no half a listener.
    NetListener six, both;
    KV_CHECK(c, six.open(net_addr_loopback(NetFamily::V6, 0)));
    err = 0;
    KV_CHECK(c, !both.open(six.port, NetScope::Loopback, &err) && err == Err::AddrInUse && both.error == Err::AddrInUse && !both.is_open());
    KV_CHECK(c, !both.open(l.port, NetScope::Loopback, &err) && err == Err::AddrInUse);
    six.close();

    // Asked for port 0, both families get the same one, every time.
    for (u32 i = 0; i < 64; ++i) {
        NetListener any;
        KV_CHECK(c, any.open(0) && any.families == (kNetV4 | kNetV6) && any.port != 0);
        any.close();
    }

    // Open to every interface: loopback's two addresses are among them.
    NetListener wide;
    KV_CHECK(c, wide.open(0, NetScope::Any, &err) && wide.families == (kNetV4 | kNetV6));
    KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V4, wide.port), &c4, 5.0) && accept_one(wide, &s4, &from4) && from4.family == NetFamily::V4);
    KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V6, wide.port), &c6, 5.0) && accept_one(wide, &s6, &from6) && from6.family == NetFamily::V6);
    c4.close(); c6.close(); s4.close(); s6.close();
}

} // namespace

void test_net_families(kv::TestCtx& c) {
    c.begin("net, IPv4");
    one_family(c, NetFamily::V4);
    if (have_v6()) {
        c.begin("net, IPv6");
        one_family(c, NetFamily::V6);
        c.begin("net, both families");
        both_families(c);
    }

    // A machine without IPv6, as a listener told to leave it out: it opens with IPv4
    // alone and says so; ::1 is then refused, 127.0.0.1 is not.
    c.begin("net, a family missing");
    NetListener l;
    i32 err = 0;
    l.skip = kNetV6;
    KV_CHECK(c, l.open(0, NetScope::Loopback, &err) && l.families == kNetV4 && os_handle_open(l.fds[0]) && !os_handle_open(l.fds[1]));
    NetSocket client, server;
    KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V4, l.port), &client, 5.0) && accept_one(l, &server, nullptr));
    client.close(); server.close();
    if (have_v6()) KV_CHECK(c, !net_connect_now(net_addr_loopback(NetFamily::V6, l.port), &client, 5.0, &err) && err == Err::Refused);
    if (have_v6()) {
        l.skip = kNetV4; // and the other way
        KV_CHECK(c, l.open(0) && l.families == kNetV6 && !os_handle_open(l.fds[0]));
        KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V6, l.port), &client, 5.0) && accept_one(l, &server, nullptr));
        client.close(); server.close();
    }
    l.skip = kNetV4 | kNetV6; // neither is the failure
    err = 0;
    KV_CHECK(c, !l.open(0, NetScope::Loopback, &err) && err != 0 && l.error == err && !l.is_open());
    NetListener none;
    KV_CHECK(c, !none.open(NetAddr{}, &err) && err == Err::Invalid);

    c.begin("net, connect refusals");
    // No address, and a link-local one with no scope: refused here, by name.
    NetSocket s;
    NetAddr link;
    err = 0;
    KV_CHECK(c, !net_connect(NetAddr{}, &s, &err) && err == Err::Invalid && !s.is_open());
    err = 0;
    KV_CHECK(c, net_addr_parse("[fe80::1]:9", &link) && !net_connect(link, &s, &err) && err == Err::Invalid && !s.is_open());
    err = 0;
    KV_CHECK(c, !net_connect_now(link, &s, 1.0, &err) && err == Err::Invalid);

#if defined(__linux__)
    // An address that drops packets: the connect ends at its deadline, not at the OS's two
    // minutes. Linux drops the opening packet for a listener whose queue is full, so one
    // that never accepts is such an address once enough have connected.
    c.begin("net, connect deadline");
    NetListener full;
    KV_CHECK(c, full.open(net_addr_loopback(NetFamily::V4, 0)));
    NetSocket filler[32];
    for (NetSocket& f : filler) net_connect_local(full.port, &f);
    time_sleep(0.05);
    NetSocket late;
    err = 0;
    f64 t0 = time_now();
    bool up = net_connect_now(net_addr_loopback(NetFamily::V4, full.port), &late, 0.3, &err);
    f64 took = time_now() - t0;
    KV_CHECK(c, !up && err == Err::TimedOut && late.error == Err::TimedOut && !late.is_open());
    KV_CHECK(c, took >= 0.29 && took < 1.0);
    for (NetSocket& f : filler) f.close();
#endif
}
