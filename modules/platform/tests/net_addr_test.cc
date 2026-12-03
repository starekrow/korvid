// Addresses (net.h, net slice 1 N1): the forms net_addr_parse reads, each with the one form
// net_addr_format writes back; the forms it refuses; and a loop that parses, formats and
// parses again (a heavy test, KV_FUZZ_SECONDS).
#include "korvid/platform/net.h"
#include "korvid/core/format.h"
#include "korvid/core/test.h"
#include <string.h>

namespace {

using namespace kv;

// What is read, and what is written back with its port and without.
struct Good { const char* text; NetFamily family; u16 port; const char* with_port; const char* bare; };
const Good kGood[] = {
    {"127.0.0.1",              NetFamily::V4, 0,     "127.0.0.1:0",           "127.0.0.1"},
    {"127.0.0.1:80",           NetFamily::V4, 80,    "127.0.0.1:80",          "127.0.0.1"},
    {"0.0.0.0:65535",          NetFamily::V4, 65535, "0.0.0.0:65535",         "0.0.0.0"},
    {"255.255.255.255:0",      NetFamily::V4, 0,     "255.255.255.255:0",     "255.255.255.255"},
    {"10.0.200.9",             NetFamily::V4, 0,     "10.0.200.9:0",          "10.0.200.9"},
    {"::1",                    NetFamily::V6, 0,     "[::1]:0",               "::1"},
    {"[::1]",                  NetFamily::V6, 0,     "[::1]:0",               "::1"},
    {"[::1]:80",               NetFamily::V6, 80,    "[::1]:80",              "::1"},
    {"::",                     NetFamily::V6, 0,     "[::]:0",                "::"},
    {"[::]:7000",              NetFamily::V6, 7000,  "[::]:7000",             "::"},
    {"1::",                    NetFamily::V6, 0,     "[1::]:0",               "1::"},
    {"2001:DB8::FF00:42:8329", NetFamily::V6, 0,     "[2001:db8::ff00:42:8329]:0", "2001:db8::ff00:42:8329"}, // lower case out
    {"2001:0db8:0000:0000:0000:ff00:0042:8329", NetFamily::V6, 0, "[2001:db8::ff00:42:8329]:0", "2001:db8::ff00:42:8329"}, // leading zeros in a group are fine
    {"1:2:3:4:5:6:7:8",        NetFamily::V6, 0,     "[1:2:3:4:5:6:7:8]:0",   "1:2:3:4:5:6:7:8"},
    {"1:0:3:4:5:6:7:8",        NetFamily::V6, 0,     "[1:0:3:4:5:6:7:8]:0",   "1:0:3:4:5:6:7:8"},   // one zero group is not folded
    {"1::3:4:5:6:7:8",         NetFamily::V6, 0,     "[1:0:3:4:5:6:7:8]:0",   "1:0:3:4:5:6:7:8"},   // though it may be written so
    {"1:0:0:4:0:0:0:8",        NetFamily::V6, 0,     "[1:0:0:4::8]:0",        "1:0:0:4::8"},        // the longest run
    {"1:0:0:4:5:0:0:8",        NetFamily::V6, 0,     "[1::4:5:0:0:8]:0",      "1::4:5:0:0:8"},      // the first of two as long
    {"0:0:0:0:0:0:0:1",        NetFamily::V6, 0,     "[::1]:0",               "::1"},
    {"fe80:0:0:0:0:0:0:0",     NetFamily::V6, 0,     "[fe80::]:0",            "fe80::"},
    {"[fe80::1%3]:80",         NetFamily::V6, 80,    "[fe80::1%3]:80",        "fe80::1%3"},
    {"fe80::1%12",             NetFamily::V6, 0,     "[fe80::1%12]:0",        "fe80::1%12"},
    {"64:ff9b::192.0.2.33",    NetFamily::V6, 0,     "[64:ff9b::c000:221]:0", "64:ff9b::c000:221"}, // a dotted last part
    {"::1.2.3.4",              NetFamily::V6, 0,     "[::102:304]:0",         "::102:304"},
    {"1:2:3:4:5:6:1.2.3.4",    NetFamily::V6, 0,     "[1:2:3:4:5:6:102:304]:0", "1:2:3:4:5:6:102:304"},
    {"::1:80",                 NetFamily::V6, 0,     "[::1:80]:0",            "::1:80"},            // an address, not ::1 at port 80: brackets say which
    // An IPv4 address inside an IPv6 one is V4, however it is written.
    {"::ffff:1.2.3.4",         NetFamily::V4, 0,     "1.2.3.4:0",             "1.2.3.4"},
    {"[::FFFF:1.2.3.4]:443",   NetFamily::V4, 443,   "1.2.3.4:443",           "1.2.3.4"},
    {"::ffff:102:304",         NetFamily::V4, 0,     "1.2.3.4:0",             "1.2.3.4"},
    {"0:0:0:0:0:ffff:7f00:1",  NetFamily::V4, 0,     "127.0.0.1:0",           "127.0.0.1"},
};

const char* const kBad[] = {
    "", " ", "localhost", "example.com", "example.com:80", "a", ":", ".", "[", "]", "[]", "[]:80",
    "1.2.3", "1.2", "1", "1.2.3.4.5", "1.2.3.", ".1.2.3", "1..2.3", "0x7f.1", "0x7f.0.0.1", "1.2.3.0x4",   // short and hex
    "01.2.3.4", "1.2.3.04", "1.2.3.00", "010.0.0.1", "256.1.1.1", "1.2.3.256", "1.2.3.1000",                // leading zeros, too large
    "1.2.3.4:", "1.2.3.4:65536", "1.2.3.4:99999", "1.2.3.4:100000", "1.2.3.4:080", "1.2.3.4:-1", "1.2.3.4:+1",
    "1.2.3.4:8o", "1.2.3.4: 80", " 1.2.3.4", "1.2.3.4 ", "1.2.3.4\n", "1.2.3.4:80x", "1.2.3.4:80:90", "1.2.3.4/24",
    "[1.2.3.4]", "[1.2.3.4]:80", "1.2.3.4%1", "1.2.3.-4", "1.2.3.+4", "1.2.3.4e0",
    "[::1", "::1]", "[::1]80", "[::1]:", "[::1]:65536", "[::1]:080", "[::1] :80", "[::1]:80 ", "[[::1]]", "[::1]]:80", "[::1]x",
    "1:2:3:4:5:6:7:8:80", "1:2:3:4:5:6:7:8:9",                                                              // a bare address and a port; nine groups
    ":::", "::1::", "1::2::3", ":1", "1:", ":1:2:3:4:5:6:7:8", "1:2:3:4:5:6:7:8:", "1:2:3:4:5:6:7", "1:2:3:4:5:6:7::8",
    "12345::", "::g", "::1x", "1:2:3:4:5:6:7:8x", "::-1", ":: 1",
    "::1.2.3", "::1.2.3.4.5", "::01.2.3.4", "::1.2.3.256", "1.2.3.4::", "::1.2.3.4:5", "1:2:3:4:5:6:7:1.2.3.4", "1:2:3:4:5:1.2.3.4",
    "fe80::1%", "[fe80::1%]:80", "fe80::1%0", "fe80::1%no-such-interface-here", "fe80::1%99999999999", "fe80::1%3%4", "%3", "::ffff:1.2.3.4%3",
};

bool roundtrips(TestCtx& c, const Good& g) {
    NetAddr a;
    if (!net_addr_parse(g.text, &a)) { KV_ERROR("test", "\"%s\" was refused", g.text); return false; }
    char with_port[kNetAddrText], bare[kNetAddrText];
    net_addr_format(a, with_port, sizeof with_port);
    net_addr_format(a, bare, sizeof bare, false);
    bool ok = a.family == g.family && a.port == g.port && !strcmp(with_port, g.with_port) && !strcmp(bare, g.bare);
    if (!ok) KV_ERROR("test", "\"%s\": written \"%s\" and \"%s\", port %u", g.text, with_port, bare, a.port);
    // What is written is read back as the same address.
    NetAddr again, again_bare;
    ok = ok && net_addr_parse(with_port, &again) && net_addr_equal(a, again);
    ok = ok && net_addr_parse(bare, &again_bare, a.port) && net_addr_equal(a, again_bare);
    (void)c;
    return ok;
}

} // namespace

void test_net_addr(kv::TestCtx& c) {
    c.begin("net_addr");

    KV_CHECK(c, sizeof(NetAddr) == 24);
    for (const Good& g : kGood) KV_CHECK(c, roundtrips(c, g));
    for (const char* text : kBad) {
        NetAddr a = net_addr_loopback(NetFamily::V6, 9); // what was there is cleared
        bool refused = !net_addr_parse(text, &a, 7) && a.family == NetFamily::None && a.port == 0 && a.scope == 0 && a.is_any() == false;
        if (!refused) KV_ERROR("test", "\"%s\" was not refused, or left something behind", text);
        KV_CHECK(c, refused);
        for (u8 b : a.ip) KV_CHECK(c, b == 0);
    }
    { NetAddr a; KV_CHECK(c, !net_addr_parse(nullptr, &a)); }

    // The port: the text's, or the default when it has none.
    NetAddr a;
    KV_CHECK(c, net_addr_parse("10.1.2.3", &a, 4000) && a.port == 4000 && a.ip[0] == 10 && a.ip[3] == 3);
    KV_CHECK(c, net_addr_parse("10.1.2.3:5", &a, 4000) && a.port == 5);
    KV_CHECK(c, net_addr_parse("[2001:db8::1]", &a, 4000) && a.port == 4000 && a.ip[0] == 0x20 && a.ip[1] == 0x01 && a.ip[15] == 1);
    KV_CHECK(c, net_addr_parse("fe80::1%7", &a, 4000) && a.port == 4000 && a.scope == 7);

    // A scope by name is asked of the OS at the parse: loopback's interface is on every machine.
#if defined(__APPLE__)
    const char* lo = "lo0";
#elif defined(_WIN32)
    const char* lo = nullptr; // Windows' names are not short ones
#else
    const char* lo = "lo";
#endif
    if (lo) {
        char text[64];
        format(text, sizeof text, "[fe80::1%%%s]:9", lo);
        NetAddr named, numbered;
        KV_CHECK(c, net_addr_parse(text, &named) && named.scope != 0 && named.port == 9 && named.is_link_local());
        net_addr_format(named, text, sizeof text);
        KV_CHECK(c, net_addr_parse(text, &numbered) && net_addr_equal(named, numbered)); // written as its index
    }

    // What an address is.
    auto is = [&](const char* text, bool loopback, bool any, bool link_local, bool multicast) {
        NetAddr x;
        return net_addr_parse(text, &x) && x.is_loopback() == loopback && x.is_any() == any &&
               x.is_link_local() == link_local && x.is_multicast() == multicast;
    };
    KV_CHECK(c, is("127.0.0.1", true, false, false, false) && is("127.255.0.9", true, false, false, false) && is("128.0.0.1", false, false, false, false));
    KV_CHECK(c, is("::1", true, false, false, false) && is("::2", false, false, false, false) && is("::ffff:127.0.0.1", true, false, false, false));
    KV_CHECK(c, is("0.0.0.0", false, true, false, false) && is("::", false, true, false, false));
    KV_CHECK(c, is("169.254.1.1", false, false, true, false) && is("169.253.1.1", false, false, false, false));
    KV_CHECK(c, is("fe80::1", false, false, true, false) && is("febf::1", false, false, true, false) && is("fec0::1", false, false, false, false));
    KV_CHECK(c, is("224.0.0.251", false, false, false, true) && is("239.255.255.250", false, false, false, true) && is("240.0.0.1", false, false, false, false));
    KV_CHECK(c, is("ff02::1", false, false, false, true) && is("fe02::1", false, false, false, false));
    NetAddr none;
    KV_CHECK(c, !none.is_loopback() && !none.is_any() && !none.is_link_local() && !none.is_multicast());

    // Equal: family, address, scope; the port unless told not to look.
    NetAddr p, q;
    KV_CHECK(c, net_addr_parse("10.0.0.1:1", &p) && net_addr_parse("10.0.0.1:2", &q) && !net_addr_equal(p, q) && net_addr_equal(p, q, false));
    KV_CHECK(c, net_addr_parse("fe80::1%1", &p) && net_addr_parse("fe80::1%2", &q) && !net_addr_equal(p, q, false));
    KV_CHECK(c, net_addr_parse("::1", &p) && net_addr_parse("0.0.0.1", &q) && !net_addr_equal(p, q)); // the same first bytes, another family
    KV_CHECK(c, net_addr_equal(net_addr_loopback(NetFamily::V4, 80), (net_addr_parse("127.0.0.1:80", &p), p)));
    KV_CHECK(c, net_addr_equal(net_addr_loopback(NetFamily::V6, 80), (net_addr_parse("[::1]:80", &p), p)));
    KV_CHECK(c, net_addr_any(NetFamily::V4, 5).is_any() && net_addr_any(NetFamily::V6, 5).is_any() && net_addr_any(NetFamily::V6, 5).port == 5);
    KV_CHECK(c, net_addr_equal(NetAddr{}, net_addr_any(NetFamily::None, 5)) && net_addr_equal(NetAddr{}, net_addr_loopback(NetFamily::None, 5)));

    // Written into what it is given, cut if that is too small, always ended.
    char text[kNetAddrText];
    net_addr_format(NetAddr{}, text, sizeof text);
    KV_CHECK(c, !strcmp(text, "none"));
    NetAddr longest;
    for (u8& b : longest.ip) b = 0xff;
    longest.ip[0] = 0xfe; longest.ip[1] = 0x80;
    longest.family = NetFamily::V6; longest.scope = 0xffffffffu; longest.port = 65535;
    net_addr_format(longest, text, sizeof text);
    KV_CHECK(c, !strcmp(text, "[fe80:ffff:ffff:ffff:ffff:ffff:ffff:ffff%4294967295]:65535") && strlen(text) < kNetAddrText);
    KV_CHECK(c, net_addr_parse(text, &p) && net_addr_equal(p, longest));
    char small[8];
    memset(small, 'x', sizeof small);
    net_addr_format(longest, small, 6);
    KV_CHECK(c, !strcmp(small, "[fe80") && small[6] == 'x');
    net_addr_format(longest, small, 0); // nothing to write into: nothing written
    KV_CHECK(c, small[0] == '[');
}

// Parse, format, parse: a heavy test (KV_FUZZ_SECONDS; docs/design/heavy-tests.md). Text
// made of an address's own characters, and good addresses with a few characters changed.
// Whatever is accepted is written in one form, which reads back as the same address and
// writes the same again; whatever is refused leaves nothing behind.
void test_net_addr_fuzz(kv::TestCtx& c) {
    c.begin("net_addr fuzz");
    TestFuzz f("net_addr");
    static const char alphabet[] = "0123456789abcdefABCDEF::::....[]%%lo x";
    u64 accepted = 0, refused = 0, wrong = 0;
    while (f.more()) {
        char text[96];
        u32 n = 0;
        if (f.below(3) == 0) {
            n = f.below(48);
            for (u32 i = 0; i < n; ++i) text[i] = alphabet[f.below(sizeof alphabet - 1)];
        } else {
            const Good& g = kGood[f.below(sizeof kGood / sizeof kGood[0])];
            n = (u32)strlen(g.text);
            memcpy(text, g.text, n);
            for (u32 edits = f.below(4); edits && n; --edits) {
                u32 at = f.below(n);
                switch (f.below(3)) {
                case 0: text[at] = alphabet[f.below(sizeof alphabet - 1)]; break;
                case 1: memmove(text + at, text + at + 1, n - at - 1); --n; break;
                default: if (n < 90) { memmove(text + at + 1, text + at, n - at); text[at] = alphabet[f.below(sizeof alphabet - 1)]; ++n; } break;
                }
            }
        }
        text[n] = 0;
        NetAddr a;
        if (!net_addr_parse(text, &a, 17)) {
            ++refused;
            if (!net_addr_equal(a, NetAddr{}) || a.port != 0) { ++wrong; KV_ERROR("test", "refused \"%s\" and left something", text); }
            continue;
        }
        ++accepted;
        char one[kNetAddrText], two[kNetAddrText];
        net_addr_format(a, one, sizeof one);
        NetAddr b;
        bool ok = net_addr_parse(one, &b) && net_addr_equal(a, b);
        net_addr_format(b, two, sizeof two);
        ok = ok && !strcmp(one, two) && strlen(one) < kNetAddrText;
        net_addr_format(a, one, sizeof one, false);
        ok = ok && net_addr_parse(one, &b, a.port) && net_addr_equal(a, b);
        // An IPv4 address inside an IPv6 one never comes out as V6.
        static const u8 mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        ok = ok && !(a.family == NetFamily::V6 && !memcmp(a.ip, mapped, 12));
        if (!ok) { ++wrong; KV_ERROR("test", "\"%s\" read, written \"%s\", and not read back the same", text, one); }
    }
    if (f.on) {
        KV_INFO("test", "fuzz net_addr: %llu rounds, %llu accepted, %llu refused", (unsigned long long)f.rounds, (unsigned long long)accepted, (unsigned long long)refused);
        KV_CHECK(c, wrong == 0 && accepted > 0 && refused > 0);
    }
}
