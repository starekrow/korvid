// The response machine held to the PRD's table (net slice 4, Tolerated, and refused; H4,
// H5, H11, H20): every row whole, split in two at every byte, and a byte at a time, each
// with one byte of room, three, and plenty, and every way must give the same outcome as the
// row expects. Every run under the counting allocator, held to the bound the caps give.
#include "drive.h"
#include "korvid/core/log.h"
#include "korvid/core/test.h"
#include "korvid/inflate/inflate.h"
#include <stdio.h>

namespace {

using namespace kv;

enum : u32 {
    kHead = 1u << 0, kConnect = 1u << 1, kUpgrade = 1u << 2, kReused = 1u << 3, kLenient = 1u << 4,
    kNoDecode = 1u << 5, kRefuseCoded = 1u << 6, kSettled = 1u << 7, kUnclean = 1u << 8, kSmallCaps = 1u << 9,
    kFewSplits = 1u << 10, kMax16 = 1u << 11,
};

struct Row {
    const char* name;
    const u8*   resp;
    u32         len;
    u32         opts;
    HttpStep    step;
    i32         err;       // Failed
    u16         code;      // Done
    const char* body;      // Done: the body expected; null: not checked
    u32         body_len;
    i32         reusable;  // -1: not checked
    u32         tolerated;
    u32         extra;     // bytes after Done
};

const HttpCaps& small_caps() {
    static HttpCaps c = [] {
        HttpCaps k;
        k.head_bytes = 96;
        k.headers = 3;
        k.interim = 2;
        k.trailer_bytes = 40;
        k.trailers = 2;
        k.chunk_line = 16;
        return k;
    }();
    return c;
}

HttpParseSpec spec_for(u32 opts) {
    HttpParseSpec s;
    s.head_method    = opts & kHead;
    s.connect_method = opts & kConnect;
    s.upgrade        = (opts & kUpgrade) ? "websocket" : nullptr;
    s.reused         = opts & kReused;
    s.lenient_lines  = opts & kLenient;
    s.decode         = !(opts & kNoDecode);
    s.coded_refused  = opts & kRefuseCoded;
    s.end_settled    = opts & kSettled;
    s.caps           = (opts & kSmallCaps) ? &small_caps() : nullptr;
    return s;
}

const char* step_name(HttpStep s) {
    static const char* const n[] = {"More", "Interim", "Head", "Full", "Done", "Failed"};
    return n[(u32)s];
}

void describe(const char* row, const char* how, const Outcome& o) {
    KV_ERROR("test", "  %s (%s): %s, %s at %s (%s), code %u, body %u bytes, reusable %d, tolerated 0x%x, extra %u, peak %llu of %llu",
             row, how, step_name(o.step), os_error_name(o.err), http_stage_name(o.stage), o.why, (unsigned)o.code, o.body.len,
             (int)o.reusable, o.tolerated, o.extra, (unsigned long long)o.peak, (unsigned long long)o.bound);
}

u32 g_runs = 0;

// One row every way. True when every way agreed with the row.
bool run_row(TestCtx& c, const Row& r) {
    HttpParseSpec spec = spec_for(r.opts);
    HttpEnd end = (r.opts & kUnclean) ? HttpEnd::Unclean : HttpEnd::Clean;
    u64 max = (r.opts & kMax16) ? 16 : 0;
    Outcome whole;
    drive(spec, r.resp, r.len, nullptr, 0, end, 1 << 16, max, whole);
    ++g_runs;
    bool ok = whole.step == r.step && whole.peak <= whole.bound;
    if (r.step == HttpStep::Failed) ok = ok && whole.err == r.err;
    if (r.step == HttpStep::Done) {
        ok = ok && whole.code == r.code && whole.tolerated == r.tolerated && whole.extra == r.extra;
        if (r.body) ok = ok && whole.body.equals(r.body, r.body_len);
        if (r.reusable >= 0) ok = ok && whole.reusable == (r.reusable != 0);
    }
    if (!ok) {
        KV_ERROR("test", "response row \"%s\": not as expected", r.name);
        describe(r.name, "whole", whole);
    }
    KV_CHECK(c, ok);
    // The same, every way it can be cut and with every room.
    const u32 rooms[] = {1, 3, 1 << 16};
    u32 bad = 0;
    for (u32 room : rooms) {
        u32 stride = (r.opts & kFewSplits) ? r.len / 23 + 1 : 1;
        for (u32 cut = 1; cut < r.len && bad < 3; cut += stride) {
            if (room == 1 && r.len > 4096 && cut > 64 && cut + 64 < r.len) continue; // a large body a byte of room at a time: its ends
            Outcome o;
            drive(spec, r.resp, r.len, &cut, 1, end, room, max, o);
            ++g_runs;
            if (!o.same(whole) || o.peak > o.bound) {
                char how[64];
                snprintf(how, sizeof how, "cut at %u, room %u", cut, room);
                describe(r.name, how, o);
                ++bad;
            }
            o.body.release();
            o.names.release();
        }
        if (r.len <= 70000) {
            u32* every = (u32*)malloc(sizeof(u32) * (r.len ? r.len : 1));
            KV_TEST_HAVE(every);
            u32 k = 0;
            for (u32 i = 1; i < r.len; ++i) every[k++] = i;
            Outcome o;
            drive(spec, r.resp, r.len, every, k, end, room, max, o);
            ++g_runs;
            if (!o.same(whole) || o.peak > o.bound) {
                char how[64];
                snprintf(how, sizeof how, "a byte at a time, room %u", room);
                describe(r.name, how, o);
                ++bad;
            }
            o.body.release();
            o.names.release();
            free(every);
        }
    }
    if (bad) KV_ERROR("test", "response row \"%s\": %u ways differ from whole", r.name, bad);
    KV_CHECK(c, bad == 0);
    whole.body.release();
    whole.names.release();
    return ok && !bad;
}

#define S(text) (const u8*)text, (u32)(sizeof text - 1)
#define BODY(text) text, (u32)(sizeof text - 1)
constexpr HttpStep D = HttpStep::Done;
constexpr HttpStep F = HttpStep::Failed;

const Row k_rows[] = {
    // ---- the status line and the head -----------------------------------------------------
    {"plain", S("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello"), 0, D, 0, 200, BODY("hello"), 1, 0, 0},
    {"1.0, no keep-alive", S("HTTP/1.0 200 OK\r\nContent-Length: 5\r\n\r\nhello"), 0, D, 0, 200, BODY("hello"), 0, 0, 0},
    {"1.0, keep-alive", S("HTTP/1.0 200 OK\r\nConnection: Keep-Alive\r\nContent-Length: 5\r\n\r\nhello"), 0, D, 0, 200, BODY("hello"), 1, 0, 0},
    {"1.0, keep-alive, read to close", S("HTTP/1.0 200 OK\r\nConnection: keep-alive\r\n\r\nhello"), 0, D, 0, 200, BODY("hello"), 0, 0, 0},
    {"HTTP/1.7", S("HTTP/1.7 200 OK\r\nContent-Length: 2\r\n\r\nhi"), 0, D, 0, 200, BODY("hi"), 1, 0, 0},
    {"HTTP/2", S("HTTP/2 200 OK\r\nContent-Length: 2\r\n\r\nhi"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"ICY", S("ICY 200 OK\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"not HTTP at all", S("<html>hello</html>"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"lower-case version", S("http/1.1 200 OK\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"HTTP/1.10", S("HTTP/1.10 200 OK\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"no reason, no space", S("HTTP/1.1 200\r\nContent-Length: 0\r\n\r\n"), 0, D, 0, 200, BODY(""), 0, kHttpTolNoReasonSp, 0},
    {"no reason, with the space", S("HTTP/1.1 200 \r\nContent-Length: 0\r\n\r\n"), 0, D, 0, 200, BODY(""), 1, 0, 0},
    {"reason past ASCII", S("HTTP/1.1 200 \xC3\xA9t\xE9\r\nContent-Length: 0\r\n\r\n"), 0, D, 0, 200, BODY(""), 1, 0, 0},
    {"reason with a control byte", S("HTTP/1.1 200 O\x01K\r\nContent-Length: 0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"code of two digits", S("HTTP/1.1 20 OK\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"code of four digits", S("HTTP/1.1 2000 OK\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"code under 100", S("HTTP/1.1 099 OK\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"code over 599", S("HTTP/1.1 600 OK\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"a 404 is an answer", S("HTTP/1.1 404 Not Found\r\nContent-Length: 4\r\n\r\nnope"), 0, D, 0, 404, BODY("nope"), 1, 0, 0},
    {"blank lines, reused", S("\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nx"), kReused, D, 0, 200, BODY("x"), 0, kHttpTolBlankLines, 0},
    {"blank line, fresh", S("\r\nHTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nx"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"three blank lines, reused", S("\r\n\r\n\r\nHTTP/1.1 200 OK\r\n\r\n"), kReused, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"bare CR", S("HTTP/1.1 200 OK\rX: y\r\nContent-Length: 0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"bare CR in a value", S("HTTP/1.1 200 OK\r\nX: a\rb\r\nContent-Length: 0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"bare LF", S("HTTP/1.1 200 OK\nContent-Length: 2\n\nhi"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"bare LF, lenient", S("HTTP/1.1 200 OK\nContent-Length: 2\n\nhi"), kLenient, D, 0, 200, BODY("hi"), 0, kHttpTolBareLf, 0},
    {"NUL in a value", S("HTTP/1.1 200 OK\r\nX: a\0b\r\nContent-Length: 0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"control byte in a value", S("HTTP/1.1 200 OK\r\nX: a\x1b[0m\r\nContent-Length: 0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"DEL in a value", S("HTTP/1.1 200 OK\r\nX: a\x7f\r\nContent-Length: 0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"tab in a value", S("HTTP/1.1 200 OK\r\nX: a\tb\r\nContent-Length: 0\r\n\r\n"), 0, D, 0, 200, BODY(""), 1, 0, 0},
    {"no colon", S("HTTP/1.1 200 OK\r\nX y\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"empty name", S("HTTP/1.1 200 OK\r\n: y\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"name not a token", S("HTTP/1.1 200 OK\r\nX@y: z\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"space before the colon", S("HTTP/1.1 200 OK\r\nTransfer-Encoding : chunked\r\n\r\n0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"folded", S("HTTP/1.1 200 OK\r\nX: a\r\n \t b \r\nContent-Length: 0\r\n\r\n"), 0, D, 0, 200, BODY(""), 0, kHttpTolFolded, 0},
    {"folded first", S("HTTP/1.1 200 OK\r\n X: y\r\nContent-Length: 0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"folded Content-Length", S("HTTP/1.1 200 OK\r\nContent-Length: 1\r\n 0\r\n\r\nxxxxxxxxxx"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"value past ASCII", S("HTTP/1.1 200 OK\r\nX: \xFF\xFE\r\nContent-Length: 0\r\n\r\n"), 0, D, 0, 200, BODY(""), 1, 0, 0},
    {"value trimmed", S("HTTP/1.1 200 OK\r\nX: \t v \t\r\nContent-Length: 0\r\n\r\n"), 0, D, 0, 200, BODY(""), 1, 0, 0},
    {"a header twice", S("HTTP/1.1 200 OK\r\nX: 1\r\nX: 2\r\nContent-Length: 0\r\n\r\n"), 0, D, 0, 200, BODY(""), 1, 0, 0},
    {"head past head_bytes", S("HTTP/1.1 200 OK\r\nX: aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\r\n\r\n"), kSmallCaps, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0},
    {"head past head_bytes, endless", S("HTTP/1.1 200 OKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOKOK"), kSmallCaps, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0},
    {"more headers than headers", S("HTTP/1.1 200 OK\r\nA: 1\r\nB: 2\r\nC: 3\r\nD: 4\r\n\r\n"), kSmallCaps, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0},
    {"100 then 200", S("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nx"), 0, D, 0, 200, BODY("x"), 1, 0, 0},
    {"103 and 102 skipped", S("HTTP/1.1 103 Early Hints\r\nLink: </a>\r\n\r\nHTTP/1.1 102 Processing\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nx"), 0, D, 0, 200, BODY("x"), 1, 0, 0},
    {"1xx past interim", S("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\n\r\n"), kSmallCaps, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0},
    {"101 unasked", S("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"101 asked", S("HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: WebSocket\r\n\r\n\x81\x05hello"), kUpgrade, D, 0, 101, BODY(""), 0, 0, 7},
    {"101 another protocol", S("HTTP/1.1 101 Switching Protocols\r\nUpgrade: h2c\r\n\r\n"), kUpgrade, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"upgrade asked, refused", S("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nno"), kUpgrade, D, 0, 200, BODY("no"), 1, 0, 0},

    // ---- framing, in RFC 9112's order ------------------------------------------------------
    {"HEAD with a length", S("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\n"), kHead, D, 0, 200, BODY(""), 1, 0, 0},
    {"HEAD with chunked", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"), kHead, D, 0, 200, BODY(""), 1, 0, 0},
    {"204 with a length", S("HTTP/1.1 204 No Content\r\nContent-Length: 5\r\n\r\n"), 0, D, 0, 204, BODY(""), 1, 0, 0},
    {"304 with a length", S("HTTP/1.1 304 Not Modified\r\nContent-Length: 5\r\n\r\n"), 0, D, 0, 304, BODY(""), 1, 0, 0},
    {"bytes after a 204", S("HTTP/1.1 204 No Content\r\n\r\nhello"), 0, D, 0, 204, BODY(""), 0, kHttpTolExtraBytes, 5},
    {"2xx to CONNECT", S("HTTP/1.1 200 Connection established\r\nContent-Length: 10\r\nTransfer-Encoding: chunked\r\n\r\n\x16\x03\x01"), kConnect, D, 0, 200, BODY(""), 0, 0, 3},
    {"407 to CONNECT", S("HTTP/1.1 407 Proxy Authentication Required\r\nContent-Length: 3\r\n\r\nwho"), kConnect, D, 0, 407, BODY("who"), 1, 0, 0},
    {"chunked, any case", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: ChUnKeD\r\n\r\n5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n"), 0, D, 0, 200, BODY("hello world"), 1, 0, 0},
    {"chunked, hex sizes", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nA\r\n0123456789\r\na\r\nabcdefghij\r\n0\r\n\r\n"), 0, D, 0, 200, BODY("0123456789abcdefghij"), 1, 0, 0},
    {"Transfer-Encoding and Content-Length", S("HTTP/1.1 200 OK\r\nContent-Length: 3\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Transfer-Encoding in 1.0", S("HTTP/1.0 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Transfer-Encoding gzip", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip\r\n\r\n"), 0, F, Err::NotSupported, 0, nullptr, 0, -1, 0, 0},
    {"Transfer-Encoding gzip, chunked", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, chunked\r\n\r\n"), 0, F, Err::NotSupported, 0, nullptr, 0, -1, 0, 0},
    {"chunked twice in one", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked, chunked\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Transfer-Encoding twice", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nTransfer-Encoding: chunked\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Transfer-Encoding empty", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: \r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Content-Length list, equal", S("HTTP/1.1 200 OK\r\nContent-Length: 3, 3\r\n\r\nabc"), 0, D, 0, 200, BODY("abc"), 0, kHttpTolManyLengths, 0},
    {"Content-Length twice, equal", S("HTTP/1.1 200 OK\r\nContent-Length: 3\r\nContent-Length: 3\r\n\r\nabc"), 0, D, 0, 200, BODY("abc"), 0, kHttpTolManyLengths, 0},
    {"Content-Lengths differ", S("HTTP/1.1 200 OK\r\nContent-Length: 3\r\nContent-Length: 4\r\n\r\nabcd"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Content-Length signed", S("HTTP/1.1 200 OK\r\nContent-Length: +3\r\n\r\nabc"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Content-Length space inside", S("HTTP/1.1 200 OK\r\nContent-Length: 1 2\r\n\r\nabc"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Content-Length hex", S("HTTP/1.1 200 OK\r\nContent-Length: 0x3\r\n\r\nabc"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Content-Length nothing", S("HTTP/1.1 200 OK\r\nContent-Length:\r\n\r\nabc"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Content-Length list with a gap", S("HTTP/1.1 200 OK\r\nContent-Length: 3,,3\r\n\r\nabc"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Content-Length past 2^63", S("HTTP/1.1 200 OK\r\nContent-Length: 9223372036854775808\r\n\r\nabc"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"Content-Length of twenty digits", S("HTTP/1.1 200 OK\r\nContent-Length: 00000000000000000003\r\n\r\nabc"), 0, D, 0, 200, BODY("abc"), 1, 0, 0},
    {"Content-Length 2^63 - 1, cut", S("HTTP/1.1 200 OK\r\nContent-Length: 9223372036854775807\r\n\r\nabc"), 0, F, Err::HttpTruncated, 0, nullptr, 0, -1, 0, 0},
    {"Content-Length past max_bytes", S("HTTP/1.1 200 OK\r\nContent-Length: 17\r\n\r\n"), kMax16, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0},
    {"Content-Length at max_bytes", S("HTTP/1.1 200 OK\r\nContent-Length: 16\r\n\r\n0123456789abcdef"), kMax16, D, 0, 200, BODY("0123456789abcdef"), 1, 0, 0},
    {"read to close", S("HTTP/1.1 200 OK\r\n\r\nall of it"), 0, D, 0, 200, BODY("all of it"), 0, 0, 0},
    {"read to close past max_bytes", S("HTTP/1.1 200 OK\r\n\r\n0123456789abcdefg"), kMax16, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0},
    {"read to close, TLS cut", S("HTTP/1.1 200 OK\r\n\r\nall of it"), kUnclean, F, Err::TlsTruncated, 0, nullptr, 0, -1, 0, 0},
    {"read to close, TLS cut, settled", S("HTTP/1.1 200 OK\r\n\r\nall of it"), kUnclean | kSettled, D, 0, 200, BODY("all of it"), 0, 0, 0},
    {"fewer bytes than the length", S("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nshort"), 0, F, Err::HttpTruncated, 0, nullptr, 0, -1, 0, 0},
    {"more bytes than the length", S("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi there"), 0, D, 0, 200, BODY("hi"), 0, kHttpTolExtraBytes, 6},
    {"a length met, TLS cut", S("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nhi"), kUnclean, D, 0, 200, BODY("hi"), 1, 0, 0},
    {"inside a length, TLS cut", S("HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nhi"), kUnclean, F, Err::HttpTruncated, 0, nullptr, 0, -1, 0, 0},
    {"Connection: close", S("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Length: 2\r\n\r\nhi"), 0, D, 0, 200, BODY("hi"), 0, 0, 0},
    {"cut before a response", S(""), 0, F, Err::HttpTruncated, 0, nullptr, 0, -1, 0, 0},
    {"cut inside the head", S("HTTP/1.1 200 OK\r\nContent-Len"), 0, F, Err::HttpTruncated, 0, nullptr, 0, -1, 0, 0},

    // ---- chunked --------------------------------------------------------------------------
    {"chunk size padded", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5 \t\r\nhello\r\n0  \r\n\r\n"), 0, D, 0, 200, BODY("hello"), 0, kHttpTolChunkPad, 0},
    {"chunk size 0x", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0x5\r\nhello\r\n0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"chunk size signed", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n+5\r\nhello\r\n0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"chunk size after a space", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n 5\r\nhello\r\n0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"chunk size none", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n;x\r\nhello\r\n0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"chunk size, space inside", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n1 0\r\nhello\r\n0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"chunk extensions", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5;name=value;x\r\nhello\r\n0;last\r\n\r\n"), 0, D, 0, 200, BODY("hello"), 1, 0, 0},
    {"chunk data then not CRLF", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhelloXX0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"chunk data then LF", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\n0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"chunk data then LF, lenient", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\n0\r\n\r\n"), kLenient, D, 0, 200, BODY("hello"), 0, kHttpTolBareLf, 0},
    {"trailers", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nhi\r\n0\r\nX-Sum: 12\r\nX-Other: 3\r\n\r\n"), 0, D, 0, 200, BODY("hi"), 1, 0, 0},
    {"trailers past trailers", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nA: 1\r\nB: 2\r\nC: 3\r\n\r\n"), kSmallCaps, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0},
    {"trailers past trailer_bytes", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nA: 0123456789012345678901234567890123456789\r\n\r\n"), kSmallCaps, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0},
    {"a bad trailer", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nnot a field\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"end before the final CRLF", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nhi\r\n0\r\n"), 0, D, 0, 200, BODY("hi"), 0, kHttpTolNoFinalCrlf, 0},
    {"end inside a trailer", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nhi\r\n0\r\nX-Su"), 0, F, Err::HttpTruncated, 0, nullptr, 0, -1, 0, 0},
    {"end before the last chunk", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nhi\r\n"), 0, F, Err::HttpTruncated, 0, nullptr, 0, -1, 0, 0},
    {"end inside a chunk", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhi"), 0, F, Err::HttpTruncated, 0, nullptr, 0, -1, 0, 0},
    {"end inside a chunk, TLS cut", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhi"), kUnclean, F, Err::HttpTruncated, 0, nullptr, 0, -1, 0, 0},
    {"chunk size of 17 hex digits", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n10000000000000000\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"chunk size 2^63", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n8000000000000000\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"chunk line past chunk_line", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5;aaaaaaaaaaaaaaaaaaaa\r\nhello\r\n0\r\n\r\n"), kSmallCaps, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0},
    {"control byte in an extension", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5;a\x01\r\nhello\r\n0\r\n\r\n"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"chunked past max_bytes", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n10\r\n0123456789abcdef\r\n1\r\nx\r\n0\r\n\r\n"), kMax16, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0},
    {"bytes after the last chunk", S("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\nHTTP/1.1 200 OK\r\n"), 0, D, 0, 200, BODY(""), 0, kHttpTolExtraBytes, 17},
    {"Content-Encoding not decoded", S("HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: 3\r\n\r\nabc"), kNoDecode, D, 0, 200, BODY("abc"), 1, 0, 0},
    {"Content-Encoding identity", S("HTTP/1.1 200 OK\r\nContent-Encoding: identity\r\nContent-Length: 3\r\n\r\nabc"), 0, D, 0, 200, BODY("abc"), 1, 0, 0},
    {"Content-Encoding br", S("HTTP/1.1 200 OK\r\nContent-Encoding: br\r\nContent-Length: 3\r\n\r\nabc"), 0, F, Err::NotSupported, 0, nullptr, 0, -1, 0, 0},
    {"two codings", S("HTTP/1.1 200 OK\r\nContent-Encoding: gzip, deflate\r\nContent-Length: 3\r\n\r\nabc"), 0, F, Err::NotSupported, 0, nullptr, 0, -1, 0, 0},
    {"two codings, two headers", S("HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Encoding: gzip\r\nContent-Length: 3\r\n\r\nabc"), 0, F, Err::NotSupported, 0, nullptr, 0, -1, 0, 0},
    {"a coded body to a range", S("HTTP/1.1 206 Partial Content\r\nContent-Encoding: gzip\r\nContent-Length: 3\r\n\r\nabc"), kRefuseCoded, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"a coded body, empty", S("HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: 0\r\n\r\n"), 0, D, 0, 200, BODY(""), 0, kHttpTolEmptyCoded, 0},
    {"a coded body, not coded", S("HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: 3\r\n\r\nabc"), 0, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0},
    {"a coded 204", S("HTTP/1.1 204 No Content\r\nContent-Encoding: gzip\r\n\r\n"), 0, D, 0, 204, BODY(""), 1, 0, 0},
};

// ---- coded bodies, made here ---------------------------------------------------------------

struct Made {
    TestBytes resp;
    TestBytes plain;
};

void* g_deflate_state = nullptr;

// `plain` deflated, framed as asked: 0 raw, 1 zlib, 2 gzip.
void coded(const u8* plain, u32 n, int framing, TestBytes& out) {
    usize cap = deflate_bound(n);
    u8* z = (u8*)malloc(cap);
    KV_TEST_HAVE(z);
    usize zn = deflate_zlib(plain, n, z, cap, g_deflate_state, 6);
    if (framing == 1) out.add(z, (u32)zn);
    else if (framing == 0) out.add(z + 2, (u32)zn - 6);
    else {
        const u8 head[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 3};
        out.add(head, 10);
        out.add(z + 2, (u32)zn - 6);
        u32 crc = crc32(0, plain, n);
        u8 t[8];
        for (u32 i = 0; i < 4; ++i) { t[i] = (u8)(crc >> (8 * i)); t[4 + i] = (u8)(n >> (8 * i)); }
        out.add(t, 8);
    }
    free(z);
}

void head_line(TestBytes& r, const char* s) { r.add(s, (u32)strlen(s)); }

// A response around `body`: by length, or chunked in pieces of `piece`.
void around(TestBytes& r, const char* coding, const TestBytes& body, u32 piece) {
    head_line(r, "HTTP/1.1 200 OK\r\n");
    if (coding) { head_line(r, "Content-Encoding: "); head_line(r, coding); head_line(r, "\r\n"); }
    char line[64];
    if (!piece) {
        snprintf(line, sizeof line, "Content-Length: %u\r\n\r\n", body.len);
        head_line(r, line);
        r.add(body.data, body.len);
        return;
    }
    head_line(r, "Transfer-Encoding: chunked\r\n\r\n");
    for (u32 at = 0; at < body.len; at += piece) {
        u32 k = body.len - at < piece ? body.len - at : piece;
        snprintf(line, sizeof line, "%x\r\n", k);
        head_line(r, line);
        r.add(body.data + at, k);
        head_line(r, "\r\n");
    }
    head_line(r, "0\r\n\r\n");
}

u8* text(u32 n) {
    u8* p = (u8*)malloc(n ? n : 1);
    KV_TEST_HAVE(p);
    u32 x = 5;
    for (u32 i = 0; i < n; ++i) { x = x * 1103515245u + 12345u; p[i] = (u8)("abcdefgh \n"[(x >> 16) % 10]); }
    return p;
}

void run_coded(TestCtx& c) {
    g_deflate_state = malloc(KV_DEFLATE_STATE_BYTES);
    KV_TEST_HAVE(g_deflate_state);
    const u32 n = 3000;
    u8* plain = text(n);
    const char* codings[] = {"gzip", "deflate", "deflate", "x-gzip", "GZIP"};
    const int framings[] = {2, 1, 0, 2, 2};
    const u32 k_pieces[] = {0, 97};
    for (u32 i = 0; i < 5; ++i)
        for (u32 piece : k_pieces) {
            TestBytes body, r;
            coded(plain, n, framings[i], body);
            around(r, codings[i], body, piece);
            char name[64];
            snprintf(name, sizeof name, "%s (%s), %s", codings[i], framings[i] == 2 ? "gzip" : framings[i] ? "zlib" : "raw", piece ? "chunked" : "by length");
            Row row{name, r.data, r.len, kFewSplits, D, 0, 200, (const char*)plain, n, 1, 0, 0};
            run_row(c, row);
            // Not decoded: as sent.
            Row raw{name, r.data, r.len, kFewSplits | kNoDecode, D, 0, 200, (const char*)body.data, body.len, 1, 0, 0};
            run_row(c, raw);
            body.release();
            r.release();
        }
    // gzip with two members; with a byte after its last; cut; a flipped CRC; a stream that
    // ends before its body does; deflate with bytes after its end.
    {
        TestBytes one, two, r;
        coded(plain, n, 2, one);
        two.add(one.data, one.len);
        two.add(one.data, one.len);
        around(r, "gzip", two, 0);
        TestBytes twice;
        twice.add(plain, n);
        twice.add(plain, n);
        Row row{"gzip, two members", r.data, r.len, kFewSplits, D, 0, 200, (const char*)twice.data, twice.len, 1, 0, 0};
        run_row(c, row);
        r.clear();
        TestBytes extra;
        extra.add(one.data, one.len);
        extra.add("\0", 1);
        around(r, "gzip", extra, 0);
        Row bad{"gzip, a byte after its last member", r.data, r.len, kFewSplits, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0};
        run_row(c, bad);
        r.clear();
        TestBytes cut;
        cut.add(one.data, one.len - 5);
        around(r, "gzip", cut, 0);
        Row cutr{"gzip, cut short", r.data, r.len, kFewSplits, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0};
        run_row(c, cutr);
        r.clear();
        one.data[one.len - 6] ^= 0x10;
        around(r, "gzip", one, 0);
        Row crc{"gzip, a bad CRC", r.data, r.len, kFewSplits, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0};
        run_row(c, crc);
        r.clear();
        TestBytes z;
        coded(plain, n, 1, z);
        z.add("tail", 4);
        around(r, "deflate", z, 50);
        Row tail{"deflate, bytes after its end", r.data, r.len, kFewSplits, F, Err::Malformed, 0, nullptr, 0, -1, 0, 0};
        run_row(c, tail);
        r.clear();
        // Read to close, coded.
        TestBytes g;
        coded(plain, n, 2, g);
        head_line(r, "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\n\r\n");
        r.add(g.data, g.len);
        Row close{"gzip, read to close", r.data, r.len, kFewSplits, D, 0, 200, (const char*)plain, n, 0, 0, 0};
        run_row(c, close);
        Row capped{"gzip past max_bytes", r.data, r.len, kFewSplits | kMax16, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0};
        run_row(c, capped);
        one.release(); two.release(); r.release(); twice.release(); extra.release(); cut.release(); z.release(); g.release();
    }
    // A bomb: 8 MiB of zeros, a few KiB coded, fails at the ratio once 1 MiB is out, having
    // cost the caps and no more.
    {
        const u32 big = 8u << 20;
        u8* zeros = (u8*)calloc(big, 1);
        KV_TEST_HAVE(zeros);
        TestBytes body, r;
        coded(zeros, big, 2, body);
        around(r, "gzip", body, 0);
        Row bomb{"a gzip bomb", r.data, r.len, kFewSplits, F, Err::TooBig, 0, nullptr, 0, -1, 0, 0};
        run_row(c, bomb);
        free(zeros);
        body.release();
        r.release();
    }
    free(plain);
    free(g_deflate_state);
}

} // namespace

void test_response(kv::TestCtx& c) {
    using namespace kv;
    c.begin("http response");
    g_runs = 0;
    u32 failed = 0;
    for (const Row& r : k_rows) failed += run_row(c, r) ? 0 : 1;
    run_coded(c);

    // What the head says, looked at directly.
    {
        HttpParse p;
        HttpParseSpec spec;
        http_parse_init(p, spec);
        const char* resp = "HTTP/1.1 200 Fine\r\nX: 1\r\nx: 2\r\nFolded: a\r\n  b\r\nEmpty:\r\nContent-Length: 0\r\n\r\n";
        u8 buf[8];
        u32 used = 0, made = 0;
        HttpStep s = http_parse(p, (const u8*)resp, (u32)strlen(resp), HttpEnd::No, buf, sizeof buf, &used, &made);
        KV_CHECK(c, s == HttpStep::Head && !strcmp(p.resp.reason, "Fine") && p.resp.headers.len == 5);
        const char* all[4];
        KV_CHECK(c, !strcmp(http_find(p.resp, "x"), "1") && http_find_all(p.resp, "X", all, 4) == 2 && !strcmp(all[1], "2"));
        KV_CHECK(c, !strcmp(http_find(p.resp, "folded"), "a b") && !strcmp(http_find(p.resp, "empty"), "") && !http_find(p.resp, "nope"));
        KV_CHECK(c, http_find_all(p.resp, "X", all, 1) == 2);
        s = http_parse(p, (const u8*)resp + used, (u32)strlen(resp) - used, HttpEnd::No, buf, sizeof buf, &used, &made);
        KV_CHECK(c, s == HttpStep::Done && http_parse_reusable(p) == false); // folded: tolerated
        http_parse_free(p);
    }
    {
        HttpParse p;
        HttpParseSpec spec;
        http_parse_init(p, spec);
        const char* resp = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n1\r\nx\r\n0\r\nChecksum: 9\r\n\r\n";
        u8 buf[8];
        u32 used = 0, made = 0, at = 0;
        HttpStep s;
        do { s = http_parse(p, (const u8*)resp + at, (u32)strlen(resp) - at, HttpEnd::No, buf, sizeof buf, &used, &made); at += used; } while (s == HttpStep::Head || s == HttpStep::Full);
        KV_CHECK(c, s == HttpStep::Done && p.resp.trailers.len == 1 && !strcmp(p.resp.trailers.data[0].value, "9") && !http_find(p.resp, "Checksum"));
        KV_CHECK(c, p.resp.framing == HttpFraming::Chunked && p.resp.body_bytes == 1 && http_parse_reusable(p));
        http_parse_free(p);
    }
    KV_CHECK(c, !strcmp(http_tolerated_name(kHttpTolFolded), "a folded header") && !strcmp(http_stage_name(HttpStage::Decode), "decode"));
    KV_INFO("test", "http response: %u rows, %u runs", (unsigned)KV_COUNTOF(k_rows), g_runs);
    (void)failed;
}
