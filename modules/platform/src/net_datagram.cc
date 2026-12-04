// Korvid platform: NetDatagram (net.h, net slice 1 N7), written once over each OS's send and
// receive (net_internal.h). Nothing here waits but recv_from(seconds), and nothing queues.
#include "net_internal.h"
#include "blocking.h"
#include "os_err.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/time.h"
#include <errno.h>

namespace kv {

namespace {

constexpr f64 kDatagramSlice = 0.25; // the longest one wait for a datagram lasts, with no deadline

Handle datagram_handle(i64 s, const NetAddr& at, u16 port) {
    NetAddr bound = at;
    bound.port = port;
    char text[kNetAddrText], what[kNetAddrText + 16];
    net_addr_format(bound, text, sizeof text);
    format(what, sizeof what, "datagrams %s", text);
    return os_handle_make(OsKind::Socket, s, what);
}

u32 slot_of(NetFamily f) { return f == NetFamily::V6 ? 1 : 0; }

} // namespace

bool NetDatagram::open(u16 want_port, NetScope scope, i32* err) {
    close();
    i64 s[2] = {-1, -1};
    NetAddr at[2];
    i32 why = 0;
    if (!net_open_families(want_port, scope, skip, true, shared, "datagrams", s, at, &port, &why)) { error = why; return os_fail(err, why); }
    for (u32 i = 0; i < 2; ++i) {
        if (s[i] < 0) continue;
        fds[i] = datagram_handle(s[i], at[i], port);
        families |= (u8)(1u << i);
    }
    error = 0;
    return true;
}

bool NetDatagram::open(const NetAddr& at, i32* err) {
    close();
    i32 why = EINVAL;
    u16 bound = 0;
    i64 s = at.family == NetFamily::None ? -1 : net_os_bound(at, true, shared, &bound, &why);
    if (s < 0) { error = why; return os_fail(err, why); }
    u32 i = slot_of(at.family);
    port = bound;
    fds[i] = datagram_handle(s, at, port);
    families = (u8)(1u << i);
    error = 0;
    return true;
}

void NetDatagram::close() {
    for (Handle& fd : fds) {
        i64 v = os_handle_release(fd); // the slot first, then the socket
        if (v >= 0) net_os_close(v);
        fd = Handle{};
    }
    port = 0;
    families = 0;
    turn = 0;
    warned = false;
}

bool NetDatagram::send_to(const NetAddr& to, const void* data, u32 size) {
    Handle fd = to.family == NetFamily::None ? Handle{} : fds[slot_of(to.family)];
    if (!os_handle_open(fd)) {
        error = to.family == NetFamily::None ? (i32)Err::Invalid : (i32)Err::NotSupported;
        if (!warned) {
            warned = true;
            char text[kNetAddrText];
            net_addr_format(to, text, sizeof text);
            if (!is_open()) KV_WARN("net", "send_to %s on a datagram socket that is not open: nothing is sent", text);
            else KV_WARN("net", "send_to %s: this datagram socket has no %s socket (it has %s alone); nothing is sent",
                         text, to.family == NetFamily::V6 ? "IPv6" : "IPv4", to.family == NetFamily::V6 ? "IPv4" : "IPv6");
        }
        return false;
    }
    i32 why = net_os_send_to(fd, to, data, size);
    if (why == 0) {
        ++sent;
        os_handle_count(fd, 0, size);
        return true;
    }
    if (why == Err::WouldBlock) { ++dropped; return false; } // not now is never: nothing queues
    if (why == Err::Refused) { ++refused; return false; }    // an earlier send's refusal, reported at this one (the BSDs)
    error = why;
    return false;
}

bool NetDatagram::recv_from(void* buf, u32 cap, u32* size, NetAddr* from) {
    *size = 0;
    if (from) *from = NetAddr{};
    u32 first = turn;
    turn ^= 1; // the other first next time, so one busy family never starves the other
    for (u32 k = 0; k < 2; ++k) {
        Handle fd = fds[first ^ k];
        if (!os_handle_open(fd)) continue;
        for (u32 tries = 0; tries < 64; ++tries) { // refusals waiting are passed over, not without end
            NetAddr who;
            bool cut = false;
            u32 n = 0;
            i32 why = net_os_recv_from(fd, buf, cap, &n, &who, &cut);
            if (why == Err::Refused) { ++refused; continue; } // a port nobody holds: counted, and nothing else
            if (why != 0) break;                             // none waiting, or an error the next call may not meet
            ++received;
            if (cut) { ++truncated; n = n > cap ? cap : n; }
            os_handle_count(fd, n, 0);
            *size = n;
            if (from) *from = who;
            return true;
        }
    }
    return false;
}

bool NetDatagram::recv_from(void* buf, u32 cap, u32* size, NetAddr* from, f64 seconds) {
    BlockingCall blocking("NetDatagram::recv_from(seconds)", nullptr);
    f64 deadline = seconds >= 0.0 ? time_now() + seconds : -1.0;
    for (;;) {
        if (recv_from(buf, cap, size, from)) return true;
        if (!is_open()) { time_sleep(seconds >= 0.0 ? seconds : kDatagramSlice); return false; } // no socket: wait out the time, so a loop of these idles
        f64 left = deadline < 0.0 ? kDatagramSlice : deadline - time_now();
        if (left <= 0.0) return false;
        net_wait_readable(fds, 2, left < kDatagramSlice ? left : kDatagramSlice);
    }
}

bool NetDatagram::set_broadcast(bool on) {
    return os_handle_open(fds[0]) && net_os_broadcast(fds[0], on);
}

bool NetDatagram::join(const NetAddr& group, u32 interface_index) {
    if (!group.is_multicast()) return false;
    Handle fd = fds[slot_of(group.family)];
    return os_handle_open(fd) && net_os_membership(fd, group, interface_index, true);
}

bool NetDatagram::leave(const NetAddr& group, u32 interface_index) {
    if (!group.is_multicast()) return false;
    Handle fd = fds[slot_of(group.family)];
    return os_handle_open(fd) && net_os_membership(fd, group, interface_index, false);
}

bool NetDatagram::set_multicast(u8 hops, bool loop_back, u32 interface_index) {
    if (!is_open()) return false;
    bool ok = true;
    if (os_handle_open(fds[0])) ok = net_os_multicast(fds[0], NetFamily::V4, hops, loop_back, interface_index) && ok;
    if (os_handle_open(fds[1])) ok = net_os_multicast(fds[1], NetFamily::V6, hops, loop_back, interface_index) && ok;
    return ok;
}

} // namespace kv
