// Korvid platform: a name's addresses (net.h, net slice 1 N5): what is answered without a
// resolver (a literal, localhost), what is refused before one is asked (a name that is not
// ASCII, an address written wrongly), and then the OS's lookup, under a deadline, in
// posix/net_lookup_posix.cc and win32/net_lookup_win32.cc. And an interface's index by its
// name, asked of net_interfaces.
#include "net_internal.h"
#include "blocking.h"
#include "os_err.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/time.h"
#include "korvid/core/os_error.h"
#include <string.h>

namespace kv {

namespace {

constexpr usize kNameMax = 253; // DNS's longest name, as text

char lower(char ch) { return ch >= 'A' && ch <= 'Z' ? (char)(ch - 'A' + 'a') : ch; }

// `name` (n bytes) ends with `tail`, without regard to ASCII case.
bool ends_with(const char* name, usize n, const char* tail) {
    usize t = strlen(tail);
    if (n < t) return false;
    for (usize i = 0; i < t; ++i) if (lower(name[n - t + i]) != tail[i]) return false;
    return true;
}

// localhost, or anything under it (RFC 6761): never asked of a resolver.
bool is_localhost(const char* name, usize n) {
    if (n && name[n - 1] == '.') --n; // the root's dot
    return (n == 9 && ends_with(name, n, "localhost")) || ends_with(name, n, ".localhost");
}

// What DNS holds: letters, digits, hyphens and dots.
bool is_dns_ascii(const char* name, usize n) {
    for (usize i = 0; i < n; ++i) {
        char ch = name[i];
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.';
        if (!ok) return false;
    }
    return true;
}

// The last part is a number, decimal or 0x hex: `1.2.3`, `0x7f.1`, `10`. Not a name: an
// IPv4 address written a way net_addr_parse refuses, which inet_aton, and so some
// resolvers, would read as an address nobody meant (1.2.3 is 1.2.0.3).
bool ends_in_number(const char* name, usize n) {
    if (n && name[n - 1] == '.') --n;
    usize start = n;
    while (start > 0 && name[start - 1] != '.') --start;
    if (start == n) return false;
    if (n - start > 2 && name[start] == '0' && lower(name[start + 1]) == 'x') {
        for (usize i = start + 2; i < n; ++i) {
            char ch = lower(name[i]);
            if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
        }
        return true;
    }
    for (usize i = start; i < n; ++i) if (name[i] < '0' || name[i] > '9') return false;
    return true;
}

bool wanted(NetFamily only, NetFamily f) { return only == NetFamily::None || only == f; }

} // namespace

void net_addrs_add(NetAddrs* out, const NetAddr& a) {
    for (u32 i = 0; i < out->count; ++i) if (net_addr_equal(out->at[i], a)) return;
    if (out->count == KV_COUNTOF(out->at)) { out->more = true; return; }
    out->at[out->count++] = a;
}

namespace {

enum class Checked : u8 { Refused, Answered, Resolver };

// What is answered or refused before a resolver is asked: a literal, localhost, a name DNS
// cannot hold. Answered fills *out; Refused sets *err (and logs).
Checked check(const char* host, u16 port, NetFamily only, NetAddrs* out, i32* err) {
    *out = NetAddrs{};
    if (!host || !*host) { os_fail(err, Err::Invalid); return Checked::Refused; }
    usize n = strlen(host);

    // A literal address: parsed, never looked up. One that carries its own port is not a
    // host: two parses with different default ports agree only when the text has one.
    NetAddr a, b;
    if (net_addr_parse(host, &a, 0) && net_addr_parse(host, &b, 1)) {
        if (a.port == b.port) {
            KV_WARN("net", "lookup of '%s': a host is a name or an address, without a port (the port is the call's)", host);
            os_fail(err, Err::Invalid);
            return Checked::Refused;
        }
        if (!wanted(only, a.family)) { os_fail(err, Err::NoName); return Checked::Refused; } // an address, of the other family
        a.port = port;
        net_addrs_add(out, a);
        return Checked::Answered;
    }
    if (n > kNameMax + 1 || (n == kNameMax + 1 && host[n - 1] != '.')) {
        KV_WARN("net", "lookup of a name of %u bytes: DNS holds %u at most", (u32)n, (u32)kNameMax);
        os_fail(err, Err::Invalid);
        return Checked::Refused;
    }
    if (!is_dns_ascii(host, n)) {
        KV_WARN("net", "lookup of '%s': a name here is ASCII letters, digits, hyphens and dots, as DNS holds it; "
                "idna_from_utf8 (module idna) turns a name as people write it into that", host);
        os_fail(err, Err::Invalid);
        return Checked::Refused;
    }
    if (ends_in_number(host, n)) {
        KV_WARN("net", "lookup of '%s': not a name, and not an address as net_addr_parse reads one (four dotted decimal parts, or IPv6)", host);
        os_fail(err, Err::Invalid);
        return Checked::Refused;
    }
    if (is_localhost(host, n)) {
        if (wanted(only, NetFamily::V4)) net_addrs_add(out, net_addr_loopback(NetFamily::V4, port));
        if (wanted(only, NetFamily::V6)) net_addrs_add(out, net_addr_loopback(NetFamily::V6, port));
        return Checked::Answered;
    }
    return Checked::Resolver;
}

// net_lookup_now's wait: the helper's done() says so under the waiter's own lock, and the
// waiter takes the job outside it (the helper holds the job's lock while it calls).
struct Waiter {
    OsMutex lock;
    OsCond  answered;
    bool    told = false;
};

void waiter_done(void* user) {
    Waiter& w = *(Waiter*)user;
    os_mutex_lock(&w.lock);
    w.told = true;
    os_cond_signal(&w.answered);
    os_mutex_unlock(&w.lock);
}

} // namespace

struct NetLookupJob {
    bool         ready; // answered before a resolver was asked
    NetAddrs     out;
    NetOsLookup* os;
};

NetLookupJob* net_lookup_start(const char* host, u16 port, NetFamily only, void (*done)(void* user), void* user, i32* err) {
    NetAddrs answer;
    i32 why = 0;
    Checked k = check(host, port, only, &answer, &why);
    if (k == Checked::Refused) { os_fail(err, why); return nullptr; }
    NetLookupJob* job = (NetLookupJob*)mem_alloc(sizeof(NetLookupJob));
    if (!job) { os_fail(err, Err::NoMemory); return nullptr; }
    *job = NetLookupJob{};
    if (k == Checked::Answered) { job->ready = true; job->out = answer; return job; }
    job->os = net_os_lookup_start(host, port, only, done, user, &why);
    if (!job->os) { mem_free(job); os_fail(err, why ? why : (i32)Err::Io); return nullptr; }
    return job;
}

bool net_lookup_take(NetLookupJob* job, NetAddrs* out, i32* err) {
    *out = NetAddrs{};
    if (job->ready) { *out = job->out; mem_free(job); return true; }
    i32 why = 0;
    if (!net_os_lookup_take(job->os, out, &why)) return false;
    mem_free(job);
    if (why) { *out = NetAddrs{}; os_fail(err, why); }
    return true;
}

void net_lookup_cancel(NetLookupJob* job) {
    if (!job) return;
    if (job->os) net_os_lookup_cancel(job->os);
    mem_free(job);
}

bool net_lookup_now(const char* host, u16 port, NetAddrs* out, f64 seconds, NetFamily only, i32* err) {
    *out = NetAddrs{};
    Waiter w;
    os_mutex_init(&w.lock);
    os_cond_init(&w.answered);
    i32 why = 0;
    NetLookupJob* job = nullptr;
    {
        // The check first, as before: a literal or a refusal is not a blocking call.
        NetAddrs answer;
        Checked k = check(host, port, only, &answer, &why);
        if (k != Checked::Resolver) {
            os_cond_destroy(&w.answered);
            os_mutex_destroy(&w.lock);
            if (k == Checked::Refused) return os_fail(err, why);
            *out = answer;
            return true;
        }
    }
    BlockingCall blocking("net_lookup_now", host);
    job = net_lookup_start(host, port, only, waiter_done, &w, &why);
    bool ok = false;
    if (job) {
        f64 deadline = seconds >= 0.0 ? time_now() + seconds : -1.0;
        for (;;) {
            if (net_lookup_take(job, out, &why)) { job = nullptr; ok = why == 0; break; }
            os_mutex_lock(&w.lock);
            bool late = false;
            while (!w.told) {
                if (deadline < 0.0) { os_cond_wait(&w.answered, &w.lock); continue; }
                f64 left = deadline - time_now();
                if (left <= 0.0) { late = true; break; }
                os_cond_timed_wait(&w.answered, &w.lock, left);
            }
            w.told = false;
            os_mutex_unlock(&w.lock);
            if (late) {
                if (net_lookup_take(job, out, &why)) { job = nullptr; ok = why == 0; break; } // it came at the last moment
                net_lookup_cancel(job); // done() is not called after this: the waiter may go
                job = nullptr;
                why = Err::TimedOut;
                break;
            }
        }
    }
    os_cond_destroy(&w.answered);
    os_mutex_destroy(&w.lock);
    if (ok) return true;
    *out = NetAddrs{};
    return os_fail(err, why ? why : (i32)Err::NoName);
}

u32 net_scope_index(const char* name) {
    struct Find { const char* name; u32 index; } find = {name, 0};
    net_interfaces([](void* user, const NetInterface& i) {
        Find& f = *(Find*)user;
        if (strcmp(i.name, f.name) != 0) return true;
        f.index = i.index;
        return false;
    }, &find);
    return find.index;
}

} // namespace kv
