// Datagrams (net.h, net slice 1 N7): two sockets exchanging over 127.0.0.1 and ::1, one cut
// to its buffer and counted, an empty one, a send to a port nobody holds, a family the
// socket has not, a broadcast, a multicast group on loopback, a port shared (with another
// process too: this test's own binary, run with --datagram-child), and the watch.
#include "korvid/platform/net.h"
#include "korvid/platform/module.h"
#include "korvid/platform/paths.h"
#include "korvid/platform/process.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h> // _NSGetExecutablePath: Apple has no /proc
#elif !defined(_WIN32)
#include <unistd.h>
#endif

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

// A send the OS takes. "Not now" (a full buffer, counted in `dropped`) and a late refusal
// (`refused`) are what a datagram socket answers under load, every suite at once: tried
// again for a while, as a game would send its next. Any other error is a failure at once,
// and a send not taken in the end says why.
bool send_taken(NetDatagram& s, const NetAddr& to, const char* text) {
    u32 n = (u32)strlen(text);
    f64 end = time_now() + 5.0;
    for (;;) {
        u64 dropped = s.dropped, refused = s.refused;
        if (s.send_to(to, text, n)) return true;
        bool again = s.dropped != dropped || s.refused != refused;
        if (!again || time_now() >= end) {
            KV_ERROR("test", "send of \"%s\" not taken: %s (%llu dropped, %llu refused)", text, again ? "still not now" : os_error_name(s.error),
                     (unsigned long long)s.dropped, (unsigned long long)s.refused);
            return false;
        }
        time_sleep(0.005);
    }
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
    KV_CHECK(c, send_taken(says, group, "early"));
    KV_CHECK(c, !hears.recv_from(buf, sizeof buf, &n, &from, 0.05));
    KV_CHECK(c, hears.join(group, lo));
    KV_CHECK(c, send_taken(says, group, "found me"));
    KV_CHECK(c, hears.recv_from(buf, sizeof buf, &n, &from, 2.0) && n == 8 && !memcmp(buf, "found me", 8));
    KV_CHECK(c, from.family == f && from.port == says.port); // who to answer
    // (Loop-back off is not tested here: on loopback's own interface what is sent comes
    // back whatever the option says. Checked by hand on a real one, net slice 1's Status.)
    // Left: nothing more arrives.
    KV_CHECK(c, hears.leave(group, lo) && send_taken(says, group, "gone"));
    KV_CHECK(c, !hears.recv_from(buf, sizeof buf, &n, &from, 0.05));
    KV_CHECK(c, !hears.leave(group, lo)); // not a member: the OS says so
}

const char* const kChildGroup = "239.255.77.78";

// Runs this binary as a child that opens `port` (`how`: "shared" or "alone"), joins the
// group and answers the first datagram it hears there (datagram_child, below).
bool start_child(Process& p, u16 port, const char* how) {
    static char self[1024];
#if defined(_WIN32)
    LocalPath dir; // it ends with its separator
    if (!platform_exe_dir(dir)) return false;
    format(self, sizeof self, "%splatform_tests.exe", dir.c_str());
#elif defined(__APPLE__)
    uint32_t cap = sizeof self;
    if (_NSGetExecutablePath(self, &cap) != 0) return false;
#else
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) return false;
    self[n] = 0;
#endif
    char port_text[8];
    format(port_text, sizeof port_text, "%u", port);
    const char* argv[] = {self, "--datagram-child", port_text, how};
    ProcessDesc d;
    d.argv = Span<const char* const>(argv, 4);
    return p.spawn(d);
}

// True once the child's output has `word` in it.
bool child_says(Process& p, const char* word, f64 seconds) {
    char text[256] = {};
    u32 len = 0;
    for (f64 end = time_now() + seconds; time_now() < end; time_sleep(0.005)) {
        i32 n = p.read_out(text + len, (u32)(sizeof text - 1 - len));
        if (n > 0) len += (u32)n;
        text[len] = 0;
        if (strstr(text, word)) return true;
        if (!p.running()) return false;
    }
    return false;
}

// How many of `socks` have `want` waiting, each asked for up to `seconds`.
u32 heard_by(NetDatagram* const* socks, u32 count, const char* want, f64 seconds) {
    u32 heard = 0;
    for (u32 i = 0; i < count; ++i) {
        char buf[32];
        u32 n = 0;
        NetAddr from;
        if (socks[i]->recv_from(buf, sizeof buf, &n, &from, heard || i ? 0.05 : seconds) && n == strlen(want) && !memcmp(buf, want, n)) ++heard;
    }
    return heard;
}

void shared_port(TestCtx& c, u32 lo) {
    // A port is one socket's unless each that wants it said `shared` before its open.
    NetDatagram one, two, three, alone, says;
    i32 err = 0;
    one.shared = two.shared = true;
    KV_CHECK(c, one.open(0, NetScope::Any, &err) && one.port != 0);
    KV_CHECK(c, two.open(one.port, NetScope::Any, &err) && two.port == one.port && two.families == one.families);
    KV_CHECK(c, !three.open(one.port, NetScope::Any, &err) && err == Err::AddrInUse); // it did not ask
    KV_CHECK(c, !three.open(net_addr_any(NetFamily::V4, one.port), &err) && err == Err::AddrInUse);
    // And a socket that did not ask is shared with by nobody, asking or not.
    KV_CHECK(c, alone.open(0, NetScope::Any));
    three.shared = true;
    KV_CHECK(c, !three.open(alone.port, NetScope::Any, &err) && err == Err::AddrInUse && !three.is_open());
    KV_CHECK(c, three.open(net_addr_any(NetFamily::V4, one.port), &err) && three.port == one.port); // one address, shared too
    three.close();
    KV_CHECK(c, three.shared); // the opener's word, as `skip` is: close() keeps it

    // Sent to a group both joined: each hears it. This is what the sharing is for.
    NetDatagram* const both[] = {&one, &two};
    NetAddr group;
    net_addr_parse(kChildGroup, &group, one.port);
    KV_CHECK(c, says.open(net_addr_any(NetFamily::V4, 0)) && says.set_multicast(1, true, lo));
    KV_CHECK(c, one.join(group, lo) && two.join(group, lo));
    KV_CHECK(c, says.send_to(group, "anyone?", 7) && heard_by(both, 2, "anyone?", 2.0) == 2);
    KV_CHECK(c, heard_by(both, 2, "anyone?", 0.05) == 0); // once each
#if defined(__linux__)
    // A broadcast too (loopback's own, so nothing leaves the machine).
    NetAddr all;
    net_addr_parse("127.255.255.255", &all, one.port);
    KV_CHECK(c, says.set_broadcast(true) && says.send_to(all, "all of you", 10) && heard_by(both, 2, "all of you", 2.0) == 2);
#endif
    // Sent to the port by address: one of them has it, and only one.
    for (u32 i = 0; i < 8; ++i) KV_CHECK(c, says.send_to(net_addr_loopback(NetFamily::V4, one.port), "you", 3) && heard_by(both, 2, "you", 0.25) == 1); // loopback has delivered it by now: the wait is only for a loaded machine
    // One gone, the other holds the port still.
    one.close();
    KV_CHECK(c, says.send_to(net_addr_loopback(NetFamily::V4, two.port), "left", 4) && heard_by(both + 1, 1, "left", 2.0) == 1);
    KV_CHECK(c, says.send_to(group, "still?", 6) && heard_by(both + 1, 1, "still?", 2.0) == 1);

    // Another program: it opens the port this one holds, hears the group beside it, and
    // answers the asker at the asker's own port. One that does not ask is refused.
    if (!process_supported()) return; // iOS starts no other program
    Process child;
    KV_CHECK(c, start_child(child, two.port, "shared") && child_says(child, "ready", 10.0));
    char buf[48];
    u32 n = 0;
    NetAddr from;
    KV_CHECK(c, says.send_to(group, "who?", 4) && heard_by(both + 1, 1, "who?", 2.0) == 1);
    KV_CHECK(c, says.recv_from(buf, sizeof buf, &n, &from, 5.0) && n == 16 && !memcmp(buf, "child heard who?", 16) && from.port == two.port);
    for (u32 i = 0; i < 1000 && child.running(); ++i) time_sleep(0.005);
    KV_CHECK(c, !child.running() && child.code == 0);
    child.close();
    KV_CHECK(c, start_child(child, two.port, "alone"));
    for (u32 i = 0; i < 1000 && child.running(); ++i) time_sleep(0.005);
    KV_CHECK(c, !child.running() && child.code == 3); // Err::AddrInUse, as in this process
    child.close();
}

} // namespace

// The other program of the shared port's test: 0 once it has answered, 3 if the port was
// taken, else which step failed.
int datagram_child(int argc, char** argv) {
    if (argc < 4) return 2;
    NetDatagram d;
    d.shared = !strcmp(argv[3], "shared");
    i32 err = 0;
    if (!d.open((u16)atoi(argv[2]), NetScope::Any, &err)) return err == Err::AddrInUse ? 3 : 4;
    NetAddr group;
    net_addr_parse(kChildGroup, &group, d.port);
    if (!d.join(group, loopback_interface().index)) return 5;
    fputs("ready\n", stdout);
    fflush(stdout);
    char buf[32], out[48];
    u32 n = 0;
    NetAddr from;
    if (!d.recv_from(buf, sizeof buf, &n, &from, 10.0)) return 6;
    format(out, sizeof out, "child heard %.*s", (int)n, buf);
    return d.send_to(from, out, (u32)strlen(out)) ? 0 : 7;
}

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
#if defined(__APPLE__) && TARGET_OS_IPHONE && !TARGET_OS_SIMULATOR
    // An iPhone sends nothing to a group by loopback's interface ("unreachable", seen on iOS
    // 27), and a real interface's group is an entitlement's (com.apple.developer.networking.
    // multicast): left out on a device. The Simulator is the Mac's network, and runs it.
    KV_INFO("test", "multicast is left out on an iOS device: loopback carries no group there");
    if (false) {
#else
    if (lo.index) {
#endif
        multicast(c, NetFamily::V4, lo.index);
        // IPv6 routes a group only over an interface that is a multicast one. macOS's lo0
        // is; Linux's lo is not (no route to ff00::/8 on it: "network unreachable"), and
        // there the IPv6 case needs a real interface, which kormake test never touches.
        if (v6 && lo.multicast) multicast(c, NetFamily::V6, lo.index);
        else if (v6) KV_INFO("test", "IPv6 multicast is left out: %s is not a multicast interface here", lo.name);
    }

    c.begin("datagrams, a shared port");
    if (lo.index) shared_port(c, lo.index);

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
