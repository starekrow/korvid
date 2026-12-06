// The pool and redirects (net slice 4 milestone 3: H9, H10, H6), against the scripted peer.
// A connection reused, and the head that says so; Close and Fresh; every response that may
// not be pooled; the server's Keep-Alive timeout; a request resent once on a new connection
// when a reused one ends before a byte, and not when resend or the method forbids it; six a
// host as two, the waiting served in priority order; the pool's total, the idle connection
// used longest ago closed for a newcomer; http_pool_close by host. Redirects: each code's
// method and body, a relative Location, the connection kept for the next hop, secrets
// dropped at an origin change and kept within one, a body drained past drain_bytes, every
// refusal, and https to http and a request's own tls to another host. Each on the thread
// and Inline.
#include "korvid/http/http.h"
#include "korvid/net/net.h"
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace kv {
struct NetTlsBackend;
void net_tls_use(const NetTlsBackend*);
const NetTlsBackend* net_tls_os();
}

namespace http_pool_tests {

using namespace kv;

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

void pump_for(Env& e, f64 seconds) {
    f64 end = time_now() + seconds;
    while (time_now() < end) { e.q.pump(); time_sleep(0.0005); }
}

// Pumps until the peer has run its script, or the time is up: true if it did.
bool peer_done(Env& e, NetPeer& p, f64 seconds) {
    f64 end = time_now() + seconds;
    while (!atomic_load(&p.done, MO_ACQUIRE) && time_now() < end) { e.q.pump(); time_sleep(0.0005); }
    return atomic_load(&p.done, MO_ACQUIRE) != 0;
}

u64 connects(Env& e) {
    NetStats st;
    net_stats(e.q, &st);
    return st.connects;
}

// A request, waited for: its completion, and its response when it is one.
struct Got {
    IoCompletion c{};
    HttpResponse r;
    HttpFailure  f;
    bool         done = false;  // Done, with a response
    bool         failed = false; // Failed, with a failure
};

Got ask(Env& e, const HttpRequest& r, f64 seconds = 5.0) {
    Got g;
    Handle h = http_request(e.q, r);
    if (h.is_null() || !wait_for(e.q, h, &g.c, seconds)) return g;
    g.done = http_result(g.c, &g.r);
    g.failed = http_failure(g.c, &g.f);
    return g;
}

bool body_is(const Got& g, const char* text) {
    return g.c.bytes.data && g.c.bytes.size == strlen(text) && !memcmp(g.c.bytes.data, text, g.c.bytes.size);
}

void say(Env& e, const char* what, const Got& g) {
    KV_ERROR("test", "%s: %s: status %d error %s code %u redirects %u reused %d; failure %s \"%s\"", e.name, what, (int)g.c.status,
             os_error_name(g.c.error), g.done ? g.r.code : g.f.code, g.done ? g.r.redirects : 0u, g.done ? g.r.reused : 0, http_stage_name(g.f.stage), g.f.why);
}

const char* kOk = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok";

// ---- the pool ----

void reuse(Env& e) {
    TestCtx& c = e.c;
    char url[96];
    // Two requests, one connection; the second's head as the first's, and no Connection.
    {
        NetPeerStep steps[] = {peer_expect_head("GET /1 HTTP/1.1\n!Connection"), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\na1"),
                               peer_expect_head("GET /2 HTTP/1.1\nAuthorization: Bearer t\n!Connection"),
                               peer_send("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nb2"), peer_expect_end()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 5));
        u64 before = connects(e);
        HttpRequest r;
        format(url, sizeof url, "http://127.0.0.1:%u/1", (unsigned)p.port());
        r.url = url;
        Got a = ask(e, r);
        KV_CHECK(c, a.done && a.r.code == 200 && body_is(a, "a1") && !a.r.reused);
        format(url, sizeof url, "http://127.0.0.1:%u/2", (unsigned)p.port());
        HttpHeader auth[] = {{"Authorization", "Bearer t"}};
        r.headers = Span<const HttpHeader>(auth, 1);
        Got b = ask(e, r);
        KV_CHECK(c, b.done && b.r.code == 200 && body_is(b, "b2") && b.r.reused);
        if (!b.done || !b.r.reused) say(e, "reused", b);
        KV_CHECK(c, connects(e) - before == 1);
        http_pool_close(e.q);
        KV_CHECK(c, peer_done(e, p, 3.0) && p.finish(1.0));
        if (!p.ok) KV_ERROR("test", "%s: reuse: %s", e.name, p.why);
        a.c.bytes.free();
        b.c.bytes.free();
    }
    // Close: Connection: close sent, never pooled. Two connections, each closed by the client.
    {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1\nConnection: close"), peer_send(kOk), peer_expect_end()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3, NetPeerFaults{}, 2));
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        r.reuse = HttpReuse::Close;
        for (int i = 0; i < 2; ++i) {
            Got g = ask(e, r);
            KV_CHECK(c, g.done && g.r.code == 200 && !g.r.reused);
            g.c.bytes.free();
        }
        KV_CHECK(c, peer_done(e, p, 3.0) && p.finish(1.0));
    }
    // Fresh: a new connection with one idle beside it. The peer serves one connection at a
    // time, so the second waits until the pool's close lets the first go; a connection in
    // use is left alone by the close.
    {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1\n!Connection"), peer_send(kOk), peer_expect_end()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3, NetPeerFaults{}, 2));
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        Got a = ask(e, r);
        KV_CHECK(c, a.done && !a.r.reused);
        r.reuse = HttpReuse::Fresh;
        Handle h = http_request(e.q, r);
        pump_for(e, 0.05);
        KV_CHECK(c, e.q.is_pending(h));
        http_pool_close(e.q);
        IoCompletion done;
        HttpResponse resp;
        KV_CHECK(c, wait_for(e.q, h, &done) && http_result(done, &resp) && resp.code == 200 && !resp.reused);
        done.bytes.free();
        a.c.bytes.free();
        http_pool_close(e.q);
        KV_CHECK(c, peer_done(e, p, 3.0) && p.finish(1.0));
    }
    // Never pooled: the server's close, HTTP/1.0, a Keep-Alive timeout of a second, a
    // tolerated head. The peer waits for the client to close each.
    const char* answers[] = {
        "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 2\r\n\r\nok",
        "HTTP/1.0 200 OK\r\nContent-Length: 2\r\n\r\nok",
        "HTTP/1.1 200 OK\r\nKeep-Alive: timeout=1\r\nContent-Length: 2\r\n\r\nok",
        "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nContent-Length: 2\r\n\r\nok",
    };
    for (const char* answer : answers) {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send(answer), peer_expect_end()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3, NetPeerFaults{}, 2));
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        for (int i = 0; i < 2; ++i) {
            Got g = ask(e, r);
            KV_CHECK(c, g.done && g.r.code == 200 && !g.r.reused && body_is(g, "ok"));
            if (!g.done || g.r.reused) say(e, answer, g);
            g.c.bytes.free();
        }
        KV_CHECK(c, peer_done(e, p, 3.0) && p.finish(1.0));
    }
    // The server's Keep-Alive timeout less a second: closed after about a second idle.
    {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send("HTTP/1.1 200 OK\r\nKeep-Alive: timeout=2, max=5\r\nContent-Length: 2\r\n\r\nok"),
                               peer_expect_end()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3));
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        Got g = ask(e, r);
        f64 t0 = time_now();
        KV_CHECK(c, g.done);
        KV_CHECK(c, peer_done(e, p, 4.0) && p.finish(1.0));
        f64 took = time_now() - t0;
        KV_CHECK(c, took > 0.7 && took < 2.5);
        if (took <= 0.7 || took >= 2.5) KV_ERROR("test", "%s: idle for %.2f s, not about 1", e.name, took);
        g.c.bytes.free();
    }
}

// A reused connection that ends before a byte of response: sent again on a new one when
// resend allows; a failure when it does not.
void resend(Env& e) {
    TestCtx& c = e.c;
    char url[96];
    struct Case { const char* method; HttpResend resend; bool again; };
    const Case cases[] = {{"GET", HttpResend::Safe, true}, {"GET", HttpResend::Never, false}, {"POST", HttpResend::Safe, false}, {"POST", HttpResend::Always, true}};
    for (const Case& k : cases) {
        NetPeerStep steps[] = {peer_expect_head(""), peer_send(kOk), peer_expect_head(""), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 4, NetPeerFaults{}, 2));
        format(url, sizeof url, "http://127.0.0.1:%u/r", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        Got a = ask(e, r);
        KV_CHECK(c, a.done && !a.r.reused);
        r.method = k.method;
        r.resend = k.resend;
        Got b = ask(e, r);
        if (k.again) KV_CHECK(c, b.done && b.r.code == 200 && !b.r.reused && p.taken == 2);
        else KV_CHECK(c, b.failed && b.c.error == Err::HttpTruncated && b.f.stage == HttpStage::Head);
        if (k.again ? !b.done : !b.failed) say(e, k.method, b);
        http_pool_close(e.q);
        p.abandon(); // the second connection's second head never comes when resent
        a.c.bytes.free();
        b.c.bytes.free();
    }
}

// A queue of its own: two a host, three in all.
void limits(TestCtx& c, NetBackend backend, const char* name) {
    Env e{c, IoQueue{}, name};
    HttpConfig cfg;
    cfg.per_host = 2;
    cfg.pool = 3;
    cfg.idle = 5.0;
    KV_CHECK(c, e.q.init(mem_general(), 16, IoBackend::Sync) && net_attach(e.q, nullptr, 64, backend) && http_attach(e.q, nullptr, cfg));
    char url[96];
    // Four at once: two connect, two wait, and the waiting go in priority order.
    {
        NetPeerStep steps[] = {peer_expect_head(""), peer_send("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 2\r\n\r\nok"), peer_expect_end()};
        NetPeerFaults f;
        f.accept_after = 0.3;
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3, f, 4));
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        u64 before = connects(e);
        Handle h[4];
        const IoPriority prio[4] = {IoPriority::Normal, IoPriority::Normal, IoPriority::Low, IoPriority::High};
        for (int i = 0; i < 4; ++i) {
            HttpRequest r;
            r.url = url;
            r.priority = prio[i];
            h[i] = http_request(e.q, r);
        }
        pump_for(e, 0.15);
        KV_CHECK(c, connects(e) - before == 2);
        // The peer serves its connections one at a time, in the order they came, so the order
        // they finish in is the order they connected in. Time enough for four in turn on a
        // machine running every suite at once.
        f64 at[4] = {};
        f64 t0 = time_now(), end = t0 + 15.0;
        u32 left = 4;
        while (left && time_now() < end) {
            e.q.pump();
            for (int i = 0; i < 4; ++i) {
                IoCompletion done;
                if (at[i] == 0.0 && !e.q.is_pending(h[i]) && e.q.take(h[i], &done)) {
                    at[i] = time_now();
                    --left;
                    HttpResponse resp;
                    KV_CHECK(c, http_result(done, &resp) && resp.code == 200);
                    done.bytes.free();
                }
            }
            time_sleep(0.0002);
        }
        KV_CHECK(c, !left && at[3] < at[2]); // High before Low, though asked after it
        if (left || at[3] >= at[2])
            KV_ERROR("test", "%s: two a host: %u of 4 left; done at %.3f, %.3f, %.3f (Low), %.3f (High) s (0: not done)", name, left,
                     at[0] ? at[0] - t0 : 0.0, at[1] ? at[1] - t0 : 0.0, at[2] ? at[2] - t0 : 0.0, at[3] ? at[3] - t0 : 0.0);
        KV_CHECK(c, connects(e) - before == 4);
        KV_CHECK(c, peer_done(e, p, 3.0) && p.finish(1.0));
    }
    // Three idle to three peers; a fourth closes the one used longest ago.
    {
        NetPeerStep steps[] = {peer_expect_head(""), peer_send(kOk), peer_expect_end()};
        NetPeer p[4];
        for (NetPeer& one : p) KV_CHECK(c, one.start(steps, 3));
        for (int i = 0; i < 4; ++i) {
            format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p[i].port());
            HttpRequest r;
            r.url = url;
            Got g = ask(e, r);
            KV_CHECK(c, g.done && g.r.code == 200);
            g.c.bytes.free();
            pump_for(e, 0.01);
        }
        KV_CHECK(c, peer_done(e, p[0], 2.0) && p[0].finish(1.0));
        KV_CHECK(c, !atomic_load(&p[1].done, MO_ACQUIRE) && !atomic_load(&p[2].done, MO_ACQUIRE) && !atomic_load(&p[3].done, MO_ACQUIRE));
        // A host the pool has nothing of: nothing closed. Then this one's: every idle one.
        http_pool_close(e.q, "example.com");
        pump_for(e, 0.1);
        KV_CHECK(c, !atomic_load(&p[1].done, MO_ACQUIRE));
        http_pool_close(e.q, "127.0.0.1");
        for (int i = 1; i < 4; ++i) KV_CHECK(c, peer_done(e, p[i], 2.0) && p[i].finish(1.0));
    }
    http_detach(e.q);
    net_detach(e.q);
    e.q.free();
}

// ---- redirects ----

void redirects(Env& e) {
    TestCtx& c = e.c;
    char url[128];
    // A relative Location on the same connection; the drained body; a secret kept within the origin.
    {
        NetPeerStep steps[] = {peer_expect_head("GET /a HTTP/1.1\nAuthorization: Bearer t"), peer_send("HTTP/1.1 302 Found\r\nLocation: b/../c?x=1\r\nContent-Length: 4\r\n\r\nmove"),
                               peer_expect_head("GET /c?x=1 HTTP/1.1\nAuthorization: Bearer t"), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\ndone"),
                               peer_expect_end()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 5));
        format(url, sizeof url, "http://127.0.0.1:%u/a", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        HttpHeader auth[] = {{"Authorization", "Bearer t"}};
        r.headers = Span<const HttpHeader>(auth, 1);
        Got g = ask(e, r);
        KV_CHECK(c, g.done && g.r.code == 200 && body_is(g, "done") && g.r.redirects == 1 && g.r.reused && strstr(g.r.url, "/c?x=1"));
        if (!g.done || g.r.redirects != 1) say(e, "relative", g);
        http_pool_close(e.q);
        KV_CHECK(c, peer_done(e, p, 3.0) && p.finish(1.0));
        g.c.bytes.free();
    }
    // Each code's method and body.
    struct Case { const char* method; u16 code; u32 flags; const char* second; bool body; };
    const Case cases[] = {
        {"POST", 303, 0, "GET /n HTTP/1.1\n!Content-Length\n!Content-Type", false},
        {"PUT", 303, 0, "GET /n HTTP/1.1\n!Content-Type", false},
        {"HEAD", 303, 0, "HEAD /n HTTP/1.1", false},
        {"POST", 302, 0, "GET /n HTTP/1.1\n!Content-Type", false},
        {"POST", 301, 0, "GET /n HTTP/1.1\n!Content-Type", false},
        {"POST", 301, kHttpKeepMethod, "POST /n HTTP/1.1\nContent-Type: text/plain\nContent-Length: 3", true},
        {"PUT", 302, 0, "PUT /n HTTP/1.1\nContent-Type: text/plain", true},
        {"POST", 307, 0, "POST /n HTTP/1.1\nContent-Type: text/plain\nContent-Length: 3", true},
        {"POST", 308, 0, "POST /n HTTP/1.1\nContent-Type: text/plain", true},
    };
    for (const Case& k : cases) {
        char first[64], answer[160];
        format(first, sizeof first, "%s /o HTTP/1.1", k.method);
        format(answer, sizeof answer, "HTTP/1.1 %u Moved\r\nLocation: /n\r\nContent-Length: 0\r\n\r\n", (unsigned)k.code);
        bool head = !strcmp(k.method, "HEAD");
        NetPeerStep steps[8];
        u32 n = 0;
        steps[n++] = peer_expect_head(first);
        if (!head) steps[n++] = peer_expect_body("abc");
        steps[n++] = peer_send(answer);
        steps[n++] = peer_expect_head(k.second);
        if (k.body) steps[n++] = peer_expect_body("abc");
        steps[n++] = peer_send(head ? "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n" : kOk);
        steps[n++] = peer_expect_end();
        NetPeer p;
        KV_CHECK(c, p.start(steps, n));
        format(url, sizeof url, "http://127.0.0.1:%u/o", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        r.method = k.method;
        r.flags = k.flags;
        HttpHeader ct[] = {{"Content-Type", "text/plain"}};
        r.headers = Span<const HttpHeader>(ct, 1);
        if (!head) r.body = HttpBody::memory(Span<const u8>((const u8*)"abc", 3));
        Got g = ask(e, r);
        KV_CHECK(c, g.done && g.r.code == 200 && g.r.redirects == 1);
        http_pool_close(e.q);
        bool fin = peer_done(e, p, 3.0) && p.finish(1.0);
        KV_CHECK(c, fin);
        if (!g.done || !fin) { say(e, first, g); KV_ERROR("test", "%s: %u: %s; head %s", e.name, (unsigned)k.code, p.why, p.head); }
        g.c.bytes.free();
    }
    // Another origin (a port of its own): the secrets dropped, the rest kept.
    {
        NetPeerStep to_steps[] = {peer_expect_head("GET /x HTTP/1.1\n!Authorization\n!Cookie\n!X-Secret\nX-Keep: 1"), peer_send(kOk), peer_close()};
        NetPeer to;
        KV_CHECK(c, to.start(to_steps, 3));
        char answer[160];
        format(answer, sizeof answer, "HTTP/1.1 302 Found\r\nLocation: http://localhost:%u/x\r\nContent-Length: 0\r\n\r\n", (unsigned)to.port());
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1\nAuthorization: Basic eDp5\nCookie: c=1\nX-Secret: s"), peer_send(answer), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3));
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        HttpHeader hs[] = {{"Authorization", "Basic eDp5"}, {"Cookie", "c=1"}, {"X-Secret", "s", true}, {"X-Keep", "1"}};
        r.headers = Span<const HttpHeader>(hs, 4);
        Got g = ask(e, r);
        KV_CHECK(c, g.done && g.r.code == 200 && g.r.redirects == 1 && !g.r.reused);
        if (!g.done) say(e, "origin", g);
        KV_CHECK(c, p.finish(2.0) && to.finish(2.0));
        if (!to.ok) KV_ERROR("test", "%s: origin: %s; head %s", e.name, to.why, to.head);
        g.c.bytes.free();
    }
    // A body past drain_bytes: its connection closed, the next hop on a new one.
    {
        NetPeerStep to_steps[] = {peer_expect_head("GET /after HTTP/1.1"), peer_send(kOk), peer_close()};
        NetPeer to;
        KV_CHECK(c, to.start(to_steps, 3));
        char answer[160];
        format(answer, sizeof answer, "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%u/after\r\nContent-Length: 300000\r\n\r\n", (unsigned)to.port());
        NetPeerStep steps[] = {peer_expect_head(""), peer_send(answer), peer_source(300000), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 4));
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        Got g = ask(e, r);
        KV_CHECK(c, g.done && g.r.code == 200 && body_is(g, "ok") && g.r.redirects == 1);
        if (!g.done) say(e, "drained", g);
        p.finish(2.0); // its source may meet the close
        KV_CHECK(c, to.finish(2.0));
        g.c.bytes.free();
    }
    // The 3xx is the answer: no Location, or redirects 0.
    {
        NetPeerStep steps[] = {peer_expect_head(""), peer_send("HTTP/1.1 302 Found\r\nContent-Length: 4\r\n\r\nhere"), peer_expect_head(""),
                               peer_send("HTTP/1.1 301 Moved\r\nLocation: /else\r\nContent-Length: 4\r\n\r\nhere"), peer_expect_end()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 5));
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        Got a = ask(e, r);
        KV_CHECK(c, a.done && a.r.code == 302 && body_is(a, "here") && a.r.redirects == 0);
        r.redirects = 0;
        Got b = ask(e, r);
        KV_CHECK(c, b.done && b.r.code == 301 && body_is(b, "here") && b.r.redirects == 0);
        http_pool_close(e.q);
        KV_CHECK(c, peer_done(e, p, 3.0) && p.finish(1.0));
        a.c.bytes.free();
        b.c.bytes.free();
    }
    // Refused: each a failure at the stage Redirect, with the 3xx's code.
    char long_loc[200];
    format(long_loc, sizeof long_loc, "HTTP/1.1 302 Found\r\nLocation: /%0100d\r\nContent-Length: 0\r\n\r\n", 7);
    struct Refusal { const char* answers[3]; u32 count; u8 redirects; bool small_urls; const char* what; };
    const Refusal refusals[] = {
        {{"HTTP/1.1 302 Found\r\nLocation: ftp://127.0.0.1/f\r\nContent-Length: 0\r\n\r\n"}, 1, 5, false, "another scheme"},
        {{"HTTP/1.1 302 Found\r\nLocation: http://u:p@127.0.0.1/f\r\nContent-Length: 0\r\n\r\n"}, 1, 5, false, "userinfo"},
        {{"HTTP/1.1 302 Found\r\nLocation: /a\r\nLocation: /b\r\nContent-Length: 0\r\n\r\n"}, 1, 5, false, "two Locations"},
        {{"HTTP/1.1 302 Found\r\nLocation: /two\r\nContent-Length: 0\r\n\r\n", "HTTP/1.1 302 Found\r\nLocation: /one\r\nContent-Length: 0\r\n\r\n"}, 2, 5, false, "a loop"},
        {{"HTTP/1.1 302 Found\r\nLocation: /2\r\nContent-Length: 0\r\n\r\n", "HTTP/1.1 302 Found\r\nLocation: /3\r\nContent-Length: 0\r\n\r\n",
          "HTTP/1.1 302 Found\r\nLocation: /4\r\nContent-Length: 0\r\n\r\n"}, 3, 2, false, "one too many"},
        {{long_loc}, 1, 5, true, "past url_bytes"},
    };
    for (const Refusal& k : refusals) {
        NetPeerStep steps[8];
        u32 n = 0;
        for (u32 i = 0; i < k.count; ++i) { steps[n++] = peer_expect_head(""); steps[n++] = peer_send(k.answers[i]); }
        steps[n++] = peer_expect_end();
        NetPeer p;
        KV_CHECK(c, p.start(steps, n));
        format(url, sizeof url, "http://127.0.0.1:%u/one", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        r.redirects = k.redirects;
        HttpCaps caps;
        caps.url_bytes = 64;
        if (k.small_urls) r.caps = &caps;
        Got g = ask(e, r);
        bool ok = g.failed && g.c.error == Err::HttpRedirect && g.f.stage == HttpStage::Redirect && g.f.code == 302;
        KV_CHECK(c, ok);
        if (!ok) say(e, k.what, g);
        http_pool_close(e.q);
        KV_CHECK(c, peer_done(e, p, 3.0) && p.finish(1.0));
        g.c.bytes.free();
    }
}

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

// The TLS listener's side of one exchange: the arrival, its head, `answer`, a close.
bool tls_serve(Env& e, const void* owner, const char* answer) {
    Handle s;
    f64 end = time_now() + 5.0;
    while (time_now() < end && s.is_null()) {
        e.q.pump();
        Span<const IoCompletion> list = e.q.completions(owner);
        if (list.len) {
            IoCompletion a = list[0];
            e.q.reap(a.request);
            if (!a.made.is_null() && a.status == IoStatus::Done) s = a.made;
        }
        time_sleep(0.0005);
    }
    if (s.is_null()) return false;
    char got[2048] = {};
    u32 n = 0;
    while (time_now() < end && !strstr(got, "\r\n\r\n")) {
        e.q.pump();
        i32 k = e.q.read(s, got + n, sizeof got - 1 - n);
        if (k > 0) n += (u32)k; else time_sleep(0.0005);
    }
    e.q.write(s, answer, (u32)strlen(answer));
    e.q.close(s);
    return true;
}

// https to http, refused and then allowed; a request's own tls to another host, refused.
void tls_redirects(Env& e) {
    TestCtx& c = e.c;
    if (!net_tls_backend_name()) { KV_INFO("test", "%s: no TLS backend: https redirects skipped", e.name); return; }
    Data id("server.p12"), root("root.pem");
    NetTls server;
    server.identity.pkcs12 = id.span();
    server.identity.password = "korvid-test";
    NetListenRequest lr;
    lr.tls = &server;
    int owner = 0;
    lr.owner = &owner;
    IoCompletion done;
    KV_CHECK(c, wait_for(e.q, net_listen(e.q, lr), &done) && done.status == IoStatus::Done);
    Handle listener = done.made;
    NetListenerInfo li;
    net_listener_info(e.q, listener, &li);
    NetTls trust;
    trust.trust = NetTrust::Only;
    trust.roots = root.span();
    NetPeerStep plain_steps[] = {peer_expect_head("GET /plain HTTP/1.1"), peer_send(kOk), peer_close()};
    NetPeer plain;
    KV_CHECK(c, plain.start(plain_steps, 3));
    char url[96], down[160], other[160];
    format(url, sizeof url, "https://localhost:%u/s", (unsigned)li.port);
    format(down, sizeof down, "HTTP/1.1 302 Found\r\nLocation: http://localhost:%u/plain\r\nContent-Length: 0\r\n\r\n", (unsigned)plain.port());
    format(other, sizeof other, "HTTP/1.1 302 Found\r\nLocation: https://127.0.0.1:%u/s\r\nContent-Length: 0\r\n\r\n", (unsigned)li.port);
    struct Case { const char* answer; u32 flags; bool follows; const char* what; };
    const Case cases[] = {{down, 0, false, "https to http"}, {other, 0, false, "own tls, another host"}, {down, kHttpAllowDowngrade, true, "https to http, allowed"}};
    for (const Case& k : cases) {
        HttpRequest r;
        r.url = url;
        r.tls = &trust;
        r.flags = k.flags;
        r.reuse = HttpReuse::Close;
        Handle h = http_request(e.q, r);
        KV_CHECK(c, tls_serve(e, &owner, k.answer));
        Got g;
        g.done = wait_for(e.q, h, &g.c) && http_result(g.c, &g.r);
        http_failure(g.c, &g.f);
        bool ok = k.follows ? g.done && g.r.code == 200 && g.r.redirects == 1
                            : g.c.status == IoStatus::Failed && g.c.error == Err::HttpRedirect && g.f.stage == HttpStage::Redirect;
        KV_CHECK(c, ok);
        if (!ok) say(e, k.what, g);
        g.c.bytes.free();
    }
    KV_CHECK(c, plain.finish(2.0));
    net_close_listener(e.q, listener);
    e.q.drain(&owner);
}

void run(TestCtx& c, NetBackend backend, const char* name) {
    c.begin(name);
    Env e{c, IoQueue{}, name};
    KV_CHECK(c, e.q.init(mem_general(), 16, IoBackend::Sync) && net_attach(e.q, nullptr, 64, backend) && http_attach(e.q, nullptr));
    reuse(e);
    resend(e);
    redirects(e);
    tls_redirects(e);
    http_detach(e.q);
    NetStats st;
    f64 end = time_now() + 2.0; // the pool's connections, closed at detach, leave in net's next pass
    while (net_stats(e.q, &st) && st.conns_open && time_now() < end) { e.q.pump(); time_sleep(0.0005); }
    KV_CHECK(c, st.conns_open == 0);
    net_detach(e.q);
    e.q.free();
    char limits_name[64];
    format(limits_name, sizeof limits_name, "%s, two a host", name);
    c.begin(limits_name);
    limits(c, backend, name);
}

} // namespace http_pool_tests

void test_pool(kv::TestCtx& c) {
    kv::net_tls_use(kv::net_tls_os());
    http_pool_tests::run(c, kv::NetBackend::Thread, "http pool (thread)");
    http_pool_tests::run(c, kv::NetBackend::Inline, "http pool (inline)");
    kv::net_tls_use(nullptr);
}
