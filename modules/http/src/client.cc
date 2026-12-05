// Korvid http: requests on the queue (net slice 4, H1, H3, H9, H10, H14, H21). The main
// thread copies a request into one block and hands it to the guest; the guest, on the net
// thread (korvid/net/guest.h), parses the URL, finds a connection in the pool or makes one,
// sends, reads through the machine (exchange.cc), follows what redirects it may, and posts
// what finished; the provider's pump completes it on the owner's list.
#include "http_internal.h"
#include "korvid/core/array.h"
#include "korvid/core/atomic.h"
#include "korvid/core/format.h"
#include "korvid/core/hash.h"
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
constexpr u32 kKeyMax     = 640;        // a pool key's text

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
    u8           redirects;
    HttpReuse    reuse;
    HttpResend   resend;
    u32          flags;
    HttpVersion  version;
    bool         has_tls;
    NetTls       tls;
    u64          tls_hash;     // the pool key's part for `tls`: every field of it
    const char*  target;
    const char*  connect_host;
    u16          connect_port;
    NetAddr      connect_to;
    HttpCaps     caps;
    Allocator*   alloc;
    IoPriority   priority;
};

u64 tls_hash_of(const NetTls& t) {
    u64 h = 0x6b7674736cULL;
    auto mix = [&](const void* p, usize n) { h = hash_mix(h ^ hash_bytes(p, n)) + n; };
    auto str = [&](const char* s) { if (s) mix(s, strlen(s) + 1); else mix("", 0); };
    str(t.server_name);
    u8 trust = (u8)t.trust;
    mix(&trust, 1);
    mix(t.roots.data, t.roots.len);
    mix(t.pins.data, t.pins.len);
    mix(t.identity.pkcs12.data, t.identity.pkcs12.len);
    str(t.identity.password);
    str(t.identity.stored);
    str(t.alpn);
    u8 rp = t.require_peer ? 1 : 0;
    mix(&rp, 1);
    return h;
}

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
    c->redirects = r.redirects;
    c->reuse = r.reuse;
    c->resend = r.resend;
    c->flags = r.flags;
    c->version = r.version;
    c->has_tls = r.tls != nullptr;
    c->tls = tls;
    c->tls_hash = r.tls ? tls_hash_of(*r.tls) : 0;
    c->target = target;
    c->connect_host = chost;
    c->connect_port = r.connect_port;
    c->connect_to = r.connect_to;
    c->caps = r.caps ? *r.caps : caps;
    c->alloc = r.alloc ? r.alloc : mem_general();
    c->priority = r.priority;
    *out = c;
}

// ---- the state ------------------------------------------------------------------------------

struct HttpEx;

// A connection of the pool's: the exchange on it, or idle until `idle_until`.
struct HttpConn {
    NetGuestConn* gc = nullptr;
    char          key[kKeyMax] = {};
    char          host[kHttpHostMax] = {};
    HttpEx*       ex = nullptr;   // null: idle
    bool          up = false;
    u32           uses = 0;       // exchanges it carried to their end
    f64           idle_since = 0, idle_until = 0;
    NetConnInfo   info;
};

// XStart: the hop's URL, head and key to make. XWait: for a connection. XConnect: its own
// connection's connect. XExchange: sending and reading.
enum : u8 { XStart, XWait, XConnect, XExchange };

struct HttpEx {
    HttpCopy*     rq;
    u8            phase = XStart;
    u64           seq = 0;      // the order asked
    bool          ended = false;
    // The chain: what each hop sends, changed by a redirect.
    const char*   method = "GET";
    Span<const u8> body;
    Array<HttpHeader> hdrs;
    LocalPath     url_text;     // the hop's URL: the caller's, then each Location resolved
    LocalPath     carry;        // userinfo kept across a redirect within the origin
    u32           hops = 0;     // redirects followed
    Array<u64>    seen;         // each hop's method and URL
    u8            deny = 0;     // kNetDeny*: the redirect's guard
    char          first_host[kHttpHostMax] = {};
    u16           first_port = 0;
    bool          direct = true; // connect_host and connect_to apply: the hop is to the URL's own host and port
    bool          fresh = false; // a new connection, whatever reuse says (a resend)
    bool          retried = false;
    // This hop.
    HttpUrl       url;
    LocalPath     shown;        // the URL with its query struck: logs, the failure's record
    char          key[kKeyMax] = {};
    HttpParseSpec ps;
    HttpConn*     conn = nullptr;
    bool          reused = false;
    PathBuf       head;         // the request's head, to send
    u32           head_at = 0;
    u32           body_at = 0;
    bool          sent_all = false;
    HttpXfer      x;
    bool          got_byte = false;
    f64           began = 0, wait_from = 0, connected = 0, sent_at = 0, first_at = 0, head_at_t = 0, progress_at = 0;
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

struct HttpPoolClose {
    char host[kHttpHostMax];
    bool all;
};

struct HttpState {
    IoQueue*   q = nullptr;
    u32        provider = 0, guest = 0;
    Allocator* storage = nullptr;
    HttpCaps   caps;
    char       ua[128] = {};
    u32        max_requests = 64;
    u32        per_host = 6, pool = 24;
    f64        idle = 90.0;
    OsMutex    lock;              // inbox, cancels, closes, outbox
    Array<HttpCopy*> inbox;
    Array<Handle>    cancels;
    Array<HttpPoolClose> closes;
    Array<HttpDone>  outbox;
    u32        outbox_count = 0;  // atomic
    u32        stop_req = 0;      // atomic: the main thread asks the guest to let go of everything
    u32        stopped = 0;       // atomic: it has
    bool       net_gone = false;  // net's stop told the guest: no more passes
    // The guest's own (the net thread's).
    Array<HttpEx*>   live;
    Array<HttpEx*>   waiting;
    Array<HttpConn*> conns;
    Array<HttpCopy*> taken;
    Array<Handle>    cancels_taken;
    Array<HttpPoolClose> closes_taken;
    Array<HttpDone>  finished;
    u64        seq = 0;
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

// ---- the pool -------------------------------------------------------------------------------

void pool_drop(HttpState& s, HttpConn* c) {
    if (c->ex) c->ex->conn = nullptr;
    net_guest_close(c->gc);
    for (u32 i = 0; i < s.conns.len; ++i) {
        if (s.conns[i] != c) continue;
        s.conns[i] = s.conns.last();
        s.conns.pop();
        break;
    }
    mem_free(c);
}

// The server's Keep-Alive timeout, or -1.
f64 keep_alive_timeout(const HttpParse& p) {
    for (u32 i = 0; i < p.nhdrs; ++i) {
        if (!http_ieq(p.hdrs[i].name, "Keep-Alive")) continue;
        for (const char* v = p.hdrs[i].value; *v; ++v) {
            if (!http_ieqn(v, "timeout=", 8)) continue;
            v += 8;
            u64 n = 0;
            u32 digits = 0;
            while (*v >= '0' && *v <= '9' && digits < 9) { n = n * 10 + (u64)(*v - '0'); ++v; ++digits; }
            return digits ? (f64)n : -1.0;
        }
    }
    return -1.0;
}

// The exchange lets go of its connection: back to the pool, idle, or closed.
void ex_release(HttpState& s, HttpEx& x, bool reusable, f64 t) {
    HttpConn* c = x.conn;
    if (!c) return;
    x.conn = nullptr;
    c->ex = nullptr;
    f64 life = s.idle;
    f64 ka = keep_alive_timeout(x.x.parse);
    if (ka >= 0.0 && ka - 1.0 < life) life = ka - 1.0;
    if (!reusable || life <= 0.0) { pool_drop(s, c); return; }
    ++c->uses;
    c->idle_since = t;
    c->idle_until = t + life;
}

// An idle connection the server closed, or sent something on: not one to reuse.
bool pool_gone(HttpConn* c) {
    const u8* d = nullptr;
    return net_guest_peek(c->gc, &d) > 0 || net_guest_read(c->gc, nullptr, 0) < 0;
}

void pool_upkeep(HttpState& s, f64 t) {
    for (u32 i = 0; i < s.conns.len;) {
        HttpConn* c = s.conns[i];
        bool drop = false;
        if (!c->ex && c->up) {
            drop = t >= c->idle_until || pool_gone(c);
            for (const HttpPoolClose& k : s.closes_taken) drop = drop || k.all || http_ieq(k.host, c->host);
        }
        if (drop) pool_drop(s, c); // swapped: the same index again
        else ++i;
    }
    s.closes_taken.clear();
}

// ---- one exchange ---------------------------------------------------------------------------

void ex_free(HttpState& s, HttpEx* x) {
    if (x->conn) pool_drop(s, x->conn);
    http_xfer_free(x->x);
    x->url.free();
    x->head.free();
    x->hdrs.free();
    x->seen.free();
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

// No coherent answer: one log line, and the record http_failure reads. False, for the
// caller's return.
bool ex_fail(HttpState& s, HttpEx& x, HttpStage stage, i32 err, const char* why, f64 t) {
    char addr[kNetAddrText + 4];
    char hops[32] = "";
    if (x.hops) format(hops, sizeof hops, " after %u redirect%s", x.hops, x.hops == 1 ? "" : "s");
    KV_INFO("http", "%s %s%s: %s: %s (%s)%s after %.2f s", x.method, x.shown.c_str(), ex_addr_of(x, addr, sizeof addr), http_stage_name(stage), why,
            os_error_name(err), hops, t - x.began);
    u16 code = x.x.head_seen ? x.x.parse.resp.code : 0;
    ex_finish(s, x, IoStatus::Failed, err, http_failure_bytes(x.rq->alloc, stage, code, err, why, x.shown.c_str()));
    return false;
}

HttpStage stage_now(const HttpEx& x) {
    if (x.phase != XExchange) return HttpStage::Connect;
    if (!x.sent_all) return HttpStage::Send;
    return x.x.head_seen ? HttpStage::Body : HttpStage::Head;
}

u64 hop_hash(const char* method, const HttpUrl& u) {
    LocalPath full;
    http_url_format(u, full, true);
    return hash_mix(hash_str(method) * 31 + hash_str(full.c_str()));
}

// The hop's exchange from its start: nothing sent, nothing read, waiting for a connection.
void ex_hop_reset(HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    http_xfer_free(x.x);
    http_xfer_init(x.x, x.ps, r.alloc, r.sink.max_bytes);
    x.x.follow = r.redirects ? (u8)(kHttpFollow301 | kHttpFollow302 | kHttpFollow303 | kHttpFollow307 | kHttpFollow308) : 0;
    x.head_at = x.body_at = 0;
    x.sent_all = x.got_byte = x.reused = false;
    x.connected = x.sent_at = x.first_at = x.head_at_t = x.progress_at = x.rate_from = 0.0;
    x.rate_bytes = 0;
    x.info = NetConnInfo{};
    x.wait_from = t;
    x.phase = XWait;
}

// The hop's URL parsed, its head written, its key made. False when it ended (failed).
bool ex_hop_start(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    const char* why = nullptr;
    if (!http_url_parse(x.url_text.c_str(), &x.url, &why)) {
        x.shown.set(x.url_text.c_str()); // not a URL: as given, so the log says what it was
        return ex_fail(s, x, x.hops ? HttpStage::Redirect : HttpStage::Url, x.hops ? (i32)Err::HttpRedirect : (i32)Err::Invalid, why, t);
    }
    if (x.hops && !x.carry.empty()) x.url.userinfo.set(x.carry.c_str());
    http_url_format(x.url, x.shown, false);
    if (!x.hops) {
        format(x.first_host, sizeof x.first_host, "%s", x.url.host);
        x.first_port = x.url.port;
        x.seen.push(hop_hash(x.method, x.url));
    }
    x.direct = !strcmp(x.url.host, x.first_host) && x.url.port == x.first_port;
    HttpHeadSpec h;
    h.method = x.method;
    h.url = &x.url;
    h.target = x.hops ? nullptr : r.target;
    h.headers = Span<const HttpHeader>(x.hdrs.data, x.hdrs.len);
    h.flags = r.flags;
    h.version = r.version;
    h.close = r.reuse == HttpReuse::Close;
    h.body = x.body.len ? HttpBodyKind::Length : HttpBodyKind::None;
    h.body_size = x.body.len;
    h.accept_encoding = !(r.flags & (kHttpNoDecode | kHttpBare));
    h.user_agent = s.ua;
    x.head.clear();
    if (!http_write_head(h, x.head, &why)) return ex_fail(s, x, x.hops ? HttpStage::Redirect : HttpStage::Url, x.hops ? (i32)Err::HttpRedirect : (i32)Err::Invalid, why, t);
    x.ps = HttpParseSpec{};
    x.ps.head_method = http_ieq(x.method, "HEAD");
    x.ps.connect_method = http_ieq(x.method, "CONNECT");
    x.ps.decode = !(r.flags & kHttpNoDecode);
    x.ps.end_settled = (r.flags & kHttpLenientEnd) != 0;
    x.ps.lenient_lines = (r.flags & kHttpLenientLines) != 0;
    x.ps.caps = &r.caps;
    // The pool's key: two requests share a connection only when all of it is equal.
    char to[kNetAddrText] = "";
    if (x.direct && r.connect_to.family != NetFamily::None) net_addr_format(r.connect_to, to, sizeof to);
    format(x.key, sizeof x.key, "%s://%s:%u|%016llx|%s|%s|%u", x.url.tls() ? "https" : "http", x.url.host, (unsigned)x.url.port,
           (unsigned long long)(x.url.tls() ? r.tls_hash : 0), x.direct && r.connect_host ? r.connect_host : "", to,
           (unsigned)(x.direct ? r.connect_port : 0));
    ex_hop_reset(x, t);
    return true;
}

// A connection for the exchange: an idle one of the pool's, or a new one. 1 it has one, 0
// it waits, -1 it ended (failed).
i32 ex_acquire(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    if (r.reuse == HttpReuse::Pool && !x.fresh) {
        for (HttpConn* c : s.conns) {
            if (c->ex || !c->up || strcmp(c->key, x.key) || (net_addr_classes(c->info.peer) & x.deny)) continue;
            c->ex = &x;
            x.conn = c;
            x.reused = true;
            x.x.parse.spec.reused = true; // two blank lines first are taken
            x.info = c->info;
            x.connected = x.progress_at = t;
            x.phase = XExchange;
            return 1;
        }
    }
    u32 same = 0;
    for (const HttpConn* c : s.conns) same += !strcmp(c->key, x.key);
    if (same >= s.per_host) return 0;
    if (s.conns.len >= s.pool) {
        HttpConn* old = nullptr; // the idle one used longest ago
        for (HttpConn* c : s.conns) if (!c->ex && c->up && (!old || c->idle_since < old->idle_since)) old = c;
        if (!old) return 0;
        pool_drop(s, old);
    }
    NetConnectRequest c;
    if (x.direct && r.connect_to.family != NetFamily::None) {
        c.to = r.connect_to;
        if (!c.to.port) c.to.port = r.connect_port ? r.connect_port : x.url.port;
    } else {
        c.host = x.direct && r.connect_host ? r.connect_host : x.url.host;
        c.port = x.direct && r.connect_port ? r.connect_port : x.url.port;
    }
    f64 left = r.times.connect > 0.0 ? x.wait_from + r.times.connect - t : 1e9;
    c.seconds = left > 0.001 ? left : 0.001;
    c.deny = x.deny;
    NetTls tls;
    if (x.url.tls()) {
        if (r.has_tls) tls = r.tls;
        // Somewhere else than the URL's host: the name checked is still the URL's.
        if (!tls.server_name && x.direct && (r.connect_host || r.connect_to.family != NetFamily::None) && !x.url.host_addr) tls.server_name = x.url.host;
        c.tls = &tls;
    }
    NetGuestConn* gc = net_guest_connect(*s.q, s.guest, c);
    if (!gc) { ex_fail(s, x, HttpStage::Connect, Err::Invalid, "the connect could not be asked", t); return -1; }
    HttpConn* pc = new (mem_alloc(sizeof(HttpConn))) HttpConn{};
    pc->gc = gc;
    format(pc->key, sizeof pc->key, "%s", x.key);
    format(pc->host, sizeof pc->host, "%s", x.url.host);
    pc->ex = &x;
    s.conns.push(pc);
    x.conn = pc;
    x.phase = XConnect;
    return 1;
}

bool ex_can_resend(const HttpEx& x) {
    if (x.retried || !x.reused || x.got_byte) return false;
    switch (x.rq->resend) {
    case HttpResend::Never: return false;
    case HttpResend::Always: return true;
    case HttpResend::Safe: break;
    }
    static const char* const safe[] = {"GET", "HEAD", "PUT", "DELETE", "OPTIONS", "TRACE"};
    for (const char* m : safe) if (http_ieq(x.method, m)) return true;
    return false;
}

// A reused connection failed before a byte of response: sent once more, on a new one.
bool ex_resend(HttpState& s, HttpEx& x, f64 t) {
    KV_TRACE("http", "%s %s: the reused connection ended before a response: sent again on a new one", x.method, x.shown.c_str());
    ex_release(s, x, false, t);
    x.retried = x.fresh = true;
    ex_hop_reset(x, t);
    return true;
}

// A 3xx with a Location, its body drained (or not, past drain_bytes: `reusable` false).
// The next hop begun, or the request failed: false when it ended.
bool ex_follow(HttpState& s, HttpEx& x, f64 t, bool reusable) {
    HttpCopy& r = *x.rq;
    const HttpParse& p = x.x.parse;
    u16 code = p.resp.code;
    auto refuse = [&](const char* why) {
        ex_release(s, x, reusable, t);
        return ex_fail(s, x, HttpStage::Redirect, Err::HttpRedirect, why, t);
    };
    const char* loc = nullptr;
    for (u32 i = 0; i < p.nhdrs; ++i) {
        if (!http_ieq(p.hdrs[i].name, "Location")) continue;
        if (loc && strcmp(loc, p.hdrs[i].value)) return refuse("several Locations that differ");
        loc = p.hdrs[i].value;
    }
    if (x.hops >= r.redirects) return refuse("more redirects than the request follows");
    LocalPath base, next;
    http_url_format(x.url, base, true);
    const char* why = nullptr;
    if (!http_url_resolve(base.c_str(), loc, next, &why)) return refuse(why);
    if (next.len() > r.caps.url_bytes) return refuse("a Location past url_bytes");
    HttpUrl nu;
    bool parsed = http_url_parse(next.c_str(), &nu, &why);
    bool userinfo = !nu.userinfo.empty();
    bool same_host = parsed && !strcmp(nu.host, x.url.host);
    bool same_origin = same_host && nu.scheme == x.url.scheme && nu.port == x.url.port;
    bool downgrade = parsed && x.url.tls() && !nu.tls();
    const char* method = x.method;
    if (code == 303 && !http_ieq(method, "HEAD")) method = "GET";
    if ((code == 301 || code == 302) && http_ieq(method, "POST") && !(r.flags & kHttpKeepMethod)) method = "GET";
    u64 hh = parsed ? hop_hash(method, nu) : 0;
    nu.free();
    if (!parsed) return refuse(why);
    if (userinfo) return refuse("a Location with user:password@");
    if (downgrade && !(r.flags & kHttpAllowDowngrade)) return refuse("from https to http");
    if (r.has_tls && !same_host && !(r.flags & kHttpAnyHost)) return refuse("a request with its own tls to another host");
    for (u64 seen : x.seen) if (seen == hh) return refuse("the same request a second time");
    // The guard: a public address may not send the client to a private or loopback one.
    u8 deny = !(r.flags & kHttpAllowPrivate) && !net_addr_classes(x.info.peer) ? kNetDenyLocal : 0;
    KV_TRACE("http", "%s %s: %u to %s", x.method, x.shown.c_str(), (unsigned)code, next.c_str());
    ex_release(s, x, reusable, t);
    x.seen.push(hh);
    ++x.hops;
    x.deny = deny;
    bool to_get = method != x.method && !http_ieq(x.method, "GET");
    x.method = method;
    if (to_get) x.body = Span<const u8>();
    for (u32 i = 0; i < x.hdrs.len;) {
        const HttpHeader& h = x.hdrs[i];
        bool drop = (!same_origin && (h.secret || http_secret_name(h.name))) || (to_get && http_ieqn(h.name, "Content-", 8));
        if (drop) { for (u32 k = i + 1; k < x.hdrs.len; ++k) x.hdrs[k - 1] = x.hdrs[k]; x.hdrs.pop(); }
        else ++i;
    }
    if (same_origin) x.carry.set(x.url.userinfo.c_str());
    else x.carry.clear();
    x.url_text.set(next.c_str());
    return ex_hop_start(s, x, t);
}

// One exchange moved on. False when it ended.
bool ex_step(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    const HttpTimes& tm = r.times;
    if (x.phase == XStart && !ex_hop_start(s, x, t)) return false;
    if (x.phase == XWait) {
        x.due = -1.0;
        if (tm.total > 0.0) {
            if (t - x.began >= tm.total) return ex_fail(s, x, HttpStage::Connect, Err::TimedOut, "past the request's total time", t);
            x.due = x.began + tm.total;
        }
        if (tm.connect > 0.0) {
            if (t - x.wait_from >= tm.connect) return ex_fail(s, x, HttpStage::Connect, Err::TimedOut, "no connection free in time", t);
            if (x.due < 0.0 || x.wait_from + tm.connect < x.due) x.due = x.wait_from + tm.connect;
        }
        return true;
    }
    if (x.phase == XConnect) {
        i32 err = 0;
        i32 st = net_guest_state(x.conn->gc, &err);
        if (st < 0) {
            if (err == Err::Denied && x.hops) return ex_fail(s, x, HttpStage::Redirect, err, "a redirect from a public address to a private or loopback one", t);
            return ex_fail(s, x, http_connect_stage(err), err, err == Err::TimedOut ? "no connection in time" : "the connect failed", t);
        }
        if (st == 0) {
            if (tm.total > 0.0 && t - x.began >= tm.total) return ex_fail(s, x, HttpStage::Connect, Err::TimedOut, "past the request's total time", t);
            x.due = tm.total > 0.0 ? x.began + tm.total : -1.0;
            return true;
        }
        x.conn->up = true;
        net_guest_info(x.conn->gc, &x.conn->info);
        x.info = x.conn->info;
        x.connected = t;
        x.progress_at = t;
        x.phase = XExchange;
    }
    NetGuestConn* gc = x.conn->gc;
    // Send what fits: the head, then the body.
    u32 wrote = 0;
    while (!x.sent_all) {
        const u8* d;
        u32 left;
        if (x.head_at < x.head.len()) { d = (const u8*)x.head.c_str() + x.head_at; left = x.head.len() - x.head_at; }
        else if (x.body_at < x.body.len) { d = x.body.data + x.body_at; left = (u32)(x.body.len - x.body_at); }
        else { x.sent_all = true; x.sent_at = t; break; }
        u32 room = net_guest_room(gc);
        u32 n = left < room ? left : room;
        if (!n || !net_guest_write(gc, d, n)) break;
        if (x.head_at < x.head.len()) x.head_at += n;
        else x.body_at += n;
        wrote += n;
    }
    if (wrote) x.progress_at = t;
    // Read what came, through the machine.
    u64 took = 0;
    i32 got = 0;
    bool drained_over = false;
    for (;;) {
        const u8* d = nullptr;
        u32 n = net_guest_peek(gc, &d);
        if (!n) break;
        if (!x.got_byte) { x.got_byte = true; x.first_at = t; }
        bool had_head = x.x.head_seen;
        u32 cons = 0;
        got = http_xfer_feed(x.x, d, n, HttpEnd::No, &cons);
        net_guest_take(gc, cons);
        took += cons;
        if (cons) x.progress_at = t;
        if (!had_head && x.x.head_seen) { x.head_at_t = t; x.rate_from = t; x.rate_bytes = 0; }
        if (got) break;
        if (x.x.draining && x.x.dropped + x.x.len > r.caps.drain_bytes) { drained_over = true; break; }
        if (took >= kPassBudget) { net_guest_wake(*s.q); break; } // the rest in the next pass, at once
    }
    if (drained_over) return ex_follow(s, x, t, false); // past drain_bytes: the connection is not worth the rest
    if (!got && took < kPassBudget && net_guest_read(gc, nullptr, 0) < 0) {
        // The far end's end, or the connection's failure.
        i32 e = net_guest_error(gc);
        if (ex_can_resend(x)) return ex_resend(s, x, t);
        if (e && e != Err::TlsTruncated) return ex_fail(s, x, stage_now(x), e, x.got_byte ? "the connection failed" : "the connection failed before a response", t);
        u32 cons = 0;
        got = http_xfer_feed(x.x, nullptr, 0, e ? HttpEnd::Unclean : HttpEnd::Clean, &cons);
        if (!got) return ex_fail(s, x, stage_now(x), Err::HttpTruncated, "the connection ended", t);
    }
    if (got > 0) {
        bool reusable = x.sent_all && r.reuse != HttpReuse::Close && http_parse_reusable(x.x.parse);
        if (reusable) {
            const u8* d = nullptr;
            if (net_guest_peek(gc, &d)) { http_parse_extra(x.x.parse); reusable = false; } // bytes after the response: not its own
        }
        if (x.x.draining) return ex_follow(s, x, t, reusable);
        HttpTook tk;
        if (!x.reused) { // a reused connection's were an earlier exchange's
            tk.lookup = x.info.lookup_seconds;
            tk.connect = x.info.connect_seconds;
            tk.handshake = x.info.handshake_seconds;
        }
        tk.first_byte = x.got_byte ? x.first_at - (x.sent_all ? x.sent_at : x.connected) : 0.0;
        tk.total = t - x.began;
        LocalPath full;
        http_url_format(x.url, full, true);
        x.x.parse.resp.reused = x.reused;
        x.x.parse.resp.redirects = (u8)x.hops;
        ex_release(s, x, reusable, t);
        IoBytes b = http_xfer_result(x.x, full.c_str(), &x.info, tk);
        if (!b.data) return ex_fail(s, x, HttpStage::Sink, Err::NoMemory, "no memory for the response", t);
        KV_TRACE("http", "%s %s: %u, %llu bytes in %.3f s%s", x.method, x.shown.c_str(), (unsigned)x.x.parse.resp.code,
                 (unsigned long long)b.size, t - x.began, x.reused ? " (reused)" : "");
        ex_finish(s, x, IoStatus::Done, 0, b);
        return false;
    }
    if (got < 0) return ex_fail(s, x, x.x.stage, x.x.err, x.x.why, t);
    // The limits, and when the nearest comes.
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
            if ((f64)x.rate_bytes / (t - x.rate_from) < tm.min_rate) return ex_fail(s, x, HttpStage::Body, Err::TimedOut, "the body came slower than min_rate", t);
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

// Every exchange and connection let go of (the provider's removal completes the requests).
void http_let_go(HttpState& s) {
    for (HttpEx* x : s.live) ex_free(s, x);
    s.live.clear();
    while (s.conns.len) pool_drop(s, s.conns.last());
}

void http_sweep(HttpState& s) {
    for (u32 i = 0; i < s.live.len;) {
        if (!s.live[i]->ended) { ++i; continue; }
        ex_free(s, s.live[i]);
        s.live[i] = s.live.last();
        s.live.pop();
    }
}

// Before: higher priority, then asked earlier.
bool http_before(const HttpEx* a, const HttpEx* b) {
    if (a->rq->priority != b->rq->priority) return (u8)a->rq->priority > (u8)b->rq->priority;
    return a->seq < b->seq;
}

void http_guest_pass(void* user, f64 t) {
    HttpState& s = *(HttpState*)user;
    if (atomic_load(&s.stop_req, MO_ACQUIRE)) {
        if (!atomic_load(&s.stopped, MO_RELAXED)) {
            http_let_go(s);
            atomic_store(&s.stopped, 1u, MO_RELEASE);
        }
        return;
    }
    os_mutex_lock(&s.lock);
    http_swap(s.taken, s.inbox);
    http_swap(s.cancels_taken, s.cancels);
    for (const HttpPoolClose& k : s.closes) s.closes_taken.push(k);
    s.closes.clear();
    os_mutex_unlock(&s.lock);
    for (HttpCopy* c : s.taken) {
        HttpEx* x = new (mem_alloc(sizeof(HttpEx))) HttpEx{};
        x->rq = c;
        x->began = t;
        x->seq = ++s.seq;
        x->method = c->method;
        x->body = c->body;
        for (u32 i = 0; i < c->nheaders; ++i) x->hdrs.push(c->headers[i]);
        x->url_text.set(c->url);
        s.live.push(x);
    }
    s.taken.clear();
    for (Handle h : s.cancels_taken) {
        for (HttpEx* x : s.live) {
            if (x->rq->h != h || x->ended) continue;
            ex_finish(s, *x, IoStatus::Cancelled, Err::Cancelled, IoBytes{});
            x->ended = true; // its connection, mid-exchange, is closed with it
            break;
        }
    }
    s.cancels_taken.clear();
    http_sweep(s);
    pool_upkeep(s, t);
    for (HttpEx* x : s.live) if (!ex_step(s, *x, t)) x->ended = true;
    http_sweep(s);
    // The waiting, in priority order and then the order asked, for what the pool has now.
    s.waiting.clear();
    for (HttpEx* x : s.live) {
        if (x->phase != XWait) continue;
        u32 at = s.waiting.len;
        s.waiting.push(x);
        while (at > 0 && http_before(x, s.waiting[at - 1])) { s.waiting[at] = s.waiting[at - 1]; --at; }
        s.waiting[at] = x;
    }
    bool again = false;
    for (HttpEx* x : s.waiting) {
        i32 got = ex_acquire(s, *x, t);
        if (got < 0) x->ended = true;
        else if (got > 0 && !ex_step(s, *x, t)) x->ended = true;
        else if (x->phase == XWait && got > 0) again = true; // resent: waiting again, after this loop
    }
    if (again) net_guest_wake(*s.q);
    s.waiting.clear();
    http_sweep(s);
    http_post_finished(s);
}

f64 http_guest_deadline(void* user) {
    HttpState& s = *(HttpState*)user;
    f64 until = -1.0;
    for (const HttpEx* x : s.live) if (x->due >= 0.0 && (until < 0.0 || x->due < until)) until = x->due;
    for (const HttpConn* c : s.conns) if (!c->ex && c->up && (until < 0.0 || c->idle_until < until)) until = c->idle_until;
    return until;
}

// net's stop: the net thread is gone, and its connections with it after this.
void http_guest_stop(void* user) {
    HttpState& s = *(HttpState*)user;
    http_let_go(s);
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
            http_let_go(*s); // Inline: the pump is this thread
        }
        net_guest_remove(*s->q, s->guest);
    }
    http_let_go(*s);
    for (HttpCopy* c : s->inbox) free_copy(c);
    for (HttpDone& d : s->outbox) if (d.bytes.data) d.bytes.free();
    for (HttpDone& d : s->finished) if (d.bytes.data) d.bytes.free();
    s->live.free();
    s->waiting.free();
    s->conns.free();
    s->closes.free();
    s->closes_taken.free();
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
    s->per_host = config.per_host ? config.per_host : 6;
    s->pool = config.pool ? config.pool : 24;
    s->idle = config.idle;
    s->inbox.alloc = s->outbox.alloc = s->taken.alloc = s->finished.alloc = s->collected.alloc = storage;
    s->cancels.alloc = s->cancels_taken.alloc = storage;
    s->live.alloc = s->waiting.alloc = storage;
    s->conns.alloc = storage;
    s->closes.alloc = s->closes_taken.alloc = storage;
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

void http_pool_close(IoQueue& q, const char* host) {
    HttpState* s = http_state_of(q);
    if (!s || s->net_gone) return;
    HttpPoolClose k{};
    k.all = !host || !*host;
    if (!k.all) format(k.host, sizeof k.host, "%s", host);
    os_mutex_lock(&s->lock);
    s->closes.push(k);
    os_mutex_unlock(&s->lock);
    net_guest_wake(q);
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
