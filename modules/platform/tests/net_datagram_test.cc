// Datagrams (net.h, net slice 1 N7): two sockets exchanging over 127.0.0.1 and ::1, one cut
// to its buffer and counted, an empty one, a send to a port nobody holds, a family the
// socket has not, a broadcast, a multicast group on loopback, and the watch.
#include "korvid/platform/net.h"
#include "korvid/platform/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace {

using namespace kv;

bool v6_here() {
    NetDatagram d;
    bool have = d.open(net_addr_loopback(NetFamily::V6, 0));
    d.close();
    return have;
}

// Loopback's interface: where a multicast test can run with no network. Whether the OS
// counts it a multicast interface decides IPv6 below.
NetInterface loopback_interface() {
    NetInterface lo;
    net_interfaces([](void* user, const NetInterface& i) {
        if (!i.loopback) return true;
        *(NetInterface*)user = i;
        return false;
    }, &lo);
    return lo;
}

void exchange(TestCtx& c, NetFamily f) {
    NetDatagram a, b;
    i32 err = 0;
    KV_CHECK(c, a.open(net_addr_loopback(f, 0), &err) && b.open(net_addr_loopback(f, 0), &err));
    KV_CHECK(c, a.is_open() && a.port != 0 && b.port != 0 && a.port != b.port);
    KV_CHECK(c, a.families == (f == NetFamily::V4 ? kNetV4 : kNetV6));
    const NetAddr to_a = net_addr_loopback(f, a.port), to_b = net_addr_loopback(f, b.port);

    // None waiting: false, and no wait.
    char buf[64];
    u32 n = 99;
    NetAddr from;
    KV_CHECK(c, !b.recv_from(buf, sizeof buf, &n, &from) && n == 0 && from.family == NetFamily::None);
    f64 t0 = time_now();
    KV_CHECK(c, !b.recv_from(buf, sizeof buf, &n, &from, 0.05) && time_now() - t0 >= 0.045);

    // One each way: the bytes, the size, and who sent it.
    KV_CHECK(c, a.send_to(to_b, "ping", 4) && a.sent == 1);
    KV_CHECK(c, b.recv_from(buf, sizeof buf, &n, &from, 2.0) && n == 4 && !memcmp(buf, "ping", 4) && net_addr_equal(from, to_a));
    KV_CHECK(c, b.send_to(from, "pong!", 5)); // answered to where it came from
    KV_CHECK(c, a.recv_from(buf, sizeof buf, &n, &from, 2.0) && n == 5 && !memcmp(buf, "pong!", 5) && net_addr_equal(from, to_b));
    KV_CHECK(c, a.received == 1 && b.received == 1 && b.sent == 1);

    // An empty datagram is a datagram: true, with size 0.
    KV_CHECK(c, a.send_to(to_b, nullptr, 0));
    n = 7;
    KV_CHECK(c, b.recv_from(buf, sizeof buf, &n, &from, 2.0) && n == 0 && net_addr_equal(from, to_a) && b.received == 2);

    // One larger than the buffer: cut to it and counted, never an error, and the next is whole.
    u8 big[kNetDatagramSafe];
    for (u32 i = 0; i < sizeof big; ++i) big[i] = (u8)(i * 7);
    KV_CHECK(c, a.send_to(to_b, big, sizeof big) && a.send_to(to_b, "after", 5));
    u8 small[100];
    KV_CHECK(c, b.recv_from(small, sizeof small, &n, &from, 2.0) && n == sizeof small && !memcmp(small, big, sizeof small));
    KV_CHECK(c, b.truncated == 1 && b.error == 0 && b.is_open());
    KV_CHECK(c, b.recv_from(buf, sizeof buf, &n, &from, 2.0) && n == 5 && !memcmp(buf, "after", 5) && b.truncated == 1);
    // And the whole of it, into room enough.
    u8 whole[kNetDatagramSafe + 8];
    KV_CHECK(c, a.send_to(to_b, big, sizeof big) && b.recv_from(whole, sizeof whole, &n, &from, 2.0) && n == sizeof big && !memcmp(whole, big, sizeof big));

    // A send to a port nobody holds: it goes, and the socket is as good as before, on any
    // OS, for the sends and the receives after.
    NetDatagram gone;
    KV_CHECK(c, gone.open(net_addr_loopback(f, 0)));
    const NetAddr nobody = net_addr_loopback(f, gone.port);
    gone.close();
    for (u32 i = 0; i < 4; ++i) KV_CHECK(c, a.send_to(nobody, "anyone?", 7));
    time_sleep(0.02); // the refusals, where an OS reports them, are back by now
    KV_CHECK(c, !a.recv_from(buf, sizeof buf, &n, &from) && a.is_open() && a.error == 0);
    KV_CHECK(c, a.send_to(to_b, "still here", 10) && b.recv_from(buf, sizeof buf, &n, &from, 2.0) && n == 10);
    KV_CHECK(c, b.send_to(to_a, "and you", 7) && a.recv_from(buf, sizeof buf, &n, &from, 2.0) && n == 7);
    KV_INFO("test", "four sends to a port nobody holds: %llu refusals heard, nothing broken", (unsigned long long)a.refused);

    // A family this socket has not: false, the error named, said once in the log.
    const NetFamily other = f == NetFamily::V4 ? NetFamily::V6 : NetFamily::V4;
    u64 sent = a.sent;
    KV_CHECK(c, !a.send_to(net_addr_loopback(other, b.port), "x", 1) && a.error == Err::NotSupported && a.warned && a.sent == sent);
    KV_CHECK(c, !a.send_to(NetAddr{}, "x", 1) && a.error == Err::Invalid);

    // Options that are about another family's socket say false.
    NetAddr group4, group6;
    net_addr_parse("239.255.77.77", &group4);
    net_addr_parse("ff02::7777", &group6);
    KV_CHECK(c, !a.join(f == NetFamily::V4 ? group6 : group4) && !a.join(to_b)); // no such socket; not a group
    if (f == NetFamily::V6) KV_CHECK(c, !a.set_broadcast(true)); // IPv6 has no broadcast

    a.close();
    KV_CHECK(c, !a.is_open() && a.port == 0 && a.families == 0);
    KV_CHECK(c, !a.send_to(to_b, "x", 1) && !a.recv_from(buf, sizeof buf, &n, &from));
    b.close();
}

void multicast(TestCtx& c, NetFamily f, u32 lo) {
    // A group joined on loopback's interface hears its sender, with no network at all.
    NetAddr group;
    net_addr_parse(f == NetFamily::V4 ? "239.255.77.77" : "ff02::7777", &group);
    NetDatagram hears, says;
    KV_CHECK(c, hears.open(net_addr_any(f, 0)) && says.open(net_addr_any(f, 0)));
    group.port = hears.port;
    if (f == NetFamily::V6) group.scope = lo; // a link-local group is on an interface
    char buf[32];
    u32 n = 0;
    NetAddr from;
    // Not joined: a datagram to the group is not this socket's.
    KV_CHECK(c, says.set_multicast(1, true, lo));
    KV_CHECK(c, says.send_to(group, "early", 5));
    KV_CHECK(c, !hears.recv_from(buf, sizeof buf, &n, &from, 0.05));
    KV_CHECK(c, hears.join(group, lo));
    KV_CHECK(c, says.send_to(group, "found me", 8));
    KV_CHECK(c, hears.recv_from(buf, sizeof buf, &n, &from, 2.0) && n == 8 && !memcmp(buf, "found me", 8));
    KV_CHECK(c, from.family == f && from.port == says.port); // who to answer
    // (Loop-back off is not tested here: on loopback's own interface what is sent comes
    // back whatever the option says. Checked by hand on a real one, net slice 1's Status.)
    // Left: nothing more arrives.
    KV_CHECK(c, hears.leave(group, lo) && says.send_to(group, "gone", 4));
    KV_CHECK(c, !hears.recv_from(buf, sizeof buf, &n, &from, 0.05));
    KV_CHECK(c, !hears.leave(group, lo)); // not a member: the OS says so
}

} // namespace

void test_net_datagram(kv::TestCtx& c) {
    const bool v6 = v6_here();
    c.begin("datagrams, IPv4");
    exchange(c, NetFamily::V4);
    if (v6) { c.begin("datagrams, IPv6"); exchange(c, NetFamily::V6); }

    c.begin("datagrams, both families");
    // By port: a socket for each family at one port, and a datagram from either arrives.
    NetDatagram both, other;
    i32 err = 0;
    KV_CHECK(c, both.open(0, NetScope::Loopback, &err) && other.open(0));
    KV_CHECK(c, both.families == (v6 ? (kNetV4 | kNetV6) : kNetV4) && both.port != 0 && both.port != other.port);
    char buf[32];
    u32 n = 0;
    NetAddr from;
    KV_CHECK(c, other.send_to(net_addr_loopback(NetFamily::V4, both.port), "four", 4));
    KV_CHECK(c, both.recv_from(buf, sizeof buf, &n, &from, 2.0) && n == 4 && from.family == NetFamily::V4 && from.port == other.port);
    if (v6) {
        KV_CHECK(c, other.send_to(net_addr_loopback(NetFamily::V6, both.port), "six", 3));
        KV_CHECK(c, both.recv_from(buf, sizeof buf, &n, &from, 2.0) && n == 3 && from.family == NetFamily::V6 && from.port == other.port);
        // With some waiting on each, they are taken in turn.
        for (u32 i = 0; i < 3; ++i) {
            KV_CHECK(c, other.send_to(net_addr_loopback(NetFamily::V4, both.port), "4", 1));
            KV_CHECK(c, other.send_to(net_addr_loopback(NetFamily::V6, both.port), "6", 1));
        }
        time_sleep(0.02);
        char order[8] = {};
        for (u32 i = 0; i < 6 && both.recv_from(buf, sizeof buf, &n, &from); ++i) order[i] = buf[0];
        KV_CHECK(c, !strcmp(order, "464646") || !strcmp(order, "646464"));
    }
    // A port a datagram socket holds is taken, for the next to ask; and a family left out.
    NetDatagram second;
    KV_CHECK(c, !second.open(both.port, NetScope::Loopback, &err) && err == Err::AddrInUse && second.error == Err::AddrInUse && !second.is_open());
    second.skip = kNetV6;
    KV_CHECK(c, second.open(0) && second.families == kNetV4 && !second.send_to(net_addr_loopback(NetFamily::V6, both.port), "x", 1) && second.error == Err::NotSupported);
    second.skip = kNetV4 | kNetV6;
    KV_CHECK(c, !second.open(0) && !second.open(NetAddr{}, &err) && err == Err::Invalid);

#if defined(__linux__)
    // A broadcast needs asking for. Loopback's own broadcast address, so nothing leaves the machine.
    c.begin("datagrams, broadcast");
    NetDatagram wide, caller;
    NetAddr all;
    KV_CHECK(c, wide.open(net_addr_any(NetFamily::V4, 0)) && caller.open(net_addr_any(NetFamily::V4, 0)));
    net_addr_parse("127.255.255.255", &all, wide.port);
    KV_CHECK(c, !caller.send_to(all, "anyone", 6) && caller.error == Err::Denied); // not asked for: the OS refuses, and says why
    KV_CHECK(c, caller.set_broadcast(true) && caller.send_to(all, "anyone", 6));
    KV_CHECK(c, wide.recv_from(buf, sizeof buf, &n, &from, 2.0) && n == 6 && !memcmp(buf, "anyone", 6) && from.port == caller.port);
    KV_CHECK(c, caller.set_broadcast(false) && !caller.send_to(all, "anyone", 6));
#endif

    c.begin("datagrams, multicast");
    const NetInterface lo = loopback_interface();
    KV_CHECK(c, lo.index != 0);
    if (lo.index) {
        multicast(c, NetFamily::V4, lo.index);
        // IPv6 routes a group only over an interface that is a multicast one. macOS's lo0
        // is; Linux's lo is not (no route to ff00::/8 on it: "network unreachable"), and
        // there the IPv6 case needs a real interface, which kormake test never touches.
        if (v6 && lo.multicast) multicast(c, NetFamily::V6, lo.index);
        else if (v6) KV_INFO("test", "IPv6 multicast is left out: %s is not a multicast interface here", lo.name);
    }

    // Watched like a socket: a datagram arriving ends a wait, and its handle is the source.
    c.begin("datagrams, watched");
    const ModuleDesc* const list[] = {&platform_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    {
        NetDatagram d, peer;
        int owner = 0;
        KV_CHECK(c, d.open(0) && peer.open(0));
        PlatformWatch pw(e);
        pw.add(d);
        KV_CHECK(c, pw.count == (d.families == (kNetV4 | kNetV6) ? 2u : 1u) && pw.due == 0.0);
        platform_watch(e, &owner, pw);
        KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time); // nothing yet
        KV_CHECK(c, peer.send_to(net_addr_loopback(NetFamily::V4, d.port), "wake", 4));
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
        KV_CHECK(c, d.recv_from(buf, sizeof buf, &n, &from) && n == 4);
        platform_unwatch(e, &owner);
        // Standing, and by the IPv6 socket where there is one.
        platform_watch_add(e, &owner, d);
        KV_CHECK(c, platform_wait(e, 0.05) == PlatformWoken::Time);
        const NetFamily f = v6 ? NetFamily::V6 : NetFamily::V4;
        KV_CHECK(c, peer.send_to(net_addr_loopback(f, d.port), "again", 5));
        KV_CHECK(c, platform_wait(e, 5.0) == PlatformWoken::Wake);
        KV_CHECK(c, d.recv_from(buf, sizeof buf, &n, &from) && n == 5 && from.family == f);
        platform_watch_remove(e, &owner, d);
        KV_CHECK(c, peer.send_to(net_addr_loopback(f, d.port), "unheard", 7));
        KV_CHECK(c, platform_wait(e, 0.1) == PlatformWoken::Time);
        platform_unwatch(e, &owner);
    }
    engine_shutdown(e);
}
