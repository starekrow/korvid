// Korvid platform: the listener's two families and the connect to an address (net.h, net
// slice 1 N2, N3), written once over what each OS's sockets give (net_internal.h).
#include "net_internal.h"
#include "misuse.h"
#include "os_err.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include <errno.h>
#include <string.h>

namespace kv {

namespace {

constexpr u32 kPortTries = 8; // picks of a port by the OS before both families get the same one

const char* family_name(u32 i) { return i == 0 ? "IPv4" : "IPv6"; }

// The machine does not have the family, or not this address of it (IPv6 turned off leaves
// the socket and takes ::1 away). Anything else is a refusal the caller must hear of.
bool family_missing(i32 err) {
    return err == EAFNOSUPPORT || err == EADDRNOTAVAIL
#if defined(EPROTONOSUPPORT)
        || err == EPROTONOSUPPORT
#endif
        ;
}

Handle listener_handle(i64 s, const NetAddr& at, u16 port) {
    NetAddr bound = at;
    bound.port = port;
    char text[kNetAddrText], what[kNetAddrText + 16];
    net_addr_format(bound, text, sizeof text);
    format(what, sizeof what, "listener %s", text);
    return os_handle_make(OsKind::Socket, s, what);
}

} // namespace

bool net_open_families(u16 want_port, NetScope scope, u8 skip, bool datagram, bool shared, const char* who, i64 s[2], NetAddr at[2], u16* port, i32* err, u32 backlog) {
    i32 why[2] = {0, 0};
    bool skipped[2] = {(skip & kNetV4) != 0, (skip & kNetV6) != 0};
    u16 got = 0;
    for (u32 attempt = 0; attempt < kPortTries; ++attempt) {
        got = want_port;
        for (u32 i = 0; i < 2; ++i) {
            s[i] = -1;
            why[i] = 0;
            if (skipped[i]) { why[i] = EAFNOSUPPORT; continue; }
            NetFamily f = i == 0 ? NetFamily::V4 : NetFamily::V6;
            at[i] = scope == NetScope::Loopback ? net_addr_loopback(f, got) : net_addr_any(f, got);
            u16 bound = 0;
            s[i] = net_os_bound(at[i], datagram, shared, &bound, &why[i], backlog);
            if (s[i] >= 0) got = bound; // the OS's pick for the first is what the second asks for
        }
        // The OS picked a port for IPv4 that IPv6 has taken: let both go and have it pick again.
        if (want_port == 0 && s[0] >= 0 && s[1] < 0 && why[1] == EADDRINUSE && attempt + 1 < kPortTries) {
            net_os_close(s[0]);
            continue;
        }
        break;
    }
    i32 refusal = 0; // the first that is not "no such family here"
    for (u32 i = 0; i < 2; ++i) if (s[i] < 0 && !family_missing(why[i]) && !refusal) refusal = why[i];
    if (refusal || (s[0] < 0 && s[1] < 0)) {
        for (u32 i = 0; i < 2; ++i) if (s[i] >= 0) { net_os_close(s[i]); s[i] = -1; }
        *err = refusal ? refusal : why[0];
        return false;
    }
    *port = got;
    for (u32 i = 0; i < 2; ++i) {
        at[i].port = got;
        if (s[i] < 0)
            KV_INFO("net", "%s on port %u: no %s (%s), %s alone", who, got, family_name(i),
                    skipped[i] ? "left out by its opener" : os_error_text(why[i]), family_name(i ^ 1));
    }
    return true;
}

bool NetListener::open(u16 want_port, NetScope scope, i32* err) {
    close();
    i64 s[2] = {-1, -1};
    NetAddr at[2];
    i32 why = 0;
    if (!net_open_families(want_port, scope, skip, false, false, "listener", s, at, &port, &why, backlog)) { error = why; return os_fail(err, why); }
    for (u32 i = 0; i < 2; ++i) {
        if (s[i] < 0) continue;
        fds[i] = listener_handle(s[i], at[i], port);
        families |= (u8)(1u << i);
    }
    error = 0;
    return true;
}

bool NetListener::open(const NetAddr& at, i32* err) {
    close();
    i32 why = EINVAL;
    u16 bound = 0;
    i64 s = at.family == NetFamily::None ? -1 : net_os_bound(at, false, false, &bound, &why, backlog);
    if (s < 0) { error = why; return os_fail(err, why); }
    u32 i = at.family == NetFamily::V4 ? 0 : 1;
    port = bound;
    fds[i] = listener_handle(s, at, port);
    families = (u8)(1u << i);
    error = 0;
    return true;
}

void NetListener::close() {
    for (Handle& fd : fds) {
        i64 v = os_handle_release(fd); // the slot first, then the socket: every copy of the handle is stale before the OS reuses it
        if (v >= 0) net_os_close(v);
        fd = Handle{};
    }
    port = 0;
    families = 0;
    turn = 0;
    warned = false;
}

Handle NetListener::accept() { return accept((NetAddr*)nullptr); }

Handle NetListener::accept(NetAddr* peer) {
    if (peer) *peer = NetAddr{};
    if (!is_open()) { misuse_listener(*this); return Handle{}; }
    u32 first = turn;
    turn ^= 1; // the other first next time, so one busy family never starves the other
    for (u32 k = 0; k < 2; ++k) {
        u32 i = first ^ k;
        if (!os_handle_open(fds[i])) continue;
        NetAddr from;
        i64 c = net_os_accept(fds[i], &from);
        if (c < 0) continue;
        char text[kNetAddrText], what[kNetAddrText + 32];
        net_addr_format(from, text, sizeof text);
        format(what, sizeof what, "accepted on :%u from %s", port, text);
        if (peer) *peer = from;
        return os_handle_make(OsKind::Socket, c, what);
    }
    return Handle{};
}

bool net_connect(const NetAddr& to, NetSocket* out, i32* err) {
    if (to.family == NetFamily::None) return os_fail(err, Err::Invalid);
    char text[kNetAddrText];
    net_addr_format(to, text, sizeof text);
    if (to.family == NetFamily::V6 && to.is_link_local() && to.scope == 0) {
        // Which interfaces there are to name: each once, those that are up and not loopback.
        struct Names { char text[256]; u32 len; char last[64]; } names = {{}, 0, {}};
        net_interfaces([](void* user, const NetInterface& i) {
            Names& n = *(Names*)user;
            if (!i.up || i.loopback || strstr(n.text, i.name)) return true; // the OS lists a name once for each address
            format(n.last, sizeof n.last, "%s", i.name);
            if (n.len < sizeof n.text) n.len += (u32)format(n.text + n.len, sizeof n.text - n.len, "%s%s", n.len ? ", " : "", i.name);
            return true;
        }, &names);
        KV_WARN("net", "connect to %s: a link-local address needs a scope, the interface it is on, as in %s%%%s (this machine has: %s)",
                text, "fe80::1", names.last[0] ? names.last : "eth0", names.text[0] ? names.text : "none that is up");
        return os_fail(err, Err::Invalid);
    }
    i32 why = 0;
    i64 s = net_os_connect(to, &why);
    if (s < 0) return os_fail(err, why);
    char what[kNetAddrText + 8];
    format(what, sizeof what, "to %s", text);
    out->adopt(os_handle_make(OsKind::Socket, s, what));
    out->link_state = NetLink::Connecting; // link() finds out which way it went
    out->peer = to;
    return true;
}

bool net_connect_local(u16 port, NetSocket* out, i32* err) { return net_connect(net_addr_loopback(NetFamily::V4, port), out, err); }

bool NetSocket::set_nodelay(bool on) {
    if (!os_handle_open(fd) || closed) { misuse_socket(*this, "set_nodelay"); return false; }
    return net_os_nodelay(fd, on);
}

} // namespace kv
