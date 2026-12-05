// Korvid http: requests on the queue (net slice 4, H1, H3, H14, H21). The main thread
// copies a request into one block and hands it to the guest; the guest, on the net thread
// (korvid/net/guest.h), parses the URL, connects, sends, reads through the machine
// (exchange.cc) and posts what finished; the provider's pump completes it on the owner's
// list. Milestone 2: one exchange a connection, closed after it (the pool is milestone 3's).
#include "http_internal.h"
#include "korvid/core/array.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/time.h"
#include "korvid/net/guest.h"
#include "korvid/platform/io_provider.h"
#include <new>
#include <string.h>

namespace kv {

namespace {

constexpr u64 kPassBudget = 256 * 1024; // bytes an exchange takes a pass, then another pass at once
constexpr f64 kRateWindow = 30.0;       // min_rate's

// ---- the request's copy: one block, made at the call ---------------------------------------

// Writes into a block, or (base null) counts what it would.
struct Packer {
    u8*   base = nullptr;
    usize at   = 0;
    void* raw(const void* src, usize n, usize align = 8) {
        at = (at + align - 1) & ~(align - 1);
        void* r = base ? base + at : nullptr;
        if (base && src && n) memcpy(r, src, n);
        at += n;
        return r;
    }
    const char* str(const char* s) { return s ? (const char*)raw(s, strlen(s) + 1, 1) : nullptr; }
    Span<const u8> span(Span<const u8> s) { return s.len ? Span<const u8>((const u8*)raw(s.data, s.len, 1), s.len) : Span<const u8>(); }
};

struct HttpCopy {
    usize        size;
    Handle       h;
    const char*  method;
    const char*  url;
    HttpHeader*  headers;
    u32          nheaders;
    Span<const u8> body;
    HttpBody::Kind body_kind;
    HttpSink     sink;
    HttpTimes    times;
    u32          flags;
    HttpVersion  version;
    bool         has_tls;
    NetTls       tls;
    const char*  target;
    const char*  connect_host;
    u16          connect_port;
    NetAddr      connect_to;
    HttpCaps     caps;
    Allocator*   alloc;
};

void req_pack(Packer& p, const HttpRequest& r, const HttpCaps& caps, HttpCopy** out) {
    HttpCopy* c = (HttpCopy*)p.raw(nullptr, sizeof(HttpCopy), 16);
    const char* method = p.str(r.method && *r.method ? r.method : "GET");
    const char* url = p.str(r.url);
    HttpHeader* hs = (HttpHeader*)p.raw(nullptr, sizeof(HttpHeader) * r.headers.len, 8);
    for (u32 i = 0; i < r.headers.len; ++i) {
        const char* n = p.str(r.headers[i].name);
        const char* v = p.str(r.headers[i].value);
        if (hs) { hs[i].name = n; hs[i].value = v; hs[i].secret = r.headers[i].secret; }
    }
    Span<const u8> body = r.body.kind == HttpBody::Memory ? p.span(r.body.data) : r.body.data;
    NetTls tls;
    if (r.tls) {
        tls = *r.tls;
        tls.server_name = p.str(r.tls->server_name);
        tls.roots = p.span(r.tls->roots);
        tls.pins = p.span(r.tls->pins);
        tls.identity.pkcs12 = p.span(r.tls->identity.pkcs12);
        tls.identity.password = p.str(r.tls->identity.password);
        tls.identity.stored = p.str(r.tls->identity.stored);
        tls.alpn = p.str(r.tls->alpn);
    }
    const char* target = p.str(r.target);
    const char* chost = p.str(r.connect_host);
    if (!c) return;
    *c = HttpCopy{};
    c->size = 0;
    c->method = method;
    c->url = url;
    c->headers = hs;
    c->nheaders = r.headers.len;
    c->body = body;
    c->body_kind = r.body.kind;
    c->sink = r.sink;
    c->times = r.times;
    c->flags = r.flags;
    c->version = r.version;
    c->has_tls = r.tls != nullptr;
    c->tls = tls;
    c->target = target;
    c->connect_host = chost;
    c->connect_port = r.connect_port;
    c->connect_to = r.connect_to;
    c->caps = r.caps ? *r.caps : caps;
    c->alloc = r.alloc ? r.alloc : mem_general();
    *out = c;
}

// ---- the state ------------------------------------------------------------------------------

enum : u8 { XStart, XConnect, XExchange };

struct HttpEx {
    HttpCopy*     rq;
    u8            phase = XStart;
    HttpUrl       url;
    LocalPath     shown;        // the URL with its query struck: logs, the failure's record
    NetGuestConn* conn = nullptr;
    PathBuf       head;         // the request's head, to send
    u32           head_at = 0;
    u32           body_at = 0;
    bool          sent_all = false;
    HttpXfer      x;
    bool          got_byte = false;
    f64           began = 0, connected = 0, sent_at = 0, first_at = 0, head_at_t = 0, progress_at = 0;
    f64           rate_from = 0;
    u64           rate_bytes = 0;
    f64           due = -1.0;   // the nearest time a limit of its ends it
    NetConnInfo   info;
};

struct HttpDone {
    Handle   h;
    IoStatus status;
    i32      err;
    IoBytes  bytes;
};

struct HttpState {
    IoQueue*   q = nullptr;
    u32        provider = 0, guest = 0;
    Allocator* storage = nullptr;
    HttpCaps   caps;
    char       ua[128] = {};
    u32        max_requests = 64;
    OsMutex    lock;              // inbox, cancels, outbox
    Array<HttpCopy*> inbox;
    Array<Handle>    cancels;
    Array<HttpDone>  outbox;
    u32        outbox_count = 0;  // atomic
    u32        stop_req = 0;      // atomic: the main thread asks the guest to let go of everything
    u32        stopped = 0;       // atomic: it has
    bool       net_gone = false;  // net's stop told the guest: no more passes
    // The guest's own (the net thread's).
    Array<HttpEx*>   live;
    Array<HttpCopy*> taken;
    Array<Handle>    cancels_taken;
    Array<HttpDone>  finished;
    // The main thread's.
    Array<HttpDone>  collected;
    u32        out = 0;           // requests begun and not completed
};

struct HttpAttached { IoQueue* q; HttpState* s; };
HttpAttached g_https[8];

HttpState* http_state_of(const IoQueue& q) {
    for (const HttpAttached& a : g_https) if (a.q == &q) return a.s;
    return nullptr;
}

template <class T> void http_swap(Array<T>& a, Array<T>& b) { Array<T> t = a; a = b; b = t; }

void free_copy(HttpCopy* c) { if (c) mem_free(c); }

void ex_free(HttpEx* x) {
    if (x->conn) net_guest_close(x->conn);
    http_xfer_free(x->x);
    x->url.free();
    x->head.free();
    free_copy(x->rq);
    x->~HttpEx();
    mem_free(x);
}

void ex_finish(HttpState& s, HttpEx& x, IoStatus status, i32 err, IoBytes bytes) {
    HttpDone d{};
    d.h = x.rq->h;
    d.status = status;
    d.err = err;
    d.bytes = bytes;
    s.finished.push(d);
}

const char* ex_addr_of(const HttpEx& x, char* buf, u32 cap) {
    if (x.info.peer.family == NetFamily::None) return "";
    char a[kNetAddrText];
    net_addr_format(x.info.peer, a, sizeof a);
    format(buf, cap, " (%s)", a);
    return buf;
}

// No coherent answer: one log line, and the record http_failure reads.
void ex_fail(HttpState& s, HttpEx& x, HttpStage stage, i32 err, const char* why, f64 t) {
    char addr[kNetAddrText + 4];
    KV_INFO("http", "%s %s%s: %s: %s (%s) after %.2f s", x.rq->method, x.shown.c_str(), ex_addr_of(x, addr, sizeof addr), http_stage_name(stage), why,
            os_error_name(err), t - x.began);
    u16 code = x.x.head_seen ? x.x.parse.resp.code : 0;
    ex_finish(s, x, IoStatus::Failed, err, http_failure_bytes(x.rq->alloc, stage, code, err, why, x.shown.c_str()));
}

HttpStage stage_now(const HttpEx& x) {
    if (x.phase != XExchange) return HttpStage::Connect;
    if (!x.sent_all) return HttpStage::Send;
    return x.x.head_seen ? HttpStage::Body : HttpStage::Head;
}

// The parse URL, the head, the connect. False when it ended (failed).
bool ex_start(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    const char* why = nullptr;
    if (!http_url_parse(r.url, &x.url, &why)) {
        x.shown.set(r.url); // not a URL: as given, so the log says what it was
        ex_fail(s, x, HttpStage::Url, Err::Invalid, why, t);
        return false;
    }
    http_url_format(x.url, x.shown, false);
    HttpHeadSpec h;
    h.method = r.method;
    h.url = &x.url;
    h.target = r.target;
    h.headers = Span<const HttpHeader>(r.headers, r.nheaders);
    h.flags = r.flags;
    h.version = r.version;
    h.close = true; // one exchange a connection until the pool (milestone 3)
    h.body = r.body.len ? HttpBodyKind::Length : HttpBodyKind::None;
    h.body_size = r.body.len;
    h.accept_encoding = !(r.flags & (kHttpNoDecode | kHttpBare));
    h.user_agent = s.ua;
    if (!http_write_head(h, x.head, &why)) { ex_fail(s, x, HttpStage::Url, Err::Invalid, why, t); return false; }
    HttpParseSpec ps;
    ps.head_method = http_ieq(r.method, "HEAD");
    ps.connect_method = http_ieq(r.method, "CONNECT");
    ps.decode = !(r.flags & kHttpNoDecode);
    ps.end_settled = (r.flags & kHttpLenientEnd) != 0;
    ps.lenient_lines = (r.flags & kHttpLenientLines) != 0;
    ps.caps = &r.caps;
    http_xfer_init(x.x, ps, r.alloc, r.sink.max_bytes);
    NetConnectRequest c;
    if (r.connect_to.family != NetFamily::None) {
        c.to = r.connect_to;
        if (!c.to.port) c.to.port = r.connect_port ? r.connect_port : x.url.port;
    } else {
        c.host = r.connect_host ? r.connect_host : x.url.host;
        c.port = r.connect_port ? r.connect_port : x.url.port;
    }
    c.seconds = r.times.connect > 0.0 ? r.times.connect : 1e9;
    NetTls tls;
    if (x.url.tls()) {
        if (r.has_tls) tls = r.tls;
        // Somewhere else than the URL's host: the name checked is still the URL's.
        if (!tls.server_name && (r.connect_host || r.connect_to.family != NetFamily::None) && !x.url.host_addr) tls.server_name = x.url.host;
        c.tls = &tls;
    }
    x.conn = net_guest_connect(*s.q, s.guest, c);
    if (!x.conn) { ex_fail(s, x, HttpStage::Connect, Err::Invalid, "the connect could not be asked", t); return false; }
    x.phase = XConnect;
    return true;
}

// One exchange moved on. False when it ended.
bool ex_step(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    if (x.phase == XStart && !ex_start(s, x, t)) return false;
    if (x.phase == XConnect) {
        i32 err = 0;
        i32 st = net_guest_state(x.conn, &err);
        if (st < 0) {
            ex_fail(s, x, http_connect_stage(err), err, err == Err::TimedOut ? "no connection in time" : "the connect failed", t);
            return false;
        }
        if (st == 0) {
            if (r.times.total > 0.0 && t - x.began >= r.times.total) { ex_fail(s, x, HttpStage::Connect, Err::TimedOut, "past the request's total time", t); return false; }
            x.due = r.times.total > 0.0 ? x.began + r.times.total : -1.0;
            return true;
        }
        net_guest_info(x.conn, &x.info);
        x.connected = t;
        x.progress_at = t;
        x.phase = XExchange;
    }
    // Send what fits: the head, then the body.
    u32 wrote = 0;
    while (!x.sent_all) {
        const u8* d;
        u32 left;
        if (x.head_at < x.head.len()) { d = (const u8*)x.head.c_str() + x.head_at; left = x.head.len() - x.head_at; }
        else if (x.body_at < r.body.len) { d = r.body.data + x.body_at; left = r.body.len - x.body_at; }
        else { x.sent_all = true; x.sent_at = t; break; }
        u32 room = net_guest_room(x.conn);
        u32 n = left < room ? left : room;
        if (!n || !net_guest_write(x.conn, d, n)) break;
        if (x.head_at < x.head.len()) x.head_at += n;
        else x.body_at += n;
        wrote += n;
    }
    if (wrote) x.progress_at = t;
    // Read what came, through the machine.
    u64 took = 0;
    i32 got = 0;
    for (;;) {
        const u8* d = nullptr;
        u32 n = net_guest_peek(x.conn, &d);
        if (!n) break;
        if (!x.got_byte) { x.got_byte = true; x.first_at = t; }
        bool had_head = x.x.head_seen;
        u32 cons = 0;
        got = http_xfer_feed(x.x, d, n, HttpEnd::No, &cons);
        net_guest_take(x.conn, cons);
        took += cons;
        if (cons) x.progress_at = t;
        if (!had_head && x.x.head_seen) { x.head_at_t = t; x.rate_from = t; x.rate_bytes = 0; }
        if (got) break;
        if (took >= kPassBudget) { net_guest_wake(*s.q); break; } // the rest in the next pass, at once
    }
    if (!got && took < kPassBudget && net_guest_read(x.conn, nullptr, 0) < 0) {
        // The far end's end, or the connection's failure.
        i32 e = net_guest_error(x.conn);
        if (e && e != Err::TlsTruncated) {
            ex_fail(s, x, stage_now(x), e, x.got_byte ? "the connection failed" : "the connection failed before a response", t);
            return false;
        }
        u32 cons = 0;
        got = http_xfer_feed(x.x, nullptr, 0, e ? HttpEnd::Unclean : HttpEnd::Clean, &cons);
        if (!got) { ex_fail(s, x, stage_now(x), Err::HttpTruncated, "the connection ended", t); return false; }
    }
    if (got > 0) {
        HttpTook tk;
        tk.lookup = x.info.lookup_seconds;
        tk.connect = x.info.connect_seconds;
        tk.handshake = x.info.handshake_seconds;
        tk.first_byte = x.got_byte ? x.first_at - (x.sent_all ? x.sent_at : x.connected) : 0.0;
        tk.total = t - x.began;
        LocalPath full;
        http_url_format(x.url, full, true);
        IoBytes b = http_xfer_result(x.x, full.c_str(), &x.info, tk);
        if (!b.data) { ex_fail(s, x, HttpStage::Sink, Err::NoMemory, "no memory for the response", t); return false; }
        KV_TRACE("http", "%s %s: %u, %llu bytes in %.3f s", r.method, x.shown.c_str(), (unsigned)x.x.parse.resp.code, (unsigned long long)b.size, t - x.began);
        ex_finish(s, x, IoStatus::Done, 0, b);
        return false;
    }
    if (got < 0) { ex_fail(s, x, x.x.stage, x.x.err, x.x.why, t); return false; }
    // The limits, and when the nearest comes.
    const HttpTimes& tm = r.times;
    x.due = -1.0;
    auto limit = [&](f64 from, f64 seconds, HttpStage stage, const char* why) {
        if (seconds <= 0.0) return false;
        if (t - from >= seconds) { ex_fail(s, x, stage, Err::TimedOut, why, t); return true; }
        if (x.due < 0.0 || from + seconds < x.due) x.due = from + seconds;
        return false;
    };
    if (limit(x.began, tm.total, stage_now(x), "past the request's total time")) return false;
    if (!x.sent_all) return !limit(x.progress_at, tm.stall, HttpStage::Send, "the request could not be sent: no progress");
    if (!x.got_byte) return !limit(x.sent_at, tm.first_byte, HttpStage::Head, "no response in time");
    if (!x.x.head_seen) return !limit(x.first_at, tm.head, HttpStage::Head, "the head did not end in time");
    if (limit(x.progress_at, tm.stall, HttpStage::Body, "the body stalled")) return false;
    if (tm.min_rate > 0.0) {
        x.rate_bytes += took;
        if (t - x.rate_from >= kRateWindow) {
            if ((f64)x.rate_bytes / (t - x.rate_from) < tm.min_rate) { ex_fail(s, x, HttpStage::Body, Err::TimedOut, "the body came slower than min_rate", t); return false; }
            x.rate_from = t;
            x.rate_bytes = 0;
        }
        if (x.due < 0.0 || x.rate_from + kRateWindow < x.due) x.due = x.rate_from + kRateWindow;
    }
    return true;
}

// ---- the guest: on the net thread ------------------------------------------------------------

void http_post_finished(HttpState& s) {
    if (!s.finished.len) return;
    os_mutex_lock(&s.lock);
    for (const HttpDone& d : s.finished) s.outbox.push(d);
    atomic_store(&s.outbox_count, s.outbox.len, MO_RELEASE);
    os_mutex_unlock(&s.lock);
    s.finished.clear();
    io_provider_wake(*s.q);
}

void http_guest_pass(void* user, f64 t) {
    HttpState& s = *(HttpState*)user;
    if (atomic_load(&s.stop_req, MO_ACQUIRE)) {
        if (!atomic_load(&s.stopped, MO_RELAXED)) {
            for (HttpEx* x : s.live) ex_free(x); // the provider's removal completes them
            s.live.clear();
            atomic_store(&s.stopped, 1u, MO_RELEASE);
        }
        return;
    }
    os_mutex_lock(&s.lock);
    http_swap(s.taken, s.inbox);
    http_swap(s.cancels_taken, s.cancels);
    os_mutex_unlock(&s.lock);
    for (HttpCopy* c : s.taken) {
        HttpEx* x = new (mem_alloc(sizeof(HttpEx))) HttpEx{};
        x->rq = c;
        x->began = t;
        s.live.push(x);
    }
    s.taken.clear();
    for (Handle h : s.cancels_taken) {
        for (u32 i = 0; i < s.live.len; ++i) {
            if (s.live[i]->rq->h != h) continue;
            ex_finish(s, *s.live[i], IoStatus::Cancelled, Err::Cancelled, IoBytes{});
            ex_free(s.live[i]);
            s.live[i] = s.live.last();
            s.live.pop();
            break;
        }
    }
    s.cancels_taken.clear();
    for (u32 i = 0; i < s.live.len;) {
        if (ex_step(s, *s.live[i], t)) { ++i; continue; }
        ex_free(s.live[i]);
        s.live[i] = s.live.last();
        s.live.pop();
    }
    http_post_finished(s);
}

f64 http_guest_deadline(void* user) {
    HttpState& s = *(HttpState*)user;
    f64 until = -1.0;
    for (const HttpEx* x : s.live) if (x->due >= 0.0 && (until < 0.0 || x->due < until)) until = x->due;
    return until;
}

// net's stop: the net thread is gone, and its connections with it after this.
void http_guest_stop(void* user) {
    HttpState& s = *(HttpState*)user;
    for (HttpEx* x : s.live) ex_free(x);
    s.live.clear();
    s.net_gone = true;
}

// ---- the provider: the main thread's ---------------------------------------------------------

void http_provider_pump(void* user, IoQueue& q) {
    HttpState& s = *(HttpState*)user;
    if (!atomic_load(&s.outbox_count, MO_ACQUIRE)) return;
    os_mutex_lock(&s.lock);
    http_swap(s.collected, s.outbox);
    atomic_store(&s.outbox_count, 0u, MO_RELAXED);
    os_mutex_unlock(&s.lock);
    for (HttpDone& d : s.collected) {
        IoCompletion c{};
        c.request = d.h;
        c.status = d.status;
        c.error = d.err;
        c.bytes = d.bytes;
        if (io_provider_complete(q, c)) { if (s.out) --s.out; }
        else if (c.bytes.data) c.bytes.free();
    }
    s.collected.clear();
}

bool http_provider_cancel(void* user, Handle request) {
    HttpState& s = *(HttpState*)user;
    os_mutex_lock(&s.lock);
    s.cancels.push(request);
    os_mutex_unlock(&s.lock);
    net_guest_wake(*s.q);
    return true;
}

void http_provider_stop(void* user) {
    HttpState* s = (HttpState*)user;
    if (!s->net_gone && s->guest) {
        NetStats st;
        if (net_stats(*s->q, &st) && st.thread) {
            // The guest's connections are the net thread's: it lets go of them in a pass.
            atomic_store(&s->stop_req, 1u, MO_RELEASE);
            net_guest_wake(*s->q);
            f64 end = time_now() + 5.0;
            while (!atomic_load(&s->stopped, MO_ACQUIRE) && time_now() < end) time_sleep(0.0002);
            if (!atomic_load(&s->stopped, MO_ACQUIRE)) KV_WARN("http", "detach: the net thread did not let go of http's connections in 5 s");
        } else {
            for (HttpEx* x : s->live) ex_free(x); // Inline: the pump is this thread
            s->live.clear();
        }
        net_guest_remove(*s->q, s->guest);
    }
    for (HttpEx* x : s->live) ex_free(x);
    for (HttpCopy* c : s->inbox) free_copy(c);
    for (HttpDone& d : s->outbox) if (d.bytes.data) d.bytes.free();
    for (HttpDone& d : s->finished) if (d.bytes.data) d.bytes.free();
    s->live.free();
    s->inbox.free();
    s->cancels.free();
    s->outbox.free();
    s->taken.free();
    s->cancels_taken.free();
    s->finished.free();
    s->collected.free();
    os_mutex_destroy(&s->lock);
    for (HttpAttached& a : g_https) if (a.s == s) a = HttpAttached{};
    s->~HttpState();
    mem_free(s);
}

// The checks a request's own strings can be held to at the call (H2): the head written
// against a stand-in URL.
bool req_check(const HttpRequest& r, const HttpState& s) {
    if (!r.url || !*r.url) { KV_ERROR("http", "a request with no URL"); return false; }
    HttpUrl u;
    format(u.host, sizeof u.host, "check");
    u.port = 80;
    u.target.set("/");
    u.path_len = 1;
    HttpHeadSpec h;
    h.method = r.method && *r.method ? r.method : "GET";
    h.url = &u;
    h.target = r.target;
    h.headers = r.headers;
    h.flags = r.flags | kHttpAllowUserinfo;
    h.version = r.version;
    h.body = r.body.data.len ? HttpBodyKind::Length : HttpBodyKind::None;
    h.body_size = r.body.data.len;
    h.user_agent = s.ua;
    PathBuf out;
    const char* why = nullptr;
    bool ok = http_write_head(h, out, &why);
    out.free();
    u.free();
    if (!ok) { KV_ERROR("http", "%s %s refused: %s", h.method, r.url, why); return false; }
    if (r.body.kind != HttpBody::None && r.body.data.len && !r.body.data.data) { KV_ERROR("http", "%s %s refused: a body with no bytes", h.method, r.url); return false; }
    return true;
}

} // namespace

bool http_attach(IoQueue& q, Allocator* storage, const HttpConfig& config) {
    if (http_state_of(q)) { KV_ERROR("http", "http_attach: this queue has http already"); return false; }
    if (!net_attached(q)) { KV_ERROR("http", "http_attach: net is not attached to this queue"); return false; }
    HttpAttached* slot = nullptr;
    for (HttpAttached& a : g_https) if (!a.q) { slot = &a; break; }
    if (!slot) return false;
    HttpState* s = new (mem_alloc(sizeof(HttpState))) HttpState{};
    s->q = &q;
    s->storage = storage;
    s->caps = config.caps;
    format(s->ua, sizeof s->ua, "%s", config.user_agent ? config.user_agent : "");
    s->max_requests = config.requests ? config.requests : 64;
    s->inbox.alloc = s->outbox.alloc = s->taken.alloc = s->finished.alloc = s->collected.alloc = storage;
    s->cancels.alloc = s->cancels_taken.alloc = storage;
    s->live.alloc = storage;
    os_mutex_init(&s->lock);
    NetGuest g;
    g.name = "http";
    g.user = s;
    g.pass = http_guest_pass;
    g.deadline = http_guest_deadline;
    g.stop = http_guest_stop;
    s->guest = net_guest_add(q, g);
    IoProvider p;
    p.name = "http";
    p.user = s;
    p.requests = s->max_requests;
    p.pump = http_provider_pump;
    p.cancel = http_provider_cancel;
    p.stop = http_provider_stop;
    s->provider = s->guest ? io_provider_add(q, p) : 0;
    if (!s->provider) {
        if (s->guest) net_guest_remove(q, s->guest);
        os_mutex_destroy(&s->lock);
        s->~HttpState();
        mem_free(s);
        return false;
    }
    *slot = HttpAttached{&q, s};
    return true;
}

void http_detach(IoQueue& q) {
    if (HttpState* s = http_state_of(q)) io_provider_remove(q, s->provider);
}

Handle http_request(IoQueue& q, const HttpRequest& req) {
    HttpState* s = http_state_of(q);
    if (!s) { KV_ERROR("http", "http_request: http is not attached to this queue"); return Handle{}; }
    if (s->net_gone) { KV_ERROR("http", "http_request: net has been detached from this queue"); return Handle{}; }
    if (!req_check(req, *s)) return Handle{};
    Packer measure;
    HttpCopy* none = nullptr;
    req_pack(measure, req, s->caps, &none);
    Packer fill;
    fill.base = (u8*)mem_alloc_aligned(measure.at, 16);
    if (!fill.base) { KV_ERROR("http", "%s: no memory for the request", req.url); return Handle{}; }
    HttpCopy* c = nullptr;
    req_pack(fill, req, s->caps, &c);
    c->size = measure.at;
    char what[300];
    format(what, sizeof what, "%s %s", c->method, req.url);
    Handle h = io_provider_begin(q, s->provider, what, req.priority, req.user, req.owner);
    if (h.is_null()) { free_copy(c); return h; }
    c->h = h;
    ++s->out;
    os_mutex_lock(&s->lock);
    s->inbox.push(c);
    os_mutex_unlock(&s->lock);
    net_guest_start(q);
    return h;
}

Handle http_get(IoQueue& q, const char* url, const void* owner, u64 user) {
    HttpRequest r;
    r.url = url;
    r.owner = owner;
    r.user = user;
    return http_request(q, r);
}

Handle http_post(IoQueue& q, const char* url, Span<const u8> body, const char* content_type, const void* owner, u64 user) {
    HttpRequest r;
    r.method = "POST";
    r.url = url;
    r.body = HttpBody::memory(body);
    HttpHeader ct[1];
    if (content_type && *content_type) { ct[0].name = "Content-Type"; ct[0].value = content_type; r.headers = Span<const HttpHeader>(ct, 1); }
    r.owner = owner;
    r.user = user;
    return http_request(q, r);
}

} // namespace kv
