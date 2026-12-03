// Korvid platform: a NetAddr as the OS's sockaddr and back, for each OS's sockets (included
// after its socket headers: the types and field names are the same on POSIX and Winsock).
// The one place a v4-mapped IPv6 address is turned into the IPv4 address it carries, so none
// is ever handed up (net.h).
#pragma once
#include "korvid/platform/net.h"
#include <string.h>

namespace kv {

// The sockaddr's length, or 0 for no address.
inline int net_to_sockaddr(const NetAddr& a, sockaddr_storage* out) {
    memset(out, 0, sizeof *out);
    if (a.family == NetFamily::V4) {
        sockaddr_in* in = (sockaddr_in*)out;
        in->sin_family = AF_INET;
        in->sin_port = htons(a.port);
        memcpy(&in->sin_addr, a.ip, 4);
        return (int)sizeof *in;
    }
    if (a.family == NetFamily::V6) {
        sockaddr_in6* in = (sockaddr_in6*)out;
        in->sin6_family = AF_INET6;
        in->sin6_port = htons(a.port);
        memcpy(&in->sin6_addr, a.ip, 16);
        in->sin6_scope_id = a.scope;
        return (int)sizeof *in;
    }
    return 0;
}

// False, with *out cleared, for a family that is neither (a Unix-domain socket's name).
inline bool net_from_sockaddr(const sockaddr_storage& sa, NetAddr* out) {
    *out = NetAddr{};
    if (sa.ss_family == AF_INET) {
        const sockaddr_in* in = (const sockaddr_in*)&sa;
        out->family = NetFamily::V4;
        out->port = ntohs(in->sin_port);
        memcpy(out->ip, &in->sin_addr, 4);
        return true;
    }
    if (sa.ss_family == AF_INET6) {
        const sockaddr_in6* in = (const sockaddr_in6*)&sa;
        static const u8 mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        const u8* ip = (const u8*)&in->sin6_addr;
        out->port = ntohs(in->sin6_port);
        if (!memcmp(ip, mapped, 12)) { // never from a socket of the engine's (IPV6_V6ONLY); from one handed in, or a resolver
            out->family = NetFamily::V4;
            memcpy(out->ip, ip + 12, 4);
            return true;
        }
        out->family = NetFamily::V6;
        memcpy(out->ip, ip, 16);
        out->scope = in->sin6_scope_id;
        return true;
    }
    return false;
}

} // namespace kv
