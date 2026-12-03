// Korvid platform: a name's addresses (net.h, net slice 1 N5): what is answered without a
// resolver (a literal, localhost), what is refused before one is asked (a name that is not
// ASCII, an address written wrongly), and then the OS's lookup, under a deadline, in
// posix/net_lookup_posix.cc and win32/net_lookup_win32.cc. And an interface's index by its
// name, asked of net_interfaces.
#include "net_internal.h"
#include "blocking.h"
#include "os_err.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include <string.h>

namespace kv {

namespace {

constexpr usize kNameMax = 253; // DNS's longest name, as text

char lower(char ch) { return ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch; }

// `name` (n bytes) ends with `tail`, without regard to ASCII case.
bool ends_with(const char* name, usize n, const char* tail) {
    usize t = strlen(tail);
    if (n < t) return false;
    for (usize i = 0; i < t; ++i) if (lower(name[n - t + i]) != tail[i]) return false;
    return true;
}

// localhost, or anything under it (RFC 6761): never asked of a resolver.
bool is_localhost(const char* name, usize n) {
    if (n && name[n - 1] == '.') --n; // the root's dot
    return (n == 9 && ends_with(name, n, "localhost")) || ends_with(name, n, ".localhost");
}

// What DNS holds: letters, digits, hyphens and dots.
bool is_dns_ascii(const char* name, usize n) {
    for (usize i = 0; i < n; ++i) {
        char ch = name[i];
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.';
        if (!ok) return false;
    }
    return true;
}

// The last part is a number, decimal or 0x hex: `1.2.3`, `0x7f.1`, `10`. Not a name: an
// IPv4 address written a way net_addr_parse refuses, which inet_aton, and so some
// resolvers, would read as an address nobody meant (1.2.3 is 1.2.0.3).
bool ends_in_number(const char* name, usize n) {
    if (n && name[n - 1] == '.') --n;
    usize start = n;
    while (start > 0 && name[start - 1] != '.') --start;
    if (start == n) return false;
    if (n - start > 2 && name[start] == '0' && lower(name[start + 1]) == 'x') {
        for (usize i = start + 2; i < n; ++i) {
            char ch = lower(name[i]);
            if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
        }
        return true;
    }
    for (usize i = start; i < n; ++i) if (name[i] < '0' || name[i] > '9') return false;
    return true;
}

bool wanted(NetFamily only, NetFamily f) { return only == NetFamily::None || only == f; }

} // namespace

void net_addrs_add(NetAddrs* out, const NetAddr& a) {
    for (u32 i = 0; i < out->count; ++i) if (net_addr_equal(out->at[i], a)) return;
    if (out->count == KV_COUNTOF(out->at)) { out->more = true; return; }
    out->at[out->count++] = a;
}

bool net_lookup_now(const char* host, u16 port, NetAddrs* out, f64 seconds, NetFamily only, i32* err) {
    *out = NetAddrs{};
    if (!host || !*host) return os_fail(err, Err::Invalid);
    usize n = strlen(host);

    // A literal address: parsed, never looked up. One that carries its own port is not a
    // host: two parses with different default ports agree only when the text has one.
    NetAddr a, b;
    if (net_addr_parse(host, &a, 0) && net_addr_parse(host, &b, 1)) {
        if (a.port == b.port) {
            KV_WARN("net", "lookup of '%s': a host is a name or an address, without a port (the port is the call's)", host);
            return os_fail(err, Err::Invalid);
        }
        if (!wanted(only, a.family)) return os_fail(err, Err::NoName); // an address, of the other family
        a.port = port;
        net_addrs_add(out, a);
        return true;
    }
    if (n > kNameMax + 1 || (n == kNameMax + 1 && host[n - 1] != '.')) {
        KV_WARN("net", "lookup of a name of %u bytes: DNS holds %u at most", (u32)n, (u32)kNameMax);
        return os_fail(err, Err::Invalid);
    }
    if (!is_dns_ascii(host, n)) {
        KV_WARN("net", "lookup of '%s': a name here is ASCII letters, digits, hyphens and dots, as DNS holds it; "
                "idna_to_ascii (module idna) turns a name as people write it into that", host);
        return os_fail(err, Err::Invalid);
    }
    if (ends_in_number(host, n)) {
        KV_WARN("net", "lookup of '%s': not a name, and not an address as net_addr_parse reads one (four dotted decimal parts, or IPv6)", host);
        return os_fail(err, Err::Invalid);
    }
    if (is_localhost(host, n)) {
        if (wanted(only, NetFamily::V4)) net_addrs_add(out, net_addr_loopback(NetFamily::V4, port));
        if (wanted(only, NetFamily::V6)) net_addrs_add(out, net_addr_loopback(NetFamily::V6, port));
        return true;
    }
    BlockingCall blocking("net_lookup_now", host);
    i32 why = 0;
    if (net_os_lookup(host, port, only, out, seconds, &why)) return true;
    *out = NetAddrs{};
    return os_fail(err, why ? why : (i32)Err::NoName);
}

u32 net_scope_index(const char* name) {
    struct Find { const char* name; u32 index; } find = {name, 0};
    net_interfaces([](void* user, const NetInterface& i) {
        Find& f = *(Find*)user;
        if (strcmp(i.name, f.name) != 0) return true;
        f.index = i.index;
        return false;
    }, &find);
    return find.index;
}

} // namespace kv
