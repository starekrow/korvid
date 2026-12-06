// Korvid http: the blocking twins (H15). The same head, the same machine, the same redirect
// rules and the same landing as a request on the queue (client.cc, exchange.cc, files.cc),
// driven from a NetStream on the caller's thread: no queue, no net thread, no pool, no file
// thread, a connection a hop.
#include "http_internal.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/time.h"
#include <string.h>

namespace kv {

namespace {

constexpr u32 kRoom = 64 * 1024; // what the machine writes into for any sink but memory

// Where a twin's body goes, besides HttpSink's own.
struct NowEach {
    bool (*fn)(void* user, const u8* data, usize n) = nullptr;
    void* user = nullptr;
};

struct Now {
    const HttpRequest& req;
    NowEach            each;
    HttpCaps           caps;
    f64                began = 0, end = 0;   // end: the total's, or never
    HttpChain          ch;
    HttpUrl            url;
    LocalPath          shown;
    NetStream          ns;
    HttpXfer           x;
    bool               xfer = false;
    PathBuf            head;
    IoFileReader       file;                 // a File body's
    bool               file_open = false;
    HttpLand           land;                 // a File sink's
    // Resume (H13): what a cut left, and what a cut of this one keeps.
    HttpResume         saved;
    bool               no_range = false;     // a 416 said: once more without one
    bool               again = false, whole = false, resumed = false;
    u64                from = 0;             // the part's bytes there already, for this answer
    char               validator[kHttpValidatorMax] = {};
    u64                total = 0;
    char               range[48] = {};
    const char*        bad = nullptr;        // a 206 that is not the range asked
    u8*                room = nullptr;
    u8                 mode = 0;             // 0 memory, 1 file, 2 discard, 3 each, 4 error
    u32                keep = 0;
    bool               stopped = false;      // `each` said stop
    bool               hashing = false;
    Sha256             sha;
    u64                hashed = 0;
    u8                 hash[32] = {};
    bool               has_hash = false;
    f64                first = 0;
    explicit Now(const HttpRequest& r) : req(r) {}
};

f64 left_of(const Now& n, f64 limit) {
    f64 l = limit > 0.0 ? limit : 1e9;
    f64 total = n.end - time_now();
    return total < l ? total : l;
}

void now_clean(Now& n) {
    if (n.xfer) http_xfer_free(n.x);
    n.xfer = false;
    n.ns.close();
    n.land.abort();
    n.land.free();
    n.file.close();
    n.head.free();
    n.url.free();
    n.ch.free();
    if (n.room) mem_free(n.room);
    n.room = nullptr;
}

bool now_fail(Now& n, HttpStage stage, i32 code, const char* why, i32* err) {
    // A cut with a validator to resume by keeps the part and its record (H13).
    if (n.validator[0] && code != Err::Malformed && code != Err::TooBig && code != Err::HashMismatch)
        n.land.keep(n.req.url, n.validator, n.total, n.req.sink.sync);
    char hops[32] = "";
    if (n.ch.hops) format(hops, sizeof hops, " after %u redirect%s", n.ch.hops, n.ch.hops == 1 ? "" : "s");
    KV_INFO("http", "%s %s: %s: %s (%s)%s after %.2f s", n.ch.method, n.shown.c_str(), http_stage_name(stage), why, os_error_name(code), hops,
            time_now() - n.began);
    if (err) *err = code;
    now_clean(n);
    return false;
}

// The final head is in: the sink chosen, as ex_pick does.
void now_pick(Now& n) {
    const HttpRequest& r = n.req;
    bool ok2 = n.x.parse.resp.code >= 200 && n.x.parse.resp.code < 300;
    n.from = 0;
    n.validator[0] = 0;
    if (n.each.fn) n.mode = 3;
    else if (r.sink.kind == HttpSink::File) {
        // What the answer means for the part (resume's table, H13), as ex_pick has it.
        HttpResume asked = n.no_range ? HttpResume{} : n.saved;
        const char* why = "";
        HttpResumeAct act = http_resume_act(n.x.parse, asked, &why);
        n.mode = ok2 ? 1 : 4;
        if (act == HttpResumeAct::Bad) { n.bad = why; n.mode = 2; }
        else if (act == HttpResumeAct::Again) { n.again = true; n.mode = 2; }
        else if (act != HttpResumeAct::Leave) {
            n.from = act == HttpResumeAct::Fresh ? 0 : asked.have;
            if (r.sink.resume) {
                if (n.from) { format(n.validator, sizeof n.validator, "%s", asked.validator); n.total = asked.total ? asked.total : http_resume_total(n.x.parse); }
                else if (http_resume_validator(n.x.parse, n.validator, sizeof n.validator)) n.total = http_resume_total(n.x.parse);
            }
            n.resumed = n.from != 0;
            if (act == HttpResumeAct::Whole) { n.whole = true; n.mode = 2; }
            else n.mode = 1;
        }
    }
    else if (r.sink.kind == HttpSink::Discard) n.mode = 2;
    else n.mode = 0;
    if (n.mode == 4) n.keep = (r.flags & kHttpNoErrorBody) ? 0 : n.caps.error_body;
    if (n.mode == 1 && r.sink.max_bytes) http_parse_set_max(n.x.parse, r.sink.max_bytes > n.from ? r.sink.max_bytes - n.from : 1);
    n.x.ext = n.mode != 0;
    n.hashing = r.sha256 && ok2 && n.mode != 1 && n.mode != 4 && r.sink.kind != HttpSink::File;
    if (n.hashing) { n.sha.init(); n.hashed = 0; }
}

// What the machine wrote, taken: false when the sink failed (*e, *why) or `each` stopped.
bool now_harvest(Now& n, i32* e, const char** why) {
    HttpXfer& t = n.x;
    if (!t.ext) {
        if (n.hashing && t.len > n.hashed) { n.sha.update(t.body + n.hashed, (usize)(t.len - n.hashed)); n.hashed = t.len; }
        return true;
    }
    u32 k = t.ext_len;
    t.ext_len = 0;
    if (!k) return true;
    if (n.hashing) n.sha.update(n.room, k);
    switch (n.mode) {
    case 1:
        if (!n.land.write(n.room, k, e)) { *why = *e == Err::NoSpace ? "the disk is full" : "the file could not be written"; return false; }
        return true;
    case 3:
        if (!n.each.fn(n.each.user, n.room, k)) n.stopped = true;
        return true;
    case 4: {
        u32 kept = k < n.keep ? k : n.keep;
        if (kept && http_xfer_append(t, n.room, kept)) n.keep -= kept;
        else n.keep = 0;
        return true;
    }
    default: return true;
    }
}

// Feeds the machine, the head and the room handled. As http_xfer_feed, or -2: the sink
// failed (*e, *why), or -3: `each` stopped.
i32 now_feed(Now& n, const u8* d, u32 len, HttpEnd end, i32* e, const char** why) {
    for (;;) {
        u32 c = 0;
        i32 got = http_xfer_feed(n.x, d, len, end, &c);
        d += c;
        len -= c;
        if (got == 2) {
            now_pick(n);
            if (n.bad) { *e = Err::Malformed; *why = n.bad; return -2; }
            if ((n.mode == 1 || n.whole) && !n.land.open(n.req.sink.path, e, n.from)) {
                if (n.from && *e == Err::Malformed) { HttpLand::forget(n.req.sink.path); *why = "the part is not the size its record said"; }
                else *why = "the file could not be made";
                n.validator[0] = 0;
                return -2;
            }
            continue;
        }
        if (got == 3) {
            if (!now_harvest(n, e, why)) return -2;
            if (n.stopped) return -3;
            if (!n.room) n.room = (u8*)mem_alloc(kRoom);
            if (!n.room) { *e = Err::NoMemory; *why = "no memory for the body"; return -2; }
            n.x.ext_dst = n.room;
            n.x.ext_cap = kRoom;
            n.x.ext_len = 0;
            continue;
        }
        if (got >= 0) {
            if (!now_harvest(n, e, why)) return -2;
            if (n.stopped) return -3;
        }
        return got;
    }
}

// The body's bytes sent, from memory or the file. False with *e and *why.
bool now_send_body(Now& n, u8 kind, u64 size, i32* e, const char** why) {
    const HttpRequest& r = n.req;
    if (kind == HttpBody::Memory || kind == HttpBody::Lent) {
        if (!n.ns.write_now(r.body.data.data, r.body.data.len, left_of(n, r.times.stall))) {
            *e = n.ns.error() ? n.ns.error() : (i32)Err::TimedOut;
            *why = "the request could not be sent";
            return false;
        }
        return true;
    }
    if (kind != HttpBody::File) return true;
    if (!n.room) n.room = (u8*)mem_alloc(kRoom);
    if (!n.room) { *e = Err::NoMemory; *why = "no memory for the body"; return false; }
    for (u64 at = 0; at < size;) {
        u32 want = size - at < kRoom ? (u32)(size - at) : kRoom;
        i64 got = n.file.read_at(n.room, want, at);
        if (got <= 0) { *e = got < 0 ? n.file.error : (i32)Err::Io; *why = got < 0 ? "the body's file could not be read" : "the body's file changed size under the send"; return false; }
        if (!n.ns.write_now(n.room, (u32)got, left_of(n, r.times.stall))) {
            *e = n.ns.error() ? n.ns.error() : (i32)Err::TimedOut;
            *why = "the request could not be sent";
            return false;
        }
        at += (u64)got;
    }
    u8 one;
    if (n.file.read_at(&one, 1, size) != 0) { *e = Err::Io; *why = "the body's file changed size under the send"; return false; }
    return true;
}

bool now_run(const HttpRequest& req, NowEach each, HttpResult* out, i32* err) {
    *out = HttpResult{};
    if (err) *err = 0;
    Now n(req);
    n.each = each;
    n.began = time_now();
    n.end = req.times.total > 0.0 ? n.began + req.times.total : n.began + 1e9;
    n.caps = req.caps ? *req.caps : HttpCaps{};
    n.ch.method = req.method && *req.method ? req.method : "GET";
    n.ch.url_text.set(req.url ? req.url : "");
    n.shown.set(req.url ? req.url : "");
    if (req.body.kind == HttpBody::Pieces || req.body.kind == HttpBody::Conn) return now_fail(n, HttpStage::Url, Err::NotSupported, "a body from pieces or a stream: the twin has no queue", err);
    if (req.sink.kind == HttpSink::Chunks || req.sink.kind == HttpSink::Conn) return now_fail(n, HttpStage::Url, Err::NotSupported, "a Chunks or Conn sink: the twin has no queue", err);
    if (req.upgrade || http_ieq(n.ch.method, "CONNECT")) return now_fail(n, HttpStage::Url, Err::NotSupported, "an upgrade or a CONNECT: the twin has no stream to give", err);
    if (req.sink.kind == HttpSink::File && (!req.sink.path || !*req.sink.path)) return now_fail(n, HttpStage::Url, Err::Invalid, "a file sink with no path", err);
    u8 body_kind = req.body.kind;
    if ((body_kind == HttpBody::Memory || body_kind == HttpBody::Lent) && !req.body.data.len) body_kind = HttpBody::None;
    n.ch.body = body_kind != HttpBody::None;
    for (u32 i = 0; i < req.headers.len; ++i) n.ch.hdrs.push(req.headers[i]);
    bool ranged = false;
    for (const HttpHeader& h : req.headers) ranged = ranged || http_ieq(h.name, "Range");
    if (req.sink.kind == HttpSink::File && req.sink.resume && !ranged) HttpLand::probe(req.sink.path, req.url, &n.saved);
    u64 file_size = 0;
    if (body_kind == HttpBody::File) {
        if (!req.body.path || !n.file.open(req.body.path)) return now_fail(n, HttpStage::Send, req.body.path ? n.file.error : (i32)Err::Invalid, "the body's file could not be opened", err);
        file_size = n.file.size;
    }
    for (;;) {
        i32 e = 0;
        const char* why = nullptr;
        n.url.free();
        if (!http_chain_url(n.ch, &n.url, &why)) {
            n.shown.set(n.ch.url_text.c_str());
            return now_fail(n, n.ch.hops ? HttpStage::Redirect : HttpStage::Url, n.ch.hops ? (i32)Err::HttpRedirect : (i32)Err::Invalid, why, err);
        }
        http_url_format(n.url, n.shown, false);
        bool direct = http_chain_direct(n.ch, n.url);
        u8 bkind = n.ch.body ? body_kind : (u8)HttpBody::None;
        u64 bsize = bkind == HttpBody::File ? file_size : bkind == HttpBody::None ? 0 : req.body.data.len;
        // A part to resume: the rest asked for, if it is still what the part is of (If-Range).
        Array<HttpHeader> hdrs;
        for (const HttpHeader& hh : n.ch.hdrs) hdrs.push(hh);
        bool our_range = n.saved.have && !n.no_range;
        if (our_range) {
            format(n.range, sizeof n.range, "bytes=%llu-", (unsigned long long)n.saved.have);
            hdrs.push(HttpHeader{"Range", n.range, false});
            hdrs.push(HttpHeader{"If-Range", n.saved.validator, false});
        }
        HttpHeadSpec h;
        h.method = n.ch.method;
        h.url = &n.url;
        h.target = n.ch.hops ? nullptr : req.target;
        h.headers = Span<const HttpHeader>(hdrs.data, hdrs.len);
        h.flags = req.flags;
        h.version = req.version;
        h.close = true; // a connection a hop
        h.body = bkind == HttpBody::None ? HttpBodyKind::None : HttpBodyKind::Length;
        h.body_size = bsize;
        bool expect = bkind != HttpBody::None && req.version == HttpVersion::V11 &&
                      (req.expect == HttpExpect::Always || (req.expect == HttpExpect::Auto && bsize > kHttpExpectAuto));
        h.expect = expect;
        h.accept_encoding = !(req.flags & (kHttpNoDecode | kHttpBare)) && !req.sha256 && !ranged && req.sink.kind != HttpSink::File;
        n.head.clear();
        bool head_ok = http_write_head(h, n.head, &why);
        hdrs.free();
        if (!head_ok) return now_fail(n, n.ch.hops ? HttpStage::Redirect : HttpStage::Url, n.ch.hops ? (i32)Err::HttpRedirect : (i32)Err::Invalid, why, err);
        // The connect.
        char to[kNetAddrText] = "";
        const char* host = n.url.host;
        u16 port = n.url.port;
        if (direct && req.connect_to.family != NetFamily::None) {
            NetAddr a = req.connect_to;
            if (!a.port) a.port = req.connect_port ? req.connect_port : n.url.port;
            net_addr_format(a, to, sizeof to, false);
            host = to;
            port = a.port;
        } else if (direct && req.connect_host) {
            host = req.connect_host;
            if (req.connect_port) port = req.connect_port;
        }
        NetTls tls;
        if (n.url.tls()) {
            if (req.tls) tls = *req.tls;
            if (!tls.server_name && direct && (req.connect_host || req.connect_to.family != NetFamily::None) && !n.url.host_addr) tls.server_name = n.url.host;
        }
        n.ns.close();
        if (!net_connect_now(host, port, &n.ns, left_of(n, req.times.connect), &e, n.url.tls() ? &tls : nullptr, n.ch.deny)) {
            if (e == Err::Denied && n.ch.hops) return now_fail(n, HttpStage::Redirect, e, "a redirect from a public address to a private or loopback one", err);
            return now_fail(n, http_connect_stage(e), e, e == Err::TimedOut ? "no connection in time" : "the connect failed", err);
        }
        NetConnInfo info;
        n.ns.conn_info(&info);
        // The head, then the body (after the 100, with Expect).
        if (!n.ns.write_now(n.head.c_str(), n.head.len(), left_of(n, req.times.stall)))
            return now_fail(n, HttpStage::Send, n.ns.error() ? n.ns.error() : (i32)Err::TimedOut, "the request could not be sent", err);
        HttpParseSpec ps;
        ps.head_method = http_ieq(n.ch.method, "HEAD");
        ps.connect_method = http_ieq(n.ch.method, "CONNECT");
        ps.decode = !(req.flags & kHttpNoDecode);
        ps.coded_refused = ranged || our_range;
        ps.end_settled = (req.flags & kHttpLenientEnd) != 0 || req.sha256;
        ps.lenient_lines = (req.flags & kHttpLenientLines) != 0;
        ps.caps = &n.caps;
        if (n.xfer) http_xfer_free(n.x);
        http_xfer_init(n.x, ps, req.alloc, req.sink.kind == HttpSink::Memory && !each.fn ? req.sink.max_bytes : 0);
        n.xfer = true;
        n.x.follow = req.redirects ? (u8)(kHttpFollow301 | kHttpFollow302 | kHttpFollow303 | kHttpFollow307 | kHttpFollow308) : 0;
        n.x.pick = true;
        n.mode = 0;
        n.hashing = false;
        u8 buf[16 * 1024];
        i32 got = 0;
        bool cut = false;
        bool sent_body = bkind == HttpBody::None;
        if (!sent_body && expect) {
            // Up to a second for the 100, or a final answer that costs no upload.
            f64 until = time_now() + kHttpExpectWait;
            while (!n.x.parse.interim && !n.x.head_seen && !got && time_now() < until) {
                f64 l = until - time_now();
                i32 k = n.ns.read(buf, sizeof buf, l < left_of(n, -1.0) ? l : left_of(n, -1.0));
                if (k > 0) {
                    if (n.first == 0.0) n.first = time_now();
                    got = now_feed(n, buf, (u32)k, HttpEnd::No, &e, &why);
                    // A 100 and the head after it in one read: the machine has gone on.
                } else if (k < 0) break;
            }
            if (n.x.head_seen || got) { sent_body = true; cut = true; }
        }
        if (!sent_body) {
            if (!now_send_body(n, bkind, bsize, &e, &why)) return now_fail(n, HttpStage::Send, e, why, err);
        }
        f64 sent_at = time_now();
        while (!got) {
            HttpStage stage = n.x.head_seen ? HttpStage::Body : HttpStage::Head;
            f64 limit = n.x.head_seen ? req.times.stall : n.first > 0.0 ? req.times.head : req.times.first_byte;
            f64 left = left_of(n, limit);
            if (left <= 0.0) return now_fail(n, stage, Err::TimedOut, n.x.head_seen ? "the body stalled" : "no answer in time", err);
            i32 k = n.ns.read(buf, sizeof buf, left);
            if (k > 0) {
                if (n.first == 0.0) n.first = time_now();
                got = now_feed(n, buf, (u32)k, HttpEnd::No, &e, &why);
                if (!got && n.x.draining && n.x.dropped + n.x.len > n.caps.drain_bytes) { got = 1; cut = true; } // not worth the rest
                if (!got && n.mode == 4 && !n.keep && n.x.delivered > n.caps.error_body) { got = 1; cut = true; }
            } else if (k < 0) {
                i32 ce = n.ns.error();
                if (ce && ce != Err::TlsTruncated) return now_fail(n, stage, ce, "the connection failed", err);
                got = now_feed(n, nullptr, 0, ce ? HttpEnd::Unclean : HttpEnd::Clean, &e, &why);
                if (!got) return now_fail(n, stage, Err::HttpTruncated, "the connection ended", err);
            }
        }
        (void)cut;
        if (got == -2) {
            if (n.bad && n.saved.have) HttpLand::forget(req.sink.path);
            return now_fail(n, n.bad ? HttpStage::Head : HttpStage::Sink, e, why, err);
        }
        if (got == -1) return now_fail(n, n.x.stage, n.x.err, n.x.why, err);
        // got 1: whole; -3: `each` stopped, which is not a failure.
        if (got == 1 && n.x.draining) {
            HttpChainRules rules;
            rules.redirects = req.redirects;
            rules.flags = req.flags;
            rules.has_tls = req.tls != nullptr;
            rules.url_bytes = n.caps.url_bytes;
            if (!http_chain_follow(n.ch, n.x.parse, n.url, info.peer, rules, &why)) return now_fail(n, HttpStage::Redirect, Err::HttpRedirect, why, err);
            if (!n.ch.body) body_kind = HttpBody::None;
            continue;
        }
        if (got == 1 && n.again) {
            // A 416 for a part that is not the whole: forgotten, then once more without a range.
            n.again = false;
            n.no_range = true;
            n.saved = HttpResume{};
            HttpLand::forget(req.sink.path);
            continue;
        }
        if ((n.mode == 1 || n.whole) && got == 1) {
            HttpStage st = HttpStage::None;
            n.validator[0] = 0; // landed, or failed for good: nothing to keep
            if (!n.land.finish(req.sink.sync, req.sha256, n.hash, &e, &st, &why)) return now_fail(n, st, e, why, err);
            n.has_hash = true;
            n.x.delivered = n.land.size; // the file's size, a resumed one's whole
            n.x.parse.resp.resumed = n.resumed;
        } else if (n.mode == 1) {
            n.land.abort();
        }
        if (n.hashing && got == 1) {
            n.sha.finish(n.hash);
            n.has_hash = true;
            if (memcmp(n.hash, req.sha256, 32) != 0) return now_fail(n, HttpStage::Hash, Err::HashMismatch, "the body does not match its hash", err);
        }
        HttpTook tk;
        tk.lookup = info.lookup_seconds;
        tk.connect = info.connect_seconds;
        tk.handshake = info.handshake_seconds;
        tk.first_byte = n.first > 0.0 ? n.first - sent_at : 0.0;
        tk.total = time_now() - n.began;
        LocalPath full;
        http_url_format(n.url, full, true);
        n.x.parse.resp.redirects = (u8)n.ch.hops;
        if (n.has_hash) memcpy(n.x.parse.resp.sha256, n.hash, 32);
        out->bytes = http_xfer_result(n.x, full.c_str(), &info, tk);
        if (!out->bytes.data) return now_fail(n, HttpStage::Sink, Err::NoMemory, "no memory for the response", err);
        http_bytes_result(out->bytes, &out->response);
        now_clean(n);
        return true;
    }
}

} // namespace

bool http_request_now(const HttpRequest& req, HttpResult* out, i32* err) { return now_run(req, NowEach{}, out, err); }

bool http_get_now(const char* url, IoBytes* out, f64 seconds, Allocator* alloc, i32* err) {
    HttpRequest r;
    r.url = url;
    r.alloc = alloc;
    r.times.total = seconds > 0.0 ? seconds : 0.001;
    HttpResult res;
    bool ok = now_run(r, NowEach{}, &res, err);
    *out = res.bytes;
    return ok;
}

bool http_download_now(const char* url, const char* path, f64 seconds, const u8* sha256, i32* err) {
    HttpRequest r;
    r.url = url;
    r.sink = HttpSink::file(path);
    r.sha256 = sha256;
    r.times.total = seconds > 0.0 ? seconds : 0.001;
    HttpResult res;
    i32 e = 0;
    bool ok = now_run(r, NowEach{}, &res, &e);
    if (ok && !res.response.ok()) {
        KV_INFO("http", "GET %s: %u: nothing landed", res.response.url, (unsigned)res.response.code);
        e = Err::Io;
        ok = false;
    }
    res.free();
    if (err) *err = e;
    return ok;
}

bool http_each_now(const char* url, bool (*fn)(void* user, const u8* data, usize n), void* user, f64 seconds, i32* err) {
    HttpRequest r;
    r.url = url;
    r.times.total = seconds > 0.0 ? seconds : 0.001;
    NowEach each;
    each.fn = fn;
    each.user = user;
    HttpResult res;
    bool ok = now_run(r, each, &res, err);
    res.free();
    return ok;
}

} // namespace kv
