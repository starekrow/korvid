// Sinks, bodies and files (net slice 4 milestone 4: H7, H8, H12, H15's rest): against the
// scripted peer. Every sink (Memory with a hash, Discard, Chunks drained slowly, File landing
// whole or not at all, Conn into another stream) and every body (a file, pieces sized and
// chunked, a stream), Expect: 100-continue each way, gzip and deflate decoded end to end,
// http_head and http_progress before the completion, a 307 sending a file again. Each on the
// thread and Inline. Then the blocking twins: a download, a body in pieces to a callback, a
// whole request with a redirect.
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
#include "korvid/inflate/inflate.h"
#include <string.h>

namespace {

using namespace kv;

struct Env {
    TestCtx&    c;
    IoQueue     q;
    const char* name;
    LocalPath   dir;
};

bool wait_for(IoQueue& q, Handle h, IoCompletion* out, f64 seconds = 10.0) {
    f64 end = time_now() + seconds;
    while (q.is_pending(h) && time_now() < end) { q.pump(); time_sleep(0.0002); }
    return q.take(h, out);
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

bool file_is_pattern(const char* path, u64 n) {
    IoBytes b;
    if (!io_read_file(path, &b)) return false;
    bool ok = b.size == n;
    for (u64 i = 0; ok && i < n; ++i) ok = b.data[i] == net_peer_pattern(i);
    b.free();
    return ok;
}

bool file_is(const char* path, const char* text) {
    IoBytes b;
    if (!io_read_file(path, &b)) return false;
    bool ok = b.size == strlen(text) && !memcmp(b.data, text, b.size);
    b.free();
    return ok;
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

struct Ran {
    IoCompletion c{};
    bool         came = false;
    bool         peer_ok = false;
    char         why[200] = {};
    char         head[4096] = {};
};

Ran run_one(Env& e, HttpRequest r, const NetPeerStep* steps, u32 n, f64 seconds = 10.0) {
    Ran out;
    NetPeer p;
    if (!p.start(steps, n)) return out;
    char url[256];
    format(url, sizeof url, r.url ? r.url : "http://127.0.0.1:%u/", (unsigned)p.port());
    r.url = url;
    Handle h = http_request(e.q, r);
    out.came = !h.is_null() && wait_for(e.q, h, &out.c, seconds);
    // Inline, the connection's close is the pump's to send: pumped until the peer is done.
    f64 end = time_now() + 3.0;
    while (time_now() < end && !atomic_load(&p.done, MO_ACQUIRE)) { e.q.pump(); time_sleep(0.0005); }
    out.peer_ok = p.finish(1.0);
    format(out.why, sizeof out.why, "%s", p.why);
    format(out.head, sizeof out.head, "%s", p.head);
    return out;
}

void report(Env& e, const char* what, const Ran& r) {
    HttpFailure f;
    http_failure(r.c, &f);
    KV_ERROR("test", "%s: %s: came %d status %d error %s; failure %s \"%s\"; peer %s; head:\n%s", e.name, what, r.came, (int)r.c.status,
             os_error_name(r.c.error), http_stage_name(f.stage), f.why, r.peer_ok ? "ok" : r.why, r.head);
}

const char* big_head(u64 n) {
    static char head[128];
    format(head, sizeof head, "HTTP/1.1 200 OK\r\nContent-Length: %llu\r\n\r\n", (unsigned long long)n);
    return head;
}

// A gzip member and a zlib stream of the same text, for the codings end to end.
struct Coded {
    char  plain[20000];
    u8    z[30000];
    usize zn = 0;
    u8    gz[30000];
    usize gzn = 0;
    Coded() {
        for (u32 i = 0; i < sizeof plain; ++i) plain[i] = "the quick brown fox jumps "[(i * 7) % 26];
        void* st = mem_alloc(KV_DEFLATE_STATE_BYTES);
        KV_TEST_HAVE(st);
        zn = deflate_zlib(plain, sizeof plain, z, sizeof z, st, 6);
        mem_free(st);
        const u8 gh[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 3};
        memcpy(gz, gh, 10);
        memcpy(gz + 10, z + 2, zn - 6); // the raw deflate inside the zlib wrapping
        gzn = 10 + zn - 6;
        u32 crc = crc32(0, plain, sizeof plain);
        for (u32 i = 0; i < 4; ++i) { gz[gzn + i] = (u8)(crc >> (8 * i)); gz[gzn + 4 + i] = (u8)((u32)sizeof plain >> (8 * i)); }
        gzn += 8;
    }
};

// A response's head and a binary body in one Send's text: the peer sends text, so the body
// goes after the head as its own step.
NetPeerStep send_bytes(const u8* data, usize n) {
    NetPeerStep s = peer_send("");
    s.data = data;
    s.size = (u32)n;
    return s;
}

// ---- sinks --------------------------------------------------------------------------------

void sinks(Env& e) {
    TestCtx& c = e.c;
    const u32 big = 3u << 20;
    u8 want[32];
    pattern_hash(big, want);
    // Discard, hashed: the count and the hash; a hash that differs fails at Hash.
    for (int bad = 0; bad < 2; ++bad) {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1\n!Accept-Encoding"), peer_send(big_head(big)), peer_source(big), peer_close()};
        HttpRequest r;
        r.sink = HttpSink::discard();
        u8 sha[32];
        memcpy(sha, want, 32);
        sha[5] ^= (u8)bad;
        r.sha256 = sha;
        Ran got = run_one(e, r, steps, 4, 20.0);
        HttpResponse resp;
        HttpFailure f;
        bool ok = bad ? got.c.status == IoStatus::Failed && got.c.error == Err::HashMismatch && http_failure(got.c, &f) && f.stage == HttpStage::Hash && f.code == 200
                      : got.c.status == IoStatus::Done && http_result(got.c, &resp) && got.c.bytes.size == 0 && resp.body_bytes == big && !memcmp(resp.sha256, want, 32);
        ok = ok && got.peer_ok;
        if (!ok) report(e, bad ? "discard, the wrong hash" : "discard", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // Memory, hashed.
    {
        u8 hello[32];
        sha256("hello", 5, hello);
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1\n!Accept-Encoding"), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello"), peer_close()};
        HttpRequest r;
        r.sha256 = hello;
        Ran got = run_one(e, r, steps, 3);
        HttpResponse resp;
        bool ok = got.c.status == IoStatus::Done && http_result(got.c, &resp) && got.c.bytes.size == 5 && !memcmp(resp.sha256, hello, 32) && got.peer_ok;
        if (!ok) report(e, "memory, hashed", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
        hello[0] ^= 1;
        NetPeerStep again[] = {peer_expect_head("GET / HTTP/1.1"), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello"), peer_close()};
        got = run_one(e, r, again, 3);
        KV_CHECK(c, got.c.status == IoStatus::Failed && got.c.error == Err::HashMismatch);
        got.c.bytes.free();
    }
    // Chunks: a small queue drained slowly. The thread stops at the queue's limit while the
    // owner reads nothing; the head and the progress are there before the completion.
    {
        const u32 n = 1u << 20;
        const u32 limit = 16 * 1024;
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send(big_head(n)), peer_source(n), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 4));
        char url[64];
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        r.sink = HttpSink::chunks(limit);
        r.owner = &e;
        Handle h = http_request(e.q, r);
        HttpResponse head;
        f64 end = time_now() + 5.0;
        while (time_now() < end && !http_head(e.q, h, &head)) { e.q.pump(); time_sleep(0.0005); }
        KV_CHECK(c, head.code == 200 && head.framing == HttpFraming::Length && http_find(head, "Content-Length"));
        for (int i = 0; i < 100; ++i) { e.q.pump(); time_sleep(0.002); }
        HttpProgress pr;
        KV_CHECK(c, http_progress(e.q, h, &pr) && pr.length_known && pr.length == n && pr.received <= limit && pr.stage == HttpStage::Body);
        if (pr.received > limit) KV_ERROR("test", "%s: chunks: %llu received with nothing read", e.name, (unsigned long long)pr.received);
        u64 at = 0;
        bool same = true;
        u8 buf[3000];
        end = time_now() + 20.0;
        i32 k = 0;
        while (time_now() < end) {
            e.q.pump();
            k = http_read(e.q, h, buf, sizeof buf);
            if (k < 0) break;
            if (!k) { time_sleep(0.0002); continue; }
            for (i32 i = 0; i < k && same; ++i) same = buf[i] == net_peer_pattern(at + (u64)i);
            at += (u64)k;
        }
        IoCompletion done;
        HttpResponse resp;
        KV_CHECK(c, k < 0 && same && at == n);
        KV_CHECK(c, wait_for(e.q, h, &done) && http_result(done, &resp) && resp.body_bytes == n && done.bytes.size == 0);
        KV_CHECK(c, http_read(e.q, h, buf, sizeof buf) == -1); // reaped: no longer the request's
        KV_CHECK(c, p.finish(2.0));
        done.bytes.free();
    }
    // A Chunks sink's failure is the reader's too.
    {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nhalf"), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3));
        char url[64];
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        r.sink = HttpSink::chunks();
        Handle h = http_request(e.q, r);
        IoCompletion done;
        KV_CHECK(c, wait_for(e.q, h, &done) && done.status == IoStatus::Failed && done.error == Err::HttpTruncated);
        done.bytes.free();
        p.finish(2.0);
    }
    // Codings end to end, into memory: gzip by length, deflate (zlib) chunked.
    {
        static Coded k;
        char head[160];
        format(head, sizeof head, "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: %u\r\n\r\n", (unsigned)k.gzn);
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1\nAccept-Encoding: gzip, deflate"), peer_send(head), send_bytes(k.gz, k.gzn), peer_close()};
        Ran got = run_one(e, HttpRequest{}, steps, 4);
        HttpResponse resp;
        bool ok = got.c.status == IoStatus::Done && http_result(got.c, &resp) && resp.decoded && got.c.bytes.size == sizeof k.plain &&
                  !memcmp(got.c.bytes.data, k.plain, sizeof k.plain) && resp.wire_bytes == k.gzn && got.peer_ok;
        if (!ok) report(e, "gzip", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
        char chunk[32];
        format(chunk, sizeof chunk, "%x\r\n", (unsigned)k.zn);
        NetPeerStep coded[] = {peer_expect_head("GET / HTTP/1.1"),
                               peer_send("HTTP/1.1 200 OK\r\nContent-Encoding: deflate\r\nTransfer-Encoding: chunked\r\n\r\n"),
                               peer_send(chunk), send_bytes(k.z, k.zn), peer_send("\r\n0\r\n\r\n"), peer_close()};
        got = run_one(e, HttpRequest{}, coded, 6);
        ok = got.c.status == IoStatus::Done && got.c.bytes.size == sizeof k.plain && !memcmp(got.c.bytes.data, k.plain, sizeof k.plain);
        if (!ok) report(e, "deflate", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
}

// ---- files ---------------------------------------------------------------------------------

void files(Env& e) {
    TestCtx& c = e.c;
    const u32 big = 3u << 20;
    u8 want[32];
    pattern_hash(big, want);
    char path[600], part[620];
    format(path, sizeof path, "%s/land.bin", e.dir.c_str());
    format(part, sizeof part, "%s.part", path);
    KV_CHECK(c, io_write_file(path, "old", 3));
    // Landed whole, with its hash; no coding asked.
    {
        NetPeerStep steps[] = {peer_expect_head("GET /f HTTP/1.1\n!Accept-Encoding"), peer_send(big_head(big)), peer_source(big, 0, 7000), peer_close()};
        HttpRequest r;
        r.url = "http://127.0.0.1:%u/f";
        r.sink = HttpSink::file(path);
        r.sha256 = want;
        Ran got = run_one(e, r, steps, 4, 20.0);
        HttpResponse resp;
        bool ok = got.c.status == IoStatus::Done && http_result(got.c, &resp) && resp.code == 200 && got.c.bytes.size == 0 && resp.body_bytes == big &&
                  !memcmp(resp.sha256, want, 32) && file_is_pattern(path, big) && !io_is_file(part) && got.peer_ok;
        if (!ok) report(e, "file", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // Without a hash asked: the result has it all the same.
    {
        KV_CHECK(c, io_write_file(path, "old", 3));
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send(big_head(big)), peer_source(big), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 4));
        char url[64];
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        IoCompletion done;
        HttpResponse resp;
        KV_CHECK(c, wait_for(e.q, http_download(e.q, url, path, &e), &done, 20.0) && http_result(done, &resp) && !memcmp(resp.sha256, want, 32) && file_is_pattern(path, big));
        KV_CHECK(c, p.finish(2.0));
        done.bytes.free();
    }
    // What never touches the file: a hash that differs, an answer not 2xx (its body kept, or
    // not), a cut, past max_bytes. The file is as it was and no part is left.
    KV_CHECK(c, io_write_file(path, "old", 3));
    struct Bad { const char* what; const char* response; u32 source; bool wrong_hash; u32 flags; u64 max; IoStatus status; i32 err; HttpStage stage; const char* body; };
    const Bad bad[] = {
        {"the wrong hash", "HTTP/1.1 200 OK\r\nContent-Length: 100000\r\n\r\n", 100000, true, 0, 0, IoStatus::Failed, Err::HashMismatch, HttpStage::Hash, nullptr},
        {"404", "HTTP/1.1 404 Not Found\r\nContent-Length: 4\r\n\r\nnope", 0, false, 0, 0, IoStatus::Done, 0, HttpStage::None, "nope"},
        {"404, no error body", "HTTP/1.1 404 Not Found\r\nContent-Length: 4\r\n\r\nnope", 0, false, kHttpNoErrorBody, 0, IoStatus::Done, 0, HttpStage::None, ""},
        {"cut", "HTTP/1.1 200 OK\r\nContent-Length: 200000\r\n\r\n", 100000, false, 0, 0, IoStatus::Failed, Err::HttpTruncated, HttpStage::Body, nullptr},
        {"past max_bytes", "HTTP/1.1 200 OK\r\nContent-Length: 5000\r\n\r\n", 0, false, 0, 1000, IoStatus::Failed, Err::TooBig, HttpStage::Body, nullptr},
    };
    for (const Bad& b : bad) {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send(b.response), b.source ? peer_source(b.source) : peer_wait(0.0), peer_close()};
        HttpRequest r;
        r.sink = HttpSink::file(path);
        r.sink.max_bytes = b.max;
        r.flags = b.flags;
        u8 sha[32] = {1};
        if (b.wrong_hash) r.sha256 = sha;
        Ran got = run_one(e, r, steps, 4);
        HttpFailure f;
        HttpResponse resp;
        bool ok = got.c.status == b.status && file_is(path, "old") && !io_is_file(part);
        if (b.status == IoStatus::Failed) ok = ok && got.c.error == b.err && http_failure(got.c, &f) && f.stage == b.stage;
        else ok = ok && http_result(got.c, &resp) && resp.code == 404 && got.c.bytes.size == strlen(b.body) && !memcmp(got.c.bytes.data, b.body, got.c.bytes.size);
        if (!ok) report(e, b.what, got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // A path whose directory is not there: the part cannot be made.
    {
        char nowhere[640];
        format(nowhere, sizeof nowhere, "%s/no/such/dir/x.bin", e.dir.c_str());
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send(big_head(10)), peer_send("0123456789"), peer_wait(0.5), peer_close()};
        HttpRequest r;
        r.sink = HttpSink::file(nowhere);
        Ran got = run_one(e, r, steps, 4);
        HttpFailure f;
        KV_CHECK(c, got.c.status == IoStatus::Failed && http_failure(got.c, &f) && f.stage == HttpStage::Sink && !io_is_file(nowhere));
        got.c.bytes.free();
    }
    // A coded body a server sent anyway: decoded, and the hash of what was decoded.
    {
        static Coded k;
        u8 plain_hash[32];
        sha256(k.plain, sizeof k.plain, plain_hash);
        char head[160];
        format(head, sizeof head, "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: %u\r\n\r\n", (unsigned)k.gzn);
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1\n!Accept-Encoding"), peer_send(head), send_bytes(k.gz, k.gzn), peer_close()};
        HttpRequest r;
        r.sink = HttpSink::file(path, true, false);
        r.sha256 = plain_hash;
        Ran got = run_one(e, r, steps, 4);
        IoBytes on_disk;
        bool ok = got.c.status == IoStatus::Done && io_read_file(path, &on_disk) && on_disk.size == sizeof k.plain && !memcmp(on_disk.data, k.plain, sizeof k.plain);
        if (!ok) report(e, "a coded file", got);
        KV_CHECK(c, ok);
        on_disk.free();
        got.c.bytes.free();
    }
}

// ---- bodies ---------------------------------------------------------------------------------

// Sends `n` bytes of the pattern through http_send as room allows, then ends it (`end_at`
// bytes, if less: a body that ends short).
bool send_pieces(Env& e, Handle h, u32 n, u32 end_at) {
    u8 buf[7000];
    u32 at = 0;
    f64 end = time_now() + 10.0;
    while (at < end_at && time_now() < end) {
        e.q.pump();
        u32 room = http_send_room(e.q, h);
        u32 k = end_at - at < sizeof buf ? end_at - at : (u32)sizeof buf;
        if (k > room) k = room;
        if (!k) { time_sleep(0.0002); continue; }
        for (u32 i = 0; i < k; ++i) buf[i] = net_peer_pattern(at + i);
        if (!http_send(e.q, h, buf, k)) return false;
        at += k;
    }
    http_send_end(e.q, h);
    return at == end_at && n >= end_at;
}

void bodies(Env& e) {
    TestCtx& c = e.c;
    // A file, with a Content-Length from its size.
    char path[600];
    format(path, sizeof path, "%s/up.bin", e.dir.c_str());
    const u32 up = 200 * 1024 + 17;
    KV_CHECK(c, write_pattern(path, up));
    {
        char head[200];
        format(head, sizeof head, "POST /up HTTP/1.1\nContent-Length: %u\n!Transfer-Encoding\n!Expect", up);
        NetPeerStep steps[] = {peer_expect_head(head), peer_expect_body_pattern(up), peer_send("HTTP/1.1 201 Created\r\nContent-Length: 0\r\n\r\n"), peer_close()};
        HttpRequest r;
        r.method = "POST";
        r.url = "http://127.0.0.1:%u/up";
        r.body = HttpBody::file(path);
        Ran got = run_one(e, r, steps, 4);
        HttpResponse resp;
        HttpProgress pr;
        bool ok = got.c.status == IoStatus::Done && http_result(got.c, &resp) && resp.code == 201 && got.peer_ok;
        if (!ok) report(e, "a file body", got);
        KV_CHECK(c, ok);
        KV_CHECK(c, !http_progress(e.q, got.c.request, &pr)); // reaped: nothing to say
        got.c.bytes.free();
    }
    // A file that is not there: the Send stage.
    {
        char none[640];
        format(none, sizeof none, "%s/none.bin", e.dir.c_str());
        HttpRequest r;
        r.method = "PUT";
        r.url = "http://127.0.0.1:9/";
        r.body = HttpBody::file(none);
        IoCompletion done;
        HttpFailure f;
        KV_CHECK(c, wait_for(e.q, http_request(e.q, r), &done) && done.status == IoStatus::Failed && http_failure(done, &f) && f.stage == HttpStage::Send);
        done.bytes.free();
    }
    // A 307 sends a file body again, from its start, to the next hop.
    {
        NetPeerStep second[] = {peer_expect_head("POST /b HTTP/1.1"), peer_expect_body_pattern(up), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok"), peer_close()};
        NetPeer p2;
        KV_CHECK(c, p2.start(second, 4));
        char loc[200];
        format(loc, sizeof loc, "HTTP/1.1 307 Temporary Redirect\r\nLocation: http://127.0.0.1:%u/b\r\nContent-Length: 0\r\n\r\n", (unsigned)p2.port());
        NetPeerStep first[] = {peer_expect_head("POST /a HTTP/1.1"), peer_expect_body_pattern(up), peer_send(loc), peer_close()};
        HttpRequest r;
        r.method = "POST";
        r.url = "http://127.0.0.1:%u/a";
        r.body = HttpBody::file(path);
        Ran got = run_one(e, r, first, 4);
        HttpResponse resp;
        bool ok = got.c.status == IoStatus::Done && http_result(got.c, &resp) && resp.redirects == 1 && got.c.bytes.size == 2 && got.peer_ok && p2.finish(2.0);
        if (!ok) report(e, "307 with a file", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // Pieces: sized (a Content-Length), and not (chunked); one that ends short.
    for (int chunked = 0; chunked < 2; ++chunked) {
        const u32 n = 100000;
        char head[200];
        format(head, sizeof head, chunked ? "PUT /p HTTP/1.1\nTransfer-Encoding: chunked\n!Content-Length" : "PUT /p HTTP/1.1\nContent-Length: %u", n);
        NetPeerStep steps[] = {peer_expect_head(head), peer_expect_body_pattern(n, 0, chunked != 0), peer_send("HTTP/1.1 204 No Content\r\n\r\n"), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 4));
        char url[64];
        format(url, sizeof url, "http://127.0.0.1:%u/p", (unsigned)p.port());
        HttpRequest r;
        r.method = "PUT";
        r.url = url;
        r.body = chunked ? HttpBody::pieces() : HttpBody::pieces(n);
        Handle h = http_request(e.q, r);
        KV_CHECK(c, send_pieces(e, h, n, n));
        IoCompletion done;
        HttpResponse resp;
        bool ok = wait_for(e.q, h, &done) && http_result(done, &resp) && resp.code == 204;
        bool peer = p.finish(2.0);
        if (!ok || !peer) KV_ERROR("test", "%s: pieces (%s): %s; peer %s", e.name, chunked ? "chunked" : "sized", os_error_name(done.error), p.why);
        KV_CHECK(c, ok && peer);
        done.bytes.free();
    }
    {
        NetPeerStep steps[] = {peer_expect_head("PUT / HTTP/1.1\nContent-Length: 10"), peer_hold(1.0), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3));
        char url[64];
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        HttpRequest r;
        r.method = "PUT";
        r.url = url;
        r.body = HttpBody::pieces(10);
        Handle h = http_request(e.q, r);
        send_pieces(e, h, 10, 5);
        IoCompletion done;
        HttpFailure f;
        KV_CHECK(c, wait_for(e.q, h, &done) && done.status == IoStatus::Failed && http_failure(done, &f) && f.stage == HttpStage::Send);
        KV_CHECK(c, !http_send(e.q, h, "x", 1));
        done.bytes.free();
        p.finish(2.0, e.q);
    }
    // A chunked body to an HTTP/1.0 peer is refused at the call.
    {
        HttpRequest r;
        r.url = "http://h/";
        r.method = "POST";
        r.version = HttpVersion::V10;
        r.body = HttpBody::pieces();
        KV_CHECK(c, http_request(e.q, r).is_null());
        r.body = HttpBody::pieces(4);
        Handle h = http_request(e.q, r);
        KV_CHECK(c, !h.is_null());
        e.q.cancel(h);
        IoCompletion done;
        KV_CHECK(c, wait_for(e.q, h, &done) && done.status == IoStatus::Cancelled);
    }
    // A stream's bytes as the body (chunked), and the answer's into another stream.
    {
        const u32 n = 50000;
        NetPeerStep src_steps[] = {peer_source(n), peer_close()};
        NetPeer src;
        KV_CHECK(c, src.start(src_steps, 2));
        NetConnectRequest cr;
        cr.host = "127.0.0.1";
        cr.port = src.port();
        cr.owner = &e;
        IoCompletion conn;
        KV_CHECK(c, wait_for(e.q, net_connect(e.q, cr), &conn) && conn.status == IoStatus::Done);
        NetPeerStep steps[] = {peer_expect_head("POST / HTTP/1.1\nTransfer-Encoding: chunked"), peer_expect_body_pattern(n, 0, true),
                               peer_send("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"), peer_close()};
        HttpRequest r;
        r.method = "POST";
        r.body = HttpBody::conn(conn.made);
        Ran got = run_one(e, r, steps, 4);
        bool ok = got.c.status == IoStatus::Done && got.peer_ok;
        if (!ok) report(e, "a stream as the body", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
        e.q.close(conn.made);
        src.finish(2.0);
    }
    {
        const u32 n = 1u << 20;
        NetPeerStep sink_steps[] = {peer_sink(n)};
        NetPeer dst;
        KV_CHECK(c, dst.start(sink_steps, 1));
        NetConnectRequest cr;
        cr.host = "127.0.0.1";
        cr.port = dst.port();
        cr.owner = &e;
        IoCompletion conn;
        KV_CHECK(c, wait_for(e.q, net_connect(e.q, cr), &conn) && conn.status == IoStatus::Done);
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send(big_head(n)), peer_source(n), peer_close()};
        HttpRequest r;
        r.sink = HttpSink::conn(conn.made);
        Ran got = run_one(e, r, steps, 4, 20.0);
        HttpResponse resp;
        bool ok = got.c.status == IoStatus::Done && http_result(got.c, &resp) && resp.body_bytes == n && got.peer_ok;
        if (!ok) report(e, "the answer into a stream", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
        IoStreamInfo info;
        KV_CHECK(c, e.q.stream_info(conn.made, &info) && info.shut && !e.q.write(conn.made, "x", 1)); // shut after, by default
        f64 end = time_now() + 5.0;
        while (time_now() < end && !atomic_load(&dst.done, MO_ACQUIRE)) { e.q.pump(); time_sleep(0.0005); }
        bool sunk = dst.finish(2.0);
        if (!sunk) KV_ERROR("test", "%s: the sink's stream: %s", e.name, dst.why);
        KV_CHECK(c, sunk);
        e.q.close(conn.made);
    }
    // Lent (Decided 15): with shut_after false, the stream is the owner's to write again at
    // the completion, after the body.
    {
        const u32 n = 70000;
        NetPeerStep sink_steps[] = {peer_sink(n + 4)};
        NetPeer dst;
        KV_CHECK(c, dst.start(sink_steps, 1));
        NetConnectRequest cr;
        cr.host = "127.0.0.1";
        cr.port = dst.port();
        cr.owner = &e;
        IoCompletion conn;
        KV_CHECK(c, wait_for(e.q, net_connect(e.q, cr), &conn) && conn.status == IoStatus::Done);
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send(big_head(n)), peer_source(n), peer_close()};
        HttpRequest r;
        r.sink = HttpSink::conn(conn.made, false);
        Ran got = run_one(e, r, steps, 4, 20.0);
        bool ok = got.c.status == IoStatus::Done && got.peer_ok;
        if (!ok) report(e, "a stream kept open after", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
        u8 tail[4];
        for (u32 i = 0; i < 4; ++i) tail[i] = net_peer_pattern(n + i);
        KV_CHECK(c, e.q.write(conn.made, tail, 4)); // the owner's again
        e.q.shut_write(conn.made);
        f64 end = time_now() + 5.0;
        while (time_now() < end && !atomic_load(&dst.done, MO_ACQUIRE)) { e.q.pump(); time_sleep(0.0005); }
        bool sunk = dst.finish(2.0);
        if (!sunk) KV_ERROR("test", "%s: kept open: %s", e.name, dst.why);
        KV_CHECK(c, sunk);
        e.q.close(conn.made);
    }
    // Lent: the owner's read says 0 while the request has it; a second request with it and a
    // splice are refused; the owner's close cancels the request.
    {
        NetPeerStep src_steps[] = {peer_send("abc"), peer_hold(5.0), peer_close()}; // until the owner closes it
        NetPeer src;
        KV_CHECK(c, src.start(src_steps, 3));
        NetConnectRequest cr;
        cr.host = "127.0.0.1";
        cr.port = src.port();
        cr.owner = &e;
        IoCompletion conn;
        KV_CHECK(c, wait_for(e.q, net_connect(e.q, cr), &conn) && conn.status == IoStatus::Done);
        NetPeerStep steps[] = {peer_expect_head("POST / HTTP/1.1\nTransfer-Encoding: chunked"), peer_expect("3\r\nabc\r\n"), peer_expect_end()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3));
        char url[64];
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        r.method = "POST";
        r.body = HttpBody::conn(conn.made);
        r.owner = &e;
        Handle h = http_request(e.q, r);
        KV_CHECK(c, !h.is_null());
        KV_CHECK(c, http_request(e.q, r).is_null()); // lent already
        IoSpliceRequest sp;
        sp.from = conn.made;
        sp.to = conn.made;
        KV_CHECK(c, e.q.splice(sp).is_null());
        u8 buf[8];
        f64 end = time_now() + 3.0;
        bool sent = false;
        while (time_now() < end && !sent) {
            e.q.pump();
            KV_CHECK(c, e.q.read(conn.made, buf, sizeof buf) == 0);
            HttpProgress pr;
            sent = http_progress(e.q, h, &pr) && pr.sent >= 3;
            time_sleep(0.0005);
        }
        KV_CHECK(c, sent);
        e.q.close(conn.made);
        IoCompletion done;
        KV_CHECK(c, wait_for(e.q, h, &done) && done.status == IoStatus::Cancelled);
        done.bytes.free();
        end = time_now() + 3.0;
        while (time_now() < end && !atomic_load(&p.done, MO_ACQUIRE)) { e.q.pump(); time_sleep(0.0005); }
        bool peer_ok = p.finish(2.0);
        if (!peer_ok) KV_ERROR("test", "%s: a lent body closed: %s", e.name, p.why);
        KV_CHECK(c, peer_ok);
        src.finish(1.0, e.q);
    }
    e.q.drain(&e);
}

// ---- Expect: 100-continue ------------------------------------------------------------------

void expect(Env& e) {
    TestCtx& c = e.c;
    static const char text[] = "hello";
    HttpRequest r;
    r.method = "POST";
    r.body = HttpBody::lent(Span<const u8>((const u8*)text, 5));
    r.expect = HttpExpect::Always;
    // The 100, then the body.
    {
        NetPeerStep steps[] = {peer_expect_head("POST / HTTP/1.1\nContent-Length: 5\nExpect: 100-continue"), peer_send("HTTP/1.1 100 Continue\r\n\r\n"),
                               peer_expect_body("hello"), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"), peer_close()};
        f64 t0 = time_now();
        Ran got = run_one(e, r, steps, 5);
        bool ok = got.c.status == IoStatus::Done && got.peer_ok && time_now() - t0 < 0.9;
        if (!ok) report(e, "Expect, a 100", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // A final answer instead: no body sent.
    {
        NetPeerStep steps[] = {peer_expect_head("POST / HTTP/1.1\nExpect: 100-continue"), peer_send("HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n"),
                               peer_expect_end()};
        Ran got = run_one(e, r, steps, 3);
        HttpResponse resp;
        bool ok = got.c.status == IoStatus::Done && http_result(got.c, &resp) && resp.code == 401 && got.peer_ok;
        if (!ok) report(e, "Expect, a final answer", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // No 100 at all: the body goes after a second.
    {
        NetPeerStep steps[] = {peer_expect_head("POST / HTTP/1.1\nExpect: 100-continue"), peer_expect_body("hello"),
                               peer_send("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"), peer_close()};
        f64 t0 = time_now();
        Ran got = run_one(e, r, steps, 4);
        f64 took = time_now() - t0;
        bool ok = got.c.status == IoStatus::Done && got.peer_ok && took >= 0.9 && took < 3.0;
        if (!ok) report(e, "Expect, no 100", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
}

// ---- upgrade and CONNECT (H19) ----------------------------------------------------------------

// What the stream has, to `want` bytes, within a few seconds.
bool read_all(IoQueue& q, Handle s, char* buf, u32 want) {
    u32 got = 0;
    f64 end = time_now() + 5.0;
    while (got < want && time_now() < end) {
        q.pump();
        i32 n = q.read(s, buf + got, want - got);
        if (n < 0) return false;
        got += (u32)n;
        if (!n) time_sleep(0.0005);
    }
    return got == want;
}

void upgrade(Env& e) {
    TestCtx& c = e.c;
    // A 101 naming the protocol: the connection as `made`, what came after the head in it.
    {
        NetPeerStep steps[] = {peer_expect_head("GET /ws HTTP/1.1\nConnection: Upgrade\nUpgrade: websocket"),
                               peer_send("HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n\r\nhello"),
                               peer_expect("ping"), peer_send("pong"), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 5));
        char url[64];
        format(url, sizeof url, "http://127.0.0.1:%u/ws", (unsigned)p.port());
        HttpRequest r;
        r.url = url;
        r.upgrade = "websocket";
        r.owner = &e;
        Handle h = http_request(e.q, r);
        IoCompletion done;
        KV_CHECK(c, wait_for(e.q, h, &done) && done.status == IoStatus::Done && !done.made.is_null());
        HttpResponse resp;
        KV_CHECK(c, http_result(done, &resp) && resp.code == 101 && !resp.ok());
        char buf[8] = {};
        KV_CHECK(c, read_all(e.q, done.made, buf, 5) && !memcmp(buf, "hello", 5));
        KV_CHECK(c, e.q.write(done.made, "ping", 4));
        KV_CHECK(c, read_all(e.q, done.made, buf, 4) && !memcmp(buf, "pong", 4));
        NetConnInfo info;
        KV_CHECK(c, net_conn_info(e.q, done.made, &info) && info.peer.port == p.port());
        e.q.close(done.made);
        done.bytes.free();
        bool ok = p.finish(2.0);
        if (!ok) KV_ERROR("test", "%s: upgrade: %s", e.name, p.why);
        KV_CHECK(c, ok);
    }
    // The upgrade not taken: an ordinary answer, and no connection given.
    {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1\nUpgrade: websocket"), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nno"), peer_close()};
        HttpRequest r;
        r.upgrade = "websocket";
        Ran got = run_one(e, r, steps, 3);
        HttpResponse resp;
        bool ok = got.c.status == IoStatus::Done && got.c.made.is_null() && http_result(got.c, &resp) && resp.code == 200 && got.c.bytes.size == 2;
        if (!ok) report(e, "an upgrade not taken", got);
        KV_CHECK(c, ok);
        got.c.bytes.free();
    }
    // A CONNECT's 2xx: the tunnel as `made`.
    {
        NetPeerStep steps[] = {peer_expect_head("CONNECT game.test:443 HTTP/1.1\nHost: game.test:443"), peer_send("HTTP/1.1 200 Connection established\r\n\r\n"),
                               peer_expect("through"), peer_send("back"), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 5));
        HttpRequest r;
        r.method = "CONNECT";
        r.url = "http://game.test:443/";
        r.target = "game.test:443";
        r.connect_host = "127.0.0.1";
        r.connect_port = p.port();
        r.owner = &e;
        Handle h = http_request(e.q, r);
        IoCompletion done;
        KV_CHECK(c, wait_for(e.q, h, &done) && done.status == IoStatus::Done && !done.made.is_null());
        char buf[8] = {};
        KV_CHECK(c, e.q.write(done.made, "through", 7) && read_all(e.q, done.made, buf, 4) && !memcmp(buf, "back", 4));
        e.q.close(done.made);
        done.bytes.free();
        bool ok = p.finish(2.0);
        if (!ok) KV_ERROR("test", "%s: CONNECT: %s", e.name, p.why);
        KV_CHECK(c, ok);
    }
    // The twin has no stream to give.
    {
        HttpRequest r;
        r.url = "http://127.0.0.1:1/";
        r.upgrade = "websocket";
        HttpResult res;
        i32 err = 0;
        KV_CHECK(c, !http_request_now(r, &res, &err) && err == Err::NotSupported);
    }
    e.q.drain(&e);
}

void run(TestCtx& c, NetBackend backend, const char* name) {
    c.begin(name);
    Env e{c, IoQueue{}, name, LocalPath{}};
    KV_CHECK(c, io_make_temp_dir("korvid-http", e.dir));
    KV_CHECK(c, e.q.init(mem_general(), 16, IoBackend::Sync) && net_attach(e.q, nullptr, 64, backend) && http_attach(e.q, nullptr));
    sinks(e);
    files(e);
    bodies(e);
    expect(e);
    upgrade(e);
    http_detach(e.q);
    net_detach(e.q);
    e.q.free();
    io_remove_tree(e.dir.c_str());
}

// ---- the twins -------------------------------------------------------------------------------

bool collect(void* user, const u8* data, usize n) {
    LocalPath& p = *(LocalPath*)user;
    p.append((const char*)data, n);
    return true;
}

void twins(TestCtx& c) {
    c.begin("http twins");
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("korvid-http-now", dir));
    char path[600], url[200];
    format(path, sizeof path, "%s/now.bin", dir.c_str());
    const u32 n = 1u << 20;
    u8 want[32];
    pattern_hash(n, want);
    // A download, landed whole and checked.
    {
        NetPeerStep steps[] = {peer_expect_head("GET /d HTTP/1.1\n!Accept-Encoding"), peer_send(big_head(n)), peer_source(n), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 4));
        format(url, sizeof url, "http://127.0.0.1:%u/d", (unsigned)p.port());
        i32 err = 0;
        KV_CHECK(c, http_download_now(url, path, 10.0, want, &err) && file_is_pattern(path, n));
        KV_CHECK(c, p.finish(2.0));
        format(path + strlen(path) - 3, 8, "txt");
        KV_CHECK(c, io_write_file(path, "old", 3));
        NetPeerStep nf[] = {peer_expect_head("GET /d HTTP/1.1"), peer_send("HTTP/1.1 404 Not Found\r\nContent-Length: 4\r\n\r\nnope"), peer_close()};
        NetPeer q;
        KV_CHECK(c, q.start(nf, 3));
        format(url, sizeof url, "http://127.0.0.1:%u/d", (unsigned)q.port());
        KV_CHECK(c, !http_download_now(url, path, 10.0, nullptr, &err) && err == Err::Io && file_is(path, "old"));
        q.finish(2.0);
    }
    // Pieces to a callback.
    {
        NetPeerStep steps[] = {peer_expect_head("GET / HTTP/1.1"), peer_send("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n", 4), peer_close()};
        NetPeer p;
        KV_CHECK(c, p.start(steps, 3));
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p.port());
        LocalPath got;
        i32 err = 0;
        KV_CHECK(c, http_each_now(url, collect, &got, 5.0, &err) && !strcmp(got.c_str(), "abcde"));
        KV_CHECK(c, p.finish(2.0));
    }
    // A whole request: a POST of a file, a 307, the file again to the next hop; and a 301
    // followed by http_get_now.
    {
        const u32 up = 70000;
        format(path, sizeof path, "%s/up.bin", dir.c_str());
        KV_CHECK(c, write_pattern(path, up));
        NetPeerStep second[] = {peer_expect_head("POST /b HTTP/1.1\nConnection: close"), peer_expect_body_pattern(up), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok"), peer_close()};
        NetPeer p2;
        KV_CHECK(c, p2.start(second, 4));
        char loc[200];
        format(loc, sizeof loc, "HTTP/1.1 307 Temporary Redirect\r\nLocation: http://127.0.0.1:%u/b\r\nContent-Length: 0\r\n\r\n", (unsigned)p2.port());
        NetPeerStep first[] = {peer_expect_head("POST /a HTTP/1.1"), peer_expect_body_pattern(up), peer_send(loc), peer_close()};
        NetPeer p1;
        KV_CHECK(c, p1.start(first, 4));
        format(url, sizeof url, "http://127.0.0.1:%u/a", (unsigned)p1.port());
        HttpRequest r;
        r.method = "POST";
        r.url = url;
        r.body = HttpBody::file(path);
        HttpResult res;
        i32 err = 0;
        bool ok = http_request_now(r, &res, &err) && res.response.code == 200 && res.response.redirects == 1 && res.bytes.size == 2;
        if (!ok) KV_ERROR("test", "twin, 307: %s; first %s; second %s", os_error_name(err), p1.why, p2.why);
        KV_CHECK(c, ok && p1.finish(2.0) && p2.finish(2.0));
        res.free();
    }
    {
        NetPeerStep second[] = {peer_expect_head("GET /there HTTP/1.1"), peer_send("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nthere"), peer_close()};
        NetPeer p2;
        KV_CHECK(c, p2.start(second, 3));
        char loc[200];
        format(loc, sizeof loc, "HTTP/1.1 301 Moved\r\nLocation: http://127.0.0.1:%u/there\r\nContent-Length: 4\r\n\r\ngone", (unsigned)p2.port());
        NetPeerStep first[] = {peer_expect_head("GET / HTTP/1.1"), peer_send(loc), peer_close()};
        NetPeer p1;
        KV_CHECK(c, p1.start(first, 3));
        format(url, sizeof url, "http://127.0.0.1:%u/", (unsigned)p1.port());
        IoBytes b;
        HttpResponse resp;
        i32 err = 0;
        KV_CHECK(c, http_get_now(url, &b, 5.0, nullptr, &err) && http_bytes_result(b, &resp) && resp.redirects == 1 && b.size == 5 && !memcmp(b.data, "there", 5));
        b.free();
        p1.finish(2.0);
        p2.finish(2.0);
    }
    // What the twin has no queue for.
    {
        HttpRequest r;
        r.url = "http://127.0.0.1:9/";
        r.sink = HttpSink::chunks();
        HttpResult res;
        i32 err = 0;
        KV_CHECK(c, !http_request_now(r, &res, &err) && err == Err::NotSupported && !res.bytes.data);
    }
    io_remove_tree(dir.c_str());
}

} // namespace

void test_sinks(TestCtx& c) {
    run(c, NetBackend::Thread, "http sinks (thread)");
    run(c, NetBackend::Inline, "http sinks (inline)");
    twins(c);
}
