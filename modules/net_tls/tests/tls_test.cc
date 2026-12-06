// net_tls with OpenSSL (net slice 3, M2 and M3: T2, T5 to T8): our client and our listener
// over loopback, with the certificates of tests/data (make-certs.sh). The handshake and its
// info, bytes both ways, each end's close; the name checked against a host name and against
// an address; each certificate that must fail failing by its own name; SystemAnd, pins,
// mutual TLS and ALPN; what a context refuses. The library missing first, before anything loads it. Each on the thread and
// Inline. KV_NET_LIVE=1 adds example.com:443 with the system's roots.
#include "korvid/net_tls/module.h"
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid_abi/core/kv_handle.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/sha256.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "korvid/core/os_thread.h"
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include <unistd.h> // _exit; stdlib.h has it on Windows
#endif

namespace {

using namespace kv;

// The version a handshake here comes to: TLS 1.3, or 1.2 where SChannel is told to stop at it
// (KV_NET_TLS13=0, Windows 10's path tested on 11: Decided 8).
bool tls12_only() {
    const char* v = getenv("KV_NET_TLS13");
    return v && v[0] == '0' && net_tls_os() && !strcmp(net_tls_os()->name, "schannel");
}
u16 tls_want() { return tls12_only() ? 0x0303 : 0x0304; }
const char* tls_words() { return tls12_only() ? "1.2" : "1.3"; }

// A watchdog: where the main thread is, and when it last moved. A run that stops moving for
// 20 s says where it stopped and what the net threads were doing, and exits: a hang with
// nothing to attach to (ptrace is closed on the development machine) still says its piece.
const char* g_where = "start";
u64         g_case = 0;
u64         g_moved = 0;     // atomic: bumped at each mark
IoQueue*    g_queue = nullptr;
u32         g_watch_stop = 0; // atomic
void mark(const char* where, u64 n = 0) { g_where = where; g_case = n; atomic_add_fetch(&g_moved, (u64)1, MO_RELAXED); }

void watchdog(void*) {
    u64 last = 0;
    f64 since = time_now();
    while (!atomic_load(&g_watch_stop, MO_ACQUIRE)) {
        time_sleep(0.25);
        u64 now_moved = atomic_load(&g_moved, MO_RELAXED);
        if (now_moved != last) { last = now_moved; since = time_now(); continue; }
        if (time_now() - since < 20.0) continue;
        KV_ERROR("test", "WATCHDOG: no progress for 20 s at \"%s\" (case %llu)", g_where, (unsigned long long)g_case);
        NetStats st;
        if (g_queue && net_stats(*g_queue, &st))
            KV_ERROR("test", "WATCHDOG: net thread %s, %llu passes, %llu sleeps, %llu main wakes; handshake thread %s, %llu passes; %llu open, %llu handshakes, %llu failed; queue pending %u",
                     st.thread ? "running" : "not started", (unsigned long long)st.passes, (unsigned long long)st.sleeps, (unsigned long long)st.main_wakes,
                     st.handshake_thread ? "running" : "not started", (unsigned long long)st.hs_passes, (unsigned long long)st.conns_open,
                     (unsigned long long)st.handshakes, (unsigned long long)st.handshakes_failed, g_queue->pending());
        _exit(3);
    }
}

// A file of tests/data, whole.
struct Data {
    IoBytes b;
    explicit Data(const char* name) {
        char rel[128], path[1200];
        format(rel, sizeof rel, "modules/net_tls/tests/data/%s", name);
        test_source_path(path, sizeof path, rel);
        if (!io_read_file(path, &b)) KV_ERROR("test", "no %s", path);
    }
    ~Data() { b.free(); }
    Span<const u8> span() const { return Span<const u8>((const u8*)b.data, (u32)b.size); }
};

struct Env {
    TestCtx&    c;
    IoQueue     q;
    const char* name;
};

bool wait_for(IoQueue& q, Handle h, IoCompletion* out, f64 seconds = 5.0) {
    f64 end = time_now() + seconds;
    while (q.is_pending(h) && time_now() < end) { q.pump(); time_sleep(0.0002); }
    return q.take(h, out);
}

bool next_for(IoQueue& q, const void* owner, IoCompletion* out, f64 seconds = 5.0) {
    f64 end = time_now() + seconds;
    for (;;) {
        q.pump();
        if (q.completions(owner).len) {
            *out = q.completions(owner)[0];
            q.reap(out->request);
            return true;
        }
        if (time_now() >= end) return false;
        time_sleep(0.0002);
    }
}

void pump_for(IoQueue& q, f64 seconds) {
    f64 end = time_now() + seconds;
    while (time_now() < end) { q.pump(); time_sleep(0.0005); }
}

// A TLS listener on loopback with the identity in `p12`: its handle and info.
Handle listen_tls(Env& e, const char* p12, const void* owner, NetListenerInfo* info, u32 limit = 256 * 1024) {
    Data id(p12);
    NetTls tls;
    tls.identity.pkcs12 = id.span();
    tls.identity.password = "korvid-test";
    NetListenRequest r;
    r.tls = &tls;
    r.owner = owner;
    r.in_limit = r.out_limit = limit;
    IoCompletion done;
    Handle h = net_listen(e.q, r);
    if (!wait_for(e.q, h, &done) || done.status != IoStatus::Done) {
        KV_ERROR("test", "%s: listen with %s: %s", e.name, p12, os_error_text(done.error));
        return Handle{};
    }
    net_listener_info(e.q, done.made, info);
    return done.made;
}

// A connect with `tls`, by `host` (a name or a literal), to its end: the completion.
IoCompletion connect_tls(Env& e, const char* host, u16 port, const NetTls& tls, u32 limit = 256 * 1024) {
    NetConnectRequest r;
    r.host = host;
    r.port = port;
    r.tls = &tls;
    r.seconds = 5.0;
    r.in_limit = r.out_limit = limit;
    IoCompletion done{};
    if (!wait_for(e.q, net_connect(e.q, r), &done)) done.status = IoStatus::Failed;
    return done;
}

u32 read_n(IoQueue& q, Handle s, u8* out, u32 n, f64 seconds = 5.0, bool* end = nullptr) {
    u32 got = 0;
    f64 until = time_now() + seconds;
    if (end) *end = false;
    while (got < n && time_now() < until) {
        q.pump();
        i32 k = q.read(s, out + got, n - got);
        if (k > 0) { got += (u32)k; continue; }
        if (k < 0) { if (end) *end = true; break; }
        time_sleep(0.0002);
    }
    return got;
}

// Network.framework's TLS has no half-close: a shut is held and goes with the close (the
// backend logs it once), so on Apple the cases that shut one way and go on the other close
// instead.
#if defined(__APPLE__)
constexpr bool kHalfClose = false;
#else
constexpr bool kHalfClose = true;
#endif

bool reads_end(IoQueue& q, Handle s, f64 seconds = 5.0) {
    u8 b;
    bool end = false;
    return read_n(q, s, &b, 1, seconds, &end) == 0 && end;
}

u8 pattern(u64 at) { return (u8)((at * 131) ^ (at >> 9) ^ 0x3c); }

// The roots a test's client gives: the test root. On Windows the intermediate beside it, as
// an intermediate (it is not self-signed: no trust of its own): a listener there sends the
// chain Windows' own stores build, never the PKCS#12's, so server-chain.p12's listener sends
// its leaf alone and the client completes the chain itself.
struct TestRoots {
    Data  root{"root.pem"};
#if defined(_WIN32)
    Data  inter{"inter.pem"};
    u8*   both = nullptr;
    u32   len = 0;
    TestRoots() {
        len = (u32)(root.b.size + inter.b.size);
        both = (u8*)mem_alloc(len);
        KV_TEST_HAVE(both);
        memcpy(both, root.b.data, root.b.size);
        memcpy(both + root.b.size, inter.b.data, inter.b.size);
    }
    ~TestRoots() { mem_free(both); }
    Span<const u8> span() const { return Span<const u8>(both, len); }
#else
    Span<const u8> span() const { return root.span(); }
#endif
};

// The trust a test's client has: the test root alone.
struct OnlyRoot {
    TestRoots root;
    NetTls    tls;
    OnlyRoot() { tls.trust = NetTrust::Only; tls.roots = root.span(); }
};

// Our client and our listener, by a name and by each address: the handshake, its info,
// 1 MB each way at once through 16 KiB queues, each end's close.
void both_ends(Env& e) {
    TestCtx& c = e.c;
    int owner = 0;
    NetListenerInfo li;
    Handle l = listen_tls(e, "server.p12", &owner, &li, 16 * 1024);
    KV_CHECK(c, !l.is_null());
    OnlyRoot trust;
    const char* hosts[] = {"localhost", "127.0.0.1", "::1"};
    for (const char* host : hosts) {
        IoCompletion done = connect_tls(e, host, li.port, trust.tls, 16 * 1024), arrived;
        KV_CHECK(c, done.status == IoStatus::Done);
        if (done.status != IoStatus::Done) { KV_ERROR("test", "%s: %s: %s", e.name, host, os_error_text(done.error)); continue; }
        KV_CHECK(c, next_for(e.q, &owner, &arrived) && arrived.status == IoStatus::Done);
        Handle a = done.made, b = arrived.made;
        NetConnInfo ci, si;
        KV_CHECK(c, net_conn_info(e.q, a, &ci) && ci.tls_version == tls_want() && !strncmp(ci.cipher, "TLS_", 4));
        u8 zero[32] = {};
        KV_CHECK(c, memcmp(ci.peer_sha256, zero, 32) != 0);
        KV_CHECK(c, net_conn_info(e.q, b, &si) && si.tls_version == tls_want() && !memcmp(si.peer_sha256, zero, 32)); // no client certificate
        KV_CHECK(c, !strcmp(ci.server_name, strcmp(host, "localhost") ? "" : "localhost"));
        char desc[200];
        kv_handle_describe(a.bits, desc, sizeof desc);
        char tls_said[16];
        format(tls_said, sizeof tls_said, "net tls%s ", tls_words());
        KV_CHECK(c, strstr(desc, tls_said) != nullptr);
        KV_INFO("test", "%s: %s: %s %s, the handshake %.1f ms", e.name, host, desc, ci.cipher, ci.handshake_seconds * 1000.0);

        const u32 total = 1 << 20;
        u8* got_a = (u8*)mem_alloc(total);
        KV_TEST_HAVE(got_a);
        u8* got_b = (u8*)mem_alloc(total);
        KV_TEST_HAVE(got_b);
        u32 sent_a = 0, sent_b = 0, recv_a = 0, recv_b = 0;
        f64 until = time_now() + 20.0;
        u8 chunk[3001];
        while ((recv_a < total || recv_b < total) && time_now() < until) {
            e.q.pump();
            if (sent_a < total) {
                u32 n = total - sent_a < sizeof chunk ? total - sent_a : (u32)sizeof chunk, room = e.q.room(a);
                if (n > room) n = room;
                for (u32 i = 0; i < n; ++i) chunk[i] = pattern(sent_a + i);
                if (n && e.q.write(a, chunk, n)) sent_a += n;
            }
            if (sent_b < total) {
                u32 n = total - sent_b < 999 ? total - sent_b : 999u, room = e.q.room(b);
                if (n > room) n = room;
                for (u32 i = 0; i < n; ++i) chunk[i] = pattern(sent_b + i + 5);
                if (n && e.q.write(b, chunk, n)) sent_b += n;
            }
            i32 k = e.q.read(b, got_b + recv_b, total - recv_b);
            if (k > 0) recv_b += (u32)k;
            k = e.q.read(a, got_a + recv_a, total - recv_a);
            if (k > 0) recv_a += (u32)k;
        }
        bool good = recv_a == total && recv_b == total;
        for (u32 i = 0; good && i < total; ++i) good = got_b[i] == pattern(i) && got_a[i] == pattern(i + 5);
        KV_CHECK(c, good);
        if (!good) KV_ERROR("test", "%s: %s: a got %u, b got %u of %u", e.name, host, recv_a, recv_b, total);
        IoStreamInfo ia;
        KV_CHECK(c, e.q.stream_info(a, &ia) && ia.in_high <= 16 * 1024 && ia.out_high <= 16 * 1024);
        mem_free(got_a);
        mem_free(got_b);

#if defined(__ANDROID__)
        e.q.shut_write(a); // close_notify: b's end
        KV_CHECK(c, reads_end(e.q, b));
        // Not on Android: Conscrypt's engine answers a peer's close with its own, so a close
        // ends both ways (docs/design/net.md, TLS). a reads that end in order; b's answer
        // has nobody to read it, Err::Pipe.
        KV_CHECK(c, e.q.write(b, "late", 4));
        KV_CHECK(c, reads_end(e.q, a));
        IoStreamInfo bi{};
        f64 wait_until = time_now() + 2.0;
        while (e.q.stream_info(b, &bi) && !bi.error && time_now() < wait_until) { e.q.pump(); time_sleep(0.0005); }
        KV_CHECK(c, bi.error == Err::Pipe);
        e.q.close(b);
#else
        if (kHalfClose) {
            e.q.shut_write(a); // close_notify: b's end, and b still answers
            KV_CHECK(c, reads_end(e.q, b));
        }
        KV_CHECK(c, e.q.write(b, "late", 4));
        u8 four[4];
        KV_CHECK(c, read_n(e.q, a, four, 4) == 4 && !memcmp(four, "late", 4));
        e.q.close(b); // what is queued, then close_notify: a's end, and no error
        KV_CHECK(c, reads_end(e.q, a));
#endif
        IoStreamInfo after;
        KV_CHECK(c, e.q.stream_info(a, &after) && after.error == 0);
        e.q.close(a);
    }
    net_close_listener(e.q, l);
}

// Through the intermediate, and with an RSA key: both verify against the root alone. A
// server_name of the caller's: SNI and the check are that name, not the address's.
void other_servers(Env& e) {
    TestCtx& c = e.c;
    OnlyRoot trust;
    const char* ok[] = {"server-chain.p12", "server-rsa.p12"};
    for (const char* p12 : ok) {
        int owner = 0;
        NetListenerInfo li;
        Handle l = listen_tls(e, p12, &owner, &li);
        IoCompletion done = connect_tls(e, "localhost", li.port, trust.tls), arrived;
        KV_CHECK(c, done.status == IoStatus::Done);
        if (done.status != IoStatus::Done) KV_ERROR("test", "%s: %s: %s", e.name, p12, os_error_text(done.error));
        else {
            KV_CHECK(c, next_for(e.q, &owner, &arrived) && arrived.status == IoStatus::Done);
            e.q.close(done.made);
            e.q.close(arrived.made);
        }
        net_close_listener(e.q, l);
    }
    int owner = 0;
    NetListenerInfo li;
    Handle l = listen_tls(e, "other-name.p12", &owner, &li);
    NetTls named = trust.tls;
    named.server_name = "other.test";
    IoCompletion done = connect_tls(e, "127.0.0.1", li.port, named), arrived;
    KV_CHECK(c, done.status == IoStatus::Done);
    NetConnInfo ci;
    KV_CHECK(c, done.status == IoStatus::Done && net_conn_info(e.q, done.made, &ci) && !strcmp(ci.server_name, "other.test"));
    if (done.status == IoStatus::Done) {
        KV_CHECK(c, next_for(e.q, &owner, &arrived));
        e.q.close(done.made);
        e.q.close(arrived.made);
    }
    net_close_listener(e.q, l);
}

// Each certificate that must fail, failing by its name; the listener counts each, and
// nothing reaches its owner.
void failures(Env& e) {
    TestCtx& c = e.c;
    OnlyRoot trust;
    Data root2("root2.pem");
    NetTls wrong_root;
    wrong_root.trust = NetTrust::Only;
    wrong_root.roots = root2.span();
    NetTls system; // the test root is in no system's store
    struct Case { const char* p12; const char* host; const NetTls* tls; i32 want; } cases[] = {
        {"expired.p12", "localhost", &trust.tls, Err::TlsExpired},
        {"future.p12", "localhost", &trust.tls, Err::TlsExpired},
        {"other-name.p12", "localhost", &trust.tls, Err::TlsName},
        {"other-name.p12", "127.0.0.1", &trust.tls, Err::TlsName},
        {"self.p12", "localhost", &trust.tls, Err::TlsUntrusted},
        {"server.p12", "localhost", &wrong_root, Err::TlsUntrusted},
        {"server.p12", "localhost", &system, Err::TlsUntrusted},
    };
    for (const Case& k : cases) {
        int owner = 0;
        NetListenerInfo li;
        Handle l = listen_tls(e, k.p12, &owner, &li);
        IoCompletion done = connect_tls(e, k.host, li.port, *k.tls), x;
        KV_CHECK(c, done.status == IoStatus::Failed && done.error == k.want);
        if (done.error != k.want)
            KV_ERROR("test", "%s: %s at %s: %s, wanted %s", e.name, k.p12, k.host, os_error_name(done.error), os_error_name(k.want));
        pump_for(e.q, 0.05);
        net_listener_info(e.q, l, &li);
        if (tls12_only()) {
            // SChannel's client has the server's certificate in TLS 1.2 only once its handshake
            // is done, the listener's too: the listener accepted, and the client's alert ends
            // that stream.
            KV_CHECK(c, li.handshakes_failed == 0 && li.accepted == 1 && next_for(e.q, &owner, &x, 0.5) && x.status == IoStatus::Done);
            if (x.status == IoStatus::Done) {
                u8 b;
                bool end = false;
                read_n(e.q, x.made, &b, 1, 2.0, &end);
                KV_CHECK(c, end);
                e.q.close(x.made);
            }
        } else {
            KV_CHECK(c, li.handshakes_failed == 1 && li.accepted == 0 && !next_for(e.q, &owner, &x, 0.05));
        }
        net_close_listener(e.q, l);
    }

    // Not TLS at either end: a plain client sending something else, and a TLS client to a
    // listener that answers in plain text.
    int owner = 0;
    NetListenerInfo li;
    Handle l = listen_tls(e, "server.p12", &owner, &li);
    NetSocket plain;
    i32 err = 0;
    KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V4, li.port), &plain, 2.0, &err) && plain.write_now("GET / HTTP/1.1\r\n\r\n", 18, 2.0));
    pump_for(e.q, 0.1);
    net_listener_info(e.q, l, &li);
    KV_CHECK(c, li.handshakes_failed == 1);
    u8 b[64];
    KV_CHECK(c, plain.read(b, sizeof b, 2.0) != 0); // an alert, or the end: never a stream
    plain.close();
    net_close_listener(e.q, l);

    NetListener text;
    KV_CHECK(c, text.open(net_addr_loopback(NetFamily::V4, 0), &err));
    NetConnectRequest r;
    r.to = net_addr_loopback(NetFamily::V4, text.port);
    r.tls = &trust.tls;
    Handle h = net_connect(e.q, r);
    NetSocket in;
    f64 until = time_now() + 2.0;
    while (!in.is_open() && time_now() < until) {
        e.q.pump();
        Handle fd = text.accept(nullptr);
        if (os_handle_open(fd)) in.adopt(fd);
    }
    KV_CHECK(c, in.is_open() && in.write_now("HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n", 47, 2.0));
    IoCompletion done;
    KV_CHECK(c, wait_for(e.q, h, &done) && done.status == IoStatus::Failed && done.error == Err::TlsProtocol);
    in.close();
    text.close();
}

// A pin from tests/data/pins.txt by its name, into `out` (32 bytes).
bool pin_of(const char* name, u8* out) {
    Data pins("pins.txt");
    const char* t = (const char*)pins.b.data;
    usize len = pins.b.size;
    for (usize at = 0; at < len;) {
        usize end = at;
        while (end < len && t[end] != '\n') ++end;
        const char* line = t + at;
        usize n = end - at;
        at = end + 1;
        if (n < 66 || line[0] == '#') continue;
        usize name_len = n - 66;
        if (strlen(name) != name_len || memcmp(line + 66, name, name_len) != 0) continue;
        for (u32 i = 0; i < 32; ++i) {
            auto nib = [](char ch) { return ch <= '9' ? ch - '0' : ch - 'a' + 10; };
            out[i] = (u8)(nib(line[2 * i]) << 4 | nib(line[2 * i + 1]));
        }
        return true;
    }
    return false;
}

// A connection made, and its arrival taken: both closed. False if it did not complete.
bool made_and_closed(Env& e, IoCompletion& done, const void* owner) {
    if (done.status != IoStatus::Done) return false;
    IoCompletion arrived;
    if (next_for(e.q, owner, &arrived, 1.0) && !arrived.made.is_null()) e.q.close(arrived.made);
    e.q.close(done.made);
    return true;
}

// Milestone 3: SystemAnd, pins, a client's identity and a listener that requires one, ALPN.
void trust_and_identity(Env& e) {
    TestCtx& c = e.c;
    Data root("root.pem"), root2("root2.pem");
    int owner = 0;
    NetListenerInfo li;
    Handle l = listen_tls(e, "server-chain.p12", &owner, &li);

    // SystemAnd: the system's roots and the test's. Without the test's, the system's alone.
    TestRoots test_roots;
    NetTls and_root;
    and_root.trust = NetTrust::SystemAnd;
    and_root.roots = test_roots.span();
    IoCompletion done = connect_tls(e, "localhost", li.port, and_root);
    KV_CHECK(c, made_and_closed(e, done, &owner));
    NetTls and_nothing;
    and_nothing.trust = NetTrust::SystemAnd;
    KV_CHECK(c, connect_tls(e, "localhost", li.port, and_nothing).error == Err::TlsUntrusted);

    // Pins: the leaf's, the intermediate's, the root's each pass; another key's fails TlsPin,
    // a narrowing of a chain that verified, never a trust of its own.
    u8 pin[32 * 2];
    const char* good[] = {"server-chain", "inter", "root"};
    for (const char* name : good) {
        KV_CHECK(c, pin_of(name, pin));
        OnlyRoot trust;
        trust.tls.pins = Span<const u8>(pin, 32);
        done = connect_tls(e, "localhost", li.port, trust.tls);
        KV_CHECK(c, made_and_closed(e, done, &owner));
        if (done.status != IoStatus::Done) KV_ERROR("test", "%s: the pin of %s: %s", e.name, name, os_error_name(done.error));
    }
    {
        OnlyRoot trust;
        KV_CHECK(c, pin_of("root2", pin) && pin_of("server", pin + 32)); // neither in this chain
        trust.tls.pins = Span<const u8>(pin, 64);
        KV_CHECK(c, connect_tls(e, "localhost", li.port, trust.tls).error == Err::TlsPin);
        KV_CHECK(c, pin_of("inter", pin + 32)); // one of two is enough
        done = connect_tls(e, "localhost", li.port, trust.tls);
        KV_CHECK(c, made_and_closed(e, done, &owner));
        IoCompletion x;
        while (next_for(e.q, &owner, &x, 0.1)) if (!x.made.is_null()) e.q.close(x.made); // the pinned-out one's arrival
    }
    net_close_listener(e.q, l);

    // A listener that requires a client's certificate under the test root.
    Data server_id("server.p12"), client_id("client.p12"), other_id("client-other.p12");
    NetTls mutual;
    mutual.identity.pkcs12 = server_id.span();
    mutual.identity.password = "korvid-test";
    mutual.roots = root.span();
    mutual.require_peer = true;
    mutual.alpn = "kv/2,kv/1";
    NetListenRequest lr;
    lr.tls = &mutual;
    lr.owner = &owner;
    IoCompletion ld;
    KV_CHECK(c, wait_for(e.q, net_listen(e.q, lr), &ld) && ld.status == IoStatus::Done);
    net_listener_info(e.q, ld.made, &li);
    u16 port = li.port;

    // With the client's identity: up both ways, each end with the other's certificate's hash,
    // ALPN the listener's first that the client offers.
    OnlyRoot as_client;
    as_client.tls.identity.pkcs12 = client_id.span();
    as_client.tls.identity.password = "korvid-test";
    as_client.tls.alpn = "kv/1,kv/2";
    done = connect_tls(e, "localhost", port, as_client.tls);
    KV_CHECK(c, done.status == IoStatus::Done);
    IoCompletion arrived;
    if (done.status == IoStatus::Done && next_for(e.q, &owner, &arrived)) {
        NetConnInfo ci, si;
        u8 zero[32] = {};
        KV_CHECK(c, net_conn_info(e.q, done.made, &ci) && net_conn_info(e.q, arrived.made, &si));
        KV_CHECK(c, memcmp(si.peer_sha256, zero, 32) != 0 && memcmp(ci.peer_sha256, si.peer_sha256, 32) != 0);
        KV_CHECK(c, !strcmp(ci.alpn, "kv/2") && !strcmp(si.alpn, "kv/2"));
        KV_CHECK(c, e.q.write(done.made, "hi", 2));
        u8 two[2];
        KV_CHECK(c, read_n(e.q, arrived.made, two, 2) == 2 && !memcmp(two, "hi", 2));
        e.q.close(arrived.made);
        e.q.close(done.made);
    } else KV_ERROR("test", "%s: mutual: %s", e.name, os_error_name(done.error));
    as_client.tls.alpn = "kv/1";
    done = connect_tls(e, "localhost", port, as_client.tls);
    NetConnInfo ci;
    KV_CHECK(c, done.status == IoStatus::Done && net_conn_info(e.q, done.made, &ci) && !strcmp(ci.alpn, "kv/1"));
    made_and_closed(e, done, &owner);
    as_client.tls.alpn = nullptr; // no ALPN offered: taken, none agreed
    done = connect_tls(e, "localhost", port, as_client.tls);
    KV_CHECK(c, done.status == IoStatus::Done && net_conn_info(e.q, done.made, &ci) && ci.alpn[0] == 0);
    made_and_closed(e, done, &owner);
    as_client.tls.alpn = "x/9"; // only what the listener does not take: refused
    KV_CHECK(c, connect_tls(e, "localhost", port, as_client.tls).error == Err::TlsProtocol);

    // Without an identity, and with one under the other root: refused by the listener. In TLS
    // 1.3 the client's handshake ends before the listener judges its certificate, so the
    // refusal may come at the stream, after the connect: TlsIdentity either way.
    OnlyRoot no_id;
    OnlyRoot wrong_id;
    wrong_id.tls.identity.pkcs12 = other_id.span();
    wrong_id.tls.identity.password = "korvid-test";
    const NetTls* refused[] = {&no_id.tls, &wrong_id.tls};
    u64 failed_before = 0;
    net_listener_info(e.q, ld.made, &li);
    failed_before = li.handshakes_failed;
    for (const NetTls* t : refused) {
        done = connect_tls(e, "localhost", port, *t);
        i32 err = done.error;
        if (done.status == IoStatus::Done) {
            u8 b;
            bool end = false;
            read_n(e.q, done.made, &b, 1, 2.0, &end);
            IoStreamInfo si;
            err = end && e.q.stream_info(done.made, &si) ? si.error : 0;
            e.q.close(done.made);
        }
        KV_CHECK(c, err == Err::TlsIdentity);
        if (err != Err::TlsIdentity) KV_ERROR("test", "%s: a refused client: %s", e.name, os_error_name(err));
    }
    pump_for(e.q, 0.05);
    net_listener_info(e.q, ld.made, &li);
    IoCompletion x;
    KV_CHECK(c, li.handshakes_failed == failed_before + 2 && !next_for(e.q, &owner, &x, 0.05));
    net_close_listener(e.q, ld.made);
}

// A TLS listener whose every connection is echoed by splice(c, c) once taken: tend() takes
// what arrived and splices it.
struct Echo {
    Handle l;
    u16    port = 0;
    int    owner = 0;
    u32    taken = 0;
    Handle last;        // the last stream it took, for a report
    bool start(Env& e, const char* p12 = "server.p12") {
        NetListenerInfo li;
        l = listen_tls(e, p12, &owner, &li);
        port = li.port;
        return !l.is_null();
    }
    void tend(Env& e) {
        e.q.pump();
        while (e.q.completions(&owner).len) {
            IoCompletion k = e.q.completions(&owner)[0];
            e.q.reap(k.request);
            if (k.made.is_null() || k.status != IoStatus::Done) continue; // a splice's end
            IoSpliceRequest sp;
            sp.from = sp.to = k.made;
            sp.owner = &owner;
            if (!e.q.splice(sp).is_null()) { ++taken; last = k.made; }
            else KV_ERROR("test", "%s: the echo's splice was refused", e.name);
        }
    }
};

// Writes `total` bytes of the pattern from `a` while reading them back, the echo tended:
// true when every byte came back as sent.
bool round_trip(Env& e, Echo* echo, Handle a, u32 total, f64 seconds = 20.0) {
    u8 chunk[4001], back[8192];
    u32 sent = 0, got = 0;
    bool same = true;
    f64 until = time_now() + seconds;
    while (got < total && time_now() < until) {
        if (echo) echo->tend(e);
        else e.q.pump();
        if (sent < total) {
            u32 n = total - sent < sizeof chunk ? total - sent : (u32)sizeof chunk, room = e.q.room(a);
            if (n > room) n = room;
            for (u32 i = 0; i < n; ++i) chunk[i] = pattern(sent + i);
            if (n && e.q.write(a, chunk, n)) sent += n;
        }
        i32 k = e.q.read(a, back, sizeof back);
        for (i32 i = 0; i < k; ++i) same = same && back[i] == pattern(got + (u32)i);
        if (k > 0) got += (u32)k;
        if (k < 0) break;
        if (k == 0) time_sleep(0.0001);
    }
    if (got != total || !same) KV_ERROR("test", "%s: round trip: %u of %u back, %s", e.name, got, total, same ? "the same" : "different");
    return got == total && same;
}

// splice between a TLS stream and a plain one, both ways (T12): a terminator (TLS from the
// client, plain to an echo behind it) and an originator (plain from the client, TLS to an
// echo behind it). 1 MB through each, every byte checked, and the ends carried through.
void splice_both_ways(Env& e) {
    TestCtx& c = e.c;
    OnlyRoot trust;
    // Terminator: client -TLS-> listener | splice | plain -> echo peer.
    {
        int owner = 0;
        NetListenerInfo li;
        Handle l = listen_tls(e, "server.p12", &owner, &li);
        NetListenRequest pr; // the plain echo: a listener whose arrivals echo themselves
        int plain_owner = 0;
        pr.owner = &plain_owner;
        IoCompletion pd;
        KV_CHECK(c, wait_for(e.q, net_listen(e.q, pr), &pd) && pd.status == IoStatus::Done);
        NetListenerInfo pi;
        net_listener_info(e.q, pd.made, &pi);
        IoCompletion done = connect_tls(e, "localhost", li.port, trust.tls), arrived, plain_arrived, bd;
        KV_CHECK(c, done.status == IoStatus::Done && next_for(e.q, &owner, &arrived));
        NetConnectRequest br;
        br.to = net_addr_loopback(NetFamily::V4, pi.port);
        KV_CHECK(c, wait_for(e.q, net_connect(e.q, br), &bd) && bd.status == IoStatus::Done);
        KV_CHECK(c, next_for(e.q, &plain_owner, &plain_arrived));
        IoSpliceRequest echo, there, back;
        echo.from = echo.to = plain_arrived.made;
        there.from = arrived.made; there.to = bd.made;
        back.from = bd.made; back.to = arrived.made;
        Handle h1 = e.q.splice(echo), h2 = e.q.splice(there), h3 = e.q.splice(back);
        KV_CHECK(c, !h1.is_null() && !h2.is_null() && !h3.is_null());
        KV_CHECK(c, round_trip(e, nullptr, done.made, 1 << 20));
        if (kHalfClose) {
            e.q.shut_write(done.made); // carried through: TLS's close, the plain end, the echo's, TLS's back
            KV_CHECK(c, reads_end(e.q, done.made));
        } else {
            e.q.close(done.made); // TLS's close carried through all the same: the splices end
            done.made = Handle{};
        }
        IoCompletion x;
        KV_CHECK(c, wait_for(e.q, h2, &x) && x.status == IoStatus::Done && x.written == (1u << 20));
        KV_CHECK(c, wait_for(e.q, h3, &x) && x.status == IoStatus::Done && x.written == (1u << 20));
        Handle all[] = {done.made, arrived.made, bd.made, plain_arrived.made};
        for (Handle h : all) if (!h.is_null()) e.q.close(h);
        pump_for(e.q, 0.02);
        while (next_for(e.q, &plain_owner, &x, 0.05)) {}
        net_close_listener(e.q, l);
        net_close_listener(e.q, pd.made);
    }
    // Originator: client -plain-> listener | splice | TLS -> echo.
    {
        Echo echo;
        KV_CHECK(c, echo.start(e));
        NetListenRequest pr;
        int plain_owner = 0;
        pr.owner = &plain_owner;
        IoCompletion pd, dd, xd;
        KV_CHECK(c, wait_for(e.q, net_listen(e.q, pr), &pd) && pd.status == IoStatus::Done);
        NetListenerInfo pi;
        net_listener_info(e.q, pd.made, &pi);
        NetConnectRequest dr;
        dr.to = net_addr_loopback(NetFamily::V6, pi.port);
        KV_CHECK(c, wait_for(e.q, net_connect(e.q, dr), &dd) && dd.status == IoStatus::Done);
        KV_CHECK(c, next_for(e.q, &plain_owner, &xd));
        NetConnectRequest yr;
        yr.host = "localhost";
        yr.port = echo.port;
        yr.tls = &trust.tls;
        IoCompletion yd;
        Handle yh = net_connect(e.q, yr);
        f64 until = time_now() + 5.0;
        while (e.q.is_pending(yh) && time_now() < until) { echo.tend(e); time_sleep(0.0002); }
        KV_CHECK(c, e.q.take(yh, &yd) && yd.status == IoStatus::Done);
        IoSpliceRequest there, back;
        there.from = xd.made; there.to = yd.made;
        back.from = yd.made; back.to = xd.made;
        Handle h2 = e.q.splice(there), h3 = e.q.splice(back);
        KV_CHECK(c, !h2.is_null() && !h3.is_null());
        KV_CHECK(c, round_trip(e, &echo, dd.made, 1 << 20));
        NetConnInfo yi;
        KV_CHECK(c, net_conn_info(e.q, yd.made, &yi) && yi.tls_version == tls_want() && echo.taken == 1);
        if (kHalfClose) { // the plain end carried to TLS's close, the echo's back (Apple's waits for a close)
            e.q.shut_write(dd.made);
            until = time_now() + 5.0;
            bool end = false;
            while (!end && time_now() < until) { echo.tend(e); u8 b; end = e.q.read(dd.made, &b, 1) < 0; time_sleep(0.0002); }
            KV_CHECK(c, end);
        }
        Handle all[] = {dd.made, xd.made, yd.made};
        for (Handle h : all) e.q.close(h);
        echo.tend(e);
        net_close_listener(e.q, echo.l);
        net_close_listener(e.q, pd.made);
    }
}

// A TLS echo by splice(c, c), many rounds of 16 KB at once: sending the echo also reads and
// decrypts what came meanwhile, into the splice's own source; a run that stopped there left
// it unmoved for good (found in M5's hunt for a rare hang). Each round trip has a deadline.
void echo_round_trips(Env& e) {
    TestCtx& c = e.c;
    Echo echo;
    KV_CHECK(c, echo.start(e));
    OnlyRoot trust;
    NetConnectRequest r;
    r.host = "localhost";
    r.port = echo.port;
    r.tls = &trust.tls;
    Handle h = net_connect(e.q, r);
    f64 until = time_now() + 5.0;
    while (e.q.is_pending(h) && time_now() < until) { echo.tend(e); time_sleep(0.0002); }
    IoCompletion done;
    KV_CHECK(c, e.q.take(h, &done) && done.status == IoStatus::Done);
    if (done.status != IoStatus::Done) return;
    // Rounds of 16 KB written at once, several records arriving while the echo sends.
    static u8 msg[16384], back[16384];
    u32 trips = 0;
    const u32 kTrips = 600;
    for (; trips < kTrips; ++trips) {
        for (u32 i = 0; i < sizeof msg; ++i) msg[i] = pattern(trips * 7 + i);
        until = time_now() + 2.0;
        u32 put = 0, got = 0;
        while (got < sizeof back && time_now() < until) {
            echo.tend(e);
            if (put < sizeof msg) {
                u32 n = sizeof msg - put, room = e.q.room(done.made);
                if (n > room) n = room;
                if (n && e.q.write(done.made, msg + put, n)) put += n;
            }
            i32 k = e.q.read(done.made, back + got, sizeof back - got);
            if (k < 0) break;
            got += (u32)k;
        }
        if (got != sizeof back || memcmp(back, msg, sizeof msg) != 0) {
            KV_ERROR("test", "%s: echo round %u: %u of %u back", e.name, trips, got, (u32)sizeof back);
            break;
        }
    }
    KV_CHECK(c, trips == kTrips);
    e.q.close(done.made);
    echo.tend(e);
    net_close_listener(e.q, echo.l);
    pump_for(e.q, 0.05);
}

// The blocking twin (T5): net_connect_now with `tls`, its handshake on this thread, its
// records through the backend on every read and write. Only with the thread: the listener's
// handshake is the net thread's while this one waits.
void twin(Env& e) {
    TestCtx& c = e.c;
    Echo echo;
    KV_CHECK(c, echo.start(e));
    OnlyRoot trust;
    NetStream s;
    i32 err = 0;
    KV_CHECK(c, net_connect_now("localhost", echo.port, &s, 5.0, &err, &trust.tls));
    NetConnInfo info;
    s.conn_info(&info);
    KV_CHECK(c, s.tls && info.tls_version == tls_want() && !strcmp(info.server_name, "localhost") && info.handshake_seconds > 0.0);
    u8 out[16384], in[16384];
    bool same = true;
    // 1,000 rounds: the twin writes from this thread while the net thread runs the echo's
    // splice, so records land mid-send; a splice that stopped there was M5's rare hang.
    for (u32 round = 0; round < 1000 && same; ++round) {
        for (u32 i = 0; i < sizeof out; ++i) out[i] = pattern(round * sizeof out + i);
        u32 off = 0;
        KV_CHECK(c, s.write_now(out, sizeof out, 5.0));
        f64 give_up = time_now() + 10.0;
        while (off < sizeof in && time_now() < give_up) {
            echo.tend(e);
            i32 k = s.read(in + off, sizeof in - off, 0.002);
            if (k < 0) break;
            off += (u32)k;
        }
        if (off < sizeof in) {
            NetListenerInfo li;
            net_listener_info(e.q, echo.l, &li);
            NetStats st;
            net_stats(e.q, &st);
            IoStreamInfo es{};
            bool known = !echo.last.is_null() && e.q.stream_info(echo.last, &es);
            KV_ERROR("test", "twin: round %u: %u of %u back in 10 s; the echo took %u; its listener: %llu accepted, %u waiting, %u handshaking, %llu failed; "
                             "the twin: open %d ended %d error %s; net: %llu open, queue pending %u, %llu tls steps",
                     round, off, (u32)sizeof in, echo.taken, (unsigned long long)li.accepted, li.waiting, li.handshaking, (unsigned long long)li.handshakes_failed,
                     (int)s.is_open(), (int)s.ended(), os_error_name(s.error()), (unsigned long long)st.conns_open, e.q.pending(), (unsigned long long)st.tls_steps);
            KV_ERROR("test", "twin: the echo's stream %s: bytes in %llu out %llu, in_queued %u (cap %u) out_queued %u (cap %u), ended %d closed %d shut %d error %s",
                     known ? "live" : "unknown", (unsigned long long)es.bytes_in, (unsigned long long)es.bytes_out, es.in_queued, es.in_cap, es.out_queued, es.out_cap,
                     (int)es.ended, (int)es.closed, (int)es.shut, os_error_name(es.error));
        }
        same = off == sizeof in && !memcmp(in, out, sizeof in);
    }
    KV_CHECK(c, same && echo.taken == 1);
    KV_CHECK(c, s.shut_write(5.0)); // TLS's close, then the socket's: the echo's end comes back
    if (kHalfClose) {
        bool ended = false;
        f64 until = time_now() + 5.0;
        while (!ended && time_now() < until) { echo.tend(e); u8 b; ended = s.read(&b, 1, 0.002) < 0; }
        KV_CHECK(c, ended && s.ended());
    }
    KV_CHECK(c, s.error() == 0);
    s.close();
    KV_CHECK(c, !s.tls);

    // Failures by name: the name, a library with no backend installed.
    Echo other;
    KV_CHECK(c, other.start(e, "other-name.p12"));
    KV_CHECK(c, !net_connect_now("localhost", other.port, &s, 5.0, &err, &trust.tls) && err == Err::TlsName && !s.tls);
    net_tls_use(nullptr);
    KV_CHECK(c, !net_connect_now("localhost", other.port, &s, 5.0, &err, &trust.tls) && err == Err::NoTls);
    net_tls_use(net_tls_os());
    // Plain as before, with no `tls`.
    KV_CHECK(c, net_connect_now("localhost", other.port, &s, 5.0, &err) && !s.tls);
    s.close();
    other.tend(e);
    net_close_listener(e.q, other.l);
    net_close_listener(e.q, echo.l);
    pump_for(e.q, 0.05);
}

// ---- Faults: a relay between our client and our listener (T11) -----------------------------

// Each end's three records: their sizes, in the order written.
constexpr u32 kRecords[3] = {100, 300, 600};
constexpr u32 kRecordsTotal = 1000;

// What one connection through a faulty relay came to.
enum class Fault : u8 { Clean, Failed, StreamError, Stalled, Wrong };
struct FaultCase {
    Fault  how = Fault::Wrong;
    i32    error = 0;
    u64    moved = 0;   // what the relay carried
    char   why[160] = {}; // for a Wrong: which end, what it had
};

// One connection through a relay with `faults`: the client sends its three records, the
// listener sends its three and shuts, the client reads to the end. Every byte that arrives
// at either end is checked against what was sent.
FaultCase through_relay(Env& e, Handle listener, u16 port, const void* owner, const NetTls& trust, const NetPeerFaults& faults) {
    mark(faults.flip_at ? "a flip: starting" : faults.cut_after ? "a cut: starting" : "a clean run: starting", faults.flip_at ? faults.flip_at : faults.cut_after);
    FaultCase out;
    NetPeerStep steps[1] = {peer_relay(net_addr_loopback(NetFamily::V4, port))};
    NetPeer relay;
    if (!relay.start(steps, 1, faults)) return out;
    NetConnectRequest r;
    r.host = "localhost";
    r.port = relay.port();
    r.tls = &trust;
    r.seconds = 0.5;
    Handle h = net_connect(e.q, r);
    mark("a fault case: connecting and reading", g_case);
    Handle server;
    u32 server_got = 0, client_got = 0;
    bool wrong = false, client_end = false, wrote = false, wrong_server = false, wrong_client = false;
    i32 client_err = 0;
    f64 until = time_now() + 1.5;
    IoCompletion done{};
    bool connected = false, completed = false;
    u8 buf[2048];
    while (time_now() < until) {
        e.q.pump();
        while (e.q.completions(owner).len) { // the listener's: a connection that shook hands
            IoCompletion k = e.q.completions(owner)[0];
            e.q.reap(k.request);
            if (k.made.is_null()) continue;
            if (!server.is_null()) { e.q.close(k.made); continue; }
            server = k.made;
            u32 at = 0;
            for (u32 n : kRecords) {
                for (u32 i = 0; i < n; ++i) buf[i] = pattern(at + i + 9);
                e.q.write(server, buf, n);
                at += n;
            }
            if (kHalfClose) e.q.shut_write(server);
        }
        if (!completed && e.q.take(h, &done)) {
            completed = true;
            connected = done.status == IoStatus::Done;
            if (!connected) { out.how = Fault::Failed; out.error = done.error; break; }
        }
        if (connected && !wrote) {
            u32 at = 0;
            for (u32 n : kRecords) {
                for (u32 i = 0; i < n; ++i) buf[i] = pattern(at + i);
                e.q.write(done.made, buf, n);
                at += n;
            }
            wrote = true;
        }
        if (!server.is_null()) {
            i32 k = e.q.read(server, buf, sizeof buf);
            for (i32 i = 0; i < k; ++i) wrong_server = wrong_server || buf[i] != pattern(server_got + (u32)i);
            wrong = wrong || wrong_server;
            if (k > 0) server_got += (u32)k;
            if (!kHalfClose && server_got == kRecordsTotal) { e.q.close(server); server = Handle{}; } // its end goes with its close
        }
        if (connected && !client_end) {
            i32 k = e.q.read(done.made, buf, sizeof buf);
            for (i32 i = 0; i < k; ++i) wrong_client = wrong_client || buf[i] != pattern(client_got + (u32)i + 9);
            wrong = wrong || wrong_client;
            if (k > 0) client_got += (u32)k;
            if (k < 0) {
                client_end = true;
                IoStreamInfo si;
                bool known = e.q.stream_info(done.made, &si);
                client_err = si.error;
                if (client_got < kRecordsTotal && !client_err) {
                    IoStreamInfo sv{};
                    bool sknown = !server.is_null() && e.q.stream_info(server, &sv);
                    KV_ERROR("test", "the client's end: handle %s, ended %d closed %d shut %d error %s in_queued %u bytes_in %llu; the server's: %s ended %d closed %d shut %d error %s out_queued %u bytes_out %llu refused %llu",
                             known ? "live" : "STALE", si.ended, si.closed, si.shut, os_error_name(si.error), si.in_queued, (unsigned long long)si.bytes_in,
                             server.is_null() ? "none yet" : sknown ? "live" : "STALE", sv.ended, sv.closed, sv.shut, os_error_name(sv.error), sv.out_queued,
                             (unsigned long long)sv.bytes_out, (unsigned long long)sv.refused);
                }
                break;
            }
        }
        time_sleep(0.0001);
    }
    mark("a fault case: winding up", g_case);
    if (!completed) {
        e.q.cancel(h);
        wait_for(e.q, h, &done, 1.0);
        out.how = Fault::Stalled;
    } else if (connected) {
        if (wrong) out.how = Fault::Wrong;
        else if (!client_end) out.how = Fault::Stalled;
        else if (client_err) { out.how = Fault::StreamError; out.error = client_err; }
        else out.how = client_got == kRecordsTotal ? Fault::Clean : Fault::Wrong; // an end in order is only after everything
        e.q.close(done.made);
    }
    if (wrong) out.how = Fault::Wrong;
    if (out.how == Fault::Wrong)
        format(out.why, sizeof out.why, "%s; the client had %u of %u and %s; the server had %u", wrong_server ? "wrong bytes at the server" : wrong_client ? "wrong bytes at the client" : "an end in order too soon",
               client_got, kRecordsTotal, client_end ? (client_err ? os_error_name(client_err) : "the end in order") : "no end", server_got);
    if (!server.is_null()) e.q.close(server);
    // Inline closes at a pump: the relay sees both ends go only while this pumps.
    f64 wind = time_now() + 2.0;
    while (!atomic_load(&relay.done, MO_ACQUIRE) && time_now() < wind) { e.q.pump(); time_sleep(0.0001); }
    out.moved = atomic_load(&relay.received, MO_RELAXED) + atomic_load(&relay.sent, MO_RELAXED);
    mark("a fault case: the relay's finish", g_case);
    relay.finish(2.0);
    mark("a fault case: the listener's side", g_case);
    // This case's listener side, to its end: a handshake still running on its own thread
    // (Decided 9) ends, its arrival is closed here, and none crosses into the next case.
    NetListenerInfo li;
    wind = time_now() + 2.0;
    for (;;) {
        e.q.pump();
        while (e.q.completions(owner).len) {
            IoCompletion k = e.q.completions(owner)[0];
            e.q.reap(k.request);
            if (!k.made.is_null()) e.q.close(k.made);
        }
        if (!net_listener_info(e.q, listener, &li) || (!li.handshaking && !li.waiting) || time_now() >= wind) break;
        time_sleep(0.0001);
    }
    return out;
}

// Every place a handshake and three records each way can be cut, and every byte flipped
// (T11). Each connection completes exactly once; what it gives is the bytes sent or an
// error, never other bytes. "Clean" is the client's view: it had all it was sent and the
// end in order, which a fault in the other direction leaves possible (the relay counts both
// ways together). A flip in a record's length can leave both ends waiting for
// bytes that never come: a stall, ended by the connect's deadline or this test's, as TCP's
// own would be. `stride`: every that many bytes (1: all of them).
void every_cut_and_flip(Env& e, u32 stride) {
    TestCtx& c = e.c;
    int owner = 0;
    NetListenerInfo li;
    NetListenRequest lr;
    Data id("server.p12");
    NetTls server;
    server.identity.pkcs12 = id.span();
    server.identity.password = "korvid-test";
    lr.tls = &server;
    lr.owner = &owner;
    lr.handshake_seconds = 0.5;
    lr.waiting = 64;
    IoCompletion ld;
    KV_CHECK(c, wait_for(e.q, net_listen(e.q, lr), &ld) && ld.status == IoStatus::Done);
    net_listener_info(e.q, ld.made, &li);
    OnlyRoot trust;
    FaultCase clean = through_relay(e, ld.made, li.port, &owner, trust.tls, NetPeerFaults{});
    KV_CHECK(c, clean.how == Fault::Clean);
    u64 total = clean.moved;
    KV_INFO("test", "%s: faults: a clean run moves %llu bytes through the relay", e.name, (unsigned long long)total);
    u32 counts[2][5] = {};
    struct Tally { i32 err; u32 n; } errors[2][16] = {};
    f64 t0 = time_now();
    for (u32 kind = 0; kind < 2; ++kind) {
        for (u64 n = 1; n <= total; n += stride) {
            NetPeerFaults f;
            if (kind == 0) f.cut_after = n; else f.flip_at = n;
            FaultCase k = through_relay(e, ld.made, li.port, &owner, trust.tls, f);
            ++counts[kind][(u32)k.how];
            for (Tally& t : errors[kind]) {
                if (k.error && (t.err == k.error || !t.err)) { t.err = k.error; ++t.n; break; }
            }
            if (k.how == Fault::Wrong) KV_ERROR("test", "%s: %s at byte %llu: other bytes than were sent (%s)", e.name, kind ? "a flip" : "a cut", (unsigned long long)n, k.why);
            KV_CHECK(c, k.how != Fault::Wrong);
        }
    }
    for (u32 kind = 0; kind < 2; ++kind) {
        char names[400] = "";
        u32 at = 0;
        for (const Tally& t : errors[kind])
            if (t.n && at < sizeof names) at += (u32)format(names + at, sizeof names - at, "%s%s %u", at ? ", " : "", os_error_name(t.err), t.n);
        KV_INFO("test", "%s: %s every %u bytes: %u clean, %u failed at the connect, %u failed at the stream, %u stalled (%s)", e.name, kind ? "flips" : "cuts",
                stride, counts[kind][0], counts[kind][1], counts[kind][2], counts[kind][3], names);
    }
    KV_INFO("test", "%s: faults: %.1f s", e.name, time_now() - t0);
    pump_for(e.q, 0.6);
    IoCompletion x;
    while (next_for(e.q, &owner, &x, 0.05)) if (!x.made.is_null()) e.q.close(x.made);
    net_close_listener(e.q, ld.made);
}

// What a context refuses, at the request's completion.
void refusals(Env& e) {
    TestCtx& c = e.c;
    IoCompletion done;
    NetTls bare; // a listener with no identity
    NetListenRequest lr;
    lr.tls = &bare;
    KV_CHECK(c, wait_for(e.q, net_listen(e.q, lr), &done) && done.status == IoStatus::Failed && done.error == Err::Invalid);
    NetTls only; // Only with no roots trusts nothing
    only.trust = NetTrust::Only;
    KV_CHECK(c, connect_tls(e, "127.0.0.1", 9, only).error == Err::Invalid);
    NetTls junk;
    junk.trust = NetTrust::Only;
    static const u8 not_pem[] = "-----BEGIN NOTHING-----\n";
    junk.roots = Span<const u8>(not_pem, sizeof not_pem - 1);
    KV_CHECK(c, connect_tls(e, "127.0.0.1", 9, junk).error == Err::Malformed);
    Data id("server.p12");
    NetTls badpass;
    badpass.identity.pkcs12 = id.span();
    badpass.identity.password = "not it";
    lr.tls = &badpass;
    KV_CHECK(c, wait_for(e.q, net_listen(e.q, lr), &done) && done.status == IoStatus::Failed && done.error == Err::Malformed);
    NetTls pinned; // a pin is 32 bytes
    static const u8 pin[33] = {};
    pinned.pins = Span<const u8>(pin, 33);
    KV_CHECK(c, connect_tls(e, "127.0.0.1", 9, pinned).error == Err::Invalid);
    NetTls stored;
    stored.identity.stored = "0123456789abcdef";
#if defined(_WIN32)
    // A thumbprint is SHA-1's 40 hex digits; one the user's MY store does not hold is not found.
    KV_CHECK(c, connect_tls(e, "127.0.0.1", 9, stored).error == Err::Invalid);
    stored.identity.stored = "00112233445566778899aabbccddeeff00112233";
    KV_CHECK(c, connect_tls(e, "127.0.0.1", 9, stored).error == Err::NotFound);
#elif defined(__APPLE__)
    KV_CHECK(c, connect_tls(e, "127.0.0.1", 9, stored).error == Err::NotFound); // a keychain label no item has
#else
    KV_CHECK(c, connect_tls(e, "127.0.0.1", 9, stored).error == Err::NotSupported); // Linux holds no identities; Android's are an activity's
#endif
    NetTls client_bad; // a client's identity the password does not open
    client_bad.identity.pkcs12 = id.span();
    client_bad.identity.password = "not it";
    KV_CHECK(c, connect_tls(e, "127.0.0.1", 9, client_bad).error == Err::Malformed);
    NetTls no_roots; // require_peer with nothing to chain to
    no_roots.identity.pkcs12 = id.span();
    no_roots.identity.password = "korvid-test";
    no_roots.require_peer = true;
    lr.tls = &no_roots;
    KV_CHECK(c, wait_for(e.q, net_listen(e.q, lr), &done) && done.status == IoStatus::Failed && done.error == Err::Invalid);
    char long_name[300];
    memset(long_name, 'a', sizeof long_name - 1);
    long_name[sizeof long_name - 1] = 0;
    NetTls long_alpn;
    long_alpn.alpn = long_name;
    KV_CHECK(c, connect_tls(e, "127.0.0.1", 9, long_alpn).error == Err::Invalid);
}

void run(TestCtx& c, NetBackend backend) {
    Env e{c, IoQueue{}, backend == NetBackend::Inline ? "inline" : "thread"};
    g_queue = &e.q;
    c.begin(backend == NetBackend::Inline ? "net_tls, inline" : "net_tls, thread");
    KV_CHECK(c, e.q.init(mem_general(), 16, IoBackend::Sync) && net_attach(e.q, nullptr, 64, backend));
    mark("both ends"); both_ends(e);
    mark("other servers"); other_servers(e);
    mark("failures"); failures(e);
    mark("trust and identity"); trust_and_identity(e);
    mark("splice"); splice_both_ways(e);
    {
        const char* stride = getenv("KV_TLS_FAULT_STRIDE");
        every_cut_and_flip(e, stride ? (u32)atoi(stride) : backend == NetBackend::Thread ? 1u : 7u);
    }
    mark("echo round trips"); echo_round_trips(e);
    mark("twin");
    if (backend == NetBackend::Thread) twin(e);
    mark("refusals");
    refusals(e);
    mark("run's end");
    NetStats st;
    KV_CHECK(c, net_stats(e.q, &st) && st.handshakes >= 20 && st.handshakes_failed >= 20);
    if (backend == NetBackend::Thread) KV_CHECK(c, st.tls_steps > 0 && st.tls_steps_elsewhere == 0); // M1: TLS is the thread's alone
    g_queue = nullptr;
    e.q.free();
}

} // namespace

void test_tls(TestCtx& c) {
    c.begin("net_tls");
    if (!net_tls_os()) { KV_INFO("test", "net_tls: no backend on this OS yet"); return; }
#if defined(_WIN32)
    KV_CHECK(c, !strcmp(net_tls_os()->name, "schannel"));
#elif defined(__ANDROID__)
    KV_CHECK(c, !strcmp(net_tls_os()->name, "sslengine"));
#elif defined(__APPLE__)
    KV_CHECK(c, !strcmp(net_tls_os()->name, "network"));
#else
    KV_CHECK(c, !strcmp(net_tls_os()->name, "openssl"));
#endif
    net_tls_use(net_tls_os());

    // The library missing: NoTls at the completion, and a log line naming it. Then found.
    // Linux's alone: SChannel, the SSLEngine and Network.framework are the OS's, and always there.
#if !defined(_WIN32) && !defined(__ANDROID__) && !defined(__APPLE__)
    {
        net_tls_library_names("libssl-not-here.so.3", "libcrypto-not-here.so.3");
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync) && net_attach(q, nullptr));
        NetTls tls;
        NetConnectRequest r;
        r.to = net_addr_loopback(NetFamily::V4, 9);
        r.tls = &tls;
        IoCompletion done;
        KV_CHECK(c, wait_for(q, net_connect(q, r), &done) && done.status == IoStatus::Failed && done.error == Err::NoTls);
        q.free();
        net_tls_library_names(nullptr, nullptr);
    }
#endif

    // What a context costs (M5): the system's roots read the first time and again, the test
    // root alone, a listener's identity. Logged; made on the net thread in use, once each.
    {
        const NetTlsBackend* b = net_tls_os();
        Data root("root.pem"), id("server.p12");
        NetTls system, only, server;
        only.trust = NetTrust::Only;
        only.roots = root.span();
        server.identity.pkcs12 = id.span();
        server.identity.password = "korvid-test";
        struct { const char* what; const NetTls* tls; bool server; } kinds[] = {
            {"the system's roots, first", &system, false}, {"the system's roots, again", &system, false},
            {"the test root alone", &only, false}, {"a listener's identity", &server, true}};
        for (const auto& k : kinds) {
            i32 err = 0;
            f64 t0 = time_now();
            void* ctx = b->context(*k.tls, k.server, &err);
            f64 took = time_now() - t0;
            KV_CHECK(c, ctx != nullptr);
            if (ctx) b->context_free(ctx);
            KV_INFO("test", "a context with %s: %.2f ms", k.what, took * 1e3);
        }
    }

    OsThread dog;
    os_thread_start(&dog, watchdog, nullptr, "test");
    run(c, NetBackend::Thread);
    run(c, NetBackend::Inline);
    atomic_store(&g_watch_stop, 1u, MO_RELEASE);
    os_thread_join(&dog);

    // By hand (KV_NET_LIVE=1): a real host, by name, with the system's roots.
    if (const char* live = getenv("KV_NET_LIVE"); live && *live == '1') {
        IoQueue q;
        KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync) && net_attach(q, nullptr));
        NetTls tls;
        NetConnectRequest r;
        r.host = "example.com";
        r.port = 443;
        r.tls = &tls;
        r.seconds = 10.0;
        IoCompletion done;
        if (wait_for(q, net_connect(q, r), &done, 12.0) && done.status == IoStatus::Done) {
            NetConnInfo info;
            net_conn_info(q, done.made, &info);
            char addr[kNetAddrText], fp[65];
            net_addr_format(info.peer, addr, sizeof addr);
            sha256_hex(info.peer_sha256, fp);
            const char* req = "GET / HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n";
            q.write(done.made, req, (u32)strlen(req));
            u8 head[16] = {};
            u32 n = read_n(q, done.made, head, 12, 10.0);
            KV_INFO("test", "live: example.com:443 at %s: TLS 1.%u %s, lookup %.0f ms, connect %.0f ms, handshake %.0f ms; certificate %.16s...; \"%.12s\"",
                    addr, info.tls_version - 0x0301, info.cipher, info.lookup_seconds * 1e3, info.connect_seconds * 1e3,
                    info.handshake_seconds * 1e3, fp, n ? (const char*)head : "");
            KV_CHECK(c, n == 12 && !memcmp(head, "HTTP/1.1 ", 9));
            q.close(done.made);
        } else KV_INFO("test", "live: example.com:443: %s (offline?)", os_error_text(done.error));
        q.free();
    }

    // By hand, against OpenSSL's own tools. KV_TLS_SERVER=port: our client to
    //   openssl s_server -accept port -cert server.pem -key server.key -rev -tls1_3
    // checked by its reversed line. KV_TLS_LISTEN=port: our listener with server.p12 for 15 s,
    // each connection echoed by splice(c, c), for openssl s_client and curl.
    if (const char* port = getenv("KV_TLS_SERVER")) {
        Env e{c, IoQueue{}, "s_server"};
        KV_CHECK(c, e.q.init(mem_general(), 16, IoBackend::Sync) && net_attach(e.q, nullptr));
        OnlyRoot trust;
        IoCompletion done = connect_tls(e, "localhost", (u16)atoi(port), trust.tls);
        KV_CHECK(c, done.status == IoStatus::Done);
        if (done.status == IoStatus::Done) {
            NetConnInfo info;
            net_conn_info(e.q, done.made, &info);
            e.q.write(done.made, "hello korvid\n", 13);
            u8 back[64] = {};
            u32 n = read_n(e.q, done.made, back, 13, 5.0);
            KV_INFO("test", "s_server: TLS 1.%u %s, answered \"%.*s\"", info.tls_version - 0x0301, info.cipher, n ? (int)n - 1 : 0, (const char*)back);
            KV_CHECK(c, n == 13 && !memcmp(back, "divrok olleh\n", 13));
            e.q.close(done.made);
        } else KV_ERROR("test", "s_server at %s: %s", port, os_error_text(done.error));
        e.q.free();
    }
    if (const char* port = getenv("KV_TLS_LISTEN")) {
        Env e{c, IoQueue{}, "listen"};
        KV_CHECK(c, e.q.init(mem_general(), 16, IoBackend::Sync) && net_attach(e.q, nullptr));
        Data id("server.p12");
        NetTls tls;
        tls.identity.pkcs12 = id.span();
        tls.identity.password = "korvid-test";
        int owner = 0;
        NetListenRequest r;
        r.port = (u16)atoi(port);
        r.tls = &tls;
        r.owner = &owner;
        IoCompletion done;
        KV_CHECK(c, wait_for(e.q, net_listen(e.q, r), &done) && done.status == IoStatus::Done);
        KV_INFO("test", "listening with TLS on port %s for 15 s: each connection echoed", port);
        f64 until = time_now() + 15.0;
        while (time_now() < until) {
            IoCompletion k;
            if (!next_for(e.q, &owner, &k, until - time_now())) break;
            if (k.made.is_null() || k.status != IoStatus::Done) continue; // a splice's end
            NetConnInfo info;
            net_conn_info(e.q, k.made, &info);
            char addr[kNetAddrText];
            net_addr_format(info.peer, addr, sizeof addr);
            KV_INFO("test", "listen: %s: TLS 1.%u %s", addr, info.tls_version - 0x0301, info.cipher);
            IoSpliceRequest sp;
            sp.from = sp.to = k.made;
            sp.owner = &owner;
            e.q.splice(sp);
        }
        e.q.free();
    }
    net_tls_use(nullptr);
}
