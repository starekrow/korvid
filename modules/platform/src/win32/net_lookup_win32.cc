// Korvid platform, Windows: the resolver under a deadline, and the machine's interfaces
// (net.h, net slice 1 N5, N8). Windows' lookup is overlapped and can be cancelled
// (GetAddrInfoExW, GetAddrInfoExCancel), so no helper thread is left behind: a caller that
// gives up ends the lookup. Its event is waited on by the thread pool
// (RegisterWaitForSingleObject), whose callback takes the answer and calls the caller's
// done() (net slice 2, N15); whoever of the callback and the caller is last frees it. The interfaces are
// GetAdaptersAddresses', which brings iphlpapi: a system DLL, delay-loaded as ws2_32 is.
//
// A test's resolver (net_lookup_seam) stands where Winsock's would: it runs on the thread
// pool, and since nothing can cancel it, a lookup of it given up on is left behind and
// counted, as POSIX's helper is.
#include "../net_internal.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/os_thread.h"
#include "wide.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <errno.h>
#include <atomic>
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

namespace {
std::atomic<u32>          g_left{0};       // seamed lookups whose caller gave up
std::atomic<NetResolveFn> g_seam{nullptr}; // a test's resolver, or none
} // namespace

void net_lookup_seam(NetResolveFn fn) { g_seam.store(fn); }
u32  net_lookups_left() { return g_left.load(); } // of Winsock's own none is ever left: the lookup is cancelled

struct NetOsLookup {
    OsMutex      lock;
    bool         done = false;      // the answer is in `out`, `err` (under `lock`)
    bool         abandoned = false; // the caller has gone (under `lock`)
    void       (*told)(void* user) = nullptr;
    void*        user = nullptr;
    u16          port = 0;
    NetFamily    only = NetFamily::None;
    OVERLAPPED   ov{};
    HANDLE       wait = nullptr;    // the thread pool's wait on ov.hEvent
    HANDLE       cancel = nullptr;  // GetAddrInfoExCancel's
    PADDRINFOEXW found = nullptr;
    NetResolveFn seam = nullptr;    // a test's resolver in Winsock's place, asked on the thread pool
    char         host[256];         // for the seam
    NetAddrs     out;
    i32          err = 0;
};

namespace {

// The answer out of Winsock's list, which is freed.
void collect(NetOsLookup* l, int r) {
    if (r == 0) {
        for (PADDRINFOEXW p = l->found; p; p = p->ai_next) {
            if (!p->ai_addr || p->ai_addrlen > sizeof(sockaddr_storage)) continue;
            sockaddr_storage ss{};
            memcpy(&ss, p->ai_addr, p->ai_addrlen);
            NetAddr a;
            if (!net_from_sockaddr(ss, &a)) continue;
            if (l->only != NetFamily::None && a.family != l->only) continue;
            a.port = l->port;
            net_addrs_add(&l->out, a);
        }
    }
    if (l->found) FreeAddrInfoExW(l->found);
    l->found = nullptr;
    l->err = r != 0 ? err_from_lookup(r) : l->out.count ? 0 : (i32)Err::NoName;
}

void lookup_free(NetOsLookup* l) {
    if (l->ov.hEvent) CloseHandle(l->ov.hEvent);
    os_mutex_destroy(&l->lock);
    free(l);
}

// The thread pool's, once the lookup's event is set: the answer taken, the caller told, or,
// when the caller has gone, everything freed (the wait unregistered without waiting on
// itself, which a callback may do).
void CALLBACK answered(void* arg, BOOLEAN) {
    NetOsLookup* l = (NetOsLookup*)arg;
    collect(l, GetAddrInfoExOverlappedResult(&l->ov));
    os_mutex_lock(&l->lock);
    l->done = true;
    bool alone = l->abandoned;
    if (!alone && l->told) l->told(l->user);
    os_mutex_unlock(&l->lock);
    if (alone) {
        UnregisterWait(l->wait);
        lookup_free(l);
    }
}

// The thread pool's, for a test's resolver: as long as it takes, then as `answered`.
DWORD CALLBACK seam_asked(void* arg) {
    NetOsLookup* l = (NetOsLookup*)arg;
    NetAddrs found;
    i32 why = l->seam(l->host, l->port, l->only, &found);
    os_mutex_lock(&l->lock);
    l->out = found;
    l->err = why;
    l->done = true;
    bool alone = l->abandoned;
    if (!alone && l->told) l->told(l->user);
    os_mutex_unlock(&l->lock);
    if (alone) {
        lookup_free(l);
        g_left.fetch_sub(1);
    }
    return 0;
}

// The caller's, once done: the pool's wait over (waited for, so the callback has returned).
void finish(NetOsLookup* l) {
    if (l->wait) UnregisterWaitEx(l->wait, INVALID_HANDLE_VALUE);
    l->wait = nullptr;
    lookup_free(l);
}

} // namespace

NetOsLookup* net_os_lookup_start(const char* host, u16 port, NetFamily only, void (*done)(void* user), void* user, i32* err) {
    NetResolveFn seam = g_seam.load();
    if (seam && g_left.load() >= kNetLookupsLeft) { *err = Err::Busy; return nullptr; }
    if (!seam && !winsock_up_for_lookup()) { *err = ENETDOWN; return nullptr; }
    wchar_t wide[260];
    if (!widen(host, wide, 260)) { *err = Err::Invalid; return nullptr; }
    NetOsLookup* l = mem_place<NetOsLookup>(malloc(sizeof(NetOsLookup))); // malloc: a lookup the resolver never answers outlives the engine
    if (!l) { *err = Err::NoMemory; return nullptr; }
    os_mutex_init(&l->lock);
    l->told = done;
    l->user = user;
    l->port = port;
    l->only = only;
    if (seam) {
        l->seam = seam;
        usize n = strlen(host);
        if (n >= sizeof l->host) n = sizeof l->host - 1;
        memcpy(l->host, host, n);
        l->host[n] = 0;
        if (!QueueUserWorkItem(seam_asked, l, WT_EXECUTELONGFUNCTION)) { lookup_free(l); *err = Err::NoMemory; return nullptr; }
        return l;
    }
    l->ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!l->ov.hEvent) { lookup_free(l); *err = Err::NoMemory; return nullptr; }
    ADDRINFOEXW hints{};
    hints.ai_family   = only == NetFamily::V4 ? AF_INET : only == NetFamily::V6 ? AF_INET6 : AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags    = AI_ADDRCONFIG;
    int r = GetAddrInfoExW(wide, nullptr, NS_DNS, nullptr, &hints, &l->found, nullptr, &l->ov, nullptr, &l->cancel);
    if (r != WSA_IO_PENDING) { // answered at once, or refused: there for the first take
        collect(l, r);
        l->done = true;
        return l;
    }
    if (!RegisterWaitForSingleObject(&l->wait, l->ov.hEvent, answered, l, INFINITE, WT_EXECUTEONLYONCE)) {
        // No wait: the lookup is ended and waited out here, so nothing is left running.
        GetAddrInfoExCancel(&l->cancel);
        WaitForSingleObject(l->ov.hEvent, INFINITE);
        if (l->found) FreeAddrInfoExW(l->found);
        l->wait = nullptr;
        lookup_free(l);
        *err = Err::NoMemory;
        return nullptr;
    }
    return l;
}

bool net_os_lookup_take(NetOsLookup* l, NetAddrs* out, i32* err) {
    os_mutex_lock(&l->lock);
    bool done = l->done;
    if (done) { *out = l->out; *err = l->err; }
    os_mutex_unlock(&l->lock);
    if (done) finish(l);
    return done;
}

void net_os_lookup_cancel(NetOsLookup* l) {
    os_mutex_lock(&l->lock);
    if (l->done) { os_mutex_unlock(&l->lock); finish(l); return; }
    l->abandoned = true;
    bool seamed = l->seam != nullptr;
    if (seamed) g_left.fetch_add(1); // nothing ends a test's resolver: left behind until it answers
    HANDLE cancel = l->cancel; // `l` is the callback's to free from the unlock on
    os_mutex_unlock(&l->lock);
    if (!seamed) GetAddrInfoExCancel(&cancel); // the event is set soon: the callback frees it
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
