// Non-blocking TCP over Winsock. Where Windows differs from POSIX: Winsock starts once per
// process (here, on first use); a would-block connect reports WSAEWOULDBLOCK, not
// EINPROGRESS; SO_REUSEADDR would let another process take the port, so a listener holds
// it with SO_EXCLUSIVEADDRUSE instead; and there is no SIGPIPE to suppress.
#include "korvid/platform/net.h"
#include "../os_err.h"
#include "../blocking.h"
#include "../misuse.h"
#include "../net_internal.h"
#include "../os_handle_table.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/time.h"
#include "wide.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h> // SIO_UDP_CONNRESET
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
    // A port another socket holds alone is refused with WSAEACCES when this one asked to
    // share, WSAEADDRINUSE when it did not: one error, a port in use (net.h).
    if (bind(s, (sockaddr*)&addr, len) != 0) {
        int e = WSAGetLastError();
        *err = e == WSAEACCES ? EADDRINUSE : errno_from_wsa(e);
        closesocket(s);
        return -1;
    }
    if ((!datagram && listen(s, backlog ? (int)backlog : 8) != 0) || !set_nonblocking(s)) {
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

// ---- NetWaker, net_wait_many, net_wait (net.h, N12; the Windows catch-up).
//
// A waker is an I/O completion port, and a wait given one sleeps in the port: Winsock's
// socket notifications (ProcessSocketNotifications, Windows 11 and Server 2022) bring each
// socket's readiness to it as a completion, and wake() posts one of its own. So a wake is
// no socket, no port number, and nothing a firewall sees.
//
// Windows 10 has no such call. There the same waker is a socket and the wait is select
// with it in the read set, described below with the wait that has no waker: the same
// answers, a thread that sleeps as exactly, and a loopback UDP socket more a waker.
// KV_NET_WAIT=select in the environment chooses it on a Windows that has the call, which
// is how it is tested.
//
// The seam is poll's (the items stated afresh at every wait, nothing kept between), so the
// port is used the same way, and what it keeps is never trusted:
//   - Each wait first empties the port of what is left from before, wakes apart. What is
//     left was found for a wait that has returned; a socket may have been closed since and
//     its number given to another.
//   - Each item that wants something is then registered again, one-shot and level-triggered,
//     in the one call that sleeps: registering over a registration replaces its filter, and
//     a level trigger answers at once for what already holds. One-shot, so a socket no
//     later wait names is heard at most once more, by a wait that passes over it.
//   - The key is the socket's number: the one thing an item, a registration and a
//     completion all have. A table made for the call finds the items from it.
// What is asked of a socket is what its item wants, as with select below:
//   want_read   IN and HANGUP: bytes, a connection to accept, the peer's end (which IN
//               alone does not report). Not asked for once the end is read, when it would
//               answer for good.
//   want_write  OUT: room, a connect that is up.
//   either      an error (a reset, a connect that failed) is reported whatever was asked,
//               and is an answer to each thing wanted.
//   neither     not registered. POSIX hears a reset even so; here it is found when the
//               item next wants something.
// A socket belongs to one port at a time: one waited on with a waker is not then waited on
// with another while the first is open. A wait with no waker does not use a port at all.
//
// With no waker (and with any on Windows 10) the wait is select, not WSAPoll, though
// WSAPoll is the one shaped like poll.
// Measured on Windows 11 (26200): once a peer has sent its end, WSAPoll answers POLLHUP for
// that socket at once and for good, whatever was asked of it, the end read or not. A
// connection that goes on sending after its peer's end (N4) would end every wait of the
// thread that serves it. select is asked about reading, writing and a failed connect apart:
// the read set for want_read, the write set and the exception set (a connect that failed,
// which Windows puts nowhere else) for want_write. Winsock's fd_set is a count and an array,
// not a bitmap, and select reads the count, not FD_SETSIZE: a set made here holds as many
// sockets as there are items.

namespace {

// ws2_32's, as the Windows 11 SDK's winsock2.h has them (SOCK_NOTIFY_REGISTRATION and its
// constants), stated here so that an older SDK builds this and an older Windows loads it:
// the call is looked up by name when a waker opens.
struct PortReg {
    SOCKET socket;
    PVOID  key;
    UINT16 filter;
    UINT8  op;
    UINT8  trigger;
    DWORD  result;
};
typedef DWORD(WSAAPI* PortNotifyFn)(HANDLE port, UINT32 reg_count, PortReg* regs, UINT32 timeout_ms, ULONG entry_cap, OVERLAPPED_ENTRY* entries, UINT32* entry_count);
constexpr UINT16 kPortIn = 0x01, kPortOut = 0x02, kPortHangup = 0x04, kPortErr = 0x40;
constexpr UINT8  kPortEnable = 0x01;
constexpr UINT8  kPortOneShot = 0x01, kPortLevel = 0x04;
constexpr ULONG_PTR kPortWakeKey = ~(ULONG_PTR)0; // INVALID_SOCKET's number: no socket's key

constexpr u32 kNoItem = 0xFFFFFFFFu;

// What a waker is: the port, and the room one wait's bookkeeping takes, kept between waits.
struct Port {
    HANDLE       port = nullptr;
    PortNotifyFn notify = nullptr;   // null: Windows 10, and the wait is select with `wake` in it
    SOCKET       wake = INVALID_SOCKET; // then: a datagram in it means woken
    u32          posted = 0;      // atomic: a wake is in the port, or on its way there
    bool         refused = false; // a registration was refused, and said so once
    // The wait's own: one thread waits on a waker at a time.
    void*             block = nullptr;
    u32               cap = 0;       // items there is room for
    u32               slot_count = 0; // a power of two, at least twice cap
    PortReg*          regs = nullptr;    // one for each socket of the wait, a socket named twice once
    OVERLAPPED_ENTRY* entries = nullptr; // cap + kPortSpare of them
    u32*              slots = nullptr;   // the socket's number hashed -> its registration's index + 1
    u32*              head = nullptr;    // registration -> the last item naming its socket
    u32*              next = nullptr;    // item -> the one before it naming the same socket
};
constexpr u32 kPortSpare = 8;

bool port_room(Port& p, u32 count) {
    if (p.block && count <= p.cap) return true;
    u32 cap = count < 16 ? 16 : count + count / 2;
    u32 slot_count = 32;
    while (slot_count < cap * 2) slot_count *= 2;
    usize regs = sizeof(PortReg) * (usize)cap;
    usize entries = sizeof(OVERLAPPED_ENTRY) * (usize)(cap + kPortSpare);
    usize words = sizeof(u32) * ((usize)slot_count + cap + cap);
    void* block = mem_alloc(regs + entries + words);
    if (!block) return false;
    mem_free(p.block);
    p.block = block;
    p.cap = cap;
    p.slot_count = slot_count;
    p.regs = (PortReg*)block;
    p.entries = (OVERLAPPED_ENTRY*)((u8*)block + regs);
    p.slots = (u32*)((u8*)block + regs + entries);
    p.head = p.slots + slot_count;
    p.next = p.head + cap;
    return true;
}

// Where the socket's registration is, or would go: the slot holds its index + 1, or 0.
u32 port_slot(const Port& p, SOCKET s) {
    u32 mask = p.slot_count - 1;
    u32 at = (u32)(((u64)s * 0x9E3779B97F4A7C15ull) >> 32) & mask;
    while (p.slots[at] && p.regs[p.slots[at] - 1].socket != s) at = (at + 1) & mask;
    return at;
}

// A wake taken out of the port: the next wake() posts another.
void port_woken(Port& p, bool* woke) {
    atomic_store(&p.posted, 0u, MO_RELEASE);
    *woke = true;
}

// net_wait_many's work with a waker: asleep in its port.
i32 port_items(Port& p, NetWaitItem* items, u32 count, f64 seconds, bool* woken) {
    if (!port_room(p, count)) return -1;
    bool woke = false;
    const ULONG entry_cap = p.cap + kPortSpare;
    // What the port holds from before this wait: a wake counts, the rest is found again.
    for (;;) {
        ULONG n = 0;
        if (!GetQueuedCompletionStatusEx(p.port, p.entries, entry_cap, &n, 0, FALSE)) break;
        for (ULONG k = 0; k < n; ++k)
            if (p.entries[k].lpCompletionKey == kPortWakeKey) port_woken(p, &woke);
        if (n < entry_cap) break;
    }
    memset(p.slots, 0, sizeof(u32) * p.slot_count);
    u32 reg_count = 0;
    for (u32 i = 0; i < count; ++i) {
        items[i].got = 0;
        if (!items[i].want_read && !items[i].want_write) continue;
        i64 v = os_handle_value(items[i].fd, OsKind::Socket);
        if (v < 0) continue; // passed over: the item keeps its place
        u32 at = port_slot(p, (SOCKET)v);
        if (!p.slots[at]) {
            p.regs[reg_count] = PortReg{(SOCKET)v, (PVOID)(ULONG_PTR)(SOCKET)v, 0, kPortEnable, (UINT8)(kPortOneShot | kPortLevel), 0};
            p.head[reg_count] = kNoItem;
            p.slots[at] = ++reg_count;
        }
        u32 r = p.slots[at] - 1;
        if (items[i].want_read) p.regs[r].filter |= (UINT16)(kPortIn | kPortHangup);
        if (items[i].want_write) p.regs[r].filter |= kPortOut;
        p.next[i] = p.head[r];
        p.head[r] = i;
    }
    f64 until = seconds > 0.0 ? time_now() + seconds : 0.0;
    i32 found = 0;
    for (bool first = true;; first = false) {
        UINT32 ms = 0;
        if (!woke && seconds < 0.0) ms = INFINITE;
        else if (!woke && seconds > 0.0) {
            f64 left = (until - time_now()) * 1000.0;
            ms = left <= 0.0 ? 0 : left > 2.0e9 ? 2000000000u : (UINT32)(left + 0.999);
        }
        UINT32 n = 0;
        DWORD rc = p.notify(p.port, first ? reg_count : 0, first && reg_count ? p.regs : nullptr, ms, entry_cap, p.entries, &n);
        if (rc != ERROR_SUCCESS && rc != WAIT_TIMEOUT) {
            KV_ERROR("platform", "a wait in a completion port was refused (%lu)", (unsigned long)rc);
            return -1;
        }
        if (first && !p.refused)
            for (u32 r = 0; r < reg_count; ++r)
                if (p.regs[r].result != ERROR_SUCCESS) {
                    // WSAEINVAL: it is another open waker's (one port a socket). Not heard here.
                    p.refused = true;
                    KV_ERROR("platform", "a socket could not be waited on in a waker's port (%lu); said once a waker", (unsigned long)p.regs[r].result);
                    break;
                }
        for (UINT32 k = 0; k < n; ++k) {
            const OVERLAPPED_ENTRY& e = p.entries[k];
            if (e.lpCompletionKey == kPortWakeKey) { port_woken(p, &woke); continue; }
            u32 slot = p.slots[port_slot(p, (SOCKET)e.lpCompletionKey)];
            if (!slot) continue; // a socket of an earlier wait's, not of this one: heard once, and no more
            DWORD events = e.dwNumberOfBytesTransferred;
            for (u32 i = p.head[slot - 1]; i != kNoItem; i = p.next[i]) {
                u8 got = 0;
                if (items[i].want_read && (events & (kPortIn | kPortHangup | kPortErr))) got |= kNetReadable;
                if (items[i].want_write && (events & (kPortOut | kPortErr))) got |= kNetWritable;
                if (got && !items[i].got) ++found;
                items[i].got |= got;
            }
        }
        if (found || woke || seconds == 0.0) break;
        if (seconds > 0.0 && time_now() >= until) break;
    }
    if (woken) *woken = woke;
    return found;
}

struct SockSet {
    u_int  count;
    SOCKET s[1]; // `count` of them
};
usize sock_set_size(u32 n) { return sizeof(SockSet) + sizeof(SOCKET) * (usize)n; }

// After select a set holds what was found, in the order given as far as has been seen:
// `at` walks it, and a socket not at `at` is looked for in the whole of it.
bool sock_set_has(const SockSet* set, SOCKET s, u32* at) {
    if (*at < set->count && set->s[*at] == s) { ++*at; return true; }
    for (u32 i = 0; i < set->count; ++i)
        if (set->s[i] == s) return true;
    return false;
}

// net_wait_many's work with no waker, or with Windows 10's (`wake`, a datagram in it a wake).
i32 select_items(NetWaitItem* items, u32 count, SOCKET wake, f64 seconds, bool* woken) {
    constexpr u32 kStack = 64;
    alignas(SOCKET) u8 stack[3 * (sizeof(SockSet) + sizeof(SOCKET) * (kStack + 1))];
    usize each = sock_set_size(count + 1);
    u8* block = count <= kStack ? stack : (u8*)mem_alloc(each * 3);
    if (!block) return -1;
    SockSet* rd = (SockSet*)block;
    SockSet* wr = (SockSet*)(block + each);
    SockSet* ex = (SockSet*)(block + each * 2);
    rd->count = wr->count = ex->count = 0;
    for (u32 i = 0; i < count; ++i) {
        items[i].got = 0;
        if (!items[i].want_read && !items[i].want_write) continue;
        i64 v = os_handle_value(items[i].fd, OsKind::Socket);
        if (v < 0) continue; // passed over: the item keeps its place
        if (items[i].want_read) rd->s[rd->count++] = (SOCKET)v;
        if (items[i].want_write) { wr->s[wr->count++] = (SOCKET)v; ex->s[ex->count++] = (SOCKET)v; }
    }
    if (wake != INVALID_SOCKET) rd->s[rd->count++] = wake;
    if (!rd->count && !wr->count) { // select refuses three empty sets
        if (block != stack) mem_free(block);
        if (seconds > 0.0) time_sleep(seconds);
        return 0;
    }
    timeval t{0, 0};
    if (seconds > 0.0) {
        f64 whole = seconds > 2.0e9 ? 2.0e9 : seconds;
        t.tv_sec = (long)whole;
        t.tv_usec = (long)((whole - (f64)t.tv_sec) * 1e6 + 0.999);
        if (t.tv_usec >= 1000000) { t.tv_sec += 1; t.tv_usec -= 1000000; }
    }
    int r = select(0, rd->count ? (fd_set*)rd : nullptr, wr->count ? (fd_set*)wr : nullptr, ex->count ? (fd_set*)ex : nullptr, seconds < 0.0 ? nullptr : &t);
    i32 found = 0;
    if (r > 0) {
        u32 ri = 0, wi = 0, xi = 0;
        for (u32 i = 0; i < count; ++i) {
            if (!items[i].want_read && !items[i].want_write) continue;
            i64 v = os_handle_value(items[i].fd, OsKind::Socket);
            if (v < 0) continue;
            u8 got = 0;
            if (items[i].want_read && sock_set_has(rd, (SOCKET)v, &ri)) got |= kNetReadable;
            if (items[i].want_write) {
                // A connect that failed is an answer to the one waiting to write, as POLLOUT
                // with POLLERR is on POSIX: the next look at the socket says which.
                bool can = sock_set_has(wr, (SOCKET)v, &wi);
                bool failed = sock_set_has(ex, (SOCKET)v, &xi);
                if (can || failed) got |= kNetWritable;
            }
            items[i].got = got;
            if (got) ++found;
        }
        if (wake != INVALID_SOCKET && sock_set_has(rd, wake, &ri)) {
            if (woken) *woken = true;
            char drain[64];
            while (recv(wake, drain, sizeof drain, 0) > 0) {} // a datagram a wake
        }
    }
    if (block != stack) mem_free(block);
    return r < 0 ? -1 : found;
}

// net_wait_many's work, without the blocking call's warning (net_wait says its own).
i32 wait_items(NetWaitItem* items, u32 count, NetWaker* waker, f64 seconds, bool* woken) {
    if (woken) *woken = false;
    if (!waker || !waker->is_open()) return select_items(items, count, INVALID_SOCKET, seconds, woken);
    Port& p = *(Port*)(intptr_t)waker->read_end;
    return p.notify ? port_items(p, items, count, seconds, woken) : select_items(items, count, p.wake, seconds, woken);
}

// Windows 10's wake, since select takes nothing but sockets: UDP on 127.0.0.1, connected to
// its own port, so a byte sent to it comes back to it and nothing else's can.
SOCKET wake_socket(i32* err) {
    // Overlapped, as socket() makes one: wake() sends from one thread while another is in
    // select on it, and a handle that is not is the one thread's at a time.
    SOCKET s = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) { os_fail(err, errno_from_wsa(WSAGetLastError())); return s; }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = (int)sizeof a;
    BOOL one = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, sizeof one); // nobody else binds its port
    if (bind(s, (sockaddr*)&a, len) != 0 || getsockname(s, (sockaddr*)&a, &len) != 0 || connect(s, (sockaddr*)&a, len) != 0 || !set_nonblocking(s)) {
        os_fail(err, errno_from_wsa(WSAGetLastError()));
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

} // namespace

bool NetWaker::open(i32* err) {
    close();
    if (!winsock_up()) return os_fail(err, ENETDOWN);
    HMODULE ws2 = GetModuleHandleW(L"ws2_32.dll");
    PortNotifyFn notify = ws2 ? (PortNotifyFn)(void*)GetProcAddress(ws2, "ProcessSocketNotifications") : nullptr;
    // KV_NET_WAIT=select: Windows 10's wait on a Windows that has the port, to test it there.
    char forced[16];
    DWORD got = GetEnvironmentVariableA("KV_NET_WAIT", forced, sizeof forced);
    if (got > 0 && got < sizeof forced && !strcmp(forced, "select")) {
        if (notify) KV_INFO("platform", "KV_NET_WAIT=select: a waker is a socket, its wait select");
        notify = nullptr;
    }
    if (shares_sockets) notify = nullptr; // one port a socket, for good: a waker that shares them selects
    HANDLE port = nullptr;
    SOCKET wake = INVALID_SOCKET;
    if (notify) {
        port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1);
        if (!port) return os_fail(err, errno_from_win32(GetLastError()));
    } else {
        wake = wake_socket(err);
        if (wake == INVALID_SOCKET) return false;
    }
    Port* p = mem_push<Port>();
    if (!p) {
        if (port) CloseHandle(port);
        if (wake != INVALID_SOCKET) closesocket(wake);
        return os_fail(err, ENOMEM);
    }
    p->port = port;
    p->notify = notify;
    p->wake = wake;
    read_end = write_end = (i64)(intptr_t)p;
    return true;
}

void NetWaker::close() {
    if (read_end < 0) return;
    Port* p = (Port*)(intptr_t)read_end;
    read_end = write_end = -1;
    if (p->port) CloseHandle(p->port);
    if (p->wake != INVALID_SOCKET) closesocket(p->wake);
    mem_free(p->block);
    mem_free(p);
}

void NetWaker::wake() {
    if (write_end < 0) return;
    Port* p = (Port*)(intptr_t)write_end;
    if (!p->notify) {
        char one = 1;
        send(p->wake, &one, 1, 0); // its buffer full: there are wakes waiting already
        return;
    }
    // One in the port stands for every wake since the wait last took one out.
    if (atomic_exchange(&p->posted, 1u, MO_ACQ_REL) == 0) PostQueuedCompletionStatus(p->port, 0, kPortWakeKey, nullptr);
}

i32 net_wait_many(NetWaitItem* items, u32 count, NetWaker* waker, f64 seconds, bool* woken) {
    BlockingCall blocking("net_wait_many", nullptr);
    return wait_items(items, count, waker, seconds, woken);
}

u8 net_wait(NetSocket& s, bool want_write, NetWaker* waker, f64 seconds) {
    BlockingCall blocking("net_wait", nullptr);
    i64 v = os_handle_value(s.fd, OsKind::Socket);
    if (v >= 0 && (s.closed || (s.ended && !want_write))) return kNetReadable; // no more to come: the next read says so
    if (v < 0) misuse_socket(s, "net_wait");
    // After the peer's end only room is waited for: the end stays readable for good, and
    // would end every wait at once.
    NetWaitItem it;
    it.fd = v >= 0 ? s.fd : Handle{};
    it.want_read = !s.ended;
    it.want_write = want_write;
    bool woken = false;
    wait_items(&it, 1, waker, seconds, &woken);
    return (u8)(it.got | (woken ? kNetWoken : 0));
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
