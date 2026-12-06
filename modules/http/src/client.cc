// Korvid http: requests on the queue (net slice 4, H1, H3, H7, H8, H9, H10, H12, H14, H21).
// The main thread copies a request into one block and hands it to the guest; the guest, on
// the net thread (korvid/net/guest.h), parses the URL, finds a connection in the pool or
// makes one, sends the head and the body, reads through the machine (exchange.cc) into the
// sink, follows what redirects it may, and posts what finished; the provider's pump
// completes it on the owner's list. A File sink's writes and a file body's reads are the
// file thread's (files.cc). A Chunks sink and a body in pieces are a stream's two queues
// between the owner and the guest, with no lock: the owner reads and writes them by the
// request's handle. A Conn sink's or body's stream is the owner's, lent to the request
// (Decided 15): the guest holds it on the net thread, by pointer, until the completion.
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
#include <string.h>

namespace kv {

namespace {

constexpr u64 kPassBudget  = 256 * 1024;  // bytes an exchange takes a pass, then another pass at once
constexpr f64 kRateWindow  = 30.0;        // min_rate's
constexpr u32 kKeyMax      = 640;         // a pool key's text
constexpr u32 kScratch     = 16 * 1024;   // a Discard sink's room, and an error body's
constexpr u32 kPiecesLimit = 256 * 1024;  // a body in pieces: the owner's queue

struct HttpState;

// ---- what both threads hold of a request ------------------------------------------------------

// Made at the call, kept by the main thread until the completion is reaped and by the guest
// until the exchange ends: the last of the two frees it.
struct HttpShared {
    Handle    h;
    u32       refs = 2;              // atomic
    IoStream* chunks = nullptr;      // a Chunks sink's: the guest fills it, the main thread reads it
    IoStream* pieces = nullptr;      // a Pieces body's: the main thread fills it, the guest sends it
    const void* owner = nullptr;     // the request's: a connection handed over is adopted as its
    // The guest's to write, any thread's to read.
    u32       stage = 0;
    u64       sent = 0, received = 0, length = 0;
    u32       length_known = 0;
    u32       head_ready = 0;        // release: `head` is set
    IoBytes   head;
};

void share_unref(HttpShared* sh) {
    if (atomic_sub_fetch(&sh->refs, 1u, MO_ACQ_REL)) return;
    if (sh->head.data) sh->head.free();
    mem_free(sh);
}

// The guest lets go: the backend's side of the streams.
void share_drop_guest(HttpShared* sh) {
    if (!sh) return;
    if (sh->chunks) io_stream_release(sh->chunks);
    if (sh->pieces) io_stream_release(sh->pieces);
    share_unref(sh);
}

// The main thread lets go: the holder's side.
void share_drop_main(HttpShared* sh) {
    if (sh->chunks) io_stream_hold_close(sh->chunks);
    if (sh->pieces) io_stream_hold_close(sh->pieces);
    share_unref(sh);
}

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
    usize          size;
    Handle         h;
    HttpShared*    sh;
    const char*    method;
    const char*    url;
    HttpHeader*    headers;
    u32            nheaders;
    Span<const u8> body;
    HttpBody::Kind body_kind;
    const char*    body_path;
    u64            body_size;
    HttpSink       sink;           // its path is the copy's
    bool           has_sha;
    u8             sha[32];
    HttpExpect     expect;
    HttpTimes      times;
    u8             redirects;
    HttpReuse      reuse;
    HttpResend     resend;
    u32            flags;
    HttpVersion    version;
    bool           has_tls;
    NetTls         tls;
    u64            tls_hash;       // the pool key's part for `tls`: every field of it
    const char*    target;
    const char*    connect_host;
    u16            connect_port;
    NetAddr        connect_to;
    HttpCaps       caps;
    Allocator*     alloc;
    IoPriority     priority;
    const char*    upgrade;
    IoStream*      lent_body;      // a Conn body's stream, lent: the guest reads it
    IoStream*      lent_sink;      // a Conn sink's, lent: the guest writes it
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
    const char* body_path = r.body.kind == HttpBody::File ? p.str(r.body.path) : nullptr;
    const char* sink_path = r.sink.kind == HttpSink::File ? p.str(r.sink.path) : nullptr;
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
    const char* upgrade = p.str(r.upgrade);
    if (!c) return;
    *c = HttpCopy{};
    c->method = method;
    c->url = url;
    c->headers = hs;
    c->nheaders = r.headers.len;
    c->body = r.body.kind == HttpBody::Memory || r.body.kind == HttpBody::Lent ? body : Span<const u8>();
    c->body_kind = r.body.kind;
    if ((c->body_kind == HttpBody::Memory || c->body_kind == HttpBody::Lent) && !c->body.len) c->body_kind = HttpBody::None;
    c->body_path = body_path;
    c->body_size = r.body.kind == HttpBody::Pieces ? r.body.size : kHttpSizeUnknown;
    c->sink = r.sink;
    c->sink.path = sink_path;
    c->has_sha = r.sha256 != nullptr;
    if (r.sha256) memcpy(c->sha, r.sha256, 32);
    c->expect = r.expect;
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
    c->upgrade = upgrade;
    *out = c;
}

bool body_once(HttpBody::Kind k) { return k == HttpBody::Conn || k == HttpBody::Pieces; }

// ---- the state ------------------------------------------------------------------------------

struct HttpEx;

struct HttpDone {
    Handle    h;
    IoStatus  status;
    i32       err;
    IoBytes   bytes;
    IoStream* made;     // a connection handed over (a 101, a CONNECT's 2xx), with the guest's holder reference
};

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

// XStart: the hop's URL, head and key to make. XOpen: a file body opening on the file
// thread, for its size. XWait: for a connection. XConnect: its own connection's connect.
// XExchange: sending and reading. XFinish: a File sink landing on the file thread. XProbe:
// the file thread looking for what a cut left to resume, or forgetting it, before XStart.
enum : u8 { XStart, XOpen, XWait, XConnect, XExchange, XFinish, XProbe };

// Where the body goes this hop: memory (the machine's own), or the exchange's room.
enum : u8 { SMemory, SFile, SStream, SConn, SDiscard, SError };

struct HttpEx {
    HttpCopy*     rq;
    HttpShared*   sh = nullptr;
    u8            phase = XStart;
    u64           seq = 0;      // the order asked
    bool          ended = false;
    HttpChain     ch;
    bool          direct = true; // connect_host and connect_to apply: the hop is to the URL's own host and port
    bool          fresh = false; // a new connection, whatever reuse says (a resend)
    bool          retried = false;
    // This hop.
    HttpUrl       url;
    PathBuf       shown;        // the URL with its query struck: logs, the failure's record
    char          key[kKeyMax] = {};
    HttpParseSpec ps;
    HttpConn*     conn = nullptr;
    bool          reused = false;
    PathBuf       head;         // the request's head, to send
    u32           head_at = 0;
    f64           head_sent_t = 0;
    bool          sent_all = false;
    // The body, this hop.
    u8            bkind = HttpBody::None;
    u64           bsize = 0;    // kHttpSizeUnknown: chunked
    u64           bsent = 0;
    bool          bdone = false;
    bool          expect = false, cont = false, cut = false;
    HttpJob*      bjob = nullptr;
    bool          bopen = false;
    bool          btaken = false; // a block of the file's was taken this hop: a resend rewinds
    u8*           bblk = nullptr;
    u32           bblk_len = 0, bblk_at = 0;
    // The response.
    HttpXfer      x;
    u8            smode = SMemory;
    HttpJob*      sjob = nullptr;
    u8*           sblk = nullptr;
    u8*           scratch = nullptr;
    u32           keep = 0;     // SError: what more of the body is kept
    bool          hashing = false;
    Sha256        sha;
    u64           hashed = 0;   // SMemory: the body's bytes hashed so far
    u8            hash[32] = {};
    bool          has_hash = false;
    bool          blocked = false; // the sink had no room: the socket is not read
    // Resume (H13): what a cut left, the range asked for it, and what a cut of this one keeps.
    HttpJob*      pjob = nullptr;  // XProbe's: a probe, or a forget
    bool          probed = false;
    bool          no_range = false; // a 416 said: once more without one
    bool          again = false;    // this response is that 416, read past
    bool          whole = false;    // a 416 and the part is the whole: landed as it is
    bool          resumed = false;
    HttpResume    saved;
    char          range[48] = {};
    Array<HttpHeader> hop_hdrs;     // the caller's and the range's, for the head
    IoStream*     made = nullptr;   // the connection, handed over: the completion's
    bool          parked = false;  // ended, its completion held until the file thread has removed the part
    HttpDone      park{};          // its completion while parked: held here, so parking cannot be refused
    bool          got_byte = false;
    f64           began = 0, wait_from = 0, connected = 0, sent_at = 0, first_at = 0, head_at_t = 0, progress_at = 0;
    f64           rate_from = 0;
    u64           rate_bytes = 0;
    f64           due = -1.0;   // the nearest time a limit of its ends it
    NetConnInfo   info;
};

// A connection handed over and never adopted: closed, as its holder.
void done_drop(HttpDone& d) {
    if (d.bytes.data) d.bytes.free();
    if (d.made) { io_stream_hold_close(d.made); d.made = nullptr; }
}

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
    HttpFiles* files = nullptr;   // its thread starts at the first job
    IoStreamOps ops;              // the shared streams': a poke wakes the guest
    OsMutex    lock;              // inbox, cancels, closes, outbox
    Array<HttpCopy*> inbox;
    Array<Handle>    cancels;
    Array<HttpPoolClose> closes;
    Array<HttpDone>  outbox;
    u32        outbox_count = 0;  // atomic
    u32        stop_req = 0;      // atomic: the main thread asks the guest to let go of everything
    u32        stopped = 0;       // atomic: it has
    OsEvent    stopped_ev;        // set with `stopped`: what http_provider_stop waits on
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
    Array<HttpDone>    collected;
    Array<HttpShared*> shares;    // every request's until its completion is reaped
    u32        out = 0;           // requests begun and not completed
};

struct HttpAttached { IoQueue* q; HttpState* s; };
HttpAttached g_https[8];

HttpState* http_state_of(const IoQueue& q) {
    for (const HttpAttached& a : g_https) if (a.q == &q) return a.s;
    return nullptr;
}

HttpShared* share_of(HttpState& s, Handle h) {
    for (HttpShared* sh : s.shares) if (sh->h == h) return sh;
    return nullptr;
}

template <class T> void http_swap(Array<T>& a, Array<T>& b) { Array<T> t = a; a = b; b = t; }

// The owner's streams given back (Decided 15): before the completion is posted, so the
// owner's next read or write is its own.
void give_back(HttpCopy* c) {
    if (c->lent_body) { io_stream_lend_end(c->lent_body); c->lent_body = nullptr; }
    if (c->lent_sink) { io_stream_lend_end(c->lent_sink); c->lent_sink = nullptr; }
}

void free_copy(HttpCopy* c) {
    if (!c) return;
    give_back(c);
    share_drop_guest(c->sh);
    mem_free(c);
}

// A lent stream's backend moved bytes or room, or the owner closed it: a pass. The queue
// lives as long as any stream of it (io_stream_lend).
void lend_wake(void* q) { net_guest_wake(*(IoQueue*)q); }

void share_poke(void* user, IoStream*) { net_guest_wake(*((HttpState*)user)->q); }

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

// The sink's room and blocks given back: the hop's response is over.
void ex_sink_free(HttpState& s, HttpEx& x) {
    if (x.sblk) { http_job_unblock(s.files, x.sblk); x.sblk = nullptr; }
    if (x.sjob) { http_job_drop(x.sjob); x.sjob = nullptr; }
    if (x.scratch) { mem_free(x.scratch); x.scratch = nullptr; }
    x.x.ext = false;
    x.x.ext_dst = nullptr;
    x.x.ext_cap = x.x.ext_len = 0;
    x.smode = SMemory;
}

void ex_free(HttpState& s, HttpEx* x) {
    if (x->park.bytes.data) x->park.bytes.free();
    if (x->pjob) http_job_drop(x->pjob);
    if (x->made) io_stream_hold_close(x->made);
    x->hop_hdrs.free();
    if (x->conn) pool_drop(s, x->conn);
    ex_sink_free(s, *x);
    if (x->bblk) http_job_unblock(s.files, x->bblk);
    if (x->bjob) http_job_drop(x->bjob);
    http_xfer_free(x->x);
    x->url.free();
    x->head.free();
    x->ch.free();
    x->shown.free();
    share_drop_guest(x->sh);
    x->rq->sh = nullptr;
    free_copy(x->rq);
    mem_free(x);
}

bool job_over(HttpJob* j) {
    HttpJobState st = http_job_state(j, nullptr, nullptr, nullptr, nullptr, nullptr);
    return st == HttpJobState::Done || st == HttpJobState::Failed;
}

void ex_finish(HttpState& s, HttpEx& x, IoStatus status, i32 err, IoBytes bytes) {
    HttpDone d{};
    d.h = x.rq->h;
    d.status = status;
    d.err = err;
    d.bytes = bytes;
    d.made = status == IoStatus::Done ? x.made : nullptr;
    if (d.made) x.made = nullptr;
    if (status != IoStatus::Done && x.sjob && !job_over(x.sjob)) {
        // A download that ends without its file: the completion waits for the part's removal,
        // or (a cut, with a validator to resume by) for it and its record to be kept.
        if (x.conn) pool_drop(s, x.conn);
        if (err == Err::Malformed || err == Err::TooBig || err == Err::HashMismatch) http_job_abort(x.sjob);
        else {
            // What the machine wrote into the block it was filling goes first: a cut keeps
            // every byte that came.
            if (x.sblk && x.x.ext_dst == x.sblk && x.x.ext_len) {
                http_job_put(x.sjob, x.sblk, x.x.ext_len);
                x.sblk = nullptr;
                x.x.ext_dst = nullptr;
                x.x.ext_cap = x.x.ext_len = 0;
            }
            http_job_keep(x.sjob);
        }
        x.park = d;
        x.parked = true;
    } else {
        s.finished.push(d);
    }
    give_back(x.rq);
    // The owner's side of the streams sees the end: a failure as one.
    if (x.sh && status != IoStatus::Done) {
        if (x.sh->chunks) io_stream_fail(x.sh->chunks, err);
        if (x.sh->pieces) io_stream_fail(x.sh->pieces, err);
    }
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
    if (x.ch.hops) format(hops, sizeof hops, " after %u redirect%s", x.ch.hops, x.ch.hops == 1 ? "" : "s");
    KV_INFO("http", "%s %s%s: %s: %s (%s)%s after %.2f s", x.ch.method, x.shown.c_str(), ex_addr_of(x, addr, sizeof addr), http_stage_name(stage), why,
            os_error_name(err), hops, t - x.began);
    u16 code = x.x.head_seen ? x.x.parse.resp.code : 0;
    ex_finish(s, x, IoStatus::Failed, err, http_failure_bytes(x.rq->alloc, stage, code, err, why, x.shown.c_str()));
    return false;
}

HttpStage stage_now(const HttpEx& x) {
    if (x.phase == XOpen) return HttpStage::Send;
    if (x.phase == XFinish) return HttpStage::Sink;
    if (x.phase != XExchange) return HttpStage::Connect;
    if (!x.sent_all) return HttpStage::Send;
    return x.x.head_seen ? HttpStage::Body : HttpStage::Head;
}

void ex_publish(HttpEx& x) {
    HttpShared* sh = x.sh;
    if (!sh) return;
    atomic_store(&sh->stage, (u32)stage_now(x), MO_RELAXED);
    atomic_store(&sh->sent, x.bsent, MO_RELAXED);
    atomic_store(&sh->received, x.x.delivered, MO_RELAXED);
}

// The hop's exchange from its start: nothing sent, nothing read, waiting for a connection.
void ex_hop_reset(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    ex_sink_free(s, x);
    http_xfer_free(x.x);
    http_xfer_init(x.x, x.ps, r.alloc, r.sink.kind == HttpSink::File ? 0 : r.sink.max_bytes);
    x.x.follow = r.redirects ? (u8)(kHttpFollow301 | kHttpFollow302 | kHttpFollow303 | kHttpFollow307 | kHttpFollow308) : 0;
    x.x.pick = true;
    x.head_at = 0;
    x.sent_all = x.got_byte = x.reused = x.blocked = false;
    x.bsent = 0;
    x.bdone = x.bkind == HttpBody::None;
    x.cont = x.cut = false;
    if (x.bblk) { http_job_unblock(s.files, x.bblk); x.bblk = nullptr; }
    if (x.bjob && x.btaken) http_job_rewind(x.bjob);
    x.btaken = false;
    x.hashing = x.has_hash = false;
    x.hashed = 0;
    x.connected = x.sent_at = x.first_at = x.head_at_t = x.progress_at = x.rate_from = x.head_sent_t = 0.0;
    x.rate_bytes = 0;
    x.info = NetConnInfo{};
    x.wait_from = t;
    x.phase = XWait;
}

bool has_header(const HttpEx& x, const char* name) {
    for (const HttpHeader& h : x.ch.hdrs) if (http_ieq(h.name, name)) return true;
    return false;
}

// The hop's head written and its key made, the body's size known. False when it ended (failed).
bool ex_hop_head(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    const char* why = nullptr;
    switch (x.bkind) {
    case HttpBody::Memory:
    case HttpBody::Lent: x.bsize = r.body.len; break;
    case HttpBody::File: break; // at open
    case HttpBody::Pieces: x.bsize = r.body_size; break;
    case HttpBody::Conn: x.bsize = kHttpSizeUnknown; break;
    default: x.bsize = 0; break;
    }
    bool ranged = has_header(x, "Range");
    // A part to resume: the rest asked for, if it is still what the part is of (If-Range).
    x.hop_hdrs.clear();
    for (const HttpHeader& hh : x.ch.hdrs) x.hop_hdrs.push(hh);
    if (x.saved.have && !x.no_range) {
        format(x.range, sizeof x.range, "bytes=%llu-", (unsigned long long)x.saved.have);
        x.hop_hdrs.push(HttpHeader{"Range", x.range, false});
        x.hop_hdrs.push(HttpHeader{"If-Range", x.saved.validator, false});
        ranged = true;
    }
    HttpHeadSpec h;
    h.method = x.ch.method;
    h.url = &x.url;
    h.target = x.ch.hops ? nullptr : r.target;
    h.headers = Span<const HttpHeader>(x.hop_hdrs.data, x.hop_hdrs.len);
    h.flags = r.flags;
    h.version = r.version;
    h.close = r.reuse == HttpReuse::Close;
    h.upgrade = r.upgrade;
    h.body = x.bkind == HttpBody::None ? HttpBodyKind::None : x.bsize == kHttpSizeUnknown ? HttpBodyKind::Chunked : HttpBodyKind::Length;
    h.body_size = x.bsize;
    x.expect = x.bkind != HttpBody::None && r.version == HttpVersion::V11 &&
               (r.expect == HttpExpect::Always || (r.expect == HttpExpect::Auto && x.bsize != kHttpSizeUnknown && x.bsize > kHttpExpectAuto));
    h.expect = x.expect;
    // A hash, a range and a file are of the bytes as they are: no coding asked (Decided 4).
    h.accept_encoding = !(r.flags & (kHttpNoDecode | kHttpBare)) && !r.has_sha && !ranged && r.sink.kind != HttpSink::File;
    h.user_agent = s.ua;
    x.head.clear();
    if (!http_write_head(h, x.head, &why)) return ex_fail(s, x, x.ch.hops ? HttpStage::Redirect : HttpStage::Url, x.ch.hops ? (i32)Err::HttpRedirect : (i32)Err::Invalid, why, t);
    x.ps = HttpParseSpec{};
    x.ps.head_method = http_ieq(x.ch.method, "HEAD");
    x.ps.connect_method = http_ieq(x.ch.method, "CONNECT");
    x.ps.upgrade = r.upgrade;
    x.ps.decode = !(r.flags & kHttpNoDecode);
    x.ps.coded_refused = ranged;
    x.ps.end_settled = (r.flags & kHttpLenientEnd) != 0 || r.has_sha;
    x.ps.lenient_lines = (r.flags & kHttpLenientLines) != 0;
    x.ps.caps = &r.caps;
    // The pool's key: two requests share a connection only when all of it is equal.
    char to[kNetAddrText] = "";
    if (x.direct && r.connect_to.family != NetFamily::None) net_addr_format(r.connect_to, to, sizeof to);
    format(x.key, sizeof x.key, "%s://%s:%u|%016llx|%s|%s|%u", x.url.tls() ? "https" : "http", x.url.host, (unsigned)x.url.port,
           (unsigned long long)(x.url.tls() ? r.tls_hash : 0), x.direct && r.connect_host ? r.connect_host : "", to,
           (unsigned)(x.direct ? r.connect_port : 0));
    ex_hop_reset(s, x, t);
    return true;
}

// The hop's URL parsed; then its head, or (a file body not yet open) the wait for its size.
bool ex_hop_start(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    const char* why = nullptr;
    if (!http_chain_url(x.ch, &x.url, &why)) {
        x.shown.set(x.ch.url_text.c_str()); // not a URL: as given, so the log says what it was
        return ex_fail(s, x, x.ch.hops ? HttpStage::Redirect : HttpStage::Url, x.ch.hops ? (i32)Err::HttpRedirect : (i32)Err::Invalid, why, t);
    }
    http_url_format(x.url, x.shown, false);
    x.direct = http_chain_direct(x.ch, x.url);
    x.bkind = x.ch.body ? r.body_kind : HttpBody::None;
    if (x.bkind == HttpBody::File && !x.bopen) {
        if (!x.bjob) x.bjob = http_job_body(s.files, r.body_path);
        if (!x.bjob) return ex_fail(s, x, HttpStage::Send, Err::NoMemory, "no file job: no memory, or no file thread (logged)", t);
        x.phase = XOpen;
        return true;
    }
    return ex_hop_head(s, x, t);
}

// A connection for the exchange: an idle one of the pool's, or a new one. 1 it has one, 0
// it waits, -1 it ended (failed).
i32 ex_acquire(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    if (r.reuse == HttpReuse::Pool && !x.fresh) {
        for (HttpConn* c : s.conns) {
            if (c->ex || !c->up || strcmp(c->key, x.key) || (net_addr_classes(c->info.peer) & x.ch.deny)) continue;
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
    c.deny = x.ch.deny;
    NetTls tls;
    if (x.url.tls()) {
        if (r.has_tls) tls = r.tls;
        // Somewhere else than the URL's host: the name checked is still the URL's.
        if (!tls.server_name && x.direct && (r.connect_host || r.connect_to.family != NetFamily::None) && !x.url.host_addr) tls.server_name = x.url.host;
        c.tls = &tls;
    }
    // The record first: refused after the connect, there would be a connection to undo.
    HttpConn* pc = mem_push<HttpConn>();
    if (!pc) { ex_fail(s, x, HttpStage::Connect, Err::NoMemory, "no memory for the connection", t); return -1; }
    NetGuestConn* gc = net_guest_connect(*s.q, s.guest, c);
    if (!gc) {
        mem_free(pc);
        ex_fail(s, x, HttpStage::Connect, Err::Invalid, "the connect could not be asked", t);
        return -1;
    }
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
    if (x.bkind != HttpBody::None && body_once((HttpBody::Kind)x.bkind)) return false; // what was sent of it is gone
    switch (x.rq->resend) {
    case HttpResend::Never: return false;
    case HttpResend::Always: return true;
    case HttpResend::Safe: break;
    }
    return http_safe_method(x.ch.method);
}

// A reused connection failed before a byte of response: sent once more, on a new one.
bool ex_resend(HttpState& s, HttpEx& x, f64 t) {
    KV_TRACE("http", "%s %s: the reused connection ended before a response: sent again on a new one", x.ch.method, x.shown.c_str());
    ex_release(s, x, false, t);
    x.retried = x.fresh = true;
    ex_hop_reset(s, x, t);
    return true;
}

// A 3xx with a Location, its body drained (or not, past drain_bytes: `reusable` false).
// The next hop begun, or the request failed: false when it ended.
bool ex_follow(HttpState& s, HttpEx& x, f64 t, bool reusable) {
    HttpCopy& r = *x.rq;
    HttpChainRules rules;
    rules.redirects = r.redirects;
    rules.flags = r.flags;
    rules.has_tls = r.has_tls;
    rules.body_once = body_once(r.body_kind);
    rules.url_bytes = r.caps.url_bytes;
    const char* why = nullptr;
    bool ok = http_chain_follow(x.ch, x.x.parse, x.url, x.info.peer, rules, &why);
    ex_release(s, x, reusable, t);
    if (!ok) return ex_fail(s, x, HttpStage::Redirect, Err::HttpRedirect, why, t);
    return ex_hop_start(s, x, t);
}

// ---- the sink ------------------------------------------------------------------------------

// The final head is in: published for http_head, and the sink chosen. False when it ended.
bool ex_pick(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    const HttpParse& p = x.x.parse;
    if (x.sh && !atomic_load(&x.sh->head_ready, MO_RELAXED)) { // once: the main thread may be reading it
        LocalPath full;
        http_url_format(x.url, full, true);
        x.sh->head = http_head_bytes(p, full.c_str(), mem_general());
        if (p.resp.framing == HttpFraming::Length && !p.coding) {
            atomic_store(&x.sh->length, p.remaining, MO_RELAXED);
            atomic_store(&x.sh->length_known, 1u, MO_RELAXED);
        }
        atomic_store(&x.sh->head_ready, x.sh->head.data ? 1u : 0u, MO_RELEASE);
    }
    bool ok2 = p.resp.code >= 200 && p.resp.code < 300;
    switch (r.sink.kind) {
    case HttpSink::Memory: x.smode = SMemory; break;
    case HttpSink::File: x.smode = ok2 ? SFile : SError; break;
    case HttpSink::Chunks: x.smode = SStream; break;
    case HttpSink::Conn: x.smode = SConn; break;
    case HttpSink::Discard: x.smode = SDiscard; break;
    }
    if (x.smode == SError) {
        // Not 2xx: the file is never touched. What is kept comes back in the completion's bytes.
        x.keep = (r.flags & kHttpNoErrorBody) ? 0 : r.caps.error_body;
        if (r.sink.max_bytes) http_parse_set_max(x.x.parse, 0); // the error body's keep is its own cap
    }
    if (r.sink.kind == HttpSink::File) {
        // What the answer means for the part (resume's table, H13).
        HttpResume asked = x.no_range ? HttpResume{} : x.saved;
        const char* why = "";
        HttpResumeAct act = http_resume_act(p, asked, &why);
        if (act == HttpResumeAct::Bad) {
            if (asked.have) x.sjob = http_job_forget(s.files, r.sink.path); // the completion waits for it
            return ex_fail(s, x, HttpStage::Head, Err::Malformed, why, t);
        }
        if (act == HttpResumeAct::Again) { // read past, then once more without a range
            x.again = true;
            x.smode = SDiscard;
        } else if (act != HttpResumeAct::Leave) {
            u64 from = act == HttpResumeAct::Fresh ? 0 : asked.have;
            char validator[kHttpValidatorMax] = "";
            u64 total = 0;
            if (r.sink.resume) {
                if (from) { format(validator, sizeof validator, "%s", asked.validator); total = asked.total ? asked.total : http_resume_total(p); }
                else if (http_resume_validator(p, validator, sizeof validator)) total = http_resume_total(p);
            }
            if (act == HttpResumeAct::Whole) {
                x.whole = true;
                x.smode = SDiscard; // the 416's own body is not the file's
            } else {
                x.smode = SFile;
                if (r.sink.max_bytes) http_parse_set_max(x.x.parse, r.sink.max_bytes > from ? r.sink.max_bytes - from : 1);
            }
            x.resumed = from != 0;
            x.sjob = http_job_sink(s.files, r.sink.path, r.sink.sync, r.has_sha ? r.sha : nullptr, from, r.url, validator, total);
            if (!x.sjob) return ex_fail(s, x, HttpStage::Sink, Err::NoMemory, "no file job: no memory, or no file thread (logged)", t);
        }
    }
    x.x.ext = x.smode != SMemory;
    x.hashing = r.has_sha && ok2 && x.smode != SFile && x.smode != SError && r.sink.kind != HttpSink::File;
    if (x.hashing) { x.sha.init(); x.hashed = 0; }
    return true;
}

// What the machine wrote into the exchange's room, taken. `last`: the body is whole.
void ex_harvest(HttpEx& x, bool last) {
    HttpXfer& t = x.x;
    if (!t.ext) {
        if (x.hashing && t.len > x.hashed) { x.sha.update(t.body + x.hashed, (usize)(t.len - x.hashed)); x.hashed = t.len; }
        return;
    }
    if (!t.ext_dst) return;
    u32 n = t.ext_len;
    if (x.hashing && n) x.sha.update(t.ext_dst, n);
    switch (x.smode) {
    case SStream:
        io_stream_in_commit(x.sh->chunks, n);
        t.ext_dst = nullptr;
        t.ext_cap = t.ext_len = 0;
        break;
    case SConn:
        // Never refused: no more than the room it had (ex_room). A stream that failed
        // meanwhile refuses it, and the exchange's step sees the failure.
        if (n) io_stream_hold_write(x.rq->lent_sink, t.ext_dst, n);
        t.ext_dst = nullptr;
        t.ext_cap = t.ext_len = 0;
        break;
    case SFile:
        if (n == t.ext_cap || last) {
            http_job_put(x.sjob, x.sblk, n);
            x.sblk = nullptr;
            t.ext_dst = nullptr;
            t.ext_cap = t.ext_len = 0;
        }
        break;
    case SError: {
        u32 k = n < x.keep ? n : x.keep;
        if (k && http_xfer_append(t, t.ext_dst, k)) x.keep -= k;
        else x.keep = 0;
        t.ext_len = 0;
        break;
    }
    default: t.ext_len = 0; break;
    }
}

// Room for the machine to write into; false when there is none now (the sink is behind).
bool ex_room(HttpState& s, HttpEx& x) {
    HttpXfer& t = x.x;
    if (t.ext_dst && t.ext_len < t.ext_cap) return true;
    switch (x.smode) {
    case SStream: {
        u8* d = nullptr;
        io_stream_tend(x.sh->chunks);
        u32 n = io_stream_in_span(x.sh->chunks, &d);
        if (!n) {
            if (io_stream_in_full(x.sh->chunks)) return false; // the owner's read pokes
            n = io_stream_in_span(x.sh->chunks, &d);
            if (!n) return false;
        }
        t.ext_dst = d;
        t.ext_cap = n;
        t.ext_len = 0;
        return true;
    }
    case SFile:
        if (!x.sblk) x.sblk = http_job_block(s.files);
        if (!x.sblk) return false; // the file thread gives one back, and wakes the guest
        t.ext_dst = x.sblk;
        t.ext_cap = kHttpBlock;
        t.ext_len = 0;
        return true;
    case SConn: {
        // The scratch, no bigger than the stream's room: its backend's sending makes more,
        // and wakes the guest (io_stream_lend).
        u32 room = io_stream_hold_room(x.rq->lent_sink);
        if (!room) return false;
        if (!x.scratch) x.scratch = (u8*)mem_alloc(kScratch);
        if (!x.scratch) return false;
        t.ext_dst = x.scratch;
        t.ext_cap = room < kScratch ? room : kScratch;
        t.ext_len = 0;
        return true;
    }
    case SDiscard:
    case SError:
        if (!x.scratch) x.scratch = (u8*)mem_alloc(kScratch);
        if (!x.scratch) return false;
        t.ext_dst = x.scratch;
        t.ext_cap = kScratch;
        t.ext_len = 0;
        return true;
    default: return true;
    }
}

// The machine fed: as http_xfer_feed, the head's choice and the room handled here. 3: the
// sink has no room now, and what is not consumed waits.
i32 ex_feed(HttpState& s, HttpEx& x, const u8* d, u32 n, HttpEnd end, u32* consumed, f64 t) {
    *consumed = 0;
    for (;;) {
        u32 c = 0;
        i32 got = http_xfer_feed(x.x, d, n, end, &c);
        d += c;
        n -= c;
        *consumed += c;
        if (got == 2) { if (!ex_pick(s, x, t)) return -2; continue; }
        if (got == 3) {
            ex_harvest(x, false);
            if (!ex_room(s, x)) { x.blocked = true; return 3; }
            continue;
        }
        if (got >= 0) ex_harvest(x, got == 1);
        x.blocked = false;
        return got;
    }
}

// ---- sending -------------------------------------------------------------------------------

// The body's next piece onto the connection: 1 something was sent, 0 nothing now, -1 it
// ended (failed).
i32 ex_send_body(HttpState& s, HttpEx& x, f64 t, u32 room) {
    HttpCopy& r = *x.rq;
    NetGuestConn* gc = x.conn->gc;
    switch (x.bkind) {
    case HttpBody::Memory:
    case HttpBody::Lent: {
        u64 left = x.bsize - x.bsent;
        u32 n = left < room ? (u32)left : room;
        if (!n || !net_guest_write(gc, r.body.data + x.bsent, n)) return 0;
        x.bsent += n;
        x.bdone = x.bsent == x.bsize;
        return 1;
    }
    case HttpBody::File: {
        if (!x.bblk) {
            if (x.bsent == x.bsize) {
                i32 err = 0;
                HttpStage st = HttpStage::None;
                const char* why = "";
                HttpJobState js = http_job_state(x.bjob, nullptr, nullptr, &err, &st, &why);
                if (js == HttpJobState::Failed) return ex_fail(s, x, st, err, why, t) ? 0 : -1;
                if (js != HttpJobState::Done) return 0; // checked not to have grown, then done
                x.bdone = true;
                return 1;
            }
            x.bblk_len = http_job_next(x.bjob, &x.bblk);
            x.bblk_at = 0;
            if (!x.bblk) {
                i32 err = 0;
                HttpStage st = HttpStage::None;
                const char* why = "";
                if (http_job_state(x.bjob, nullptr, nullptr, &err, &st, &why) == HttpJobState::Failed) return ex_fail(s, x, st, err, why, t) ? 0 : -1;
                return 0; // the file thread reads ahead, and wakes the guest
            }
            x.btaken = true;
        }
        u32 left = x.bblk_len - x.bblk_at;
        u32 n = left < room ? left : room;
        if (!n || !net_guest_write(gc, x.bblk + x.bblk_at, n)) return 0;
        x.bblk_at += n;
        x.bsent += n;
        if (x.bblk_at == x.bblk_len) { http_job_unblock(s.files, x.bblk); x.bblk = nullptr; }
        return 1;
    }
    case HttpBody::Conn: {
        // The owner's stream, lent: read as its holder would, a chunk a run.
        IoStream* ls = x.rq->lent_body;
        const u8* d = nullptr;
        u32 n = io_stream_hold_peek(ls, &d);
        if (!n) {
            u8 none;
            if (io_stream_hold_read(ls, &none, 0) >= 0) return 0; // more to come: its backend wakes the guest
            if (i32 e = io_stream_hold_error(ls)) return ex_fail(s, x, HttpStage::Send, e, "the body's stream failed", t) ? 0 : -1;
            if (room < 5 || !net_guest_write(gc, "0\r\n\r\n", 5)) return 0;
            x.bdone = true;
            return 1;
        }
        if (room < 32) return 0;
        u32 k = room - 26 < n ? room - 26 : n;
        char line[24];
        u32 ln = http_chunk_line(k, line);
        if (!net_guest_write(gc, line, ln)) return 0;
        net_guest_write(gc, d, k); // within the room asked: never refused
        net_guest_write(gc, "\r\n", 2);
        io_stream_hold_take(ls, k);
        x.bsent += k;
        return 1;
    }
    case HttpBody::Pieces: {
        IoStream* ps = x.sh->pieces;
        io_stream_tend(ps);
        bool shut = (io_stream_holder(ps) & (kIoStreamShut | kIoStreamClosed)) != 0; // before the peek: what came before it is all there
        const u8* d = nullptr;
        u32 n = io_stream_out_peek(ps, &d);
        if (x.bsize != kHttpSizeUnknown) {
            if (x.bsent + n > x.bsize) return ex_fail(s, x, HttpStage::Send, Err::Invalid, "more of the body than its size said", t) ? 0 : -1;
            if (!n) {
                if (x.bsent == x.bsize) { x.bdone = true; return 1; }
                if (shut) return ex_fail(s, x, HttpStage::Send, Err::Invalid, "the body ended short of its size", t) ? 0 : -1;
                if (!io_stream_out_idle(ps)) net_guest_wake(*s.q); // came meanwhile
                return 0;
            }
            u32 k = n < room ? n : room;
            if (!k || !net_guest_write(gc, d, k)) return 0;
            io_stream_out_consume(ps, k);
            x.bsent += k;
            return 1;
        }
        // Chunked: a chunk a piece, then the last chunk once the owner has ended it.
        if (!n) {
            if (!shut) {
                if (!io_stream_out_idle(ps)) net_guest_wake(*s.q);
                return 0;
            }
            if (room < 5 || !net_guest_write(gc, "0\r\n\r\n", 5)) return 0;
            x.bdone = true;
            return 1;
        }
        if (room < 32) return 0;
        u32 k = room - 26 < n ? room - 26 : n;
        char line[24];
        u32 ln = http_chunk_line(k, line);
        if (!net_guest_write(gc, line, ln)) return 0;
        net_guest_write(gc, d, k); // within the room asked: never refused
        net_guest_write(gc, "\r\n", 2);
        io_stream_out_consume(ps, k);
        x.bsent += k;
        return 1;
    }
    default:
        x.bdone = true;
        return 1;
    }
}

// What fits sent: the head, then (after the 100, with Expect) the body. False when it ended.
bool ex_send(HttpState& s, HttpEx& x, f64 t, u32* wrote) {
    NetGuestConn* gc = x.conn->gc;
    while (!x.sent_all) {
        u32 room = net_guest_room(gc);
        if (x.head_at < x.head.len()) {
            u32 left = x.head.len() - x.head_at;
            u32 n = left < room ? left : room;
            if (!n || !net_guest_write(gc, x.head.c_str() + x.head_at, n)) break;
            x.head_at += n;
            *wrote += n;
            if (x.head_at == x.head.len()) x.head_sent_t = t;
            continue;
        }
        if (x.bdone) { x.sent_all = true; x.sent_at = t; break; }
        if (x.x.head_seen) { // a final answer before the body was all sent: the body stops, and the connection goes after
            x.cut = true;
            x.sent_all = true;
            x.sent_at = t;
            break;
        }
        if (x.expect && !x.cont) {
            if (x.x.parse.interim || t - x.head_sent_t >= kHttpExpectWait) x.cont = true;
            else break;
        }
        u64 before = x.bsent;
        i32 got = ex_send_body(s, x, t, room);
        if (got < 0) return false;
        *wrote += (u32)(x.bsent - before);
        if (!got) break;
    }
    return true;
}

// ---- the end of one exchange ----------------------------------------------------------------

// The response whole, its sink done: the completion. False (it ended).
bool ex_complete(HttpState& s, HttpEx& x, f64 t) {
    HttpTook tk;
    if (!x.reused) { // a reused connection's were an earlier exchange's
        tk.lookup = x.info.lookup_seconds;
        tk.connect = x.info.connect_seconds;
        tk.handshake = x.info.handshake_seconds;
    }
    tk.first_byte = x.got_byte ? x.first_at - (x.sent_at > 0.0 ? x.sent_at : x.connected) : 0.0;
    tk.total = t - x.began;
    LocalPath full;
    http_url_format(x.url, full, true);
    x.x.parse.resp.reused = x.reused;
    x.x.parse.resp.redirects = (u8)x.ch.hops;
    if (x.has_hash) memcpy(x.x.parse.resp.sha256, x.hash, 32);
    if (x.sjob && (x.smode == SFile || x.whole)) {
        u64 landed = 0;
        http_job_state(x.sjob, &landed, nullptr, nullptr, nullptr, nullptr);
        x.x.delivered = landed; // a File sink's body_bytes: the file's size, a resumed one's whole
        x.x.parse.resp.resumed = x.resumed;
    }
    IoBytes b = http_xfer_result(x.x, full.c_str(), &x.info, tk);
    if (!b.data) return ex_fail(s, x, HttpStage::Sink, Err::NoMemory, "no memory for the response", t);
    KV_TRACE("http", "%s %s: %u, %llu bytes in %.3f s%s", x.ch.method, x.shown.c_str(), (unsigned)x.x.parse.resp.code,
             (unsigned long long)x.x.delivered, t - x.began, x.reused ? " (reused)" : "");
    if (x.sh && x.sh->chunks) io_stream_end(x.sh->chunks);
    if (x.rq->lent_sink && x.rq->sink.shut_after) io_stream_hold_shut(x.rq->lent_sink);
    ex_finish(s, x, IoStatus::Done, 0, b);
    return false;
}

// The machine says the response is whole. False when it ended.
bool ex_whole(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    if (x.x.parse.upgraded || x.x.parse.tunnel) {
        // A 101 to the upgrade asked, or a CONNECT's 2xx (H19): the connection is the
        // owner's from now on, an ordinary one, what came after the head still in it.
        HttpConn* c = x.conn;
        x.conn = nullptr;
        c->ex = nullptr;
        for (u32 i = 0; i < s.conns.len; ++i) {
            if (s.conns[i] != c) continue;
            s.conns[i] = s.conns.last();
            s.conns.pop();
            break;
        }
        x.made = net_guest_hand_over(c->gc);
        mem_free(c);
        if (!x.made) return ex_fail(s, x, HttpStage::Head, Err::Reset, "the connection ended as it was handed over", t);
        return ex_complete(s, x, t);
    }
    NetGuestConn* gc = x.conn->gc;
    bool reusable = x.sent_all && !x.cut && r.reuse != HttpReuse::Close && http_parse_reusable(x.x.parse);
    if (reusable) {
        const u8* d = nullptr;
        if (net_guest_peek(gc, &d)) { http_parse_extra(x.x.parse); reusable = false; } // bytes after the response: not its own
    }
    if (x.x.draining) return ex_follow(s, x, t, reusable);
    ex_release(s, x, reusable, t);
    if (x.again) {
        // A 416 for a part that is not the whole: forgotten, then the request once more
        // without a range.
        KV_TRACE("http", "%s %s: 416 for the part's %llu bytes: started over", x.ch.method, x.shown.c_str(), (unsigned long long)x.saved.have);
        x.again = false;
        x.no_range = true;
        x.saved = HttpResume{};
        ex_sink_free(s, x);
        x.pjob = http_job_forget(s.files, r.sink.path);
        if (!x.pjob) return ex_fail(s, x, HttpStage::Sink, Err::NoMemory, "no file job: no memory, or no file thread (logged)", t);
        x.phase = XProbe;
        return true;
    }
    if (x.smode == SFile || x.whole) {
        if (x.sblk) { http_job_unblock(s.files, x.sblk); x.sblk = nullptr; x.x.ext_dst = nullptr; }
        http_job_finish(x.sjob);
        x.phase = XFinish;
        x.due = r.times.total > 0.0 ? x.began + r.times.total : -1.0;
        return true;
    }
    if (x.hashing) {
        x.sha.finish(x.hash);
        x.has_hash = true;
        x.hashing = false;
        if (memcmp(x.hash, r.sha, 32) != 0) return ex_fail(s, x, HttpStage::Hash, Err::HashMismatch, "the body does not match its hash", t);
    }
    return ex_complete(s, x, t);
}

// One exchange moved on. False when it ended.
bool ex_step(HttpState& s, HttpEx& x, f64 t) {
    HttpCopy& r = *x.rq;
    const HttpTimes& tm = r.times;
    // The owner closed a stream it lent: cancelled, as a splice is.
    if ((r.lent_body && (io_stream_holder(r.lent_body) & kIoStreamClosed)) || (r.lent_sink && (io_stream_holder(r.lent_sink) & kIoStreamClosed))) {
        KV_TRACE("http", "%s %s: cancelled, its %s's stream closed", x.ch.method, x.shown.c_str(), r.lent_body ? "body" : "sink");
        ex_finish(s, x, IoStatus::Cancelled, Err::Cancelled, IoBytes{});
        return false;
    }
    if (x.phase == XStart && !x.probed) {
        // A download that may resume: what a cut left looked for first, on the file thread.
        x.probed = true;
        if (r.sink.kind == HttpSink::File && r.sink.resume && !has_header(x, "Range")) {
            x.pjob = http_job_probe(s.files, r.sink.path, r.url);
            if (!x.pjob) return ex_fail(s, x, HttpStage::Sink, Err::NoMemory, "no file job: no memory, or no file thread (logged)", t);
            x.phase = XProbe;
        }
    }
    if (x.phase == XProbe) {
        if (http_job_state(x.pjob, nullptr, nullptr, nullptr, nullptr, nullptr) != HttpJobState::Done) {
            if (tm.total > 0.0 && t - x.began >= tm.total) return ex_fail(s, x, HttpStage::Sink, Err::TimedOut, "past the request's total time", t);
            x.due = tm.total > 0.0 ? x.began + tm.total : -1.0;
            return true; // the file thread wakes the guest
        }
        if (!x.no_range) x.saved = http_job_resume(x.pjob);
        if (x.saved.have) KV_TRACE("http", "%s: resuming from %llu bytes", r.url, (unsigned long long)x.saved.have);
        http_job_drop(x.pjob);
        x.pjob = nullptr;
        x.phase = XStart;
    }
    if (x.phase == XStart && !ex_hop_start(s, x, t)) return false;
    if (x.phase == XOpen) {
        i32 err = 0;
        HttpStage st = HttpStage::None;
        const char* why = "";
        u64 size = 0;
        HttpJobState js = http_job_state(x.bjob, &size, nullptr, &err, &st, &why);
        if (js == HttpJobState::Failed) return ex_fail(s, x, st, err, why, t);
        if (js == HttpJobState::Pending) {
            if (tm.total > 0.0 && t - x.began >= tm.total) return ex_fail(s, x, HttpStage::Send, Err::TimedOut, "past the request's total time", t);
            x.due = tm.total > 0.0 ? x.began + tm.total : -1.0;
            return true;
        }
        x.bopen = true;
        x.bsize = size;
        if (!ex_hop_head(s, x, t)) return false;
        x.bsize = size; // ex_hop_head's switch leaves a file's alone
    }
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
            if (err == Err::Denied && x.ch.hops) return ex_fail(s, x, HttpStage::Redirect, err, "a redirect from a public address to a private or loopback one", t);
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
    if (x.phase == XFinish) {
        i32 err = 0;
        HttpStage st = HttpStage::None;
        const char* why = "";
        HttpJobState js = http_job_state(x.sjob, nullptr, x.hash, &err, &st, &why);
        if (js == HttpJobState::Failed) return ex_fail(s, x, st, err, why, t);
        if (js == HttpJobState::Done) { x.has_hash = true; return ex_complete(s, x, t); }
        if (tm.total > 0.0 && t - x.began >= tm.total) return ex_fail(s, x, HttpStage::Sink, Err::TimedOut, "past the request's total time", t);
        return true;
    }
    NetGuestConn* gc = x.conn->gc;
    // A sink that failed on its own (a full disk, a Conn sink's stream gone).
    if (x.sjob) {
        i32 err = 0;
        HttpStage st = HttpStage::None;
        const char* why = "";
        if (http_job_state(x.sjob, nullptr, nullptr, &err, &st, &why) == HttpJobState::Failed) return ex_fail(s, x, st, err, why, t);
    }
    if (IoStream* ls = x.rq->lent_sink) {
        if (i32 e = io_stream_hold_error(ls)) return ex_fail(s, x, HttpStage::Sink, e, "the sink's stream failed", t);
        if (io_stream_holder(ls) & kIoStreamShut) return ex_fail(s, x, HttpStage::Sink, Err::Pipe, "the sink's stream was shut", t);
    }
    // Send what fits.
    u32 wrote = 0;
    if (!ex_send(s, x, t, &wrote)) return false;
    // Read what came, through the machine.
    u64 took = 0;
    i32 got = 0;
    bool drained_over = false;
    bool keep_over = false;
    if (x.blocked && ex_room(s, x)) x.blocked = false;
    while (!x.blocked) {
        const u8* d = nullptr;
        u32 n = net_guest_peek(gc, &d);
        if (!n) break;
        if (!x.got_byte) { x.got_byte = true; x.first_at = t; }
        bool had_head = x.x.head_seen;
        u32 cons = 0;
        got = ex_feed(s, x, d, n, HttpEnd::No, &cons, t);
        if (got == -2) return false; // ended in the head's pick: the exchange and its connection are gone
        net_guest_take(gc, cons);
        took += cons;
        if (cons) x.progress_at = t;
        if (!had_head && x.x.head_seen) { x.head_at_t = t; x.rate_from = t; x.rate_bytes = 0; }
        if (got == 3) { got = 0; break; }
        if (got) break;
        if (x.x.draining && x.x.dropped + x.x.len > r.caps.drain_bytes) { drained_over = true; break; }
        if (x.smode == SError && !x.keep && x.x.delivered > r.caps.error_body) { keep_over = true; break; }
        if (took >= kPassBudget) { net_guest_wake(*s.q); break; } // the rest in the next pass, at once
    }
    if (drained_over) return ex_follow(s, x, t, false); // past drain_bytes: the connection is not worth the rest
    if (keep_over) { // an error body past what is kept: the answer is had, the connection is not worth the rest
        x.cut = true;
        ex_release(s, x, false, t);
        return ex_complete(s, x, t);
    }
    if (x.blocked) x.progress_at = t; // the sink is behind, not the server
    if (!got && !x.blocked && took < kPassBudget && net_guest_read(gc, nullptr, 0) < 0) {
        // The far end's end, or the connection's failure.
        i32 e = net_guest_error(gc);
        if (ex_can_resend(x)) return ex_resend(s, x, t);
        if (e && e != Err::TlsTruncated) return ex_fail(s, x, stage_now(x), e, x.got_byte ? "the connection failed" : "the connection failed before a response", t);
        u32 cons = 0;
        got = ex_feed(s, x, nullptr, 0, e ? HttpEnd::Unclean : HttpEnd::Clean, &cons, t);
        if (got == -2) return false;
        if (got == 3) { got = 0; x.progress_at = t; } // the rest once the sink has room
        else if (!got) return ex_fail(s, x, stage_now(x), Err::HttpTruncated, "the connection ended", t);
    }
    if (got > 0) return ex_whole(s, x, t);
    if (got < 0) return ex_fail(s, x, x.x.stage, x.x.err, x.x.why, t);
    // A 100 may have come: the body goes in this pass.
    if (!x.sent_all && !ex_send(s, x, t, &wrote)) return false;
    if (wrote) x.progress_at = t;
    // The limits, and when the nearest comes.
    x.due = -1.0;
    auto limit = [&](f64 from, f64 seconds, HttpStage stage, const char* why) {
        if (seconds <= 0.0) return false;
        if (t - from >= seconds) { ex_fail(s, x, stage, Err::TimedOut, why, t); return true; }
        if (x.due < 0.0 || from + seconds < x.due) x.due = from + seconds;
        return false;
    };
    if (limit(x.began, tm.total, stage_now(x), "past the request's total time")) return false;
    if (x.expect && !x.cont && x.head_at == x.head.len()) {
        f64 go = x.head_sent_t + kHttpExpectWait;
        if (x.due < 0.0 || go < x.due) x.due = go;
    }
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
        HttpEx* x = s.live[i];
        if (!x->ended) { ++i; continue; }
        if (x->parked) {
            if (!job_over(x->sjob)) { ++i; continue; } // the file thread wakes the guest when it is
            s.finished.push(x->park);
            x->park = HttpDone{};
            x->parked = false;
        }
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
            os_event_set(&s.stopped_ev);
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
        HttpEx* x = mem_push<HttpEx>();
        if (!x) { // the request fails as any exchange that ends early: its completion, its streams told
            KV_ERROR("http", "%s: no memory for the exchange", c->url);
            if (c->sh && c->sh->chunks) io_stream_fail(c->sh->chunks, Err::NoMemory);
            if (c->sh && c->sh->pieces) io_stream_fail(c->sh->pieces, Err::NoMemory);
            HttpDone d{};
            d.h = c->h;
            d.status = IoStatus::Failed;
            d.err = Err::NoMemory;
            s.finished.push(d);
            free_copy(c);
            continue;
        }
        x->rq = c;
        x->sh = c->sh;
        x->began = t;
        x->seq = ++s.seq;
        x->ch.method = c->method;
        x->ch.body = c->body_kind != HttpBody::None;
        for (u32 i = 0; i < c->nheaders; ++i) x->ch.hdrs.push(c->headers[i]);
        x->ch.url_text.set(c->url);
        s.live.push(x);
    }
    s.taken.clear();
    for (Handle h : s.cancels_taken) {
        for (HttpEx* x : s.live) {
            if (x->rq->h != h || x->ended) continue; // a parked one is ending already
            ex_finish(s, *x, IoStatus::Cancelled, Err::Cancelled, IoBytes{});
            x->ended = true; // its connection, mid-exchange, is closed with it
            break;
        }
    }
    s.cancels_taken.clear();
    http_sweep(s);
    pool_upkeep(s, t);
    for (HttpEx* x : s.live) {
        if (x->ended) continue; // parked
        if (!ex_step(s, *x, t)) x->ended = true;
        else ex_publish(*x);
    }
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
        if (!x->ended) ex_publish(*x);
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
        if (d.made) {
            // The connection handed over: the owner's stream, as net_connect's would be.
            HttpShared* sh = share_of(s, d.h);
            c.made = io_stream_adopt(q, d.made, sh ? sh->owner : nullptr);
            if (c.made.is_null()) io_stream_hold_close(d.made);
            else io_stream_unhold(d.made);
            d.made = nullptr;
        }
        if (io_provider_complete(q, c)) { if (s.out) --s.out; }
        else {
            if (c.bytes.data) c.bytes.free();
            if (!c.made.is_null()) q.close(c.made);
        }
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

void http_provider_taken(void* user, Handle request) {
    HttpState& s = *(HttpState*)user;
    for (u32 i = 0; i < s.shares.len; ++i) {
        if (s.shares[i]->h != request) continue;
        share_drop_main(s.shares[i]);
        s.shares[i] = s.shares.last();
        s.shares.pop();
        return;
    }
}

void http_provider_stop(void* user) {
    HttpState* s = (HttpState*)user;
    bool held = false; // the net thread did not say it let go
    if (!s->net_gone && s->guest) {
        NetStats st;
        if (net_stats(*s->q, &st) && st.thread) {
            // The guest's connections are the net thread's: it lets go of them in a pass.
            atomic_store(&s->stop_req, 1u, MO_RELEASE);
            net_guest_wake(*s->q);
            held = !os_event_wait(&s->stopped_ev, 5.0) && !atomic_load(&s->stopped, MO_ACQUIRE);
        } else {
            http_let_go(*s); // Inline: the pump is this thread
        }
        net_guest_remove(*s->q, s->guest);
    }
    if (held) {
        // A shutdown gone wrong already: what the guest holds (its exchanges, its connections,
        // their file jobs, the state they point into) may be the net thread's still, and is
        // left to it, a leak in place of a use after free. Only the main thread's own goes.
        KV_WARN("http", "detach: the net thread did not let go of http's connections in 5 s: %u exchanges and %u connections left to it, not freed",
                s->live.len, s->conns.len);
        for (HttpCopy* c : s->inbox) free_copy(c);
        for (HttpDone& d : s->outbox) done_drop(d);
        for (HttpShared* sh : s->shares) share_drop_main(sh);
        s->inbox.free();
        s->outbox.free();
        s->shares.free();
        s->collected.free();
        for (HttpAttached& a : g_https) if (a.s == s) a = HttpAttached{};
        return;
    }
    http_let_go(*s);
    http_files_free(s->files);
    for (HttpCopy* c : s->inbox) free_copy(c);
    for (HttpDone& d : s->outbox) done_drop(d);
    for (HttpDone& d : s->finished) done_drop(d);
    for (HttpShared* sh : s->shares) share_drop_main(sh);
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
    s->shares.free();
    os_mutex_destroy(&s->lock);
    os_event_destroy(&s->stopped_ev);
    for (HttpAttached& a : g_https) if (a.s == s) a = HttpAttached{};
    mem_free(s);
}

// The checks a request's own strings can be held to at the call (H2): the head written
// against a stand-in URL; and what the body and the sink say of themselves.
bool req_check(const HttpRequest& r, const HttpState& s, IoQueue& q) {
    if (!r.url || !*r.url) { KV_ERROR("http", "a request with no URL"); return false; }
    const char* method = r.method && *r.method ? r.method : "GET";
    auto refuse = [&](const char* why) { KV_ERROR("http", "%s %s refused: %s", method, r.url, why); return false; };
    bool chunked = (r.body.kind == HttpBody::Pieces && r.body.size == kHttpSizeUnknown) || r.body.kind == HttpBody::Conn;
    HttpUrl u;
    format(u.host, sizeof u.host, "check");
    u.port = 80;
    u.target.set("/");
    u.path_len = 1;
    HttpHeadSpec h;
    h.method = method;
    h.url = &u;
    h.target = r.target;
    h.headers = r.headers;
    h.flags = r.flags | kHttpAllowUserinfo;
    h.version = r.version;
    h.body = r.body.kind == HttpBody::None || ((r.body.kind == HttpBody::Memory || r.body.kind == HttpBody::Lent) && !r.body.data.len) ? HttpBodyKind::None
             : chunked                                                                                                                  ? HttpBodyKind::Chunked
                                                                                                                                        : HttpBodyKind::Length;
    h.body_size = r.body.kind == HttpBody::Pieces ? r.body.size : r.body.data.len;
    h.user_agent = s.ua;
    PathBuf out;
    const char* why = nullptr;
    bool ok = http_write_head(h, out, &why);
    out.free();
    u.free();
    if (!ok) return refuse(why);
    if ((r.body.kind == HttpBody::Memory || r.body.kind == HttpBody::Lent) && r.body.data.len && !r.body.data.data) return refuse("a body with no bytes");
    if (r.body.kind == HttpBody::File && (!r.body.path || !*r.body.path)) return refuse("a file body with no path");
    if (chunked && r.version == HttpVersion::V10) return refuse("a chunked body to an HTTP/1.0 peer: say its size");
    IoStreamInfo info;
    if (r.body.kind == HttpBody::Conn && !q.stream_info(r.body.stream, &info)) return refuse("a Conn body that is not a stream");
    if (r.body.kind == HttpBody::Conn && r.sink.kind == HttpSink::Conn && r.body.stream == r.sink.stream) return refuse("one stream as both the body and the sink");
    if (r.sink.kind == HttpSink::File && (!r.sink.path || !*r.sink.path)) return refuse("a file sink with no path");
    if (r.sink.kind == HttpSink::Chunks && !r.sink.limit) return refuse("a Chunks sink with no room");
    if (r.sink.kind == HttpSink::Conn && !q.stream_info(r.sink.stream, &info)) return refuse("a Conn sink that is not a stream");
    if (r.sink.kind == HttpSink::Conn && (info.shut || info.closed)) return refuse("a Conn sink whose stream is shut or over");
    return true;
}

} // namespace

bool http_attach(IoQueue& q, Allocator* storage, const HttpConfig& config) {
    if (http_state_of(q)) { KV_ERROR("http", "http_attach: this queue has http already"); return false; }
    if (!net_attached(q)) { KV_ERROR("http", "http_attach: net is not attached to this queue"); return false; }
    HttpAttached* slot = nullptr;
    for (HttpAttached& a : g_https) if (!a.q) { slot = &a; break; }
    if (!slot) return false;
    HttpState* s = mem_push<HttpState>();
    if (!s) { KV_ERROR("http", "http_attach: no memory for its state"); return false; }
    s->q = &q;
    s->storage = storage;
    s->caps = config.caps;
    format(s->ua, sizeof s->ua, "%s", config.user_agent ? config.user_agent : "");
    s->max_requests = config.requests ? config.requests : 64;
    s->per_host = config.per_host ? config.per_host : 6;
    s->pool = config.pool ? config.pool : 24;
    s->idle = config.idle;
    s->ops.poke = share_poke;
    s->inbox.alloc = s->outbox.alloc = s->taken.alloc = s->finished.alloc = s->collected.alloc = storage;
    s->cancels.alloc = s->cancels_taken.alloc = storage;
    s->live.alloc = s->waiting.alloc = storage;
    s->conns.alloc = storage;
    s->closes.alloc = s->closes_taken.alloc = storage;
    s->shares.alloc = storage;
    os_mutex_init(&s->lock);
    os_event_init(&s->stopped_ev);
    s->files = http_files_make(&q);
    if (!s->files) {
        KV_ERROR("http", "http_attach: no memory for its files");
        os_mutex_destroy(&s->lock);
        os_event_destroy(&s->stopped_ev);
        mem_free(s);
        return false;
    }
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
    p.taken = http_provider_taken;
    s->provider = s->guest ? io_provider_add(q, p) : 0;
    if (!s->provider) {
        if (s->guest) net_guest_remove(q, s->guest);
        http_files_free(s->files);
        os_mutex_destroy(&s->lock);
        os_event_destroy(&s->stopped_ev);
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
    if (!req_check(req, *s, q)) return Handle{};
    Packer measure;
    HttpCopy* none = nullptr;
    req_pack(measure, req, s->caps, &none);
    Packer fill;
    fill.base = (u8*)mem_alloc_aligned(measure.at, 16);
    if (!fill.base) { KV_ERROR("http", "%s: no memory for the request", req.url); return Handle{}; }
    HttpCopy* c = nullptr;
    req_pack(fill, req, s->caps, &c);
    c->size = measure.at;
    // What both threads hold: the streams a Chunks sink and a Pieces body go through.
    HttpShared* sh = mem_push<HttpShared>();
    if (!sh) {
        KV_ERROR("http", "%s: no memory for the request", req.url);
        mem_free(c);
        return Handle{};
    }
    bool streams_ok = true;
    if (req.sink.kind == HttpSink::Chunks) {
        sh->chunks = io_stream_make(req.sink.limit, 16, &s->ops, s, nullptr);
        if (sh->chunks) io_stream_hold(sh->chunks);
        else streams_ok = false;
    }
    if (req.body.kind == HttpBody::Pieces) {
        sh->pieces = io_stream_make(16, kPiecesLimit, &s->ops, s, nullptr);
        if (sh->pieces) io_stream_hold(sh->pieces);
        else streams_ok = false;
    }
    if (!streams_ok) {
        KV_ERROR("http", "%s: no memory for the request's streams", req.url);
        share_drop_guest(sh);
        share_drop_main(sh);
        mem_free(c);
        return Handle{};
    }
    c->sh = sh;
    // The owner's streams, lent until the completion (Decided 15).
    if (req.body.kind == HttpBody::Conn) c->lent_body = io_stream_lend(q, req.body.stream, kIoLendRead, lend_wake, &q);
    if (req.sink.kind == HttpSink::Conn) c->lent_sink = io_stream_lend(q, req.sink.stream, kIoLendWrite, lend_wake, &q);
    if ((req.body.kind == HttpBody::Conn && !c->lent_body) || (req.sink.kind == HttpSink::Conn && !c->lent_sink)) {
        KV_ERROR("http", "%s %s refused: its %s's stream is lent already or in a splice", c->method, req.url,
                 req.body.kind == HttpBody::Conn && !c->lent_body ? "body" : "sink");
        share_drop_main(sh);
        free_copy(c);
        return Handle{};
    }
    char what[300];
    format(what, sizeof what, "%s %s", c->method, req.url);
    Handle h = io_provider_begin(q, s->provider, what, req.priority, req.user, req.owner);
    if (h.is_null()) {
        share_drop_main(sh);
        free_copy(c);
        return h;
    }
    c->h = h;
    sh->h = h;
    sh->owner = req.owner;
    s->shares.push(sh);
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

Handle http_download(IoQueue& q, const char* url, const char* path, const void* owner, const u8* sha256, u64 user) {
    HttpRequest r;
    r.url = url;
    r.sink = HttpSink::file(path);
    r.sha256 = sha256;
    r.owner = owner;
    r.user = user;
    return http_request(q, r);
}

bool http_head(IoQueue& q, Handle request, HttpResponse* out) {
    *out = HttpResponse{};
    HttpState* s = http_state_of(q);
    HttpShared* sh = s ? share_of(*s, request) : nullptr;
    if (!sh || !atomic_load(&sh->head_ready, MO_ACQUIRE)) return false;
    return http_bytes_result(sh->head, out);
}

bool http_progress(IoQueue& q, Handle request, HttpProgress* out) {
    *out = HttpProgress{};
    HttpState* s = http_state_of(q);
    HttpShared* sh = s ? share_of(*s, request) : nullptr;
    if (!sh) return false;
    out->stage = (HttpStage)atomic_load(&sh->stage, MO_RELAXED);
    out->sent = atomic_load(&sh->sent, MO_RELAXED);
    out->received = atomic_load(&sh->received, MO_RELAXED);
    out->length_known = atomic_load(&sh->length_known, MO_RELAXED) != 0;
    out->length = out->length_known ? atomic_load(&sh->length, MO_RELAXED) : 0;
    return true;
}

i32 http_read(IoQueue& q, Handle request, void* buf, u32 cap) {
    HttpState* s = http_state_of(q);
    HttpShared* sh = s ? share_of(*s, request) : nullptr;
    if (!sh || !sh->chunks) return -1;
    return io_stream_hold_read(sh->chunks, buf, cap);
}

bool http_send(IoQueue& q, Handle request, const void* data, u32 size) {
    HttpState* s = http_state_of(q);
    HttpShared* sh = s ? share_of(*s, request) : nullptr;
    if (!sh || !sh->pieces) return false;
    return io_stream_hold_write(sh->pieces, data, size);
}

u32 http_send_room(IoQueue& q, Handle request) {
    HttpState* s = http_state_of(q);
    HttpShared* sh = s ? share_of(*s, request) : nullptr;
    if (!sh || !sh->pieces) return 0;
    return io_stream_hold_room(sh->pieces);
}

void http_send_end(IoQueue& q, Handle request) {
    HttpState* s = http_state_of(q);
    HttpShared* sh = s ? share_of(*s, request) : nullptr;
    if (!sh || !sh->pieces) return;
    io_stream_hold_shut(sh->pieces);
}

} // namespace kv
