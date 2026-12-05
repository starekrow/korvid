// Korvid net: the address classes a connect may refuse (net slice 4, H6). What a redirect's
// guard is made of: a server a game talks to must not be able to aim it at the player's
// router or at a tool on loopback, by a literal or by a name that resolves to one.
#include "net_internal.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"

namespace kv {

namespace {

u8 v4_classes(const u8* ip) {
    if (ip[0] == 127 || ip[0] == 0) return kNetDenyLoopback; // 0.0.0.0/8 reaches this host on most systems
    if (ip[0] == 10) return kNetDenyPrivate;
    if (ip[0] == 172 && (ip[1] & 0xf0) == 16) return kNetDenyPrivate;
    if (ip[0] == 192 && ip[1] == 168) return kNetDenyPrivate;
    if (ip[0] == 169 && ip[1] == 254) return kNetDenyLinkLocal;
    return 0;
}

} // namespace

u8 net_addr_classes(const NetAddr& a) {
    if (a.family == NetFamily::V4) return v4_classes(a.ip);
    if (a.family != NetFamily::V6) return 0;
    const u8* ip = a.ip;
    bool zero10 = true;
    for (u32 i = 0; i < 10; ++i) zero10 = zero10 && ip[i] == 0;
    if (zero10 && ip[10] == 0xff && ip[11] == 0xff) return v4_classes(ip + 12); // ::ffff:a.b.c.d
    bool zero15 = zero10 && ip[10] == 0 && ip[11] == 0 && ip[12] == 0 && ip[13] == 0 && ip[14] == 0;
    if (zero15 && (ip[15] == 0 || ip[15] == 1)) return kNetDenyLoopback; // ::, ::1
    if ((ip[0] & 0xfe) == 0xfc) return kNetDenyPrivate;                  // fc00::/7
    if (ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80) return kNetDenyLinkLocal; // fe80::/10
    return 0;
}

bool net_deny_filter(NetAddrs& a, u8 deny, const char* host, u16 port) {
    if (!deny) return true;
    char dropped[400] = {};
    u32 at = 0, kept = 0, gone = 0;
    for (u32 i = 0; i < a.count; ++i) {
        if (!(net_addr_classes(a.at[i]) & deny)) { a.at[kept++] = a.at[i]; continue; }
        ++gone;
        char t[kNetAddrText];
        net_addr_format(a.at[i], t, sizeof t, false);
        if (at < sizeof dropped - 1) {
            i32 n = format(dropped + at, sizeof dropped - at, "%s%s", gone > 1 ? ", " : "", t);
            if (n > 0) at += (u32)n;
        }
    }
    a.count = kept;
    if (!gone) return true;
    if (kept) KV_INFO("net", "connect to %s:%u: dropped %s: an address class the connect may not reach", host, port, dropped);
    else KV_INFO("net", "connect to %s:%u: refused: %s, an address class the connect may not reach", host, port, dropped);
    return kept != 0;
}

} // namespace kv
