// Requests on the queue (net slice 4 milestone 2: H1, H3, H14, H15's http_get_now, H21):
// against the scripted peer, each request's head checked as the peer reads it, each
// response's result as the owner reaps it. The outcomes (200, 404, a body from memory,
// read to the close, a large body, the sink's cap, a malformed head, a cut, a reset, a
// refused connect, a URL that is not one, a request refused at the call), every time limit,
// a cancel at every stage and a drain, each completing exactly once. https against a TLS
// listener on the same queue with the tests' certificates. Each on the thread and Inline.
// The blocking twin against the same peer. KV_NET_LIVE=1 adds a real https host.
#include "korvid/http/http.h"
#include "korvid/net/net.h"
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <stdlib.h>
#include <string.h>

namespace kv {
struct NetTlsBackend;
void net_tls_use(const NetTlsBackend*);
const NetTlsBackend* net_tls_os();
}

namespace {

using namespace kv;

struct Env {
    TestCtx&    c;
    IoQueue     q;
    NetBackend  backend;
    const char* name;
};

// Waits for `h` and takes its completion; false if it never came.
bool wait_for(IoQueue& q, Handle h, IoCompletion* out, f64 seconds = 5.0) {
    f64 end = time_now() + seconds;
    while (q.is_pending(h) && time_now() < end) { q.pump(); time_sleep(0.0002); }
    return q.take(h, out);
}

// One request against a script: the completion, the peer finished.
struct Ran {
    IoCompletion c{};
    bool         came = false;
    bool         peer_ok = false;
    char         why[200] = {};
    char         head[4096] = {};
};

Ran run_one(Env& e, HttpRequest r, const NetPeerStep* steps, u32 n, f64 seconds = 5.0, NetPeerFaults f = NetPeerFaults{}) {
    Ran out;
    NetPeer p;
    if (!p.start(steps, n, f)) return out;
    char url[256];
    format(url, sizeof url, r.url ? r.url : "http://127.0.0.1:%u/", (unsigned)p.port());
    r.url = url;
    Handle h = http_request(e.q, r);
    out.came = !h.is_null() && wait_for(e.q, h, &out.c, seconds);
    out.peer_ok = p.finish(2.0, e.q);
    format(out.why, sizeof out.why, "%s", p.why);
    format(out.head, sizeof out.head, "%s", p.head);
    return out;
}

bool body_is(const IoCompletion& c, const char* text) {
    return c.bytes.data && c.bytes.size == strlen(text) && !memcmp(c.bytes.data, text, c.bytes.size) && c.bytes.data[c.bytes.size] == 0;
}

void report(Env& e, const char* what, const Ran& r) {
    HttpFailure f;
    http_failure(r.c, &f);
    KV_ERROR("test", "%s: %s: came %d status %d error %s; failure %s \"%s\"; peer %s; head:\n%s", e.name, what, r.came, (int)r.c.status,
             os_error_name(r.c.error), http_stage_name(f.stage), f.why, r.peer_ok ? "ok" : r.why, r.head);
}

// ---- outcomes ----

void outcomes(Env& e) {
    TestCtx& c = e.c;
    char want_head[512];
    // A GET: the engine's headers, in order; the result with its headers and body.
    {
        NetPeerStep steps[] = {peer_expect_head(""), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 5\r\nX-A: b\r\nx-a: c\r\n\r\nhello", 7, 0.002), peer_close()};
        HttpRequest r;
        r.url = "http://127.0.0.1:%u/a/b?c=d#frag";
        Ran got = run_one(e, r, steps, 3);
        HttpResponse resp;
        bool ok = got.came && got.c.status == IoStatus::Done && http_result(got.c, &resp) && resp.code == 200 && resp.ok() &&
                  !strcmp(resp.reason, "OK") && body_is(got.c, "hello") && resp.framing == HttpFraming::Length && resp.body_bytes == 5 &&
                  resp.headers.len == 3 && !strcmp(http_find(resp, "x-A"), "b") && resp.version == HttpVersion::V11 &&
                  strstr(resp.url, "/a/b?c=d") && resp.peer.port != 0 && got.peer_ok;
        const char* all[2];
        ok = ok && http_find_all(resp, "X-A", all, 2) == 2 && !strcmp(all[1], "c");
        // The head as sent: the request line, then Host, User-Agent, Accept, Accept-Encoding, Connection.
        format(want_head, sizeof want_head, "GET /a/b?c=d HTTP/1.1\nHost: 127.0.0.1:%u\nUser-Agent: korvid\nAccept: */*\nAccept-Encoding: gzip, deflate\n",
               (unsigned)resp.peer.port);
        ok = ok && !strcmp(got.head, want_head);
        if (!ok) {
            report(e, "GET", got);
            KV_ERROR("test", "result %d code %u reason '%s' body %d framing %d bytes %llu headers %u xa '%s' url '%s' port %u want:\n%s", http_result(got.c, &resp), resp.code, resp.reason,
                     body_is(got.c, "hello"), (int)resp.framing, (unsigned long long)resp.body_bytes, resp.headers.len, http_find(resp, "x-A") ? http_find(resp, "x-A") : "-", resp.url, resp.peer.port, want_head);
        }
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // A 404 is an answer.
    {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send("HTTP/1.1 404 Not Found\r\nContent-Length: 4\r\n\r\nnope"), peer_close()};
        Ran got = run_one(e, HttpRequest{}, steps, 3);
        HttpResponse resp;
        HttpFailure f;
        bool ok = got.c.status == IoStatus::Done && http_result(got.c, &resp) && resp.code == 404 && !resp.ok() && body_is(got.c, "nope") && !http_failure(got.c, &f);
        if (!ok) report(e, "404", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // A POST from memory, and a chunked answer with a trailer; the caller's headers after the engine's.
    {
        NetPeerStep steps[] = {peer_expect_head("POST /form HTTP/1.1\nContent-Type: text/plain\nContent-Length: 11\nX-Mine: 1\n!Transfer-Encoding"),
                               peer_expect_body("hello world"),
                               peer_send("HTTP/1.1 201 Created\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2;x=y\r\nde\r\n0\r\nT: v\r\n\r\n", 5), peer_close()};
        HttpHeader hs[] = {{"Content-Type", "text/plain", false}, {"X-Mine", "1", false}};
        static const char text[] = "hello world";
        HttpRequest r;
        r.method = "POST";
        r.url = "http://127.0.0.1:%u/form";
        r.headers = hs;
        r.body = HttpBody::lent(Span<const u8>((const u8*)text, 11));
        Ran got = run_one(e, r, steps, 4);
        HttpResponse resp;
        bool ok = got.c.status == IoStatus::Done && http_result(got.c, &resp) && resp.code == 201 && body_is(got.c, "abcde") &&
                  resp.framing == HttpFraming::Chunked && resp.trailers.len == 1 && !strcmp(resp.trailers[0].value, "v") && got.peer_ok;
        if (!ok) report(e, "POST", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // http_post: copied at the call.
    {
        NetPeerStep steps[] = {peer_expect_head("POST / HTTP/1.1\nContent-Type: application/json\nContent-Length: 2"), peer_expect_body("{}"),
                               peer_send("HTTP/1.1 204 No Content\r\n\r\n"), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 4));
        char url[64];
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        char body[3] = "{}";
        Handle h = http_post(e.q, url, Span<const u8>((const u8*)body, 2), "application/json", &e);
        body[0] = body[1] = 'x'; // the copy went with the call
        IoCompletion done;
        HttpResponse resp;
        KV_CHECK(c, wait_for(e.q, h, &done) && http_result(done, &resp) && resp.code == 204 && done.bytes.size == 0 && done.user == 0);
        KV_CHECK(c, p.finish(2.0));
        done.bytes.free();
    }
    // Read to the close; and a body large enough to grow and to take several passes.
    {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send("HTTP/1.1 200 OK\r\n\r\n"), peer_send("to the end", 3, 0.002), peer_close()};
        Ran got = run_one(e, HttpRequest{}, steps, 4);
        HttpResponse resp;
        KV_CHECK(c, got.c.status == IoStatus::Done && http_result(got.c, &resp) && resp.framing == HttpFraming::Close && body_is(got.c, "to the end"));
        got.c.bytes.free();
    }
    {
        const u32 big = 3u << 20;
        char head[96];
        format(head, sizeof head, "HTTP/1.1 200 OK\r\nContent-Length: %u\r\n\r\n", big);
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send(head), peer_source(big), peer_close()};
        Ran got = run_one(e, HttpRequest{}, steps, 4, 20.0);
        bool ok = got.c.status == IoStatus::Done && got.c.bytes.size == big;
        for (u32 i = 0; ok && i < big; ++i) ok = got.c.bytes.data[i] == net_peer_pattern(i);
        if (!ok) report(e, "3 MB", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // Failures: each with its stage, its error and its words.
    struct Bad { const char* what; const char* response; u64 max; HttpStage stage; i32 err; bool reset; };
    const Bad bad[] = {
        {"past max_bytes", "HTTP/1.1 200 OK\r\nContent-Length: 5000\r\n\r\n", 1000, HttpStage::Body, Err::TooBig, false},
        {"past max_bytes, read to the close", "HTTP/1.1 200 OK\r\n\r\n0123456789", 4, HttpStage::Body, Err::TooBig, false},
        {"not HTTP", "ICY 200 OK\r\n\r\n", 0, HttpStage::Head, Err::Malformed, false},
        {"two framings", "HTTP/1.1 200 OK\r\nContent-Length: 3\r\nTransfer-Encoding: chunked\r\n\r\n", 0, HttpStage::Head, Err::Malformed, false},
        {"cut short", "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nhalf", 0, HttpStage::Body, Err::HttpTruncated, false},
        {"cut in the head", "HTTP/1.1 200 OK\r\nContent-Le", 0, HttpStage::Head, Err::HttpTruncated, false},
        {"reset", "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nhalf", 0, HttpStage::Body, Err::Reset, true},
    };
    for (const Bad& b : bad) {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send(b.response), peer_wait(0.05), b.reset ? peer_reset() : peer_close()};
        HttpRequest r;
        if (b.max) r.sink = HttpSink::memory(b.max);
        Ran got = run_one(e, r, steps, 4);
        HttpFailure f;
        bool ok = got.came && got.c.status == IoStatus::Failed && got.c.error == b.err && http_failure(got.c, &f) && f.stage == b.stage &&
                  f.error == b.err && f.why[0] && strstr(f.url, "127.0.0.1") && got.c.bytes.size == 0;
        if (b.stage == HttpStage::Body) ok = ok && f.code == 200;
        if (!ok) report(e, b.what, got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // Refused: the connect's failure.
    {
        NetListener spare;
        spare.open(0, NetScope::Loopback);
        char url[64];
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)spare.port);
        spare.close();
        IoCompletion done;
        HttpFailure f;
        KV_CHECK(c, wait_for(e.q, http_get(e.q, url, &e), &done) && done.status == IoStatus::Failed && done.error == Err::Refused &&
                        http_failure(done, &f) && f.stage == HttpStage::Connect && f.code == 0);
        done.bytes.free();
    }
    // A URL that is not one: the completion's, stage Url (the parse is the thread's).
    {
        IoCompletion done;
        HttpFailure f;
        KV_CHECK(c, wait_for(e.q, http_get(e.q, "http://2130706433/", &e), &done) && done.status == IoStatus::Failed && http_failure(done, &f) &&
                        f.stage == HttpStage::Url && strstr(f.why, "number"));
        done.bytes.free();
        KV_CHECK(c, wait_for(e.q, http_get(e.q, "ftp://x/", &e), &done) && done.status == IoStatus::Failed && http_failure(done, &f) && f.stage == HttpStage::Url);
        done.bytes.free();
    }
    // Refused at the call: a null handle, nothing out.
    {
        HttpHeader lf[] = {{"X-Bad", "a\nb", false}};
        HttpHeader framing[] = {{"Content-Length", "3", false}};
        HttpRequest r;
        r.url = "http://h/";
        r.headers = lf;
        KV_CHECK(c, http_request(e.q, r).is_null());
        r.headers = framing;
        KV_CHECK(c, http_request(e.q, r).is_null());
        r.headers = Span<const HttpHeader>();
        r.method = "GE T";
        KV_CHECK(c, http_request(e.q, r).is_null());
        r.method = "GET";
        r.url = nullptr;
        KV_CHECK(c, http_request(e.q, r).is_null());
        KV_CHECK(c, e.q.pending(&e) == 0);
    }
}

// ---- time ----

i32 silent(void*, const NetAddr&, f64*) { return Err::TimedOut; }

void times(Env& e) {
    TestCtx& c = e.c;
    struct Slow { const char* what; NetPeerStep send; f64 HttpTimes::*field; HttpStage stage; };
    const Slow slow[] = {
        {"first byte", peer_wait(0.0), &HttpTimes::first_byte, HttpStage::Head},
        {"head", peer_send("HTTP/1.1 200 OK\r\n"), &HttpTimes::head, HttpStage::Head},
        {"stall", peer_send("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nhalf"), &HttpTimes::stall, HttpStage::Body},
        {"total", peer_send("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nhalf"), &HttpTimes::total, HttpStage::Body},
    };
    for (const Slow& s : slow) {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), s.send, peer_hold(1.5), peer_close()}; // done when the client gives up
        HttpRequest r;
        r.times.*s.field = 0.25;
        f64 t0 = time_now();
        Ran got = run_one(e, r, steps, 4);
        f64 took = time_now() - t0;
        HttpFailure f;
        bool ok = got.c.status == IoStatus::Failed && got.c.error == Err::TimedOut && http_failure(got.c, &f) && f.stage == s.stage;
        if (!ok) report(e, s.what, got);
        KV_CHECK(c, ok);
        (void)took;
        got.c.bytes.free();
    }
    // The connect's: an address that never answers (the test's seam).
    {
        NetSeams seams;
        seams.attempt = silent;
        net_set_seams(e.q, seams);
        HttpRequest r;
        r.url = "http://localhost:9/";
        r.times.connect = 0.25;
        IoCompletion done;
        HttpFailure f;
        KV_CHECK(c, wait_for(e.q, http_request(e.q, r), &done) && done.status == IoStatus::Failed && done.error == Err::TimedOut &&
                        http_failure(done, &f) && f.stage == HttpStage::Connect);
        done.bytes.free();
        net_set_seams(e.q, NetSeams{});
    }
}

// ---- cancel and drain ----

void cancels(Env& e) {
    TestCtx& c = e.c;
    // At each stage: in the inbox, connecting (a silent address), waiting for the response,
    // in the body. Each completes Cancelled, once. The peer holds until the cancel ends the
    // connection: long enough that a loaded machine's slow setup is not its close first.
    for (u32 stage = 0; stage < 4; ++stage) {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send(stage == 3 ? "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nhalf" : ""), peer_hold(10.0), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 4));
        char url[64];
        format(url, sizeof url, stage == 1 ? "http://localhost:9/" : "http://127.0.0.1:%u/", (unsigned)p.port());
        if (stage == 1) { NetSeams s; s.attempt = silent; net_set_seams(e.q, s); }
        int owner = 0;
        Handle h = http_get(e.q, url, &owner);
        if (stage >= 2) { // until the peer has the head (and, for 3, the body has begun)
            f64 end = time_now() + 2.0;
            while (time_now() < end && atomic_load(&p.received, MO_RELAXED) == 0) { e.q.pump(); time_sleep(0.0005); }
            for (int i = 0; i < 40; ++i) { e.q.pump(); time_sleep(0.001); }
        } else if (stage == 1) for (int i = 0; i < 20; ++i) { e.q.pump(); time_sleep(0.001); }
        e.q.cancel(h);
        IoCompletion done;
        KV_CHECK(c, wait_for(e.q, h, &done) && done.status == IoStatus::Cancelled);
        done.bytes.free();
        for (int i = 0; i < 20; ++i) { e.q.pump(); time_sleep(0.001); }
        KV_CHECK(c, e.q.pending(&owner) == 0 && !e.q.take(h, &done));
        net_set_seams(e.q, NetSeams{});
        if (stage < 2) p.abandon(); // never connected to: nothing to wait for
        else p.finish(2.0);
    }
    // A drain: three requests at three stages, gone, nothing left on the list.
    {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_hold(1.0), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3, NetPeerFaults{}, 1));
        char url[64];
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        int owner = 0;
        http_get(e.q, url, &owner);
        for (int i = 0; i < 30; ++i) { e.q.pump(); time_sleep(0.001); }
        http_get(e.q, "http://2130706433/", &owner); // fails as it starts
        http_get(e.q, url, &owner);
        e.q.drain(&owner);
        KV_CHECK(c, e.q.pending(&owner) == 0);
        p.finish(2.0, e.q);
    }
}

// ---- https: a TLS listener on the same queue, the tests' certificates ----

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

void https(Env& e) {
    TestCtx& c = e.c;
    if (!net_tls_backend_name()) { KV_INFO("test", "%s: no TLS backend: https skipped", e.name); return; }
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
    const char* hosts[] = {"localhost", "127.0.0.1"};
    for (const char* host : hosts) {
        char url[96];
        format(url, sizeof url, "https://%s:%u/secure", host, (unsigned)li.port);
        HttpRequest r;
        r.url = url;
        r.tls = &trust;
        bool by_addr = host[0] == '1';
        if (by_addr) { r.connect_host = "127.0.0.1"; format(url, sizeof url, "https://localhost:%u/secure", (unsigned)li.port); } // the name checked stays the URL's
        Handle h = http_request(e.q, r);
        // The listener's side: the arrival, the head read, an answer, a close.
        Handle s;
        f64 end = time_now() + 5.0;
        while (time_now() < end) {
            e.q.pump();
            Span<const IoCompletion> list = e.q.completions(&owner);
            if (list.len) {
                IoCompletion a = list[0];
                e.q.reap(a.request);
                if (!a.made.is_null() && a.status == IoStatus::Done) { s = a.made; break; }
            }
            time_sleep(0.0005);
        }
        if (s.is_null()) {
            NetStats st;
            net_stats(e.q, &st);
            KV_ERROR("test", "no arrival: handshakes %llu failed %llu hs thread %d conns %llu accepted %llu", (unsigned long long)st.handshakes,
                     (unsigned long long)st.handshakes_failed, st.handshake_thread, (unsigned long long)st.conns_open, (unsigned long long)st.accepted);
        }
        KV_CHECK(c, !s.is_null());
        char got[2048] = {};
        u32 n = 0;
        while (time_now() < end && !strstr(got, "\r\n\r\n")) {
            e.q.pump();
            i32 k = e.q.read(s, got + n, sizeof got - 1 - n);
            if (k > 0) n += (u32)k; else time_sleep(0.0005);
        }
        const char* answer = "HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nsecret";
        e.q.write(s, answer, (u32)strlen(answer));
        e.q.close(s);
        HttpResponse resp;
        bool ok = wait_for(e.q, h, &done) && http_result(done, &resp) && body_is(done, "secret") && resp.tls_version >= 0x0303 &&
                  strstr(got, "GET /secure HTTP/1.1\r\n") && strstr(got, "\r\nHost: localhost:");
        if (!ok) KV_ERROR("test", "%s: https by %s: %s; the head: %s", e.name, host, os_error_name(done.error), got);
        KV_CHECK(c, ok);
        done.bytes.free();
    }
    // Untrusted: the system's roots do not know the tests' authority.
    {
        char url[96];
        format(url, sizeof url, "https://localhost:%u/", (unsigned)li.port);
        HttpFailure f;
        KV_CHECK(c, wait_for(e.q, http_get(e.q, url, &e), &done) && done.status == IoStatus::Failed && done.error == Err::TlsUntrusted &&
                        http_failure(done, &f) && f.stage == HttpStage::Tls);
        done.bytes.free();
    }
    net_close_listener(e.q, listener);
    e.q.drain(&owner);
}

void run(TestCtx& c, NetBackend backend, const char* name) {
    c.begin(name);
    Env e{c, IoQueue{}, backend, name};
    KV_CHECK(c, e.q.init(mem_general(), 16, IoBackend::Sync) && net_attach(e.q, nullptr, 64, backend) && http_attach(e.q, nullptr));
    KV_CHECK(c, !http_attach(e.q, nullptr)); // once a queue
    outcomes(e);
    times(e);
    cancels(e);
    https(e);
    // A request out at detach: completed Cancelled by the provider's removal.
    {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_hold(1.0)};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 2));
        char url[64];
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        Handle h = http_get(e.q, url, &e);
        for (int i = 0; i < 30; ++i) { e.q.pump(); time_sleep(0.001); }
        http_detach(e.q);
        IoCompletion done;
        KV_CHECK(c, e.q.take(h, &done) && done.status == IoStatus::Cancelled);
        p.finish(2.0, e.q);
    }
    net_detach(e.q);
    e.q.free();
}

// The blocking twin, against the same peer.
void twin(TestCtx& c) {
    c.begin("http_get_now");
    NetPeerStep steps[] = {peer_expect_head("GET /t HTTP/1.1\nConnection: close"), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nnow"), peer_close()};
    NetPeer p;
    KV_CHECK(c, p.start(steps, 3));
    char url[64];
    format(url, sizeof url, "http://127.0.0.1:%u/t", (unsigned)p.port());
    IoBytes b;
    HttpResponse r;
    i32 err = 0;
    KV_CHECK(c, http_get_now(url, &b, 5.0, nullptr, &err) && http_bytes_result(b, &r) && r.code == 200 && b.size == 3 && !memcmp(b.data, "now", 3));
    KV_CHECK(c, p.finish(2.0));
    b.free();
    NetPeerStep cut[] = {peer_expect_head("GET /t HTTP/1.1"), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 30\r\n\r\nno"), peer_close()};
    NetPeer q;
    KV_CHECK(c, q.start(cut, 3));
    format(url, sizeof url, "http://127.0.0.1:%u/t", (unsigned)q.port());
    KV_CHECK(c, !http_get_now(url, &b, 5.0, nullptr, &err) && err == Err::HttpTruncated && !b.data);
    q.finish(2.0);
    KV_CHECK(c, !http_get_now("http://h:0/", &b, 1.0, nullptr, &err) && err == Err::Invalid);
}

void live(TestCtx& c) {
    const char* on = getenv("KV_NET_LIVE");
    if (!on || *on != '1' || !net_tls_backend_name()) return;
    c.begin("http live");
    IoQueue q;
    KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync) && net_attach(q, nullptr) && http_attach(q, nullptr));
    IoCompletion done;
    HttpResponse r;
    Handle h = http_get(q, "https://example.com/", &c);
    bool ok = wait_for(q, h, &done, 20.0) && http_result(done, &r);
    char addr[kNetAddrText] = "";
    if (ok) net_addr_format(r.peer, addr, sizeof addr);
    KV_INFO("test", "live: https://example.com/ %s: %u, %llu bytes, %s, TLS 0x%04x, %.0f ms (connect %.0f, first byte %.0f)", ok ? "done" : os_error_name(done.error),
            (unsigned)r.code, (unsigned long long)done.bytes.size, addr, (unsigned)r.tls_version, r.took.total * 1e3, r.took.connect * 1e3, r.took.first_byte * 1e3);
    KV_CHECK(c, ok && r.code == 200 && done.bytes.size > 0);
    done.bytes.free();
    IoBytes b;
    i32 err = 0;
    KV_CHECK(c, http_get_now("https://example.com/", &b, 20.0, nullptr, &err) && http_bytes_result(b, &r) && r.code == 200);
    b.free();
    http_detach(q);
    net_detach(q);
    q.free();
}

} // namespace

void test_client(TestCtx& c) {
    if (const NetTlsBackend* b = net_tls_os()) net_tls_use(b);
    run(c, NetBackend::Thread, "http client (thread)");
    run(c, NetBackend::Inline, "http client (inline)");
    twin(c);
    live(c);
    net_tls_use(nullptr);
}
