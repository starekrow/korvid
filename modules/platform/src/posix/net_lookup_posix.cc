// Korvid platform, POSIX: the resolver under a deadline, and the machine's interfaces
// (net.h, net slice 1 N5, N8).
//
// getaddrinfo blocks for as long as the resolver likes and cannot be stopped. So it runs on
// a helper thread, which calls the caller's done() when it has the answer (net slice 2,
// N15: the net thread does not wait, and net_lookup_now waits on done()). A caller that
// gives up leaves: the helper finishes whenever the resolver lets it, and frees what the
// two shared. Helpers left behind are counted, and past kNetLookupsLeft no more are started.
#include "../net_internal.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/time.h"
#include <atomic>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include "../net_sockaddr.h" // after the socket headers: it is written in their types

namespace kv {

namespace {

std::atomic<u32>          g_left{0};          // helpers whose caller gave up
std::atomic<NetResolveFn> g_seam{nullptr};    // a test's resolver, or none

} // namespace

// What the caller and its helper share. Whoever is last to need it frees it: the caller
// when it takes the answer, the helper when the caller had gone.
struct NetOsLookup {
    OsMutex   lock;
    bool      done = false;      // the helper has its answer (under `lock`)
    bool      abandoned = false; // the caller has gone (under `lock`)
    void    (*told)(void* user) = nullptr; // called under `lock` once done, unless abandoned
    void*     user = nullptr;
    char      host[256];
    u16       port = 0;
    NetFamily only = NetFamily::None;
    NetAddrs  out;
    i32       err = 0;
};

namespace {

using Lookup = NetOsLookup;

void lookup_free(Lookup* l) {
    os_mutex_destroy(&l->lock);
    free(l);
}

// getaddrinfo's own numbers, as Err's names.
i32 err_from_eai(int code) {
    switch (code) {
    case 0:            return 0;
    case EAI_NONAME:   return Err::NoName;
#if defined(EAI_NODATA) && EAI_NODATA != EAI_NONAME
    case EAI_NODATA:   return Err::NoName; // the name exists and has no address
#endif
#if defined(EAI_ADDRFAMILY)
    case EAI_ADDRFAMILY: return Err::NoName; // none of the family asked for
#endif
    case EAI_AGAIN:    return Err::Again;
    case EAI_MEMORY:   return Err::NoMemory;
    case EAI_SYSTEM:   return errno ? errno : (i32)Err::Io;
    case EAI_FAIL:     return Err::Io;     // the resolver failed, and says trying again will not help
    default:           return Err::Invalid; // a family, flag or service it refuses: this file's mistake
    }
}

i32 resolve(const char* host, u16 port, NetFamily only, NetAddrs* out) {
    if (NetResolveFn seam = g_seam.load()) return seam(host, port, only, out);
    addrinfo hints{};
    hints.ai_family   = only == NetFamily::V4 ? AF_INET : only == NetFamily::V6 ? AF_INET6 : AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;   // one answer an address, not one for each kind of socket
    hints.ai_flags    = AI_ADDRCONFIG; // no family the machine has no address of
    addrinfo* found = nullptr;
    int r = getaddrinfo(host, nullptr, &hints, &found);
    if (r != 0) return err_from_eai(r);
    for (addrinfo* p = found; p; p = p->ai_next) {
        if (!p->ai_addr || p->ai_addrlen > sizeof(sockaddr_storage)) continue;
        sockaddr_storage ss{};
        memcpy(&ss, p->ai_addr, p->ai_addrlen);
        NetAddr a;
        if (!net_from_sockaddr(ss, &a)) continue;
        if (only != NetFamily::None && a.family != only) continue; // a v4-mapped answer to a question about IPv6
        a.port = port;
        net_addrs_add(out, a);
    }
    freeaddrinfo(found);
    return out->count ? 0 : (i32)Err::NoName;
}

void* helper_main(void* arg) {
    os_thread_name("lookup"); // started by pthread_create, detached, which OsThread cannot say
    Lookup* l = (Lookup*)arg;
    NetAddrs found;
    i32 why = resolve(l->host, l->port, l->only, &found); // as long as the resolver takes
    os_mutex_lock(&l->lock);
    l->out = found;
    l->err = why;
    l->done = true;
    bool alone = l->abandoned;
    // Under the lock, so a cancel that returned has seen to it that this is not called.
    if (!alone && l->told) l->told(l->user);
    os_mutex_unlock(&l->lock);
    if (alone) { // nobody is waiting: what was shared is this thread's to free
        lookup_free(l);
        g_left.fetch_sub(1);
    }
    return nullptr;
}

u8 prefix_of(const sockaddr* mask) {
    if (!mask) return 0;
    const u8* bytes = nullptr;
    u32 n = 0;
    if (mask->sa_family == AF_INET) { bytes = (const u8*)&((const sockaddr_in*)mask)->sin_addr; n = 4; }
    else if (mask->sa_family == AF_INET6) { bytes = (const u8*)&((const sockaddr_in6*)mask)->sin6_addr; n = 16; }
    u8 bits = 0;
    for (u32 i = 0; i < n; ++i) for (u8 b = bytes[i]; b & 0x80; b = (u8)(b << 1)) ++bits;
    return bits;
}

bool from_sockaddr(const sockaddr* sa, NetAddr* out) {
    *out = NetAddr{};
    if (!sa || (sa->sa_family != AF_INET && sa->sa_family != AF_INET6)) return false;
    sockaddr_storage ss{};
    memcpy(&ss, sa, sa->sa_family == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6));
    return net_from_sockaddr(ss, out);
}

} // namespace

void net_lookup_seam(NetResolveFn fn) { g_seam.store(fn); }
u32  net_lookups_left() { return g_left.load(); }

NetOsLookup* net_os_lookup_start(const char* host, u16 port, NetFamily only, void (*done)(void* user), void* user, i32* err) {
    if (g_left.load() >= kNetLookupsLeft) {
        KV_WARN("net", "lookup of '%s': %u lookups before it are still waiting on a resolver that has not answered; not starting another",
                host, kNetLookupsLeft);
        *err = Err::Busy;
        return nullptr;
    }
    Lookup* l = mem_place<Lookup>(malloc(sizeof(Lookup))); // malloc: a lookup the resolver never answers outlives the engine
    if (!l) { *err = Err::NoMemory; return nullptr; }
    os_mutex_init(&l->lock);
    usize n = strlen(host);
    if (n >= sizeof l->host) n = sizeof l->host - 1;
    memcpy(l->host, host, n);
    l->host[n] = 0;
    l->port = port;
    l->only = only;
    l->told = done;
    l->user = user;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED); // nobody joins it: it may outlive its caller
    pthread_t thread;
    int made = pthread_create(&thread, &attr, helper_main, l);
    pthread_attr_destroy(&attr);
    if (made != 0) { lookup_free(l); *err = made; return nullptr; }
    return l;
}

bool net_os_lookup_take(NetOsLookup* l, NetAddrs* out, i32* err) {
    os_mutex_lock(&l->lock);
    if (!l->done) { os_mutex_unlock(&l->lock); return false; }
    *out = l->out;
    *err = l->err;
    os_mutex_unlock(&l->lock);
    lookup_free(l); // the helper touches nothing of it after its unlock
    return true;
}

void net_os_lookup_cancel(NetOsLookup* l) {
    os_mutex_lock(&l->lock);
    if (l->done) { os_mutex_unlock(&l->lock); lookup_free(l); return; }
    l->abandoned = true; // the helper frees it, and says nothing, when the resolver lets it go
    g_left.fetch_add(1);
    os_mutex_unlock(&l->lock);
}

i32 net_interfaces(bool (*fn)(void* user, const NetInterface& i), void* user, i32* err) {
    ifaddrs* list = nullptr;
    if (getifaddrs(&list) != 0) { if (err) *err = errno; return -1; }
    i32 count = 0;
    for (ifaddrs* p = list; p; p = p->ifa_next) {
        NetInterface i;
        if (!p->ifa_name || !from_sockaddr(p->ifa_addr, &i.addr)) continue; // a link-layer entry, or one with no address
        usize n = strlen(p->ifa_name);
        if (n >= sizeof i.name) n = sizeof i.name - 1;
        memcpy(i.name, p->ifa_name, n);
        i.index = if_nametoindex(p->ifa_name);
        i.prefix = prefix_of(p->ifa_netmask);
        i.up = (p->ifa_flags & IFF_UP) != 0;
        i.loopback = (p->ifa_flags & IFF_LOOPBACK) != 0;
        i.multicast = (p->ifa_flags & IFF_MULTICAST) != 0;
        i.point_to_point = (p->ifa_flags & IFF_POINTOPOINT) != 0;
        if (i.addr.family == NetFamily::V6 && i.addr.is_link_local() && !i.addr.scope) i.addr.scope = i.index;
        if (i.addr.family == NetFamily::V4 && (p->ifa_flags & IFF_BROADCAST)) from_sockaddr(p->ifa_broadaddr, &i.broadcast);
        ++count;
        if (!fn(user, i)) break;
    }
    freeifaddrs(list);
    return count;
}

} // namespace kv
