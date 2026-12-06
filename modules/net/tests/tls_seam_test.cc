// The TLS seam (net slice 3, milestone 1, T3): a backend's filter between the socket and
// the rings, tested before any TLS is behind it with two filters of the test's own.
//
// The identity filter copies bytes and does nothing else; main.cc runs every other suite a
// second time with it on every connection (net_tls_every_connection), so the seam is shown
// to change no behaviour.
//
// The toy filter is a protocol small enough to write by hand and deterministic enough for
// the scripted peer to speak it byte for byte: an eight-byte hello each way, then records of
// a type, a length and a payload XORed with 0x5A, at most 1,000 bytes, and a close record.
// It has what TLS has that the seam must carry: a handshake before the stream is anyone's,
// records split across reads, plaintext held back when the ring is full, a close of its own
// and an end without one (Err::TlsTruncated). Each case on the thread and Inline.
#include "korvid/net/net.h"
#include "korvid/net/tls_backend.h"
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid_abi/core/kv_handle.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace {

using namespace kv;

// ---- The identity filter ------------------------------------------------------------------

i32 g_ident_ctx;   // its one context's address
u32 g_ident_contexts = 0, g_ident_sessions = 0; // atomic: made and not yet freed or ended

void* ident_context(const NetTls&, bool, i32*) { atomic_add_fetch(&g_ident_contexts, 1u, MO_RELAXED); return &g_ident_ctx; }
void  ident_context_free(void*) { atomic_sub_fetch(&g_ident_contexts, 1u, MO_RELAXED); }
struct IdentSession { bool shut; };
void* ident_begin(void*, const char*, const NetAddr&, bool, i32*) {
    atomic_add_fetch(&g_ident_sessions, 1u, MO_RELAXED);
    return mem_push<IdentSession>();
}
i32 ident_step(void* session, NetTlsIo& io, u32* flags) {
    IdentSession& s = *(IdentSession*)session;
    *flags |= kNetTlsUp;
    u32 n = io.cin_len < io.pin_cap ? io.cin_len : io.pin_cap;
    if (n) memcpy(io.pin, io.cin, n);
    io.cin_used = io.pin_made = n;
    u32 m = io.pout_len < io.cout_cap ? io.pout_len : io.cout_cap;
    if (m) memcpy(io.cout, io.pout, m);
    io.pout_used = io.cout_made = m;
    if (io.shut && !s.shut) { s.shut = true; *flags |= kNetTlsShutSent; }
    if (io.sock_end && io.cin_used == io.cin_len) *flags |= kNetTlsPeerEnd;
    return 0;
}
void ident_end(void* session) { mem_free(session); atomic_sub_fetch(&g_ident_sessions, 1u, MO_RELAXED); }

const NetTlsBackend k_identity = {"identity", ident_context, ident_context_free, ident_begin, ident_step, nullptr, ident_end};

// ---- The toy filter ----------------------------------------------------------------------

constexpr char kHelloC[] = "KVTOY1C\n", kHelloS[] = "KVTOY1S\n";
constexpr u32 kHello = 8, kToyMost = 1000;
constexpr u8 kToyData = 1, kToyClose = 2;

struct ToyCtx {
    char server_name[64]; // as the context's NetTls said, to show the copy survived its caller
    char alpn[32];
    bool server;
};
u32 g_toy_contexts = 0, g_toy_sessions = 0; // atomic: made and not freed or ended
u32 g_toy_made = 0;                          // atomic: contexts ever made

void* toy_context(const NetTls& tls, bool server, i32*) {
    ToyCtx* c = mem_push<ToyCtx>();
    if (!c) return nullptr;
    format(c->server_name, sizeof c->server_name, "%s", tls.server_name ? tls.server_name : "");
    format(c->alpn, sizeof c->alpn, "%s", tls.alpn ? tls.alpn : "");
    c->server = server;
    atomic_add_fetch(&g_toy_contexts, 1u, MO_RELAXED);
    atomic_add_fetch(&g_toy_made, 1u, MO_RELAXED);
    return c;
}
void toy_context_free(void* c) { mem_free(c); atomic_sub_fetch(&g_toy_contexts, 1u, MO_RELAXED); }

struct ToySession {
    ToyCtx* ctx;
    bool    server, hello_sent, up, peer_closed, end_said, shut_sent;
    u8      held[kToyMost];  // a record's plaintext not yet given (the ring was full)
    u32     held_at, held_len;
    char    name[64];
};
void* toy_begin(void* ctx, const char* name, const NetAddr&, bool server, i32*) {
    ToySession* s = mem_push<ToySession>();
    if (!s) return nullptr;
    s->ctx = (ToyCtx*)ctx;
    s->server = server;
    format(s->name, sizeof s->name, "%s", name ? name : "");
    atomic_add_fetch(&g_toy_sessions, 1u, MO_RELAXED);
    return s;
}

i32 toy_step(void* session, NetTlsIo& io, u32* flags) {
    ToySession& s = *(ToySession*)session;
    auto room = [&] { return io.cout_cap - io.cout_made; };
    auto put = [&](const void* p, u32 n) { memcpy(io.cout + io.cout_made, p, n); io.cout_made += n; };
    if (!s.up) {
        if (!s.server && !s.hello_sent) {
            if (room() < kHello) return 0;
            put(kHelloC, kHello);
            s.hello_sent = true;
        }
        if (io.cin_len < kHello) return io.sock_end ? (i32)Err::TlsProtocol : 0;
        if (memcmp(io.cin, s.server ? kHelloC : kHelloS, kHello) != 0) return Err::TlsProtocol;
        if (s.server) {
            if (room() < kHello) return 0;
            put(kHelloS, kHello);
        }
        io.cin_used = kHello;
        s.up = true;
    }
    *flags |= kNetTlsUp;
    // In: what is held first, then a record at a time while the holder has room.
    for (;;) {
        if (s.held_len) {
            u32 n = s.held_len < io.pin_cap - io.pin_made ? s.held_len : io.pin_cap - io.pin_made;
            memcpy(io.pin + io.pin_made, s.held + s.held_at, n);
            io.pin_made += n;
            s.held_at += n;
            s.held_len -= n;
            if (s.held_len) break; // the ring is full
        }
        if (s.peer_closed) break;
        const u8* r = io.cin + io.cin_used;
        u32 left = io.cin_len - io.cin_used;
        if (left < 3) break;
        u32 len = ((u32)r[1] << 8) | r[2];
        if (r[0] == kToyClose && len == 0) { io.cin_used += 3; s.peer_closed = true; break; }
        if (r[0] != kToyData || len == 0 || len > kToyMost) return Err::TlsProtocol;
        if (left < 3 + len) break;
        for (u32 i = 0; i < len; ++i) s.held[i] = r[3 + i] ^ 0x5A;
        s.held_at = 0;
        s.held_len = len;
        io.cin_used += 3 + len;
    }
    if (s.peer_closed && !s.held_len && !s.end_said) { s.end_said = true; *flags |= kNetTlsPeerEnd; }
    else if (!s.peer_closed && io.sock_end && !s.held_len) {
        // The socket's end with no close record: nothing left, or a part of a record that
        // will never be whole.
        const u8* r = io.cin + io.cin_used;
        u32 left = io.cin_len - io.cin_used;
        if (left < 3 || left < 3 + (((u32)r[1] << 8) | r[2])) return Err::TlsTruncated;
    }
    // Out: the holder's bytes in records, then this end's close.
    while (io.pout_used < io.pout_len && room() > 3) {
        u32 n = io.pout_len - io.pout_used;
        if (n > kToyMost) n = kToyMost;
        if (n > room() - 3) n = room() - 3;
        u8 h[3] = {kToyData, (u8)(n >> 8), (u8)n};
        put(h, 3);
        for (u32 i = 0; i < n; ++i) io.cout[io.cout_made + i] = io.pout[io.pout_used + i] ^ 0x5A;
        io.cout_made += n;
        io.pout_used += n;
    }
    if (io.shut && !s.shut_sent && io.pout_used == io.pout_len && room() >= 3) {
        u8 h[3] = {kToyClose, 0, 0};
        put(h, 3);
        s.shut_sent = true;
        *flags |= kNetTlsShutSent;
    }
    return 0;
}

void toy_info(void* session, NetConnInfo* out) {
    ToySession& s = *(ToySession*)session;
    out->tls_version = 0x0304;
    format(out->cipher, sizeof out->cipher, "TOY_XOR_5A");
    format(out->alpn, sizeof out->alpn, "%s", s.ctx->alpn);
}
void toy_end(void* session) { mem_free(session); atomic_sub_fetch(&g_toy_sessions, 1u, MO_RELAXED); }

const NetTlsBackend k_toy = {"toy", toy_context, toy_context_free, toy_begin, toy_step, toy_info, toy_end};

// A toy record of `text`, as the peer sends it.
u32 toy_record(const char* text, u8* out) {
    u32 n = (u32)strlen(text);
    out[0] = kToyData; out[1] = (u8)(n >> 8); out[2] = (u8)n;
    for (u32 i = 0; i < n; ++i) out[3 + i] = (u8)text[i] ^ 0x5A;
    return 3 + n;
}
NetPeerStep peer_bytes(NetPeerOp op, const void* data, u32 size) {
    NetPeerStep s{};
    s.op = op;
    s.data = data;
    s.size = size;
    return s;
}

// ---- The cases ------------------------------------------------------------------------

struct Env {
    TestCtx&    c;
    IoQueue     q;
    NetBackend  backend;
    const char* name;
};

bool wait_for(IoQueue& q, Handle h, IoCompletion* out, f64 seconds = 5.0) {
    f64 end = time_now() + seconds;
    while (q.is_pending(h) && time_now() < end) { q.pump(); time_sleep(0.0002); }
    return q.take(h, out);
}

// The next completion for `owner`, within the time.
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

Handle connect_tls(Env& e, const NetAddr& to, const NetTls* tls, f64 seconds = 5.0, u32 limit = 256 * 1024) {
    NetConnectRequest r;
    r.to = to;
    r.seconds = seconds;
    r.tls = tls;
    r.in_limit = r.out_limit = limit;
    return net_connect(e.q, r);
}

// Reads until `n` bytes, the end, or the time. *end: -1 was read.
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

// -1 within the time, with nothing before it.
bool reads_end(IoQueue& q, Handle s, f64 seconds = 5.0) {
    f64 until = time_now() + seconds;
    u8 b;
    while (time_now() < until) {
        q.pump();
        i32 k = q.read(s, &b, 1);
        if (k < 0) return true;
        if (k > 0) return false;
        time_sleep(0.0002);
    }
    return false;
}

// A toy listener on loopback, its handle and port.
Handle listen_toy(Env& e, const void* owner, NetListenerInfo* info, u32 waiting = 16, f64 handshake_seconds = 10.0, u32 limit = 256 * 1024) {
    NetTls tls;
    NetListenRequest r;
    r.tls = &tls;
    r.owner = owner;
    r.waiting = waiting;
    r.handshake_seconds = handshake_seconds;
    r.in_limit = r.out_limit = limit;
    IoCompletion done;
    Handle h = net_listen(e.q, r);
    if (!wait_for(e.q, h, &done) || done.status != IoStatus::Done) return Handle{};
    net_listener_info(e.q, done.made, info);
    return done.made;
}

// With no backend installed, TLS is refused at the completion, by name.
void no_backend(Env& e) {
    TestCtx& c = e.c;
    net_tls_use(nullptr);
    KV_CHECK(c, net_tls_backend_name() == nullptr);
    NetTls tls;
    IoCompletion done;
    KV_CHECK(c, wait_for(e.q, connect_tls(e, net_addr_loopback(NetFamily::V4, 9), &tls), &done) && done.status == IoStatus::Failed &&
                done.error == Err::NoTls);
    NetListenRequest r;
    r.tls = &tls;
    KV_CHECK(c, wait_for(e.q, net_listen(e.q, r), &done) && done.status == IoStatus::Failed && done.error == Err::NoTls);
}

// Our client and our listener, both toy: the handshake, the arrival after it, the info, and
// bytes both ways through queues smaller than a record's worth of the ring, every one checked.
void both_ends(Env& e) {
    TestCtx& c = e.c;
    int owner = 0;
    NetListenerInfo li;
    Handle l = listen_toy(e, &owner, &li, 16, 10.0, 4096);
    KV_CHECK(c, !l.is_null());
    u32 made_before = atomic_load(&g_toy_made, MO_RELAXED);
    char name[16];
    format(name, sizeof name, "toy.test");
    NetTls tls;
    tls.server_name = name;
    tls.alpn = "kv/1,kv/0";
    Handle h = connect_tls(e, net_addr_loopback(NetFamily::V6, li.port), &tls, 5.0, 4096);
    memset(name, 'x', sizeof name - 1); // the request copied it: the thread reads its own
    IoCompletion done, arrived;
    KV_CHECK(c, wait_for(e.q, h, &done) && done.status == IoStatus::Done);
    KV_CHECK(c, next_for(e.q, &owner, &arrived) && arrived.status == IoStatus::Done && !arrived.made.is_null());
    Handle a = done.made, b = arrived.made;
    NetConnInfo ci, si;
    KV_CHECK(c, net_conn_info(e.q, a, &ci) && ci.tls_version == 0x0304 && !strcmp(ci.cipher, "TOY_XOR_5A") && !strcmp(ci.alpn, "kv/1,kv/0"));
    KV_CHECK(c, !strcmp(ci.server_name, "toy.test") && ci.handshake_seconds >= 0.0);
    KV_CHECK(c, net_conn_info(e.q, b, &si) && si.tls_version == 0x0304 && si.server_name[0] == 0);
    char desc[200];
    kv_handle_describe(a.bits, desc, sizeof desc);
    KV_CHECK(c, strstr(desc, "net tls1.3 [::1]:") != nullptr);
    if (!strstr(desc, "net tls1.3 [::1]:")) KV_ERROR("test", "%s: %s", e.name, desc);
    KV_CHECK(c, atomic_load(&g_toy_made, MO_RELAXED) == made_before + 1); // the client's; the listener's was made at the listen

    // 1 MB each way at once, in odd pieces, through 4 KiB queues and 1,000-byte records.
    const u32 total = 1 << 20;
    u8* got_a = (u8*)mem_alloc(total);
    KV_TEST_HAVE(got_a);
    u8* got_b = (u8*)mem_alloc(total);
    KV_TEST_HAVE(got_b);
    u32 sent_a = 0, sent_b = 0, recv_a = 0, recv_b = 0;
    f64 until = time_now() + 20.0;
    u8 chunk[1777];
    while ((recv_a < total || recv_b < total) && time_now() < until) {
        e.q.pump();
        if (sent_a < total) {
            u32 n = total - sent_a < sizeof chunk ? total - sent_a : (u32)sizeof chunk;
            u32 room = e.q.room(a);
            if (n > room) n = room;
            for (u32 i = 0; i < n; ++i) chunk[i] = net_peer_pattern(sent_a + i);
            if (n && e.q.write(a, chunk, n)) sent_a += n;
        }
        if (sent_b < total) {
            u32 n = total - sent_b < 999 ? total - sent_b : 999u;
            u32 room = e.q.room(b);
            if (n > room) n = room;
            for (u32 i = 0; i < n; ++i) chunk[i] = net_peer_pattern(sent_b + i + 7);
            if (n && e.q.write(b, chunk, n)) sent_b += n;
        }
        i32 k = e.q.read(b, got_b + recv_b, total - recv_b);
        if (k > 0) recv_b += (u32)k;
        k = e.q.read(a, got_a + recv_a, total - recv_a);
        if (k > 0) recv_a += (u32)k;
    }
    bool good_a = recv_a == total, good_b = recv_b == total;
    for (u32 i = 0; good_b && i < total; ++i) good_b = got_b[i] == net_peer_pattern(i);
    for (u32 i = 0; good_a && i < total; ++i) good_a = got_a[i] == net_peer_pattern(i + 7);
    KV_CHECK(c, good_a && good_b);
    if (!good_a || !good_b) KV_ERROR("test", "%s: a got %u, b got %u of %u", e.name, recv_a, recv_b, total);
    IoStreamInfo sa;
    KV_CHECK(c, e.q.stream_info(a, &sa) && sa.in_high <= 4096 && sa.out_high <= 4096);
    mem_free(got_a);
    mem_free(got_b);

    // The ends: a's shut is b's end, and b still answers; then b's shut is a's end.
    e.q.shut_write(a);
    KV_CHECK(c, reads_end(e.q, b));
    KV_CHECK(c, e.q.write(b, "after", 5));
    u8 reply[8];
    KV_CHECK(c, read_n(e.q, a, reply, 5) == 5 && !memcmp(reply, "after", 5));
    e.q.shut_write(b);
    KV_CHECK(c, reads_end(e.q, a));
    e.q.close(a);
    e.q.close(b);

    // The same NetTls again: no new context. Another ALPN: one more.
    IoCompletion d2;
    format(name, sizeof name, "toy.test");
    KV_CHECK(c, wait_for(e.q, connect_tls(e, net_addr_loopback(NetFamily::V4, li.port), &tls), &d2) && d2.status == IoStatus::Done);
    KV_CHECK(c, atomic_load(&g_toy_made, MO_RELAXED) == made_before + 1);
    tls.alpn = "kv/2";
    IoCompletion d3;
    KV_CHECK(c, wait_for(e.q, connect_tls(e, net_addr_loopback(NetFamily::V4, li.port), &tls), &d3) && d3.status == IoStatus::Done);
    KV_CHECK(c, atomic_load(&g_toy_made, MO_RELAXED) == made_before + 2);
    IoCompletion x;
    while (next_for(e.q, &owner, &x, 0.5)) if (!x.made.is_null()) e.q.close(x.made);
    e.q.close(d2.made);
    e.q.close(d3.made);
    net_close_listener(e.q, l);
}

// The client against the scripted peer speaking toy by hand: a record, then the socket's end
// with no close record: the record is read, then the stream's error is TlsTruncated.
void truncated(Env& e) {
    TestCtx& c = e.c;
    static u8 rec[64];
    u32 n = toy_record("hello", rec);
    NetPeerStep steps[] = {peer_expect(kHelloC), peer_send(kHelloS), peer_bytes(NetPeerOp::Send, rec, n), peer_close()};
    NetPeer p;
    KV_CHECK(c, p.start(steps, 4));
    NetTls tls;
    IoCompletion done;
    KV_CHECK(c, wait_for(e.q, connect_tls(e, p.at(NetFamily::V4), &tls), &done) && done.status == IoStatus::Done);
    u8 got[8];
    bool end = false;
    KV_CHECK(c, read_n(e.q, done.made, got, 5) == 5 && !memcmp(got, "hello", 5));
    KV_CHECK(c, read_n(e.q, done.made, got, 1, 2.0, &end) == 0 && end);
    IoStreamInfo si;
    KV_CHECK(c, e.q.stream_info(done.made, &si) && si.error == Err::TlsTruncated);
    if (si.error != Err::TlsTruncated) KV_ERROR("test", "%s: truncated: error %s", e.name, os_error_name(si.error));
    KV_CHECK(c, p.finish(5.0));
    e.q.close(done.made);

    // With the close record before the end: the end, and no error.
    static u8 tail[3] = {kToyClose, 0, 0};
    NetPeerStep clean[] = {peer_expect(kHelloC), peer_send(kHelloS), peer_bytes(NetPeerOp::Send, rec, n), peer_bytes(NetPeerOp::Send, tail, 3), peer_close()};
    NetPeer q2;
    KV_CHECK(c, q2.start(clean, 5));
    KV_CHECK(c, wait_for(e.q, connect_tls(e, q2.at(NetFamily::V4), &tls), &done) && done.status == IoStatus::Done);
    KV_CHECK(c, read_n(e.q, done.made, got, 5) == 5 && reads_end(e.q, done.made));
    KV_CHECK(c, e.q.stream_info(done.made, &si) && si.error == 0);
    KV_CHECK(c, q2.finish(5.0));
    e.q.close(done.made);
}

// The handshake's failures, a client's: an answer that is not toy, an end in the middle, no
// answer at all (the connect's deadline), and a cancel while it waits.
void client_failures(Env& e) {
    TestCtx& c = e.c;
    NetTls tls;
    IoCompletion done;
    {
        NetPeerStep steps[] = {peer_expect(kHelloC), peer_send("HTTP/1.1 400 Bad Request\r\n\r\n"), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3));
        KV_CHECK(c, wait_for(e.q, connect_tls(e, p.at(NetFamily::V4), &tls), &done) && done.status == IoStatus::Failed && done.error == Err::TlsProtocol);
        KV_CHECK(c, p.finish(5.0));
    }
    {
        NetPeerStep steps[] = {peer_expect(kHelloC), peer_send("KVTO"), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3));
        KV_CHECK(c, wait_for(e.q, connect_tls(e, p.at(NetFamily::V4), &tls), &done) && done.status == IoStatus::Failed && done.error == Err::TlsProtocol);
        KV_CHECK(c, p.finish(5.0));
    }
    {
        NetPeerStep steps[] = {peer_expect(kHelloC), peer_wait(1.0), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3));
        f64 t0 = time_now();
        KV_CHECK(c, wait_for(e.q, connect_tls(e, p.at(NetFamily::V4), &tls, 0.3), &done) && done.status == IoStatus::Failed && done.error == Err::TimedOut);
        f64 took = time_now() - t0;
        KV_CHECK(c, took >= 0.29 && took < 0.8);
        p.finish(2.0);
    }
    {
        NetPeerStep steps[] = {peer_expect(kHelloC), peer_wait(1.0), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3));
        Handle h = connect_tls(e, p.at(NetFamily::V4), &tls);
        f64 until = time_now() + 0.1;
        while (time_now() < until) { e.q.pump(); time_sleep(0.001); }
        e.q.cancel(h);
        KV_CHECK(c, wait_for(e.q, h, &done) && done.status == IoStatus::Cancelled);
        p.finish(2.0);
    }
}

// The listener's side: a client that sends something else is counted and nothing arrives;
// one that says nothing is closed at handshake_seconds; those shaking hands count against
// `waiting`; closing the listener drops them.
void listener_failures(Env& e) {
    TestCtx& c = e.c;
    int owner = 0;
    NetListenerInfo li;
    Handle l = listen_toy(e, &owner, &li, 2, 0.3);
    KV_CHECK(c, !l.is_null());
    NetSocket bad;
    i32 err = 0;
    KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V4, li.port), &bad, 2.0, &err) && bad.write_now("GET / HTTP/1.1\r\n", 16, 2.0));
    IoCompletion x;
    KV_CHECK(c, !next_for(e.q, &owner, &x, 0.2));
    net_listener_info(e.q, l, &li);
    KV_CHECK(c, li.handshakes_failed == 1 && li.accepted == 0);
    bad.close();

    // Three silent clients and `waiting` 2: two shake hands, the third waits in the backlog;
    // at 0.3 s the two are closed, then the third is taken and closed in its turn.
    NetSocket quiet[3];
    for (NetSocket& q : quiet) KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V4, li.port), &q, 2.0, &err));
    f64 until = time_now() + 0.15;
    while (time_now() < until) { e.q.pump(); time_sleep(0.001); }
    net_listener_info(e.q, l, &li);
    KV_CHECK(c, li.handshaking == 2);
    until = time_now() + 1.5;
    while (time_now() < until && li.handshakes_failed < 4) { e.q.pump(); time_sleep(0.002); net_listener_info(e.q, l, &li); }
    KV_CHECK(c, li.handshakes_failed == 4 && li.handshaking == 0 && li.accepted == 0);
    u8 b;
    for (NetSocket& q : quiet) { KV_CHECK(c, q.read(&b, 1, 2.0) < 0); q.close(); }

    // Closed while one shakes hands: it goes with the listener.
    NetSocket last;
    KV_CHECK(c, net_connect_now(net_addr_loopback(NetFamily::V4, li.port), &last, 2.0, &err));
    until = time_now() + 0.1;
    while (time_now() < until) { e.q.pump(); time_sleep(0.001); }
    net_close_listener(e.q, l);
    until = time_now() + 0.1;
    while (time_now() < until) { e.q.pump(); time_sleep(0.001); } // Inline closes it at a pump
    KV_CHECK(c, last.read(&b, 1, 2.0) < 0);
    last.close();
    KV_CHECK(c, !next_for(e.q, &owner, &x, 0.1));
}

void run(TestCtx& c, NetBackend backend) {
    Env e{c, IoQueue{}, backend, backend == NetBackend::Inline ? "inline" : "thread"};
    c.begin(backend == NetBackend::Inline ? "tls seam, inline" : "tls seam, thread");
    KV_CHECK(c, e.q.init(mem_general(), 16, IoBackend::Sync) && net_attach(e.q, nullptr, 64, backend));
    no_backend(e);
    net_tls_use(&k_toy);
    KV_CHECK(c, net_tls_backend_name() && !strcmp(net_tls_backend_name(), "toy"));
    both_ends(e);
    truncated(e);
    client_failures(e);
    listener_failures(e);
    NetStats st;
    KV_CHECK(c, net_stats(e.q, &st) && st.handshakes >= 6 && st.handshakes_failed >= 5);
    e.q.free(); // net detaches: every session ended, every context freed
    KV_CHECK(c, atomic_load(&g_toy_sessions, MO_RELAXED) == 0 && atomic_load(&g_toy_contexts, MO_RELAXED) == 0);
    net_tls_use(nullptr);
}

} // namespace

// The identity filter, for main.cc's second run of every suite.
const kv::NetTlsBackend* test_identity_tls() { return &k_identity; }
bool test_identity_tls_clean() {
    return kv::atomic_load(&g_ident_sessions, kv::MO_RELAXED) == 0 && kv::atomic_load(&g_ident_contexts, kv::MO_RELAXED) == 0;
}

void test_tls_seam(kv::TestCtx& c) {
    run(c, kv::NetBackend::Thread);
    run(c, kv::NetBackend::Inline);
}
