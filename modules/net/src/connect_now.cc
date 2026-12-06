// Korvid net: connect by name for code that waits (net.h, net slice 2 M4, Decided 4): the
// thread's idna, lookup and race, on the caller's thread, with no queue and no net thread.
// The answer is a NetStream: a blocking stream over a socket and, with TLS (net slice 3),
// the backend's session, stepped on the caller's thread with the socket's own blocking calls.
#include "net_internal.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/time.h"
#include <new>
#include <string.h>

namespace kv {

// A blocking stream's TLS. Its own context, made at the connect and freed at the close: no
// cache shared across threads, and nothing alive at exit (net slice 3 M4's Status).
struct NetStreamTls {
    const NetTlsBackend* b;
    NetTlsConfig* cfg;     // what the context was made from: it lives as long
    void*  ctx;
    void*  session;
    u8     cin[kNetTlsBuf];
    u8     cout[kNetTlsBuf];
    u32    cin_len, cout_len;
    bool   sock_end, up, ended, shut_sent;
    i32    error;
    NetConnInfo info;
    // A backend that owns the connection (net slice 5): no socket, the session the whole
    // connection, and `ev` set at each of its wakes, which this thread waits on.
    bool    owned;
    bool    ev_made;
    OsEvent ev;
};

namespace {

f64 left_of(f64 deadline) { return deadline < 0.0 ? -1.0 : (deadline - time_now() > 0.0 ? deadline - time_now() : 0.0); }

bool tls_err(i32 e) { return e >= Err::NoTls && e <= Err::TlsTruncated; }

// An owned session's wake, on the backend's thread.
void twin_wake(void* user) { os_event_set((OsEvent*)user); }

// Until the owned session wakes this thread or the deadline comes. False once it has come.
bool owned_wait(NetStreamTls& t, f64 deadline) {
    if (deadline >= 0.0 && time_now() >= deadline) return false;
    os_event_wait(&t.ev, deadline < 0.0 ? 1.0 : left_of(deadline)); // no deadline: looked at again each second
    return true;
}

// One step of the filter: what it took of `cin` and of `pout`, what it gave to `pin` and to
// `cout`, and the flags. The error that ends the stream, or 0.
i32 tls_step(NetStreamTls& t, u8* pin, u32 pin_cap, u32* got, const u8* pout, u32 pout_len, u32* used, bool shut) {
    NetTlsIo io;
    io.cin = t.cin;
    io.cin_len = t.cin_len;
    io.cout = t.cout + t.cout_len;
    io.cout_cap = t.owned ? 0 : kNetTlsBuf - t.cout_len; // an owner sends its own
    io.pin = pin;
    io.pin_cap = pin_cap;
    io.pout = pout;
    io.pout_len = pout_len;
    io.sock_end = t.sock_end;
    io.shut = shut && t.up && !t.shut_sent;
    u32 flags = 0;
    i32 err = t.b->step(t.session, io, &flags);
    if (io.cin_used) { memmove(t.cin, t.cin + io.cin_used, t.cin_len - io.cin_used); t.cin_len -= io.cin_used; }
    t.cout_len += io.cout_made;
    if (got) *got = io.pin_made;
    if (used) *used = io.pout_used;
    if (flags & kNetTlsUp) t.up = true;
    if (flags & kNetTlsShutSent) t.shut_sent = true;
    if (flags & kNetTlsPeerEnd) t.ended = true;
    return err;
}

// `cout` to the socket, all of it, by the deadline.
i32 tls_flush(NetStreamTls& t, NetSocket& sock, f64 deadline) {
    if (!t.cout_len) return 0;
    if (!sock.write_now(t.cout, t.cout_len, left_of(deadline)))
        return sock.error ? sock.error : (sock.is_open() ? (i32)Err::TimedOut : (i32)Err::Reset);
    t.cout_len = 0;
    return 0;
}

// The socket's bytes into `cin`, waiting until the deadline. 1 some, 0 the time ran out, or
// -1 with the end said (`sock_end`) or *err.
i32 tls_fill(NetStreamTls& t, NetSocket& sock, f64 deadline, i32* err) {
    if (t.sock_end || t.cin_len == kNetTlsBuf) return t.sock_end ? -1 : 1;
    i32 n = sock.read(t.cin + t.cin_len, kNetTlsBuf - t.cin_len, left_of(deadline));
    if (n > 0) { t.cin_len += (u32)n; return 1; }
    if (n == 0) return 0;
    if (sock.error) { *err = sock.error; return -1; }
    t.sock_end = true;
    return -1;
}

void tls_free(NetStreamTls* t) {
    if (!t) return;
    if (t->session) t->b->end(t->session); // no wake after it: `ev` may go
    if (t->ev_made) os_event_destroy(&t->ev);
    if (t->ctx && t->b->context_free) t->b->context_free(t->ctx);
    net_tls_config_free(t->cfg);
    t->~NetStreamTls();
    mem_free(t);
}

// The handshake on the caller's thread. 0, or the error.
i32 tls_handshake(NetStream& s, f64 deadline) {
    NetStreamTls& t = *s.tls;
    f64 t0 = time_now();
    for (; t.owned;) { // the backend connects and shakes hands on its own threads; this one waits
        i32 err = tls_step(t, nullptr, 0, nullptr, nullptr, 0, nullptr, false);
        if (err) return err;
        if (t.up) break;
        if (!owned_wait(t, deadline)) return Err::TimedOut;
    }
    for (; !t.owned;) {
        i32 err = tls_step(t, nullptr, 0, nullptr, nullptr, 0, nullptr, false);
        if (i32 e = tls_flush(t, s.sock, deadline); e && !err) err = e;
        if (err) return err;
        if (t.up) break;
        if (t.sock_end) return Err::TlsProtocol;
        i32 r = tls_fill(t, s.sock, deadline, &err);
        if (r == 0) return Err::TimedOut;
        if (err) return err;
    }
    t.info.handshake_seconds = time_now() - t0;
    if (t.b->info) t.b->info(t.session, &t.info);
    return 0;
}

} // namespace

bool NetStream::is_open() const {
    if (tls && tls->owned) return !tls->error;
    return sock.is_open() && !(tls && tls->error);
}
NetAddr NetStream::peer() const { return tls && tls->owned ? tls->info.peer : sock.peer; }
NetAddr NetStream::local() const { return tls && tls->owned ? tls->info.local : sock.local; }
bool NetStream::ended() const { return tls ? tls->ended : sock.ended; }
i32  NetStream::error() const { return tls && tls->error ? tls->error : sock.error; }

i32 NetStream::read(void* buf, u32 cap, f64 seconds) {
    if (!tls) return sock.read(buf, cap, seconds);
    NetStreamTls& t = *tls;
    if (t.error || t.ended) return -1;
    f64 deadline = seconds < 0.0 ? -1.0 : time_now() + seconds;
    for (; t.owned;) {
        u32 got = 0;
        i32 err = tls_step(t, (u8*)buf, cap, &got, nullptr, 0, nullptr, false);
        if (got) { if (err) t.error = err; return (i32)got; }
        if (err) { t.error = err; return -1; }
        if (t.ended) return -1;
        if (!owned_wait(t, deadline)) return 0;
    }
    for (;;) {
        u32 got = 0;
        i32 err = tls_step(t, (u8*)buf, cap, &got, nullptr, 0, nullptr, false);
        if (i32 e = tls_flush(t, sock, deadline); e && !err) err = e; // what the step answered (a key update's)
        if (got) { if (err) t.error = err; return (i32)got; } // the error after what came before it
        if (err) { t.error = err; return -1; }
        if (t.ended) return -1;
        i32 r = tls_fill(t, sock, deadline, &err);
        if (err) { t.error = err; return -1; }
        if (r == 0) return 0;
    }
}

bool NetStream::write_now(const void* data, u32 size, f64 seconds) {
    if (!tls) return sock.write_now(data, size, seconds);
    NetStreamTls& t = *tls;
    if (t.error || t.shut_sent) return false;
    f64 deadline = seconds < 0.0 ? -1.0 : time_now() + seconds;
    u32 at = 0;
    while (t.owned && at < size) { // handed to the backend as it takes it
        u32 used = 0;
        i32 err = tls_step(t, nullptr, 0, nullptr, (const u8*)data + at, size - at, &used, false);
        at += used;
        if (err) { t.error = err; return false; }
        if (!used && !owned_wait(t, deadline)) { t.error = Err::TimedOut; return false; }
    }
    for (u32 round = 0; !t.owned && (at < size || t.cout_len); ++round) {
        u32 used = 0;
        i32 err = tls_step(t, nullptr, 0, nullptr, (const u8*)data + at, size - at, &used, false);
        at += used;
        if (i32 e = tls_flush(t, sock, deadline); e && !err) err = e;
        if (err) { t.error = err; return false; }
        if (!used && !t.cout_len && at < size && round > 64) { t.error = Err::Io; return false; } // a filter that takes nothing
    }
    return true;
}

bool NetStream::shut_write(f64 seconds) {
    if (!tls) return sock.shut_write(seconds);
    NetStreamTls& t = *tls;
    if (t.error) return false;
    f64 deadline = seconds < 0.0 ? -1.0 : time_now() + seconds;
    while (t.owned && !t.shut_sent) { // the close handed to the backend, which shuts the connection after it
        i32 err = tls_step(t, nullptr, 0, nullptr, nullptr, 0, nullptr, true);
        if (err) { t.error = err; return false; }
        if (!t.shut_sent && !owned_wait(t, deadline)) return false;
    }
    if (t.owned) return true;
    for (u32 round = 0; !t.shut_sent && round < 8; ++round) {
        i32 err = tls_step(t, nullptr, 0, nullptr, nullptr, 0, nullptr, true);
        if (i32 e = tls_flush(t, sock, deadline); e && !err) err = e;
        if (err) { t.error = err; return false; }
    }
    return t.shut_sent && sock.shut_write(left_of(deadline));
}

void NetStream::close() {
    if (tls) {
        if (tls->owned && tls->up && !tls->shut_sent && !tls->error)
            tls_step(*tls, nullptr, 0, nullptr, nullptr, 0, nullptr, true); // the close queued; the backend's end lets it go
        else if (tls->up && !tls->shut_sent && !tls->error && sock.is_open()) {
            tls_step(*tls, nullptr, 0, nullptr, nullptr, 0, nullptr, true);
            if (tls->cout_len) sock.write_now(tls->cout, tls->cout_len, 0.0); // what the kernel takes now
        }
        tls_free(tls);
        tls = nullptr;
    }
    sock.close();
    sock.out.free();
}

void NetStream::conn_info(NetConnInfo* out) const {
    *out = tls ? tls->info : NetConnInfo{};
    if (tls && tls->owned) return; // the backend's info has the addresses
    out->peer = sock.peer;
    out->local = sock.local;
}

namespace {

// With a backend that owns the connection (net slice 5): its own connection to each address
// in the race's order, one at a time, until one is made; the handshake inside `deadline`.
bool connect_owned(const char* host, u16 port, PathBuf& ascii, const NetAddrs& found, NetStream* out, f64 deadline, f64 t0, i32* err,
                   const NetTls* tls, const NetTlsBackend* b) {
    NetTlsConfig* cfg = net_tls_copy(tls, false);
    if (!cfg) { if (err) *err = Err::NoMemory; return false; }
    void* tmem = mem_alloc(sizeof(NetStreamTls));
    if (!tmem) {
        KV_ERROR("net", "connect to %s:%u: no memory for its TLS", host, port);
        net_tls_config_free(cfg);
        if (err) *err = Err::NoMemory;
        return false;
    }
    NetStreamTls* t = new (tmem) NetStreamTls{};
    t->b = b;
    t->cfg = cfg;
    t->owned = true;
    os_event_init(&t->ev);
    t->ev_made = true;
    out->tls = t;
    NetAddr literal;
    bool by_address = net_addr_parse(host, &literal);
    const char* name = cfg->tls.server_name ? cfg->tls.server_name : (by_address ? nullptr : ascii.c_str());
    i32 e = 0;
    if (!(t->ctx = b->context(cfg->tls, false, &e))) {
        if (!e) e = Err::NoTls;
    } else {
        NetRace order; // the addresses in the race's order, which is all of it that is used
        order.begin(found, time_now(), nullptr);
        e = Err::Io;
        for (u32 i = 0; i < order.count; ++i) {
            if (t->session) { b->end(t->session); t->session = nullptr; }
            t->up = t->ended = t->shut_sent = false;
            t->error = 0;
            if (!(t->session = b->open(t->ctx, name, order.addrs[i], true, NetTlsWake{twin_wake, &t->ev}, &e))) {
                if (!e) e = Err::NoTls;
                break;
            }
            if (name) format(t->info.server_name, sizeof t->info.server_name, "%s", name);
            e = tls_handshake(*out, deadline);
            if (!e || tls_err(e) || e == Err::TimedOut) break; // the next address only for a connection not made
        }
    }
    if (e) {
        KV_INFO("net", "connect to %s:%u: TLS: %s (after %.2f s)", host, port, os_error_text(e), time_now() - t0);
        out->close();
        if (err) *err = e;
        return false;
    }
    return true;
}

} // namespace

bool net_connect_now(const char* host, u16 port, NetStream* out, f64 seconds, i32* err, const NetTls* tls, u8 deny) {
    out->close();
    if (!host || !*host) { if (err) *err = Err::Invalid; return false; }
    f64 t0 = time_now();
    f64 deadline = seconds >= 0.0 ? t0 + seconds : -1.0;
    auto left = [&]() { return deadline < 0.0 ? -1.0 : (deadline - time_now() > 0.0 ? deadline - time_now() : 0.0); };
    PathBuf ascii;
    i32 why = 0;
    if (!net_name_ascii(host, ascii, &why)) { if (err) *err = why; return false; }
    NetAddrs found;
    if (!net_lookup_now(ascii.c_str(), port, &found, left(), NetFamily::None, &why)) {
        KV_INFO("net", "connect to %s:%u: the lookup: %s", host, port, os_error_text(why));
        ascii.free();
        if (err) *err = why;
        return false;
    }
    if (!net_deny_filter(found, deny, host, port)) {
        ascii.free();
        if (err) *err = Err::Denied;
        return false;
    }
    if (const NetTlsBackend* b = net_tls_backend(); b && b->owns && (tls || net_tls_every_connection())) {
        bool ok = connect_owned(host, port, ascii, found, out, deadline, t0, err, tls, b);
        ascii.free();
        return ok;
    }
    NetRace race;
    race.begin(found, time_now(), nullptr);
    Array<NetWaitItem> items;
    u32 won = 0;
    i32 r = 0;
    for (;;) {
        f64 now = time_now();
        r = race.step(now, &won);
        if (r) break;
        if (deadline >= 0.0 && now >= deadline) break;
        items.clear();
        race.items(items);
        f64 until = race.next_time();
        if (deadline >= 0.0 && (until < 0.0 || deadline < until)) until = deadline;
        net_wait_many(items.data, items.len, nullptr, until < 0.0 ? -1.0 : (until - now > 0.0 ? until - now : 0.0));
    }
    items.free();
    if (r == 1) {
        out->sock = race.socks[won];
        race.socks[won] = NetSocket{};
        race.close_all();
        // TLS: its own context, the session, the handshake, all inside `seconds`.
        // A null copy is no TLS only when none was asked for: refused, it would be a
        // plaintext stream where TLS was wanted.
        NetTlsConfig* cfg = net_tls_copy(tls, false);
        i32 e = 0;
        void* tmem = cfg ? mem_alloc(sizeof(NetStreamTls)) : nullptr;
        if ((tls || net_tls_every_connection()) && !tmem) {
            KV_ERROR("net", "connect to %s:%u: no memory for its TLS", host, port);
            net_tls_config_free(cfg);
            cfg = nullptr;
            e = Err::NoMemory;
        }
        if (cfg) {
            const NetTlsBackend* b = net_tls_backend();
            NetStreamTls* t = new (tmem) NetStreamTls{};
            t->b = b;
            t->cfg = cfg;
            out->tls = t;
            NetAddr literal;
            bool by_address = net_addr_parse(host, &literal);
            const char* name = cfg->tls.server_name ? cfg->tls.server_name : (by_address ? nullptr : ascii.c_str());
            if (!b) {
                KV_INFO("net", "connect to %s:%u: TLS asked for, and no TLS backend is installed: name net_tls in the program's modules", host, port);
                e = Err::NoTls;
            } else if (!(t->ctx = b->context(cfg->tls, false, &e))) {
                if (!e) e = Err::NoTls;
            } else if (!(t->session = b->begin(t->ctx, name, out->sock.peer, false, &e))) {
                if (!e) e = Err::NoTls;
            } else {
                if (name) format(t->info.server_name, sizeof t->info.server_name, "%s", name);
                e = tls_handshake(*out, deadline);
            }
            if (e) KV_INFO("net", "connect to %s:%u: TLS handshake: %s (after %.2f s)", host, port, os_error_text(e), time_now() - t0);
        }
        ascii.free();
        if (e) {
            out->close();
            if (err) *err = e;
            return false;
        }
        return true;
    }
    char tried[600];
    race.describe(tried, sizeof tried);
    i32 e = r == -1 ? race.last_error() : (i32)Err::TimedOut;
    KV_INFO("net", "connect to %s:%u: %s (%s; after %.2f s)", host, port, os_error_text(e), tried, time_now() - t0);
    race.close_all();
    ascii.free();
    if (err) *err = e;
    return false;
}

} // namespace kv
