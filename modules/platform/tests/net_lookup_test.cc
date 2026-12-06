// A name's addresses and the machine's own (net.h, net slice 1 N5, N8). No test here asks
// a real resolver: what the lookup answers by itself is tested as it is, and behind it
// stands the test's own resolver (net_lookup_seam), which answers, answers wrongly, or
// never answers, on the helper thread where the OS's would run.
#include "korvid/platform/net.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "../src/net_internal.h"
#include <atomic>
#include <string.h>

namespace {

using namespace kv;

std::atomic<bool> g_hold{false};   // the resolver does not answer while this is set
std::atomic<u32>  g_asked{0};
std::atomic<u32>  g_port{0};

NetAddr addr(const char* text, u16 port) { NetAddr a; net_addr_parse(text, &a, port); return a; }

// The test's resolver: a few names it knows, and ways of failing.
i32 resolver(const char* host, u16 port, NetFamily only, NetAddrs* out) {
    g_asked.fetch_add(1);
    g_port.store(port);
    if (!strcmp(host, "never.test")) { while (g_hold.load()) time_sleep(0.002); return Err::Again; }
    if (!strcmp(host, "nowhere.test")) return Err::NoName;
    if (!strcmp(host, "later.test")) return Err::Again;
    if (!strcmp(host, "both.test")) {
        if (only != NetFamily::V4) net_addrs_add(out, addr("2001:db8::7", port));
        if (only != NetFamily::V6) net_addrs_add(out, addr("192.0.2.7", port));
        if (only != NetFamily::V6) net_addrs_add(out, addr("192.0.2.7", port)); // said twice: kept once
        return out->count ? 0 : (i32)Err::NoName;
    }
    if (!strcmp(host, "many.test")) {
        for (u32 i = 0; i < 20; ++i) { NetAddr a = addr("198.51.100.0", port); a.ip[3] = (u8)i; net_addrs_add(out, a); }
        return 0;
    }
    if (!strcmp(host, "notlocalhost")) { net_addrs_add(out, addr("203.0.113.1", port)); return 0; }
    return Err::NoName;
}

bool refused(const char* host, i32 want) {
    NetAddrs out;
    out.count = 3; // what was there is cleared
    i32 err = 0;
    return !net_lookup_now(host, 80, &out, 1.0, NetFamily::None, &err) && err == want && out.count == 0 && !out.more;
}

} // namespace

void test_net_lookup(kv::TestCtx& c) {
    c.begin("net lookup");
    NetAddrs out;
    i32 err = 0;
    net_lookup_seam(resolver);
    g_asked.store(0);

    // A literal address: parsed, with the call's port, and nobody asked.
    KV_CHECK(c, net_lookup_now("127.0.0.1", 80, &out, 1.0) && out.count == 1 && net_addr_equal(out.at[0], addr("127.0.0.1:80", 0)));
    KV_CHECK(c, net_lookup_now("2001:db8::1", 443, &out, 1.0) && out.count == 1 && net_addr_equal(out.at[0], addr("[2001:db8::1]:443", 0)));
    KV_CHECK(c, net_lookup_now("[::1]", 7, &out, 1.0) && out.count == 1 && out.at[0].is_loopback() && out.at[0].port == 7);
    KV_CHECK(c, net_lookup_now("::ffff:10.1.2.3", 7, &out, 1.0) && out.count == 1 && out.at[0].family == NetFamily::V4);
    KV_CHECK(c, net_lookup_now("10.1.2.3", 7, &out, 1.0, NetFamily::V4) && out.count == 1);
    err = 0;
    KV_CHECK(c, !net_lookup_now("10.1.2.3", 7, &out, 1.0, NetFamily::V6, &err) && err == Err::NoName && out.count == 0); // an address, of the other family
    KV_CHECK(c, refused("10.1.2.3:80", Err::Invalid) && refused("[::1]:80", Err::Invalid)); // a host has no port of its own

    // localhost and what is under it: both loopback addresses, with no resolver.
    KV_CHECK(c, net_lookup_now("localhost", 80, &out, 1.0) && out.count == 2 && !out.more);
    KV_CHECK(c, net_addr_equal(out.at[0], net_addr_loopback(NetFamily::V4, 80)) && net_addr_equal(out.at[1], net_addr_loopback(NetFamily::V6, 80)));
    KV_CHECK(c, net_lookup_now("LocalHost.", 1, &out, 1.0) && out.count == 2);
    KV_CHECK(c, net_lookup_now("my.app.localhost", 1, &out, 1.0) && out.count == 2);
    KV_CHECK(c, net_lookup_now("localhost", 1, &out, 1.0, NetFamily::V6) && out.count == 1 && out.at[0].family == NetFamily::V6);
    KV_CHECK(c, net_lookup_now("localhost", 1, &out, 0.0, NetFamily::V4) && out.count == 1 && out.at[0].family == NetFamily::V4); // no time needed

    // Not a name DNS holds: refused here, toward idna, and never sent to a resolver in
    // whatever encoding it came in. Nor an address written a way the parser refuses.
    KV_CHECK(c, refused("", Err::Invalid) && refused(nullptr, Err::Invalid));
    KV_CHECK(c, refused("b\xC3\xBC" "cher.example", Err::Invalid) && refused("two words.example", Err::Invalid));
    KV_CHECK(c, refused("under_score.example", Err::Invalid) && refused("example.com/path", Err::Invalid) && refused("user@example.com", Err::Invalid));
    KV_CHECK(c, refused("1.2.3", Err::Invalid) && refused("0x7f.1", Err::Invalid) && refused("10", Err::Invalid) && refused("example.123", Err::Invalid));
    KV_CHECK(c, refused("01.2.3.4", Err::Invalid) && refused("1.2.3.4.", Err::Invalid));
    char long_name[300];
    memset(long_name, 'a', sizeof long_name);
    for (u32 i = 63; i < sizeof long_name; i += 64) long_name[i] = '.';
    long_name[254] = 0; // 254 bytes, no root dot: one too many
    KV_CHECK(c, refused(long_name, Err::Invalid));
    KV_CHECK(c, g_asked.load() == 0); // none of the above reached the resolver

    // A name: the resolver's answer in its order, each address at the call's port, one of each.
    KV_CHECK(c, net_lookup_now("both.test", 8080, &out, 5.0, NetFamily::None, &err) && out.count == 2 && !out.more);
    KV_CHECK(c, net_addr_equal(out.at[0], addr("[2001:db8::7]:8080", 0)) && net_addr_equal(out.at[1], addr("192.0.2.7:8080", 0)));
    KV_CHECK(c, g_asked.load() == 1 && g_port.load() == 8080);
    KV_CHECK(c, net_lookup_now("both.test", 1, &out, 5.0, NetFamily::V4) && out.count == 1 && out.at[0].family == NetFamily::V4);
    KV_CHECK(c, net_lookup_now("both.test", 1, &out, 5.0, NetFamily::V6) && out.count == 1 && out.at[0].family == NetFamily::V6);
    KV_CHECK(c, net_lookup_now("notlocalhost", 1, &out, 5.0) && out.count == 1 && !out.at[0].is_loopback()); // a name that only ends like it
    KV_CHECK(c, net_lookup_now("BOTH.test", 1, &out, 5.0) == false); // the resolver's business, not folded here: this one knows it in lower case
    // More than there is room for: the first 16, and `more`.
    KV_CHECK(c, net_lookup_now("many.test", 1, &out, 5.0) && out.count == 16 && out.more && out.at[15].ip[3] == 15);

    // Failures, by name.
    KV_CHECK(c, refused("nowhere.test", Err::NoName) && refused("later.test", Err::Again));

    // A resolver that never answers costs the caller its seconds and no more. The helper
    // is left behind, and counted.
    g_hold.store(true);
    f64 t0 = time_now();
    err = 0;
    KV_CHECK(c, !net_lookup_now("never.test", 1, &out, 0.15, NetFamily::None, &err) && err == Err::TimedOut && out.count == 0);
    f64 took = time_now() - t0;
    KV_CHECK(c, took >= 0.14 && took < 0.6 && net_lookups_left() == 1);
    // Other names still resolve while it hangs.
    KV_CHECK(c, net_lookup_now("both.test", 1, &out, 5.0) && out.count == 2);
    // At most kNetLookupsLeft are left behind: the next is refused at once, Busy.
    const u32 before = g_asked.load();
    for (u32 i = 1; i < kNetLookupsLeft; ++i) KV_CHECK(c, !net_lookup_now("never.test", 1, &out, 0.0, NetFamily::None, &err) && err == Err::TimedOut);
    KV_CHECK(c, net_lookups_left() == kNetLookupsLeft);
    // A helper given no time may not have reached the resolver yet: each asks before the count is taken.
    for (u32 i = 0; i < 5000 && g_asked.load() != before + kNetLookupsLeft - 1; ++i) time_sleep(0.001);
    u32 asked = g_asked.load();
    KV_CHECK(c, asked == before + kNetLookupsLeft - 1);
    t0 = time_now();
    err = 0;
    KV_CHECK(c, !net_lookup_now("both.test", 1, &out, 5.0, NetFamily::None, &err) && err == Err::Busy && time_now() - t0 < 0.1);
    KV_CHECK(c, g_asked.load() == asked); // no thread started, nobody asked
    KV_CHECK(c, net_lookup_now("localhost", 1, &out, 1.0) && net_lookup_now("192.0.2.1", 1, &out, 1.0)); // what needs no resolver still answers
    // The resolver comes back: the helpers finish, free what they held, and lookups go on.
    g_hold.store(false);
    for (u32 i = 0; i < 2000 && net_lookups_left() != 0; ++i) time_sleep(0.001);
    KV_CHECK(c, net_lookups_left() == 0);
    KV_CHECK(c, net_lookup_now("both.test", 1, &out, 5.0) && out.count == 2);
    // With no deadline it waits for the answer, however late.
    KV_CHECK(c, !net_lookup_now("never.test", 1, &out, -1.0, NetFamily::None, &err) && err == Err::Again && net_lookups_left() == 0);

    // Without waiting (net slice 2, N15): done() once the helper has the answer, then take.
    std::atomic<u32> told{0};
    auto tell = [](void* user) { ((std::atomic<u32>*)user)->fetch_add(1); };
    NetLookupJob* job = net_lookup_start("both.test", 7, NetFamily::None, tell, &told, &err);
    KV_CHECK(c, job != nullptr);
    for (u32 i = 0; i < 5000 && told.load() == 0; ++i) time_sleep(0.001);
    KV_CHECK(c, told.load() == 1 && net_lookup_take(job, &out, &err) && out.count == 2 && out.at[0].port == 7);
    // A literal is there before start returns, and nobody is told.
    job = net_lookup_start("::1", 8, NetFamily::None, tell, &told, &err);
    KV_CHECK(c, job && net_lookup_take(job, &out, &err) && out.count == 1 && told.load() == 1);
    // A refusal is no job.
    err = 0;
    KV_CHECK(c, !net_lookup_start("a b", 8, NetFamily::None, tell, &told, &err) && err == Err::Invalid);
    // A failure is taken as one.
    job = net_lookup_start("nowhere.test", 8, NetFamily::None, tell, &told, &err);
    for (u32 i = 0; i < 5000 && told.load() == 1; ++i) time_sleep(0.001);
    err = 0;
    KV_CHECK(c, job && net_lookup_take(job, &out, &err) && err == Err::NoName && out.count == 0);
    // Cancelled while the resolver holds it: never told, counted until the helper lets go.
    g_hold.store(true);
    job = net_lookup_start("never.test", 8, NetFamily::None, tell, &told, &err);
    KV_CHECK(c, job && !net_lookup_take(job, &out, &err));
    net_lookup_cancel(job);
    KV_CHECK(c, net_lookups_left() == 1);
    g_hold.store(false);
    for (u32 i = 0; i < 2000 && net_lookups_left() != 0; ++i) time_sleep(0.001);
    KV_CHECK(c, net_lookups_left() == 0 && told.load() == 2);
    net_lookup_seam(nullptr);
}

void test_net_interfaces(kv::TestCtx& c) {
    c.begin("net interfaces");
    struct Seen {
        u32 count = 0, bad = 0;
        bool lo4 = false, lo6 = false;
        NetInterface other4, other6, link; // the first address of each kind that is not loopback's
    } seen;
    i32 err = 0;
    i32 n = net_interfaces([](void* user, const NetInterface& i) {
        Seen& s = *(Seen*)user;
        ++s.count;
        if (!i.name[0] || !i.index || i.addr.family == NetFamily::None || i.addr.port != 0) ++s.bad;
        if (i.addr.family == NetFamily::V4 && i.prefix > 32) ++s.bad;
        if (i.addr.family == NetFamily::V6 && i.addr.is_link_local() && i.addr.scope != i.index) ++s.bad; // a link-local address comes with its scope
        if (i.broadcast.family != NetFamily::None && (i.addr.family != NetFamily::V4 || i.broadcast.family != NetFamily::V4)) ++s.bad;
        if (i.loopback && i.up && i.addr.family == NetFamily::V4 && i.addr.is_loopback() && i.prefix == 8) s.lo4 = true;
        if (i.loopback && i.up && i.addr.family == NetFamily::V6 && i.addr.is_loopback() && i.prefix == 128) s.lo6 = true;
        // Not a phone's cellular interface (pdp_ip0): its address is the carrier's, and a
        // connection from the phone to it never arrives.
        if (i.up && !i.loopback && strncmp(i.name, "pdp_ip", 6) != 0) {
            if (i.addr.family == NetFamily::V4 && !s.other4.index) s.other4 = i;
            if (i.addr.family == NetFamily::V6 && i.addr.is_link_local() && !s.link.index) s.link = i;
            if (i.addr.family == NetFamily::V6 && !i.addr.is_link_local() && !s.other6.index) s.other6 = i;
        }
        return true;
    }, &seen, &err);
    KV_CHECK(c, n >= 1 && (u32)n == seen.count && seen.bad == 0 && err == 0);
    KV_CHECK(c, seen.lo4); // loopback is on every machine
    KV_INFO("test", "%d addresses; beyond loopback: IPv4 %s, IPv6 %s, link-local %s", n, seen.other4.index ? seen.other4.name : "none",
            seen.other6.index ? seen.other6.name : "none", seen.link.index ? seen.link.name : "none");

    // It stops when told.
    u32 calls = 0;
    KV_CHECK(c, net_interfaces([](void* user, const NetInterface&) { ++*(u32*)user; return false; }, &calls) == 1 && calls == 1);

    // A listener open to every interface takes a connection at an address that is not
    // loopback's, of each family the machine has one of, and says where it came from: a
    // connection to one of the machine's own addresses comes from that address.
    NetListener wide;
    KV_CHECK(c, wide.open(0, NetScope::Any));
    const NetInterface* others[] = {&seen.other4, &seen.other6, &seen.link};
    for (const NetInterface* i : others) {
        if (!i->index) continue;
        NetAddr to = i->addr;
        to.port = wide.port;
        NetSocket client, server;
        NetAddr from;
        char text[kNetAddrText];
        net_addr_format(to, text, sizeof text);
        bool up = net_connect_now(to, &client, 5.0, &err);
        if (!up) KV_ERROR("test", "connect to %s: %s", text, os_error_text(err));
        KV_CHECK(c, up);
        Handle fd = wide.accept(5.0);
        KV_CHECK(c, os_handle_open(fd));
        server.adopt(fd);
        from = server.peer;
        from.port = to.port;
        KV_CHECK(c, from.family == to.family && net_addr_equal(from, to) && net_addr_equal(server.local, to));
        client.close();
        server.close();
    }

    // A scope by an interface's name is its index, and the link-local connect that has
    // none is refused with the names it could have had.
    if (seen.link.index) {
        char text[160];
        NetAddr a;
        format(text, sizeof text, "[fe80::1%%%s]:9", seen.link.name);
        KV_CHECK(c, net_addr_parse(text, &a) && a.scope == seen.link.index);
    }
    NetAddr bare;
    NetSocket s;
    KV_CHECK(c, net_addr_parse("[fe80::1]:9", &bare) && !net_connect(bare, &s, &err) && err == Err::Invalid);
}
