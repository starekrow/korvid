// Connections by address (net slice 2 M3, N16's first part, N17, N20's peer): a stream to
// the scripted peer on both loopback addresses; 64 MB each way with every byte checked and
// neither queue past its limit; backpressure both ways with nothing dropped; a half-close
// read as the end and still answered; a reset; a close that sends what is queued; refusal,
// deadline, cancel and drain; `deny`; a reply read whole in every split of its bytes. Each on
// the thread and Inline.
#include "korvid/net/net.h"
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid_abi/core/kv_handle.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace {

using namespace kv;

struct Env {
    TestCtx&   c;
    IoQueue    q;
    NetBackend backend;
    const char* name;
};

Handle connect(Env& e, const NetAddr& to, f64 seconds = 5.0, u32 in_limit = 256 * 1024, u32 out_limit = 256 * 1024, const void* owner = nullptr) {
    NetConnectRequest r;
    r.to = to;
    r.seconds = seconds;
    r.in_limit = in_limit;
    r.out_limit = out_limit;
    r.owner = owner;
    return net_connect(e.q, r);
}

bool wait_for(IoQueue& q, Handle h, IoCompletion* out, f64 seconds = 5.0) {
    f64 end = time_now() + seconds;
    while (q.is_pending(h) && time_now() < end) { q.pump(); time_sleep(0.0002); }
    return q.take(h, out);
}

// A connected stream, or null.
Handle open(Env& e, const NetAddr& to, u32 in_limit = 256 * 1024, u32 out_limit = 256 * 1024, const void* owner = nullptr) {
    IoCompletion done;
    Handle h = connect(e, to, 5.0, in_limit, out_limit, owner);
    if (!wait_for(e.q, h, &done) || done.status != IoStatus::Done) return Handle{};
    return done.made;
}

// Reads until `n` bytes, the end, or the time: what came, into `out` (cap at least n).
u32 read_n(IoQueue& q, Handle s, u8* out, u32 n, f64 seconds = 5.0, bool* end = nullptr) {
    u32 got = 0;
    f64 until = time_now() + seconds;
    if (end) *end = false;
    while (got < n && time_now() < until) {
        q.pump();
        i32 k = q.read(s, out + got, n - got);
        if (k < 0) { if (end) *end = true; break; }
        if (k == 0) { time_sleep(0.0002); continue; }
        got += (u32)k;
    }
    return got;
}

// Waits for the end: true when read says -1.
bool read_end(IoQueue& q, Handle s, f64 seconds = 5.0) {
    u8 b[64];
    f64 until = time_now() + seconds;
    while (time_now() < until) {
        q.pump();
        i32 k = q.read(s, b, sizeof b);
        if (k < 0) return true;
        if (k > 0) return false;
        time_sleep(0.0002);
    }
    return false;
}

// The peer's script to its end, the queue pumped meanwhile (Inline sends nothing otherwise).
bool finish(Env& e, NetPeer& p, f64 seconds = 5.0) {
    f64 until = time_now() + seconds;
    while (!atomic_load(&p.done, MO_ACQUIRE) && time_now() < until) { e.q.pump(); time_sleep(0.0005); }
    bool ok = p.finish(0.5);
    if (!ok) KV_INFO("test", "%s: the peer: %s", e.name, p.why);
    return ok;
}

void echo_both_families(Env& e) {
    TestCtx& c = e.c;
    const NetFamily families[] = {NetFamily::V4, NetFamily::V6};
    for (NetFamily f : families) {
        NetPeer peer;
        NetPeerStep steps[] = {peer_expect("hello\n"), peer_send("hi there\n"), peer_expect_end()};
        KV_CHECK(c, peer.start(steps, 3));
        Handle s = open(e, peer.at(f));
        KV_CHECK(c, !s.is_null());
        NetConnInfo info;
        KV_CHECK(c, net_conn_info(e.q, s, &info) && info.peer.family == f && info.peer.port == peer.port() && info.local.family == f);
        char said[200], want[80];
        kv_handle_describe(s.bits, said, sizeof said);
        net_addr_format(peer.at(f), want, sizeof want);
        KV_CHECK(c, strstr(said, "platform.stream") && strstr(said, want));
        if (f == NetFamily::V4) KV_INFO("test", "%s: %s", e.name, said);
        KV_CHECK(c, e.q.write(s, "hello\n", 6));
        u8 got[16] = {};
        KV_CHECK(c, read_n(e.q, s, got, 9) == 9 && !memcmp(got, "hi there\n", 9));
        e.q.shut_write(s);
        KV_CHECK(c, read_end(e.q, s)); // the peer closes after our end
        IoStreamInfo si;
        KV_CHECK(c, e.q.stream_info(s, &si) && si.ended && si.shut && si.closed && si.error == 0);
        KV_CHECK(c, si.bytes_out == 6 && si.bytes_in == 9);
        e.q.close(s);
        KV_CHECK(c, finish(e, peer, 5.0));
        if (peer.why[0]) KV_INFO("test", "%s: %s", e.name, peer.why);
    }
}

void bulk(Env& e) {
    TestCtx& c = e.c;
    const u32 total = 64u << 20;
    NetPeer peer;
    NetPeerStep steps[] = {peer_source(total), peer_shut(), peer_sink(total)};
    KV_CHECK(c, peer.start(steps, 3));
    Handle s = open(e, peer.at(NetFamily::V4), 64 * 1024, 64 * 1024);
    KV_CHECK(c, !s.is_null());
    f64 t0 = time_now();
    // In: 64 MB of the pattern, then the peer's end.
    u8 buf[32768];
    u64 got = 0;
    bool bad = false, end = false;
    f64 until = time_now() + 60.0;
    while (!end && time_now() < until) {
        e.q.pump();
        i32 k;
        while ((k = e.q.read(s, buf, sizeof buf)) > 0) {
            for (i32 i = 0; i < k; ++i) if (buf[i] != net_peer_pattern(got + (u64)i)) bad = true;
            got += (u64)k;
        }
        if (k < 0) end = true;
        else time_sleep(0.0001);
    }
    f64 t_in = time_now() - t0;
    KV_CHECK(c, end && !bad && got == total);
    // Out: 64 MB of the pattern after the peer's half-close: the stream still takes writes.
    t0 = time_now();
    u64 sent = 0;
    u64 grows = 0; // writes within room() refused while the queue grew to them
    until = time_now() + 60.0;
    while (sent < total && time_now() < until) {
        u32 room = e.q.room(s);
        u32 n = room < sizeof buf ? room : (u32)sizeof buf;
        if (n > total - sent) n = (u32)(total - sent);
        if (!n) { e.q.pump(); time_sleep(0.0001); continue; }
        for (u32 i = 0; i < n; ++i) buf[i] = net_peer_pattern(sent + i);
        if (!e.q.write(s, buf, n)) { ++grows; e.q.pump(); time_sleep(0.0001); continue; }
        sent += n;
    }
    e.q.shut_write(s);
    until = time_now() + 30.0;
    while (e.q.unsent(s) && time_now() < until) { e.q.pump(); time_sleep(0.0005); }
    f64 t_out = time_now() - t0;
    IoStreamInfo si;
    KV_CHECK(c, e.q.stream_info(s, &si) && si.bytes_out == total && si.in_high <= 64 * 1024 && si.out_high <= 64 * 1024 && si.refused == grows && si.out_cap == 64 * 1024);
    e.q.close(s);
    KV_CHECK(c, finish(e, peer, 30.0));
    if (peer.why[0]) KV_INFO("test", "%s: %s", e.name, peer.why);
    KV_INFO("test", "%s: 64 MB in %.2f s (%.0f MB/s), 64 MB out %.2f s (%.0f MB/s), queues of 64 KiB", e.name,
            t_in, 64.0 / t_in, t_out, 64.0 / t_out);
}

void backpressure(Env& e) {
    TestCtx& c = e.c;
    // A peer that never reads: the sender stops at out_limit, refused and counted, nothing dropped.
    {
        NetPeer peer;
        NetPeerFaults f;
        f.never_reads = true;
        KV_CHECK(c, peer.start(nullptr, 0, f));
        Handle s = open(e, peer.at(NetFamily::V4), 64 * 1024, 64 * 1024);
        KV_CHECK(c, !s.is_null());
        static u8 block[16384];
        u64 accepted = 0;
        f64 until = time_now() + 10.0;
        u32 refusals = 0;
        // Writes until the kernel's buffers and the queue are full and stay so.
        f64 last_progress = time_now();
        while (time_now() < until && time_now() - last_progress < 0.5) {
            e.q.pump();
            if (e.q.write(s, block, sizeof block)) { accepted += sizeof block; last_progress = time_now(); }
            else { ++refusals; time_sleep(0.001); }
        }
        IoStreamInfo si;
        bool full = e.q.stream_info(s, &si) && si.open && si.out_queued > 64 * 1024 - sizeof block && si.out_high <= 64 * 1024;
        if (!full) KV_INFO("test", "%s: not full: out %u queued of cap %u (limit %u), %llu refused, %llu sent", e.name, si.out_queued, si.out_cap, si.out_limit,
                           (unsigned long long)si.refused, (unsigned long long)si.bytes_out);
        KV_CHECK(c, full);
        KV_CHECK(c, refusals > 0 && si.refused == refusals && si.bytes_out + si.out_queued == accepted);
        KV_INFO("test", "%s: a peer that never reads: %llu bytes taken (%llu by the kernel), then refused", e.name,
                (unsigned long long)accepted, (unsigned long long)si.bytes_out);
        e.q.close(s);
        peer.finish(0.1); // it never ends of itself
    }
    // A tick that does not read: the queue fills to in_limit and the peer is held by TCP's
    // window; then everything arrives, in order.
    {
        const u32 total = 16u << 20;
        NetPeer peer;
        NetPeerStep steps[] = {peer_source(total), peer_close()};
        KV_CHECK(c, peer.start(steps, 2));
        Handle s = open(e, peer.at(NetFamily::V4), 64 * 1024, 64 * 1024);
        KV_CHECK(c, !s.is_null());
        f64 until = time_now() + 0.5;
        while (time_now() < until) { e.q.pump(); time_sleep(0.002); }
        IoStreamInfo si;
        KV_CHECK(c, e.q.stream_info(s, &si) && si.in_queued == 64 * 1024 && si.bytes_in == 0);
        u64 held = atomic_load(&peer.sent, MO_RELAXED);
        KV_CHECK(c, held < total); // the peer is held: the window and the kernel's buffers, no more
        KV_INFO("test", "%s: not read for 0.5 s: %u bytes queued, the peer held at %llu of %u", e.name, si.in_queued,
                (unsigned long long)held, total);
        u8 buf[32768];
        u64 got = 0;
        bool bad = false, end = false;
        until = time_now() + 30.0;
        while (!end && time_now() < until) {
            e.q.pump();
            i32 k;
            while ((k = e.q.read(s, buf, sizeof buf)) > 0) {
                for (i32 i = 0; i < k; ++i) if (buf[i] != net_peer_pattern(got + (u64)i)) bad = true;
                got += (u64)k;
            }
            if (k < 0) end = true; else time_sleep(0.0001);
        }
        KV_CHECK(c, end && !bad && got == total);
        e.q.close(s);
        KV_CHECK(c, finish(e, peer, 5.0));
    }
}

void half_close_and_ends(Env& e) {
    TestCtx& c = e.c;
    // The peer asks and half-closes; its end is read as the end, and the answer still goes.
    {
        NetPeer peer;
        NetPeerStep steps[] = {peer_send("question\n"), peer_shut(), peer_expect("answer\n"), peer_expect_end()};
        KV_CHECK(c, peer.start(steps, 4));
        Handle s = open(e, peer.at(NetFamily::V6));
        u8 got[32] = {};
        bool end = false;
        KV_CHECK(c, read_n(e.q, s, got, 9) == 9 && !memcmp(got, "question\n", 9));
        KV_CHECK(c, read_n(e.q, s, got, 1, 5.0, &end) == 0 && end);
        IoStreamInfo si;
        KV_CHECK(c, e.q.stream_info(s, &si) && si.ended && si.open && !si.closed);
        KV_CHECK(c, e.q.write(s, "answer\n", 7));
        e.q.shut_write(s);
        KV_CHECK(c, e.q.stream_info(s, &si) && si.closed && si.error == 0);
        KV_CHECK(c, finish(e, peer, 5.0));
        if (peer.why[0]) KV_INFO("test", "%s: %s", e.name, peer.why);
        e.q.close(s);
    }
    // A reset: -1 with Err::Reset.
    {
        NetPeer peer;
        NetPeerStep steps[] = {peer_expect("x"), peer_reset()};
        KV_CHECK(c, peer.start(steps, 2));
        Handle s = open(e, peer.at(NetFamily::V4));
        KV_CHECK(c, e.q.write(s, "x", 1));
        KV_CHECK(c, read_end(e.q, s));
        IoStreamInfo si;
        KV_CHECK(c, e.q.stream_info(s, &si) && si.closed && si.error == Err::Reset);
        KV_CHECK(c, !e.q.write(s, "y", 1));
        e.q.close(s);
        KV_CHECK(c, finish(e, peer, 5.0));
    }
    // A close with 1 MB queued: the thread sends all of it, and the end.
    {
        const u32 total = 1u << 20;
        NetPeer peer;
        NetPeerStep steps[] = {peer_wait(0.1), peer_sink(total)};
        KV_CHECK(c, peer.start(steps, 2));
        Handle s = open(e, peer.at(NetFamily::V4), 64 * 1024, 2u << 20);
        static u8 data[1u << 20];
        for (u32 i = 0; i < total; ++i) data[i] = net_peer_pattern(i);
        // A write past what the stream holds now is refused, and asks for a buffer big enough:
        // the next one goes (the queue grows from 4 KiB, Decided 6).
        bool taken = e.q.write(s, data, total);
        KV_CHECK(c, !taken);
        f64 wait = time_now() + 2.0;
        while (!taken && time_now() < wait) { e.q.pump(); time_sleep(0.0005); taken = e.q.write(s, data, total); }
        KV_CHECK(c, taken);
        e.q.close(s);
        KV_CHECK(c, e.q.read(s, data, 1) == -1 && !e.q.write(s, data, 1)); // stale at once
        f64 until = time_now() + 10.0;
        while (atomic_load(&peer.received, MO_RELAXED) < total && time_now() < until) { e.q.pump(); time_sleep(0.001); }
        KV_CHECK(c, finish(e, peer, 5.0));
        if (peer.why[0]) KV_INFO("test", "%s: %s", e.name, peer.why);
    }
}

void refused_deadline_cancel_drain(Env& e) {
    TestCtx& c = e.c;
    IoCompletion done;
    // Nobody listening: refused, at once.
    NetListener l;
    KV_CHECK(c, l.open(0));
    u16 port = l.port;
    l.close();
    KV_CHECK(c, wait_for(e.q, connect(e, net_addr_loopback(NetFamily::V4, port)), &done) && done.status == IoStatus::Failed && done.error == Err::Refused);
    // An address that does not answer (TEST-NET-1): the deadline, or the OS's refusal of the route.
    NetAddr silent;
    net_addr_parse("192.0.2.1:9", &silent);
    f64 t0 = time_now();
    KV_CHECK(c, wait_for(e.q, connect(e, silent, 0.3), &done) && done.status == IoStatus::Failed);
    KV_INFO("test", "%s: 192.0.2.1: %s after %.3f s", e.name, os_error_text(done.error), time_now() - t0);
    KV_CHECK(c, done.error != Err::TimedOut || time_now() - t0 < 1.0);
    // Cancelled while it waits: Cancelled.
    Handle h = connect(e, silent, 10.0);
    e.q.pump();
    KV_CHECK(c, e.q.cancel(h));
    KV_CHECK(c, wait_for(e.q, h, &done) && (done.status == IoStatus::Cancelled || done.status == IoStatus::Failed));
    // drain: the owner's stream is closed; the peer reads the end.
    int owner = 0;
    NetPeer peer;
    NetPeerStep steps[] = {peer_expect_end()};
    KV_CHECK(c, peer.start(steps, 1));
    Handle s = open(e, peer.at(NetFamily::V4), 4096, 4096, &owner);
    KV_CHECK(c, !s.is_null());
    e.q.drain(&owner);
    IoStreamInfo si;
    KV_CHECK(c, !e.q.stream_info(s, &si));
    for (u32 i = 0; i < 100 && !atomic_load(&peer.done, MO_ACQUIRE); ++i) { e.q.pump(); time_sleep(0.01); }
    KV_CHECK(c, finish(e, peer, 5.0));
}

// `deny` (net slice 4, H6): each class of address told apart; a literal, a name and the
// blocking twin refused; a lookup's answer with some addresses dropped connects to what is
// left, and with none left is Denied.
i32 mixed_answer(void* user, const char*, u16 port, NetFamily, NetAddrs* out, f64* after) {
    const char* const* list = (const char* const*)user;
    out->count = 0;
    for (u32 i = 0; list[i]; ++i) {
        NetAddr a;
        if (net_addr_parse(list[i], &a, port)) out->at[out->count++] = a;
    }
    *after = 0.0;
    return 0;
}

void deny(Env& e) {
    TestCtx& c = e.c;
    struct Row { const char* addr; u8 classes; };
    const Row rows[] = {
        {"127.0.0.1", kNetDenyLoopback}, {"127.9.8.7", kNetDenyLoopback}, {"0.0.0.0", kNetDenyLoopback},
        {"10.1.2.3", kNetDenyPrivate}, {"172.16.0.1", kNetDenyPrivate}, {"172.31.255.255", kNetDenyPrivate},
        {"172.32.0.1", 0}, {"172.15.0.1", 0}, {"192.168.1.1", kNetDenyPrivate}, {"192.169.0.1", 0},
        {"169.254.1.1", kNetDenyLinkLocal}, {"8.8.8.8", 0}, {"93.184.216.34", 0},
        {"::1", kNetDenyLoopback}, {"::", kNetDenyLoopback}, {"::2", 0}, {"fc00::1", kNetDenyPrivate},
        {"fdff::1", kNetDenyPrivate}, {"fe80::1", kNetDenyLinkLocal}, {"febf::1", kNetDenyLinkLocal},
        {"fec0::1", 0}, {"2001:db8::1", 0}, {"::ffff:127.0.0.1", kNetDenyLoopback},
        {"::ffff:192.168.0.1", kNetDenyPrivate}, {"::ffff:8.8.8.8", 0},
    };
    for (const Row& r : rows) {
        NetAddr a;
        bool parsed = net_addr_parse(r.addr, &a, 80);
        KV_CHECK(c, parsed && net_addr_classes(a) == r.classes);
        if (!parsed || net_addr_classes(a) != r.classes) KV_INFO("test", "%s: classes %u, want %u", r.addr, (unsigned)net_addr_classes(a), (unsigned)r.classes);
    }
    NetPeer peer;
    NetPeerStep steps[] = {peer_expect("ping\n"), peer_send("pong\n"), peer_expect_end()};
    KV_CHECK(c, peer.start(steps, 3));
    u16 port = peer.at(NetFamily::V4).port;
    IoCompletion done;
    // A literal, by address and as the host's text; a name that is loopback.
    NetConnectRequest r;
    r.to = peer.at(NetFamily::V4);
    r.deny = kNetDenyLoopback;
    KV_CHECK(c, wait_for(e.q, net_connect(e.q, r), &done) && done.status == IoStatus::Failed && done.error == Err::Denied);
    r = NetConnectRequest{};
    r.host = "127.0.0.1";
    r.port = port;
    r.deny = kNetDenyLocal;
    KV_CHECK(c, wait_for(e.q, net_connect(e.q, r), &done) && done.status == IoStatus::Failed && done.error == Err::Denied);
    r.host = "localhost";
    KV_CHECK(c, wait_for(e.q, net_connect(e.q, r), &done) && done.status == IoStatus::Failed && done.error == Err::Denied);
    NetStream ns;
    i32 err = 0;
    KV_CHECK(c, !net_connect_now("localhost", port, &ns, 5.0, &err, nullptr, kNetDenyLoopback) && err == Err::Denied);
    // A name whose answer is part private, part loopback: denying the private leaves loopback.
    const char* mixed[] = {"10.255.0.9", "192.168.77.1", "127.0.0.1", nullptr};
    NetSeams seams;
    seams.answer = mixed_answer;
    seams.user = (void*)mixed;
    net_set_seams(e.q, seams);
    r = NetConnectRequest{};
    r.host = "mixed.test";
    r.port = port;
    r.deny = kNetDenyPrivate | kNetDenyLinkLocal;
    KV_CHECK(c, wait_for(e.q, net_connect(e.q, r), &done) && done.status == IoStatus::Done && !done.made.is_null());
    Handle s = done.made;
    KV_CHECK(c, e.q.write(s, "ping\n", 5));
    u8 got[8] = {};
    KV_CHECK(c, read_n(e.q, s, got, 5) == 5 && !memcmp(got, "pong\n", 5));
    e.q.close(s);
    r.deny = kNetDenyLocal;
    KV_CHECK(c, wait_for(e.q, net_connect(e.q, r), &done) && done.status == IoStatus::Failed && done.error == Err::Denied);
    net_set_seams(e.q, NetSeams{});
    KV_CHECK(c, finish(e, peer, 5.0));
}

struct Split { Env* e; bool ok; };

// A reply in two pieces (or a byte at a time) is read whole.
bool split_run(void* user, const NetPeerStep* steps, u32 count) {
    Split& sp = *(Split*)user;
    Env& e = *sp.e;
    NetPeer peer;
    if (!peer.start(steps, count)) return false;
    Handle s = open(e, peer.at(NetFamily::V4));
    u8 got[64] = {};
    bool end = false;
    u32 n = read_n(e.q, s, got, sizeof got, 5.0, &end);
    bool ok = end && n == 18 && !memcmp(got, "line one\nline two\n", 18);
    e.q.close(s);
    ok = finish(e, peer, 5.0) && ok;
    if (!ok) KV_INFO("test", "%s: a split run read %u bytes (%s)", e.name, n, peer.why);
    return ok;
}

void every_split(Env& e) {
    NetPeerStep steps[] = {peer_send("x"), peer_close()};
    Split sp{&e, true};
    KV_CHECK(e.c, net_peer_every_split(steps, 2, 0, "line one\nline two\n", split_run, &sp));
}

void run(TestCtx& c, NetBackend backend) {
    Env e{c, IoQueue{}, backend, backend == NetBackend::Inline ? "inline" : "thread"};
    KV_CHECK(c, e.q.init(mem_general(), 16, IoBackend::Sync) && net_attach(e.q, nullptr, 16, backend));
    echo_both_families(e);
    half_close_and_ends(e);
    refused_deadline_cancel_drain(e);
    deny(e);
    every_split(e);
    backpressure(e);
    bulk(e);
    NetStats st;
    KV_CHECK(c, net_stats(e.q, &st) && st.conns_open == 0);
    KV_INFO("test", "%s: %llu connects (%llu failed), %llu passes, %llu sleeps, %llu wakes from the main thread", e.name,
            (unsigned long long)st.connects, (unsigned long long)st.connects_failed, (unsigned long long)st.passes,
            (unsigned long long)st.sleeps, (unsigned long long)st.main_wakes);
    if (backend == NetBackend::Thread) KV_CHECK(c, st.main_wakes <= st.sleeps);
    e.q.free();
}

} // namespace

void test_conn(TestCtx& c) {
    c.begin("conn");
    run(c, NetBackend::Thread);
    run(c, NetBackend::Inline);
}
