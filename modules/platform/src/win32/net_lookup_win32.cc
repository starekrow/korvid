// Korvid platform, Windows: the resolver under a deadline, and the machine's interfaces
// (net.h, net slice 1 N5, N8). Windows' lookup is overlapped and can be cancelled
// (GetAddrInfoExW, GetAddrInfoExCancel), so no helper thread is left behind: at the
// deadline the lookup is ended and its memory comes back here. The interfaces are
// GetAdaptersAddresses', which brings iphlpapi: a system DLL, delay-loaded as ws2_32 is.
//
// Written, not built (net slice 1): the first Windows build is where it is first compiled.
#include "../net_internal.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "wide.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "../net_sockaddr.h" // after the socket headers: it is written in their types
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace kv {

namespace {

bool winsock_up_for_lookup() {
    static bool up = false;
    if (!up) {
        WSADATA data;
        up = WSAStartup(MAKEWORD(2, 2), &data) == 0; // counted by Winsock: a second start beside net_win32.cc's is fine
    }
    return up;
}

// Winsock's lookup errors, as Err's names.
i32 err_from_lookup(int code) {
    switch (code) {
    case 0:                    return 0;
    case WSAHOST_NOT_FOUND:    return Err::NoName;
    case WSANO_DATA:           return Err::NoName; // the name exists and has no address of the family
    case WSATRY_AGAIN:         return Err::Again;
    case WSANO_RECOVERY:       return Err::Io;
    case WSA_NOT_ENOUGH_MEMORY: return Err::NoMemory;
    case WSA_E_CANCELLED:      return Err::TimedOut; // cancelled here, at the deadline
    case WSAEAFNOSUPPORT:      return Err::NoName;
    default:                   return Err::Invalid;
    }
}

} // namespace

void net_lookup_seam(NetResolveFn) {} // POSIX's helper thread is what a test's resolver stands behind
u32  net_lookups_left() { return 0; } // none is ever left: the lookup is cancelled

bool net_os_lookup(const char* host, u16 port, NetFamily only, NetAddrs* out, f64 seconds, i32* err) {
    if (!winsock_up_for_lookup()) { *err = ENETDOWN; return false; }
    wchar_t wide[260];
    if (!widen(host, wide, 260)) { *err = Err::Invalid; return false; }
    ADDRINFOEXW hints{};
    hints.ai_family   = only == NetFamily::V4 ? AF_INET : only == NetFamily::V6 ? AF_INET6 : AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags    = AI_ADDRCONFIG;
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) { *err = Err::NoMemory; return false; }
    PADDRINFOEXW found = nullptr;
    HANDLE cancel = nullptr;
    bool timed_out = false;
    int r = GetAddrInfoExW(wide, nullptr, NS_DNS, nullptr, &hints, &found, nullptr, &ov, nullptr, &cancel);
    if (r == WSA_IO_PENDING) {
        DWORD ms = seconds < 0.0 ? INFINITE : (DWORD)(seconds * 1000.0 + 0.999);
        if (WaitForSingleObject(ov.hEvent, ms) == WAIT_TIMEOUT) {
            timed_out = true;
            GetAddrInfoExCancel(&cancel);
            WaitForSingleObject(ov.hEvent, INFINITE); // the cancel completes it: `found` and `ov` are ours again
        }
        r = GetAddrInfoExOverlappedResult(&ov);
    }
    CloseHandle(ov.hEvent);
    if (r == 0 && !timed_out) {
        for (PADDRINFOEXW p = found; p; p = p->ai_next) {
            if (!p->ai_addr || p->ai_addrlen > sizeof(sockaddr_storage)) continue;
            sockaddr_storage ss{};
            memcpy(&ss, p->ai_addr, p->ai_addrlen);
            NetAddr a;
            if (!net_from_sockaddr(ss, &a)) continue;
            if (only != NetFamily::None && a.family != only) continue;
            a.port = port;
            net_addrs_add(out, a);
        }
    }
    if (found) FreeAddrInfoExW(found);
    if (timed_out) { *err = Err::TimedOut; return false; }
    if (r != 0) { *err = err_from_lookup(r); return false; }
    if (!out->count) { *err = Err::NoName; return false; }
    return true;
}

i32 net_interfaces(bool (*fn)(void* user, const NetInterface& i), void* user, i32* err) {
    // The size is asked for, and may grow between the asking and the call: a few tries.
    ULONG size = 16 * 1024;
    IP_ADAPTER_ADDRESSES* list = nullptr;
    ULONG r = ERROR_BUFFER_OVERFLOW;
    for (u32 attempt = 0; attempt < 4 && r == ERROR_BUFFER_OVERFLOW; ++attempt) {
        free(list);
        list = (IP_ADAPTER_ADDRESSES*)malloc(size);
        if (!list) { if (err) *err = Err::NoMemory; return -1; }
        r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, list, &size);
    }
    if (r == ERROR_NO_DATA) { free(list); return 0; }
    if (r != NO_ERROR) { free(list); if (err) *err = Err::Io; return -1; }
    i32 count = 0;
    bool more = true;
    for (IP_ADAPTER_ADDRESSES* a = list; a && more; a = a->Next) {
        for (IP_ADAPTER_UNICAST_ADDRESS* u = a->FirstUnicastAddress; u && more; u = u->Next) {
            NetInterface i;
            if (!u->Address.lpSockaddr || (usize)u->Address.iSockaddrLength > sizeof(sockaddr_storage)) continue;
            sockaddr_storage ss{};
            memcpy(&ss, u->Address.lpSockaddr, (usize)u->Address.iSockaddrLength);
            if (!net_from_sockaddr(ss, &i.addr)) continue;
            i.addr.port = 0;
            if (!narrow(a->FriendlyName, i.name, (int)sizeof i.name)) i.name[0] = 0;
            i.index = i.addr.family == NetFamily::V6 ? a->Ipv6IfIndex : a->IfIndex;
            i.prefix = u->OnLinkPrefixLength;
            i.up = a->OperStatus == IfOperStatusUp;
            i.loopback = a->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
            i.multicast = (a->Flags & IP_ADAPTER_NO_MULTICAST) == 0;
            i.point_to_point = a->IfType == IF_TYPE_PPP || a->IfType == IF_TYPE_TUNNEL;
            if (i.addr.family == NetFamily::V6 && i.addr.is_link_local() && !i.addr.scope) i.addr.scope = i.index;
            if (i.addr.family == NetFamily::V4 && !i.loopback && !i.point_to_point && i.prefix < 31) {
                // Windows lists no broadcast address: it is the network's, with the host's bits set.
                i.broadcast = i.addr;
                for (u32 bit = i.prefix; bit < 32; ++bit) i.broadcast.ip[bit / 8] |= (u8)(0x80u >> (bit % 8));
            }
            ++count;
            more = fn(user, i);
        }
    }
    free(list);
    return count;
}

} // namespace kv
