// Non-blocking TCP over Winsock. Where Windows differs from POSIX: Winsock starts once per
// process (here, on first use); a would-block connect reports WSAEWOULDBLOCK, not
// EINPROGRESS; SO_REUSEADDR would let another process take the port, so a listener holds
// it with SO_EXCLUSIVEADDRUSE instead; and there is no SIGPIPE to suppress.
#include "korvid/platform/net.h"
#include "../os_err.h"
#include "../misuse.h"
#include "../net_internal.h"
#include "../os_handle_table.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "wide.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h> // SIO_UDP_CONNRESET
#include "korvid/core/os_error.h"
#include <errno.h>
#include <string.h>
#include "../net_sockaddr.h" // after the socket headers: it is written in their types
#pragma comment(lib, "ws2_32.lib")

namespace kv {

namespace {

bool winsock_up() {
    static bool up = false;
    if (!up) {
        WSADATA data;
        up = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        if (!up) KV_ERROR("net", "Winsock would not start");
    }
    return up;
}

const char* net_error(int code) {
    static char text[256];
    wchar_t w[256];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, (DWORD)code, 0, w, 256, nullptr);
    while (n > 0 && (w[n - 1] == L'\r' || w[n - 1] == L'\n' || w[n - 1] == L'.')) w[--n] = 0;
    if (n == 0 || !narrow(w, text, (int)sizeof text)) kv::format(text, sizeof text, "Winsock error %d", code);
    return text;
}

// Winsock's error as the errno POSIX would have given, for the callers' `i32* err`.
i32 errno_from_wsa(int code) {
    switch (code) {
    case WSAEADDRINUSE:    return EADDRINUSE;
    case WSAEACCES:        return EACCES;
    case WSAEADDRNOTAVAIL: return EADDRNOTAVAIL;
    case WSAECONNREFUSED:  return ECONNREFUSED;
    case WSAECONNRESET:    return ECONNRESET;
    case WSAECONNABORTED:  return ECONNABORTED; // what a send to a peer that reset says on Windows
    case WSAESHUTDOWN:     return EPIPE;
    case WSAENOTCONN:      return ENOTCONN;
    case WSAENETUNREACH:   return ENETUNREACH;
    case WSAEHOSTUNREACH:  return EHOSTUNREACH;
    case WSAETIMEDOUT:     return ETIMEDOUT;
    case WSAEMFILE:        return EMFILE;
    case WSAENOBUFS:       return ENOBUFS;
    case WSAEINVAL:        return EINVAL;
    case WSAEMSGSIZE:      return EMSGSIZE;
    case WSAEAFNOSUPPORT:  return EAFNOSUPPORT;    // the machine has no such family: a listener goes on without it
    case WSAEPROTONOSUPPORT: return EPROTONOSUPPORT;
    case WSANOTINITIALISED: case WSASYSNOTREADY: case WSAENETDOWN: return ENETDOWN;
    default:               return EIO;
    }
}

SOCKET socket_of(Handle fd) { return (SOCKET)os_handle_value(fd); }
Handle handle_of(SOCKET s, const char* what) { return s == INVALID_SOCKET ? Handle{} : os_handle_make(OsKind::Socket, (i64)s, what); }
// The slot first, then the socket: every copy of the handle is stale before the OS reuses the value.
void close_socket(Handle fd) {
    i64 v = os_handle_release(fd);
    if (v >= 0) closesocket((SOCKET)v);
}

bool set_nonblocking(SOCKET s) {
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
}

bool would_block(int e) { return e == WSAEWOULDBLOCK || e == WSAEINTR || e == WSAEINPROGRESS; }

// Not inherited by child processes, as SOCK_CLOEXEC makes a descriptor. An IPv6 one hears
// IPv6 alone: Windows' default already, said outright as on every OS.
SOCKET new_socket(NetFamily family, bool datagram = false) {
    int af = family == NetFamily::V6 ? AF_INET6 : AF_INET;
    SOCKET s = WSASocketW(af, datagram ? SOCK_DGRAM : SOCK_STREAM, datagram ? IPPROTO_UDP : IPPROTO_TCP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    DWORD one = 1;
    if (s != INVALID_SOCKET && af == AF_INET6) setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char*)&one, sizeof one);
    return s;
}

} // namespace

i64 net_os_bound(const NetAddr& at, bool datagram, bool shared, u16* port, i32* err, u32 backlog) {
    if (!winsock_up()) { *err = ENETDOWN; return -1; }
    sockaddr_storage addr;
    int len = net_to_sockaddr(at, &addr);
    if (!len) { *err = EINVAL; return -1; }
    SOCKET s = new_socket(at.family, datagram);
    if (s == INVALID_SOCKET) { *err = errno_from_wsa(WSAGetLastError()); return -1; }
    BOOL one = TRUE;
    // Held alone, unless a datagram socket asked to share: then SO_REUSEADDR, which is
    // Windows' word for it (it has no SO_REUSEPORT), and which a socket holding its port
    // with SO_EXCLUSIVEADDRUSE still refuses.
    setsockopt(s, SOL_SOCKET, datagram && shared ? SO_REUSEADDR : SO_EXCLUSIVEADDRUSE, (const char*)&one, sizeof one);
    if (datagram) {
        // Windows reports a send that found nobody (an ICMP refusal) as WSAECONNRESET on a
        // later receive of the same socket, as if a datagram socket had a connection to
        // lose. Turned off: a refusal breaks nothing here.
        BOOL off = FALSE;
        DWORD got = 0;
        WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
    }
    if (bind(s, (sockaddr*)&addr, len) != 0 || (!datagram && listen(s, backlog ? (int)backlog : 8) != 0) || !set_nonblocking(s)) {
        *err = errno_from_wsa(WSAGetLastError());
        closesocket(s);
        return -1;
    }
    *port = at.port;
    len = sizeof addr;
    NetAddr bound;
    if (getsockname(s, (sockaddr*)&addr, &len) == 0 && net_from_sockaddr(addr, &bound)) *port = bound.port;
    return (i64)s;
}

i64 net_os_accept(Handle listener, NetAddr* peer) {
    sockaddr_storage addr{};
    int len = sizeof addr;
    SOCKET c = ::accept(socket_of(listener), (sockaddr*)&addr, &len);
    if (c == INVALID_SOCKET) {
        int e = WSAGetLastError();
        if (!would_block(e)) KV_WARN("net", "accept: %s", net_error(e));
        return -1;
    }
    // An accepted socket takes the listener's non-blocking mode (adopt sets it anyway); keep
    // it out of child processes.
    SetHandleInformation((HANDLE)c, HANDLE_FLAG_INHERIT, 0);
    net_from_sockaddr(addr, peer);
    return (i64)c;
}

i64 net_os_connect(const NetAddr& to, i32* err) {
    if (!winsock_up()) { *err = ENETDOWN; return -1; }
    sockaddr_storage addr;
    int len = net_to_sockaddr(to, &addr);
    if (!len) { *err = EINVAL; return -1; }
    SOCKET s = new_socket(to.family);
    if (s == INVALID_SOCKET) { *err = errno_from_wsa(WSAGetLastError()); return -1; }
    set_nonblocking(s);
    if (connect(s, (sockaddr*)&addr, len) != 0) {
        int e = WSAGetLastError();
        if (e != WSAEWOULDBLOCK) {
            *err = errno_from_wsa(e);
            closesocket(s);
            return -1;
        }
    }
    return (i64)s;
}

void net_os_close(i64 s) { closesocket((SOCKET)s); }

void net_os_names(Handle fd, NetAddr* local, NetAddr* peer) {
    *local = NetAddr{};
    *peer = NetAddr{};
    i64 v = os_handle_value(fd, OsKind::Socket);
    if (v < 0) return;
    sockaddr_storage addr{};
    int len = sizeof addr;
    if (getsockname((SOCKET)v, (sockaddr*)&addr, &len) == 0) net_from_sockaddr(addr, local);
    addr = sockaddr_storage{};
    len = sizeof addr;
    if (getpeername((SOCKET)v, (sockaddr*)&addr, &len) == 0) net_from_sockaddr(addr, peer);
}

bool net_os_shut_write(Handle fd, i32* err) {
    if (::shutdown(socket_of(fd), SD_SEND) == 0) return true;
    *err = errno_from_wsa(WSAGetLastError());
    return false;
}

bool net_os_nodelay(Handle fd, bool on) {
    BOOL v = on ? TRUE : FALSE;
    return setsockopt(socket_of(fd), IPPROTO_TCP, TCP_NODELAY, (const char*)&v, sizeof v) == 0;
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
        set_nonblocking(socket_of(fd));
        BOOL one = TRUE;
        setsockopt(socket_of(fd), IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one); // lines, not bulk
    }
    net_os_names(fd, &local, &peer);
}

NetLink NetSocket::link() {
    if (link_state != NetLink::Connecting || !os_handle_open(fd)) return link_state;
    // A connect that has finished makes the socket writable; one that failed is in the
    // exception set (and, on later Windows, writable too). Asked without waiting.
    SOCKET s = socket_of(fd);
    fd_set can_write, failed;
    FD_ZERO(&can_write); FD_ZERO(&failed);
    FD_SET(s, &can_write); FD_SET(s, &failed);
    timeval none{0, 0};
    if (select(0, nullptr, &can_write, &failed, &none) <= 0) return link_state;
    int e = 0, len = sizeof e;
    if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&e, &len) != 0) e = WSAGetLastError();
    if (e == 0 && FD_ISSET(s, &failed)) e = WSAECONNREFUSED;
    if (e) { error = errno_from_wsa(e); closed = true; link_state = NetLink::Failed; }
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
    int n = ::recv(socket_of(fd), (char*)buf, (int)(cap > 0x7FFFFFFFu ? 0x7FFFFFFFu : cap), 0);
    if (n > 0) { bytes_in += (u64)n; os_handle_count(fd, (u64)n, 0); return (i32)n; }
    if (n == 0) { ended = true; closed = shut; return -1; } // the peer's end: over only if this end has said its own
    int e = WSAGetLastError();
    if (would_block(e)) return 0;
    error = errno_from_wsa(e);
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
    int n = ::send(socket_of(sock.fd), (const char*)data, (int)(size > 0x7FFFFFFFu ? 0x7FFFFFFFu : size), 0);
    if (n > 0) {
        *sent = (u32)n;
        sock.bytes_out += (u64)n;
        os_handle_count(sock.fd, 0, (u64)n);
        return NetSend::Some;
    }
    int e = WSAGetLastError();
    if (would_block(e)) return NetSend::Again;
    sock.error = errno_from_wsa(e);
    sock.closed = true;
    return NetSend::Over;
}

void net_wait_writable(NetSocket& sock, f64 seconds) {
    SOCKET s = socket_of(sock.fd);
    fd_set can_write, failed;
    FD_ZERO(&can_write); FD_ZERO(&failed);
    FD_SET(s, &can_write); FD_SET(s, &failed);
    long us = seconds <= 0.0 ? 0 : (long)(seconds * 1e6);
    timeval t{us / 1000000, us % 1000000};
    select(0, nullptr, &can_write, &failed, &t);
}

void net_wait_readable(const Handle* fds, u32 count, f64 seconds) {
    fd_set can_read, failed;
    FD_ZERO(&can_read); FD_ZERO(&failed);
    u32 n = 0;
    for (u32 i = 0; i < count; ++i) {
        i64 v = os_handle_value(fds[i], OsKind::Socket);
        if (v < 0) continue;
        FD_SET((SOCKET)v, &can_read); FD_SET((SOCKET)v, &failed);
        ++n;
    }
    if (!n) return;
    long us = seconds <= 0.0 ? 0 : (long)(seconds * 1e6);
    timeval t{us / 1000000, us % 1000000};
    select(0, &can_read, nullptr, &failed, &t);
}

// net_wait_many (net.h, N12): WSAPoll over the items. A waker does not open on Windows,
// so only the sockets and the time end it. Written and not yet built (net slice 2).
i32 net_wait_many(NetWaitItem* items, u32 count, NetWaker*, f64 seconds, bool* woken) {
    if (woken) *woken = false;
    constexpr u32 kStack = 64;
    WSAPOLLFD stack[kStack];
    WSAPOLLFD* p = count <= kStack ? stack : (WSAPOLLFD*)mem_alloc(sizeof(WSAPOLLFD) * count);
    if (!p) return -1;
    bool any = false;
    for (u32 i = 0; i < count; ++i) {
        items[i].got = 0;
        i64 v = os_handle_value(items[i].fd, OsKind::Socket);
        if (v >= 0) any = true;
        p[i].fd = v >= 0 ? (SOCKET)v : INVALID_SOCKET; // passed over, as a negative one is by poll
        p[i].events = (SHORT)((items[i].want_read ? POLLRDNORM : 0) | (items[i].want_write ? POLLWRNORM : 0));
        p[i].revents = 0;
    }
    if (!any || !winsock_up()) {
        if (p != stack) mem_free(p);
        if (seconds > 0.0) Sleep((DWORD)(seconds * 1000.0));
        return 0;
    }
    int ms = seconds < 0.0 ? -1 : (int)(seconds * 1000.0 + 0.999);
    int r = WSAPoll(p, (ULONG)count, ms);
    i32 found = 0;
    if (r > 0) {
        for (u32 i = 0; i < count; ++i) {
            SHORT re = p[i].revents;
            u8 got = 0;
            if (re & (POLLRDNORM | POLLHUP | POLLERR | POLLNVAL)) got |= kNetReadable;
            if (re & POLLWRNORM) got |= kNetWritable;
            items[i].got = got;
            if (got) ++found;
        }
    }
    if (p != stack) mem_free(p);
    return r < 0 ? -1 : found;
}

bool NetSocket::write_str(const char* s) { return write(s, (u32)strlen(s)); }

void NetSocket::flush() {
    if (!os_handle_open(fd) || closed || out.len == 0) return;
    u32 sent = 0;
    while (sent < out.len) {
        int n = ::send(socket_of(fd), (const char*)out.data + sent, (int)(out.len - sent), 0);
        if (n > 0) { sent += (u32)n; continue; }
        int e = WSAGetLastError();
        if (would_block(e)) break;
        if (e == WSAENOTCONN) break; // still connecting
        error = errno_from_wsa(e);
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
        LINGER l = {1, 0};
        setsockopt(socket_of(fd), SOL_SOCKET, SO_LINGER, (const char*)&l, sizeof l);
    }
    close();
}

void net_close(Handle fd) { close_socket(fd); }

i32 net_os_send_to(Handle fd, const NetAddr& to, const void* data, u32 size) {
    sockaddr_storage addr;
    int len = net_to_sockaddr(to, &addr);
    if (!len) return EINVAL;
    int n = ::sendto(socket_of(fd), (const char*)data, (int)size, 0, (sockaddr*)&addr, len);
    if (n >= 0) return 0;
    int e = WSAGetLastError();
    if (would_block(e) || e == WSAENOBUFS) return Err::WouldBlock;
    if (e == WSAEMSGSIZE) return EMSGSIZE;
    return errno_from_wsa(e);
}

i32 net_os_recv_from(Handle fd, void* buf, u32 cap, u32* size, NetAddr* from, bool* truncated) {
    sockaddr_storage addr{};
    int len = sizeof addr;
    int n = ::recvfrom(socket_of(fd), (char*)buf, (int)(cap > 0x7FFFFFFFu ? 0x7FFFFFFFu : cap), 0, (sockaddr*)&addr, &len);
    *truncated = false;
    if (n < 0) {
        int e = WSAGetLastError();
        if (would_block(e)) return Err::WouldBlock;
        if (e == WSAECONNRESET || e == WSAENETRESET) return Err::Refused; // a refusal heard all the same: counted, nothing else
        if (e != WSAEMSGSIZE) return errno_from_wsa(e);
        n = (int)cap; // larger than the buffer: Windows says so with an error, the buffer filled
        *truncated = true;
    }
    *size = (u32)n;
    net_from_sockaddr(addr, from);
    return 0;
}

bool net_os_broadcast(Handle fd, bool on) {
    BOOL v = on ? TRUE : FALSE;
    return setsockopt(socket_of(fd), SOL_SOCKET, SO_BROADCAST, (const char*)&v, sizeof v) == 0;
}

bool net_os_membership(Handle fd, const NetAddr& group, u32 interface_index, bool join) {
    if (group.family == NetFamily::V4) {
        ip_mreq m{};
        memcpy(&m.imr_multiaddr, group.ip, 4);
        m.imr_interface.s_addr = htonl(interface_index); // Winsock: an address in 0.0.0.0/8 is an interface's index
        return setsockopt(socket_of(fd), IPPROTO_IP, join ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP, (const char*)&m, sizeof m) == 0;
    }
    ipv6_mreq m{};
    memcpy(&m.ipv6mr_multiaddr, group.ip, 16);
    m.ipv6mr_interface = interface_index ? interface_index : group.scope;
    return setsockopt(socket_of(fd), IPPROTO_IPV6, join ? IPV6_ADD_MEMBERSHIP : IPV6_DROP_MEMBERSHIP, (const char*)&m, sizeof m) == 0;
}

bool net_os_multicast(Handle fd, NetFamily family, u8 hops, bool loop_back, u32 interface_index) {
    DWORD ttl = hops, loop = loop_back ? 1 : 0;
    if (family == NetFamily::V4) {
        DWORD via = htonl(interface_index);
        return setsockopt(socket_of(fd), IPPROTO_IP, IP_MULTICAST_TTL, (const char*)&ttl, sizeof ttl) == 0 &&
               setsockopt(socket_of(fd), IPPROTO_IP, IP_MULTICAST_LOOP, (const char*)&loop, sizeof loop) == 0 &&
               setsockopt(socket_of(fd), IPPROTO_IP, IP_MULTICAST_IF, (const char*)&via, sizeof via) == 0;
    }
    DWORD via = interface_index;
    return setsockopt(socket_of(fd), IPPROTO_IPV6, IPV6_MULTICAST_HOPS, (const char*)&ttl, sizeof ttl) == 0 &&
           setsockopt(socket_of(fd), IPPROTO_IPV6, IPV6_MULTICAST_LOOP, (const char*)&loop, sizeof loop) == 0 &&
           setsockopt(socket_of(fd), IPPROTO_IPV6, IPV6_MULTICAST_IF, (const char*)&via, sizeof via) == 0;
}

} // namespace kv
