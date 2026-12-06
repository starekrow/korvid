#include "korvid/platform/net.h"
#include "korvid/core/os_error.h"
#include "../os_err.h"
#include "../misuse.h"
#include "../net_internal.h"
#include "../os_handle_table.h"
#include "korvid/core/log.h"
#include "korvid/core/format.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../net_sockaddr.h" // after the socket headers: it is written in their types

// Linux sets close-on-exec and non-blocking as a socket is made (SOCK_CLOEXEC, accept4) and
// suppresses SIGPIPE per send (MSG_NOSIGNAL). macOS has neither creation flag nor accept4,
// so it sets the descriptor flags right after, and suppresses SIGPIPE once per socket with
// SO_NOSIGPIPE. Nothing here forks between the two calls, so the gap is not a leak.
#if defined(__APPLE__)
#define KV_NET_APPLE 1
#else
#define KV_NET_APPLE 0
#endif

namespace kv {

namespace {

// The slot first, then the descriptor: every copy of the handle is stale before the OS reuses it.
void close_socket(Handle fd) {
    i64 v = os_handle_release(fd);
    if (v >= 0) ::close((int)v);
}

bool set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

#if KV_NET_APPLE
// What Linux gets from SOCK_CLOEXEC and MSG_NOSIGNAL, for a descriptor made without them.
void apple_socket_flags(int fd) {
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
}
constexpr int kSendFlags = 0;
#else
constexpr int kSendFlags = MSG_NOSIGNAL;
#endif

// A TCP socket of a family that is not inherited by child processes and never raises
// SIGPIPE. An IPv6 one hears IPv6 alone: what one hears otherwise is each OS's own idea.
int tcp_socket(NetFamily family, int type = SOCK_STREAM) {
    int af = family == NetFamily::V6 ? AF_INET6 : AF_INET;
#if KV_NET_APPLE
    int s = socket(af, type, 0);
    if (s >= 0) apple_socket_flags(s);
#else
    int s = socket(af, type | SOCK_CLOEXEC, 0);
#endif
    int one = 1;
    if (s >= 0 && af == AF_INET6) setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
    return s;
}

} // namespace

i64 net_os_bound(const NetAddr& at, bool datagram, bool shared, u16* port, i32* err, u32 backlog) {
    sockaddr_storage addr;
    socklen_t len = (socklen_t)net_to_sockaddr(at, &addr);
    if (!len) { *err = EINVAL; return -1; }
    int s = tcp_socket(at.family, datagram ? SOCK_DGRAM : SOCK_STREAM);
    if (s < 0) { *err = errno; return -1; }
    int one = 1;
    // A listener may take a port whose last holder's connections are still winding down. A
    // datagram socket does not share unless it asked: that option lets a second program
    // bind the same port and take datagrams meant for the first. One that asked sets both
    // options, as each holder must: SO_REUSEADDR is what Linux wants of sockets that all
    // hear a group, SO_REUSEPORT what macOS and the BSDs want, and a daemon already at a
    // well-known port (mDNS's, SSDP's) has set one or the other.
    if (!datagram || shared) setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#ifdef SO_REUSEPORT
    if (datagram && shared) setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
#endif
    if (bind(s, (sockaddr*)&addr, len) != 0 || (!datagram && listen(s, backlog ? (int)backlog : 8) != 0) || !set_nonblocking(s)) {
        *err = errno;
        ::close(s);
        return -1;
    }
    *port = at.port;
    len = sizeof addr;
    NetAddr bound;
    if (getsockname(s, (sockaddr*)&addr, &len) == 0 && net_from_sockaddr(addr, &bound)) *port = bound.port;
    return s;
}

i64 net_os_accept(Handle listener, NetAddr* peer) {
    sockaddr_storage addr{};
    socklen_t len = sizeof addr;
#if KV_NET_APPLE
    // A socket accepted from a non-blocking listener does not inherit O_NONBLOCK on macOS
    // (it does not on Linux either, which is why accept4 is asked for it there).
    int c = ::accept((int)os_handle_value(listener), (sockaddr*)&addr, &len);
    if (c >= 0) { apple_socket_flags(c); set_nonblocking(c); }
#else
    int c = ::accept4((int)os_handle_value(listener), (sockaddr*)&addr, &len, SOCK_CLOEXEC | SOCK_NONBLOCK);
#endif
    if (c < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) KV_WARN("net", "accept: %s", os_error_text(errno));
        return -1;
    }
    net_from_sockaddr(addr, peer);
    return c;
}

i64 net_os_connect(const NetAddr& to, i32* err) {
    sockaddr_storage addr;
    socklen_t len = (socklen_t)net_to_sockaddr(to, &addr);
    if (!len) { *err = EINVAL; return -1; }
    int s = tcp_socket(to.family);
    if (s < 0) { *err = errno; return -1; }
    set_nonblocking(s);
    if (connect(s, (sockaddr*)&addr, len) != 0 && errno != EINPROGRESS) {
        *err = errno;
        ::close(s);
        return -1;
    }
    return s;
}

void net_os_close(i64 s) { ::close((int)s); }

void net_os_names(Handle fd, NetAddr* local, NetAddr* peer) {
    *local = NetAddr{};
    *peer = NetAddr{};
    i64 v = os_handle_value(fd, OsKind::Socket);
    if (v < 0) return;
    sockaddr_storage addr{};
    socklen_t len = sizeof addr;
    if (getsockname((int)v, (sockaddr*)&addr, &len) == 0) net_from_sockaddr(addr, local);
    addr = sockaddr_storage{};
    len = sizeof addr;
    if (getpeername((int)v, (sockaddr*)&addr, &len) == 0) net_from_sockaddr(addr, peer);
}

bool net_os_shut_write(Handle fd, i32* err) {
    if (::shutdown((int)os_handle_value(fd), SHUT_WR) == 0) return true;
    *err = errno;
    return false;
}

bool net_os_nodelay(Handle fd, bool on) {
    int v = on ? 1 : 0;
    return setsockopt((int)os_handle_value(fd), IPPROTO_TCP, TCP_NODELAY, &v, sizeof v) == 0;
}

void NetSocket::adopt(Handle new_fd) {
    close();
    if (os_handle_open(new_fd) && os_handle_kind(new_fd) != OsKind::Socket) {
        KV_ERROR("net", "adopt: a %s handle is not a socket", os_kind_name(os_handle_kind(new_fd)));
        return;
    }
    fd = new_fd;
    closed = false;
    ended = false;
    shut = false;
    error = 0;
    warned = false;
    link_state = os_handle_open(fd) ? NetLink::Up : NetLink::None; // accepted: connected already. net_connect says Connecting
    if (os_handle_open(fd)) {
        set_nonblocking((int)os_handle_value(fd));
        int one = 1;
        setsockopt((int)os_handle_value(fd), IPPROTO_TCP, TCP_NODELAY, &one, sizeof one); // lines, not bulk
    }
    net_os_names(fd, &local, &peer);
}

NetLink NetSocket::link() {
    if (link_state != NetLink::Connecting || !os_handle_open(fd)) return link_state;
    // A connect that has finished, either way, makes the socket writable; SO_ERROR then
    // says which way. Asked without waiting.
    struct pollfd p = {(int)os_handle_value(fd), POLLOUT, 0};
    if (::poll(&p, 1, 0) <= 0) return link_state;
    int e = 0;
    socklen_t len = sizeof e;
    if (getsockopt((int)os_handle_value(fd), SOL_SOCKET, SO_ERROR, &e, &len) != 0) e = errno;
    if (e) { error = e; closed = true; link_state = NetLink::Failed; }
    else {
        link_state = NetLink::Up;
        NetAddr to = peer; // what was asked for: its scope is the caller's word
        net_os_names(fd, &local, &peer);
        if (to.family != NetFamily::None) peer = to;
    }
    return link_state;
}

i32 NetSocket::read(void* buf, u32 cap) {
    if (link_state == NetLink::Connecting && link() == NetLink::Connecting) return 0; // nothing can have arrived yet
    if (!os_handle_open(fd) && !closed) { misuse_socket(*this, "read"); return 0; }
    if (closed || ended) return -1;
    if (cap == 0) return 0;
    ssize_t n = ::recv((int)os_handle_value(fd), buf, cap, 0);
    if (n > 0) { bytes_in += (u64)n; os_handle_count(fd, (u64)n, 0); return (i32)n; }
    if (n == 0) { ended = true; closed = shut; return -1; } // the peer's end: over only if this end has said its own
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
    error = errno;
    closed = true;
    return -1;
}

bool NetSocket::write(const void* data, u32 size) {
    if (!os_handle_open(fd) || closed || shut) { misuse_socket(*this, "write"); return false; }
    if (out.len + size > out_limit) { dropped += size; return false; }
    memcpy(out.push_n(size), data, size);
    net_mark_queued(*this);
    return true;
}

// write_now's two parts (net_internal.h, net_now.cc).
NetSend net_send_some(NetSocket& sock, const u8* data, u32 size, u32* sent) {
    *sent = 0;
    for (;;) {
        ssize_t n = ::send((int)os_handle_value(sock.fd), data, size, kSendFlags);
        if (n > 0) {
            *sent = (u32)n;
            sock.bytes_out += (u64)n;
            os_handle_count(sock.fd, 0, (u64)n);
            return NetSend::Some;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return NetSend::Again;
        sock.error = n < 0 ? errno : 0;
        sock.closed = true;
        return NetSend::Over;
    }
}

void net_wait_writable(NetSocket& sock, f64 seconds) {
    struct pollfd p = {(int)os_handle_value(sock.fd), POLLOUT, 0};
    int ms = seconds <= 0.0 ? 0 : (int)(seconds * 1000.0 + 0.999);
    ::poll(&p, 1, ms);
}

void net_wait_readable(const Handle* fds, u32 count, f64 seconds) {
    struct pollfd p[4];
    nfds_t n = 0;
    for (u32 i = 0; i < count && n < 4; ++i) {
        i64 v = os_handle_value(fds[i], OsKind::Socket);
        if (v >= 0) p[n++] = {(int)v, POLLIN, 0};
    }
    if (!n) return;
    int ms = seconds <= 0.0 ? 0 : (int)(seconds * 1000.0 + 0.999);
    ::poll(p, n, ms);
}

bool NetSocket::write_str(const char* s) { return write(s, (u32)strlen(s)); }

void NetSocket::flush() {
    if (!os_handle_open(fd) || closed || out.len == 0) return;
    u32 sent = 0;
    while (sent < out.len) {
        ssize_t n = ::send((int)os_handle_value(fd), out.data + sent, out.len - sent, kSendFlags);
        if (n > 0) { sent += (u32)n; continue; }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
        if (n < 0 && (errno == ENOTCONN || errno == EINPROGRESS)) break; // still connecting
        error = n < 0 ? errno : 0;
        closed = true;
        break;
    }
    bytes_out += sent;
    if (sent) os_handle_count(fd, 0, sent);
    if (sent) {
        memmove(out.data, out.data + sent, out.len - sent);
        out.len -= sent;
        net_mark_queued(*this);
    }
}

void NetSocket::close() {
    close_socket(fd);
    fd = Handle{};
    out.free(); // the queue's memory with it: its allocator stays, for the next use
    closed = false;
    ended = false;
    shut = false;
    link_state = NetLink::None;
    warned = false;
    peer = NetAddr{};
    local = NetAddr{};
}

void NetSocket::close_reset() {
    if (os_handle_open(fd)) {
        struct linger l = {1, 0};
        setsockopt((int)os_handle_value(fd), SOL_SOCKET, SO_LINGER, &l, sizeof l);
    }
    close();
}

void net_close(Handle fd) { close_socket(fd); }

i32 net_os_send_to(Handle fd, const NetAddr& to, const void* data, u32 size) {
    sockaddr_storage addr;
    socklen_t len = (socklen_t)net_to_sockaddr(to, &addr);
    if (!len) return EINVAL;
    for (;;) {
        ssize_t n = ::sendto((int)os_handle_value(fd), data, size, kSendFlags, (sockaddr*)&addr, len);
        if (n >= 0) return 0;
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS) return Err::WouldBlock; // ENOBUFS: the interface's queue is full
        return errno;
    }
}

i32 net_os_recv_from(Handle fd, void* buf, u32 cap, u32* size, NetAddr* from, bool* truncated) {
    sockaddr_storage addr{};
    iovec io = {buf, cap};
    msghdr msg{};
    msg.msg_name = &addr;
    msg.msg_namelen = sizeof addr;
    msg.msg_iov = &io;
    msg.msg_iovlen = 1;
    for (;;) {
        ssize_t n = ::recvmsg((int)os_handle_value(fd), &msg, 0);
        if (n >= 0) {
            *size = (u32)n;
            *truncated = (msg.msg_flags & MSG_TRUNC) != 0; // larger than the buffer: the rest is gone
            net_from_sockaddr(addr, from);
            return 0;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return Err::WouldBlock;
        return errno; // ECONNREFUSED where an OS reports a refusal on an unconnected socket (Linux does not)
    }
}

bool net_os_broadcast(Handle fd, bool on) {
    int v = on ? 1 : 0;
    return setsockopt((int)os_handle_value(fd), SOL_SOCKET, SO_BROADCAST, &v, sizeof v) == 0;
}

bool net_os_membership(Handle fd, const NetAddr& group, u32 interface_index, bool join) {
    int s = (int)os_handle_value(fd);
    if (group.family == NetFamily::V4) {
#if KV_NET_APPLE
        // Darwin takes an ip_mreqn here and ignores its index (the group is joined on the
        // default interface); RFC 3678's request names the interface by index and is heard.
        group_req m{};
        m.gr_interface = interface_index;
        sockaddr_in* g = (sockaddr_in*)&m.gr_group;
        g->sin_len    = sizeof(sockaddr_in);
        g->sin_family = AF_INET;
        memcpy(&g->sin_addr, group.ip, 4);
        return setsockopt(s, IPPROTO_IP, join ? MCAST_JOIN_GROUP : MCAST_LEAVE_GROUP, &m, sizeof m) == 0;
#else
        ip_mreqn m{};
        memcpy(&m.imr_multiaddr, group.ip, 4);
        m.imr_ifindex = (int)interface_index;
        return setsockopt(s, IPPROTO_IP, join ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP, &m, sizeof m) == 0;
#endif
    }
    ipv6_mreq m{};
    memcpy(&m.ipv6mr_multiaddr, group.ip, 16);
    m.ipv6mr_interface = interface_index ? interface_index : group.scope;
    return setsockopt(s, IPPROTO_IPV6, join ? IPV6_JOIN_GROUP : IPV6_LEAVE_GROUP, &m, sizeof m) == 0;
}

bool net_os_multicast(Handle fd, NetFamily family, u8 hops, bool loop_back, u32 interface_index) {
    int s = (int)os_handle_value(fd);
    if (family == NetFamily::V4) {
        unsigned char ttl = hops, loop = loop_back ? 1 : 0; // a byte each: what the BSDs take, and Linux too
        ip_mreqn via{};
        via.imr_ifindex = (int)interface_index;
        return setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl) == 0 &&
               setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof loop) == 0 &&
               setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &via, sizeof via) == 0;
    }
    int ttl = hops;
    unsigned loop = loop_back ? 1 : 0, via = interface_index;
    return setsockopt(s, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, &ttl, sizeof ttl) == 0 &&
           setsockopt(s, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, &loop, sizeof loop) == 0 &&
           setsockopt(s, IPPROTO_IPV6, IPV6_MULTICAST_IF, &via, sizeof via) == 0;
}

} // namespace kv
