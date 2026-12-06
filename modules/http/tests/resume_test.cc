// Resume (net slice 4 milestone 5, H13). The record beside a part, read as a stranger's:
// every way it can be wrong. The decision table against heads fed through the machine, row
// by row. Then against the scripted peer, on the thread and Inline, and through the twin: a
// cut that keeps its part, the rest asked for and appended, a cut that saves nothing, a 200
// to the range, a 206 from the wrong place, a 416 for a part that is the whole and one that
// is not, a record for another URL. The URL stays the same across the peers by connect_host.
#include "../src/http_internal.h"
#include "korvid/http/http.h"
#include "korvid/net/net.h"
#include "korvid/net_peer/peer.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/sha256.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace {

using namespace kv;

constexpr const char* kUrl = "http://res.test/x.bin";

// ---- the record ----------------------------------------------------------------------------

bool reads(const char* text, HttpResume* out, const char* url = kUrl) { return http_resume_read((const u8*)text, strlen(text), url, out); }

void record(TestCtx& c) {
    HttpResume r;
    PathBuf t;
    http_resume_write(t, kUrl, "\"v1\"", 300000);
    KV_CHECK(c, reads(t.c_str(), &r) && !strcmp(r.validator, "\"v1\"") && r.total == 300000 && r.have == 0);
    KV_CHECK(c, !reads(t.c_str(), &r, "http://res.test/other") && !r.validator[0]); // another URL
    t.free();
    KV_CHECK(c, reads("korvid part 1\nurl http://res.test/x.bin\nvalidator Tue, 01 Dec 2026 10:00:00 GMT\ntotal 0\n", &r) && r.total == 0);
    const char* bad[] = {
        "",
        "korvid part 2\nurl http://res.test/x.bin\nvalidator \"v1\"\ntotal 5\n",              // another magic
        "korvid part 1\nurl http://res.test/x.bin\nvalidator \"v1\"\ntotal 5",                 // the last line unended
        "korvid part 1\nurl http://res.test/x.bin\nvalidator \"v1\"\ntotal 5\nmore\n",         // a line more
        "korvid part 1\nvalidator \"v1\"\nurl http://res.test/x.bin\ntotal 5\n",               // out of order
        "korvid part 1\nurl http://res.test/x.bin\nvalidator \"v1\"\r\ntotal 5\n",             // a CR in the validator
        "korvid part 1\nurl http://res.test/x.bin\nvalidator \"v\x01\"\ntotal 5\n",            // a control byte
        "korvid part 1\nurl http://res.test/x.bin\nvalidator \ntotal 5\n",                     // empty
        "korvid part 1\nurl http://res.test/x.bin\nvalidator  \"v1\"\ntotal 5\n",              // a leading space
        "korvid part 1\nurl http://res.test/x.bin\nvalidator \"v1\"\ntotal 99999999999999999999\n", // overflow
        "korvid part 1\nurl http://res.test/x.bin\nvalidator \"v1\"\ntotal -5\n",
        "korvid part 1\nurl http://res.test/x.bin\nvalidator \"v1\"\ntotal 5 \n",
        "korvid part 1\nurl  http://res.test/x.bin\nvalidator \"v1\"\ntotal 5\n",             // the URL not as asked
    };
    for (const char* b : bad) {
        bool got = reads(b, &r);
        if (got) KV_ERROR("test", "resume record taken: %s", b);
        KV_CHECK(c, !got && !r.validator[0] && !r.total);
    }
    char nul[] = "korvid part 1\nurl http://res.test/x.bin\nvalidator \"v1\"\ntotal 5\n";
    nul[40] = 0; // a NUL inside the validator's line
    KV_CHECK(c, !http_resume_read((const u8*)nul, sizeof nul - 1, kUrl, &r));
}

// ---- the table -----------------------------------------------------------------------------

// The head fed through the machine to the pick: the act it means for `saved`.
HttpResumeAct act_of(TestCtx& c, const char* head, const HttpResume& saved, char* validator = nullptr, u64* total = nullptr) {
    HttpCaps caps;
    HttpParseSpec ps;
    ps.caps = &caps;
    HttpXfer x;
    http_xfer_init(x, ps, mem_general(), 0);
    x.pick = true;
    u32 used = 0;
    i32 got = http_xfer_feed(x, (const u8*)head, (u32)strlen(head), HttpEnd::No, &used);
    KV_CHECK(c, got == 2);
    const char* why = "";
    HttpResumeAct a = http_resume_act(x.parse, saved, &why);
    if (validator) http_resume_validator(x.parse, validator, kHttpValidatorMax);
    if (total) *total = http_resume_total(x.parse);
    http_xfer_free(x);
    return a;
}

void table(TestCtx& c) {
    HttpResume none;
    HttpResume s;
    s.have = 100;
    s.total = 1000;
    format(s.validator, sizeof s.validator, "\"v1\"");
    using A = HttpResumeAct;
    KV_CHECK(c, act_of(c, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 100-999/1000\r\nContent-Length: 900\r\n\r\n", s) == A::Append);
    KV_CHECK(c, act_of(c, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 100-999/*\r\nContent-Length: 900\r\n\r\n", s) == A::Append);
    KV_CHECK(c, act_of(c, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 101-999/1000\r\nContent-Length: 899\r\n\r\n", s) == A::Bad);   // another start
    KV_CHECK(c, act_of(c, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 100-1999/2000\r\nContent-Length: 1900\r\n\r\n", s) == A::Bad); // another total
    KV_CHECK(c, act_of(c, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 100-499/1000\r\nContent-Length: 400\r\n\r\n", s) == A::Bad);   // short of the end
    KV_CHECK(c, act_of(c, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 100-999/1000\r\nContent-Length: 800\r\n\r\n", s) == A::Bad);   // a length not its range's
    KV_CHECK(c, act_of(c, "HTTP/1.1 206 Partial Content\r\nContent-Length: 900\r\n\r\n", s) == A::Bad);                                         // no Content-Range
    KV_CHECK(c, act_of(c, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 100-999/1000\r\nContent-Range: bytes 100-999/1000\r\nContent-Length: 900\r\n\r\n", s) == A::Bad);
    KV_CHECK(c, act_of(c, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes  100-999/1000\r\nContent-Length: 900\r\n\r\n", s) == A::Bad);
    KV_CHECK(c, act_of(c, "HTTP/1.1 206 Partial Content\r\nContent-Type: multipart/byteranges; boundary=x\r\nContent-Length: 10\r\n\r\n", s) == A::Bad);
    KV_CHECK(c, act_of(c, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-9/10\r\nContent-Length: 10\r\n\r\n", none) == A::Bad);        // a range nobody asked for
    KV_CHECK(c, act_of(c, "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\n", s) == A::Fresh);
    KV_CHECK(c, act_of(c, "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\n", none) == A::Fresh);
    HttpResume whole = s;
    whole.have = 1000;
    KV_CHECK(c, act_of(c, "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */1000\r\nContent-Length: 0\r\n\r\n", whole) == A::Whole);
    KV_CHECK(c, act_of(c, "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */1000\r\nContent-Length: 0\r\n\r\n", s) == A::Again);
    KV_CHECK(c, act_of(c, "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\n\r\n", whole) == A::Again);
    KV_CHECK(c, act_of(c, "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\n\r\n", none) == A::Leave);
    KV_CHECK(c, act_of(c, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n", s) == A::Leave);
    // What a 2xx gives to keep: a strong ETag, else Last-Modified, else nothing; the length said.
    char v[kHttpValidatorMax];
    u64 total = 0;
    act_of(c, "HTTP/1.1 200 OK\r\nETag: \"abc\"\r\nLast-Modified: Tue, 01 Dec 2026 10:00:00 GMT\r\nContent-Length: 1000\r\n\r\n", none, v, &total);
    KV_CHECK(c, !strcmp(v, "\"abc\"") && total == 1000);
    act_of(c, "HTTP/1.1 200 OK\r\nETag: W/\"abc\"\r\nLast-Modified: Tue, 01 Dec 2026 10:00:00 GMT\r\nContent-Length: 1000\r\n\r\n", none, v, &total);
    KV_CHECK(c, !strcmp(v, "Tue, 01 Dec 2026 10:00:00 GMT"));
    act_of(c, "HTTP/1.1 200 OK\r\nETag: W/\"abc\"\r\nContent-Length: 1000\r\n\r\n", none, v, &total);
    KV_CHECK(c, !v[0]);
    act_of(c, "HTTP/1.1 200 OK\r\nETag: \"a\"\r\nETag: \"b\"\r\nTransfer-Encoding: chunked\r\n\r\n", none, v, &total);
    KV_CHECK(c, !v[0] && total == 0);
    act_of(c, "HTTP/1.1 206 Partial Content\r\nETag: \"abc\"\r\nContent-Range: bytes 100-999/1000\r\nContent-Length: 900\r\n\r\n", s, v, &total);
    KV_CHECK(c, total == 1000);
}

// ---- against the peer ----------------------------------------------------------------------

struct Env {
    TestCtx&    c;
    IoQueue*    q;          // null: the twin
    const char* name;
    LocalPath   dir;
    char        path[300], part[310], rec[320];
};

struct Got {
    bool         ran = false, peer_ok = false;
    IoStatus     status = IoStatus::Failed;
    i32          err = 0;
    HttpResponse resp;
    IoBytes      bytes;
    char         why[200] = {};
    char         head[4096] = {};
};

Got fetch(Env& e, const NetPeerStep* steps, u32 n, const u8* sha = nullptr, bool resume = true) {
    Got g;
    NetPeer p;
    if (!p.start(steps, n)) return g;
    HttpRequest r;
    r.url = kUrl;
    r.connect_host = "127.0.0.1";
    r.connect_port = p.port();
    r.sink = HttpSink::file(e.path, resume);
    r.sha256 = sha;
    r.times.total = 20.0;
    if (e.q) {
        r.owner = &e;
        Handle h = http_request(*e.q, r);
        f64 end = time_now() + 20.0;
        while (!h.is_null() && e.q->is_pending(h) && time_now() < end) { e.q->pump(); time_sleep(0.0002); }
        IoCompletion done;
        g.ran = !h.is_null() && e.q->take(h, &done);
        g.status = done.status;
        g.err = done.error;
        g.bytes = done.bytes;
        if (done.status == IoStatus::Done) http_result(done, &g.resp);
        f64 until = time_now() + 3.0;
        while (time_now() < until && !atomic_load(&p.done, MO_ACQUIRE)) { e.q->pump(); time_sleep(0.0005); }
    } else {
        HttpResult res;
        i32 err = 0;
        g.ran = true;
        g.status = http_request_now(r, &res, &err) ? IoStatus::Done : IoStatus::Failed;
        g.err = err;
        g.bytes = res.bytes;
        g.resp = res.response;
    }
    g.peer_ok = p.finish(2.0);
    format(g.why, sizeof g.why, "%s", p.why);
    format(g.head, sizeof g.head, "%s", p.head);
    return g;
}

void say(Env& e, const char* what, const Got& g) {
    KV_ERROR("test", "%s: %s: ran %d status %d error %s code %u resumed %d bytes %llu; peer %s; head:\n%s", e.name, what, g.ran, (int)g.status,
             os_error_name(g.err), (unsigned)g.resp.code, g.resp.resumed, (unsigned long long)g.resp.body_bytes, g.peer_ok ? "ok" : g.why, g.head);
}

bool is_pattern(const char* path, u64 n) {
    IoBytes b;
    if (!io_read_file(path, &b)) return false;
    bool ok = b.size == n;
    for (u64 i = 0; ok && i < n; ++i) ok = b.data[i] == net_peer_pattern(i);
    b.free();
    return ok;
}

u64 size_of(const char* path) {
    IoStat st;
    return io_stat_file(path, &st) && st.is_file() ? st.size : ~0ull;
}

bool write_pattern(const char* path, u64 n) {
    IoFileWriter w;
    if (!w.open(path)) return false;
    u8 buf[4096];
    for (u64 at = 0; at < n;) {
        u32 k = n - at < sizeof buf ? (u32)(n - at) : (u32)sizeof buf;
        for (u32 i = 0; i < k; ++i) buf[i] = net_peer_pattern(at + i);
        w.write(buf, k);
        at += k;
    }
    return w.close();
}

void pattern_hash(u64 n, u8 out[32]) {
    Sha256 h;
    h.init();
    u8 buf[4096];
    for (u64 at = 0; at < n;) {
        u32 k = n - at < sizeof buf ? (u32)(n - at) : (u32)sizeof buf;
        for (u32 i = 0; i < k; ++i) buf[i] = net_peer_pattern(at + i);
        h.update(buf, k);
        at += k;
    }
    h.finish(out);
}

void clear(Env& e) {
    io_remove(e.path);
    io_remove(e.part);
    io_remove(e.rec);
}

// A part of `have` bytes of the pattern and its record, as a cut would leave them.
bool leave_part(Env& e, u64 have, u64 total, const char* url = kUrl) {
    PathBuf t;
    http_resume_write(t, url, "\"v1\"", total);
    bool ok = write_pattern(e.part, have) && io_write_file(e.rec, t.c_str(), t.len());
    t.free();
    return ok;
}

void scenarios(Env& e) {
    TestCtx& c = e.c;
    const u32 n = 300000, k = 120000;
    u8 want[32];
    pattern_hash(n, want);
    char full[160], partial[200];
    format(full, sizeof full, "HTTP/1.1 200 OK\r\nContent-Length: %u\r\nETag: \"v1\"\r\n\r\n", n);
    format(partial, sizeof partial, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes %u-%u/%u\r\nContent-Length: %u\r\nETag: \"v1\"\r\n\r\n", k, n - 1, n, n - k);
    char ranged[120];
    format(ranged, sizeof ranged, "GET /x.bin HTTP/1.1\nRange: bytes=%u-\nIf-Range: \"v1\"", k);
    // A cut keeps the part and its record; the next request asks for the rest, appends it,
    // hashes the whole and lands it.
    {
        clear(e);
        NetPeerStep cut[] = {peer_expect_head("GET /x.bin HTTP/1.1\n!Range"), peer_send(full), peer_source(k), peer_close()};
        Got g = fetch(e, cut, 4, want);
        bool ok = g.status == IoStatus::Failed && g.peer_ok && size_of(e.part) == k && size_of(e.rec) != ~0ull && size_of(e.path) == ~0ull;
        if (!ok) say(e, "a cut kept", g);
        KV_CHECK(c, ok);
        if (g.bytes.data) g.bytes.free();
        NetPeerStep rest[] = {peer_expect_head(ranged), peer_send(partial), peer_source(n - k, k), peer_close()};
        g = fetch(e, rest, 4, want);
        ok = g.status == IoStatus::Done && g.resp.code == 206 && g.resp.resumed && g.resp.ok() && g.resp.body_bytes == n &&
             !memcmp(g.resp.sha256, want, 32) && is_pattern(e.path, n) && size_of(e.part) == ~0ull && size_of(e.rec) == ~0ull && g.peer_ok;
        if (!ok) say(e, "resumed", g);
        KV_CHECK(c, ok);
        if (g.bytes.data) g.bytes.free();
    }
    // No validator: a cut saves nothing.
    {
        clear(e);
        char plain[120];
        format(plain, sizeof plain, "HTTP/1.1 200 OK\r\nContent-Length: %u\r\nETag: W/\"weak\"\r\n\r\n", n);
        NetPeerStep cut[] = {peer_expect_head("GET /x.bin HTTP/1.1"), peer_send(plain), peer_source(k), peer_close()};
        Got g = fetch(e, cut, 4);
        bool ok = g.status == IoStatus::Failed && size_of(e.part) == ~0ull && size_of(e.rec) == ~0ull;
        if (!ok) say(e, "a cut with no validator", g);
        KV_CHECK(c, ok);
        if (g.bytes.data) g.bytes.free();
    }
    // resume off: a cut saves nothing, and a part there is not asked about.
    {
        clear(e);
        KV_CHECK(c, leave_part(e, k, n));
        NetPeerStep whole[] = {peer_expect_head("GET /x.bin HTTP/1.1\n!Range"), peer_send(full), peer_source(n), peer_close()};
        Got g = fetch(e, whole, 4, want, false);
        bool ok = g.status == IoStatus::Done && !g.resp.resumed && is_pattern(e.path, n) && size_of(e.part) == ~0ull && size_of(e.rec) == ~0ull;
        if (!ok) say(e, "resume off", g);
        KV_CHECK(c, ok);
        if (g.bytes.data) g.bytes.free();
    }
    // A 200 to the range: the part started over.
    {
        clear(e);
        KV_CHECK(c, leave_part(e, k, n));
        NetPeerStep whole[] = {peer_expect_head(ranged), peer_send(full), peer_source(n), peer_close()};
        Got g = fetch(e, whole, 4, want);
        bool ok = g.status == IoStatus::Done && g.resp.code == 200 && !g.resp.resumed && g.resp.body_bytes == n && is_pattern(e.path, n) &&
                  size_of(e.part) == ~0ull && size_of(e.rec) == ~0ull && g.peer_ok;
        if (!ok) say(e, "a 200 to the range", g);
        KV_CHECK(c, ok);
        if (g.bytes.data) g.bytes.free();
    }
    // A 206 from the wrong place: Malformed, and the part forgotten.
    {
        clear(e);
        KV_CHECK(c, leave_part(e, k, n));
        char wrong[200];
        format(wrong, sizeof wrong, "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-%u/%u\r\nContent-Length: %u\r\n\r\n", n - 1, n, n);
        NetPeerStep steps[] = {peer_expect_head(ranged), peer_send(wrong), peer_hold(0.5), peer_close()};
        Got g = fetch(e, steps, 4, want);
        bool ok = g.status == IoStatus::Failed && g.err == Err::Malformed && size_of(e.part) == ~0ull && size_of(e.rec) == ~0ull && size_of(e.path) == ~0ull;
        if (!ok) say(e, "a 206 from the wrong place", g);
        KV_CHECK(c, ok);
        if (g.bytes.data) g.bytes.free();
    }
    // A 416 and the part is the whole: landed as it is.
    {
        clear(e);
        KV_CHECK(c, leave_part(e, n, n));
        char asked[120];
        format(asked, sizeof asked, "GET /x.bin HTTP/1.1\nRange: bytes=%u-", n);
        char said[160];
        format(said, sizeof said, "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */%u\r\nContent-Length: 0\r\n\r\n", n);
        NetPeerStep steps[] = {peer_expect_head(asked), peer_send(said), peer_close()};
        Got g = fetch(e, steps, 3, want);
        bool ok = g.status == IoStatus::Done && g.resp.code == 416 && g.resp.resumed && g.resp.ok() && g.resp.body_bytes == n &&
                  !memcmp(g.resp.sha256, want, 32) && is_pattern(e.path, n) && size_of(e.part) == ~0ull && size_of(e.rec) == ~0ull;
        if (!ok) say(e, "a 416, the part whole", g);
        KV_CHECK(c, ok);
        if (g.bytes.data) g.bytes.free();
    }
    // A record for another URL: nothing asked, the part started over.
    {
        clear(e);
        KV_CHECK(c, leave_part(e, k, n, "http://res.test/other.bin"));
        NetPeerStep whole[] = {peer_expect_head("GET /x.bin HTTP/1.1\n!Range\n!If-Range"), peer_send(full), peer_source(n), peer_close()};
        Got g = fetch(e, whole, 4, want);
        bool ok = g.status == IoStatus::Done && !g.resp.resumed && is_pattern(e.path, n) && size_of(e.rec) == ~0ull;
        if (!ok) say(e, "a record for another URL", g);
        KV_CHECK(c, ok);
        if (g.bytes.data) g.bytes.free();
    }
    // A part that is not the size its record says (bigger than the whole): nothing asked.
    {
        clear(e);
        KV_CHECK(c, leave_part(e, n + 10, n));
        NetPeerStep whole[] = {peer_expect_head("GET /x.bin HTTP/1.1\n!Range"), peer_send(full), peer_source(n), peer_close()};
        Got g = fetch(e, whole, 4, want);
        bool ok = g.status == IoStatus::Done && is_pattern(e.path, n);
        if (!ok) say(e, "a part past its whole", g);
        KV_CHECK(c, ok);
        if (g.bytes.data) g.bytes.free();
    }
    if (!e.q) { clear(e); return; } // the twin's connection is one a hop: the next case needs the same one
    // A 416 for a part that is not the whole: forgotten, and the request made again without
    // a range, here on the same connection, kept from the 416.
    {
        clear(e);
        KV_CHECK(c, leave_part(e, k, n));
        NetPeerStep steps[] = {peer_expect_head(ranged), peer_send("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */999\r\nContent-Length: 0\r\n\r\n"),
                               peer_expect_head("GET /x.bin HTTP/1.1\n!Range\n!If-Range"), peer_send(full), peer_source(n), peer_close()};
        Got g = fetch(e, steps, 6, want);
        bool ok = g.status == IoStatus::Done && g.resp.code == 200 && !g.resp.resumed && is_pattern(e.path, n) && size_of(e.part) == ~0ull &&
                  size_of(e.rec) == ~0ull && g.peer_ok;
        if (!ok) say(e, "a 416, the part not the whole", g);
        KV_CHECK(c, ok);
        if (g.bytes.data) g.bytes.free();
    }
    // A cut by the owner's cancel keeps the part too.
    {
        clear(e);
        NetPeerStep steps[] = {peer_expect_head("GET /x.bin HTTP/1.1"), peer_send(full), peer_source(k), peer_hold(3.0), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 5));
        HttpRequest r;
        r.url = kUrl;
        r.connect_host = "127.0.0.1";
        r.connect_port = p.port();
        r.sink = HttpSink::file(e.path);
        r.owner = &e;
        Handle h = http_request(*e.q, r);
        f64 end = time_now() + 5.0;
        HttpProgress pr;
        while (time_now() < end && !(http_progress(*e.q, h, &pr) && pr.received >= k)) { e.q->pump(); time_sleep(0.0005); }
        e.q->cancel(h);
        end = time_now() + 5.0;
        while (time_now() < end && e.q->is_pending(h)) { e.q->pump(); time_sleep(0.0005); }
        IoCompletion done;
        KV_CHECK(c, e.q->take(h, &done) && done.status == IoStatus::Cancelled);
        done.bytes.free();
        bool ok = size_of(e.part) == k && size_of(e.rec) != ~0ull; // there the moment the completion comes
        if (!ok) KV_ERROR("test", "%s: a cancel: part %llu, record %llu", e.name, (unsigned long long)size_of(e.part), (unsigned long long)size_of(e.rec));
        KV_CHECK(c, ok);
        p.finish(0.5);
    }
    clear(e);
}

void run(TestCtx& c, NetBackend backend, const char* name) {
    c.begin(name);
    IoQueue q;
    Env e{c, &q, name, LocalPath{}, {}, {}, {}};
    KV_CHECK(c, io_make_temp_dir("korvid-resume", e.dir));
    format(e.path, sizeof e.path, "%s/x.bin", e.dir.c_str());
    format(e.part, sizeof e.part, "%s.part", e.path);
    format(e.rec, sizeof e.rec, "%s.part.kv", e.path);
    KV_CHECK(c, q.init(mem_general(), 16, IoBackend::Sync) && net_attach(q, nullptr, 64, backend) && http_attach(q, nullptr));
    scenarios(e);
    q.drain(&e);
    http_detach(q);
    net_detach(q);
    q.free();
    io_remove_tree(e.dir.c_str());
}

void twin(TestCtx& c) {
    c.begin("http resume (twin)");
    Env e{c, nullptr, "twin", LocalPath{}, {}, {}, {}};
    KV_CHECK(c, io_make_temp_dir("korvid-resume", e.dir));
    format(e.path, sizeof e.path, "%s/x.bin", e.dir.c_str());
    format(e.part, sizeof e.part, "%s.part", e.path);
    format(e.rec, sizeof e.rec, "%s.part.kv", e.path);
    scenarios(e);
    io_remove_tree(e.dir.c_str());
}

} // namespace

void test_resume(TestCtx& c) {
    c.begin("http resume: the record");
    record(c);
    c.begin("http resume: the table");
    table(c);
    run(c, NetBackend::Thread, "http resume (thread)");
    run(c, NetBackend::Inline, "http resume (inline)");
    twin(c);
}
