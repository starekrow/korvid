// Korvid http: one exchange's reading, shared by the guest on the net thread (client.cc)
// and the blocking twin (now.cc), and the completion's bytes both give: the body, its NUL,
// then a record of the head (Decided 8) that http_result points into.
#include "http_internal.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include <new>
#include <string.h>

namespace kv {

namespace {

constexpr u64 kRecMagic = 0x5f70747468766bULL; // "kvhttp_"
constexpr u64 kFirstBody = 64 * 1024;          // the most reserved before the bytes are there

struct HttpRec {
    u64          magic;
    u32          kind;     // 1 a response, 2 a failure
    HttpResponse resp;
    HttpFailure  fail;
};

usize rec_at(usize size) { return (size + 1 + 15) & ~(usize)15; }

// A block of `size` bytes from `a`, grown to `want`: in place for the general allocator.
u8* regrow(Allocator* a, u8* p, u64 size, u64 want) {
    if (a == mem_general()) return (u8*)mem_realloc(p, (usize)want);
    u8* q = (u8*)alloc_in(a, (usize)want);
    if (!q) return nullptr;
    if (p) { memcpy(q, p, (usize)size); free_in(a, p, (usize)size); }
    return q;
}

// A string's copy at *at in `base` (counted only, with base null).
const char* rec_put(u8* base, usize* at, const char* s) {
    usize n = strlen(s ? s : "") + 1;
    const char* r = base ? (const char*)memcpy(base + *at, s ? s : "", n) : nullptr;
    *at += n;
    return r;
}

} // namespace

HttpStage http_connect_stage(i32 err) {
    if (err == Err::NoName) return HttpStage::Lookup;
    if (err >= Err::NoTls && err <= Err::TlsTruncated) return HttpStage::Tls;
    return HttpStage::Connect;
}

u8 http_follow_bit(u16 code) {
    switch (code) {
    case 301: return kHttpFollow301;
    case 302: return kHttpFollow302;
    case 303: return kHttpFollow303;
    case 307: return kHttpFollow307;
    case 308: return kHttpFollow308;
    default: return 0;
    }
}

void http_xfer_init(HttpXfer& x, const HttpParseSpec& spec, Allocator* alloc, u64 max_bytes) {
    x = HttpXfer{};
    x.alloc = alloc ? alloc : mem_general();
    x.max_bytes = max_bytes;
    http_parse_init(x.parse, spec);
}

void http_xfer_free(HttpXfer& x) {
    if (x.body) free_in(x.alloc, x.body, (usize)x.cap);
    x.body = nullptr;
    x.len = x.cap = 0;
    http_parse_free(x.parse);
}

i32 http_xfer_feed(HttpXfer& x, const u8* in, u32 n, HttpEnd end, u32* consumed) {
    *consumed = 0;
    for (;;) {
        u32 cons = 0, prod = 0;
        u32 room = (u32)(x.cap - x.len > 0x40000000u ? 0x40000000u : x.cap - x.len);
        HttpStep st = http_parse(x.parse, in, n, end, x.body ? x.body + x.len : nullptr, room, &cons, &prod);
        in += cons;
        n -= cons;
        *consumed += cons;
        x.len += prod;
        switch (st) {
        case HttpStep::More: return 0;
        case HttpStep::Interim: continue;
        case HttpStep::Head:
            x.head_seen = true;
            if (x.follow & http_follow_bit(x.parse.resp.code)) {
                for (u32 i = 0; i < x.parse.nhdrs && !x.draining; ++i) x.draining = http_ieq(x.parse.hdrs[i].name, "Location");
            }
            if (x.max_bytes && !x.draining) http_parse_set_max(x.parse, x.max_bytes);
            continue;
        case HttpStep::Full: {
            if (x.draining && x.cap) { // dropped: the room again from its start
                x.dropped += x.len;
                x.len = 0;
                continue;
            }
            // Room: the first block no bigger than the stated length (64 KiB at most), then doubling.
            u64 want = x.cap ? x.cap * 2 : (x.draining ? 16 * 1024 : kFirstBody);
            if (!x.cap && x.parse.resp.framing == HttpFraming::Length && !x.parse.coding && x.parse.remaining < want)
                want = x.parse.remaining ? x.parse.remaining : 1;
            if (x.max_bytes && !x.draining && want > x.max_bytes + 1) want = x.max_bytes + 1; // one past: the machine says TooBig
            if (want <= x.cap) want = x.cap + 1;
            u8* b = regrow(x.alloc, x.body, x.cap, want);
            if (!b) { x.err = Err::NoMemory; x.why = "no memory for the body"; x.stage = HttpStage::Sink; return -1; }
            x.body = b;
            x.cap = want;
            continue;
        }
        case HttpStep::Done: return 1;
        case HttpStep::Failed:
            x.err = x.parse.err;
            x.why = x.parse.why;
            x.stage = x.parse.stage;
            return -1;
        }
    }
}

IoBytes http_xfer_result(HttpXfer& x, const char* url, const NetConnInfo* info, const HttpTook& took) {
    const HttpParse& p = x.parse;
    usize at = rec_at((usize)x.len);
    usize strings = 0;
    rec_put(nullptr, &strings, p.resp.reason);
    rec_put(nullptr, &strings, url);
    for (u32 i = 0; i < p.nhdrs; ++i) { rec_put(nullptr, &strings, p.hdrs[i].name); rec_put(nullptr, &strings, p.hdrs[i].value); }
    for (u32 i = 0; i < p.ntrs; ++i) { rec_put(nullptr, &strings, p.trs[i].name); rec_put(nullptr, &strings, p.trs[i].value); }
    usize total = at + sizeof(HttpRec) + (usize)(p.nhdrs + p.ntrs) * sizeof(HttpHeader) + strings;
    u8* b = regrow(x.alloc, x.body, x.cap, total);
    if (!b) return IoBytes{};
    x.body = nullptr;
    x.cap = 0;
    b[x.len] = 0;
    HttpRec* r = new (b + at) HttpRec{};
    r->magic = kRecMagic;
    r->kind = 1;
    HttpResponse& o = r->resp;
    o = p.resp;
    HttpHeader* hs = (HttpHeader*)(r + 1);
    usize sat = at + sizeof(HttpRec) + (usize)(p.nhdrs + p.ntrs) * sizeof(HttpHeader);
    for (u32 i = 0; i < p.nhdrs; ++i) { hs[i].name = rec_put(b, &sat, p.hdrs[i].name); hs[i].value = rec_put(b, &sat, p.hdrs[i].value); hs[i].secret = false; }
    for (u32 i = 0; i < p.ntrs; ++i) { HttpHeader& t = hs[p.nhdrs + i]; t.name = rec_put(b, &sat, p.trs[i].name); t.value = rec_put(b, &sat, p.trs[i].value); t.secret = false; }
    o.headers = Span<const HttpHeader>(hs, p.nhdrs);
    o.trailers = Span<const HttpHeader>(hs + p.nhdrs, p.ntrs);
    o.reason = rec_put(b, &sat, p.resp.reason);
    o.url = rec_put(b, &sat, url);
    o.body_bytes = x.len;
    o.took = took;
    if (info) { o.peer = info->peer; o.tls_version = info->tls_version; }
    IoBytes out;
    out.data = b;
    out.size = (usize)x.len;
    out.alloc = x.alloc;
    out.cap = total;
    x.len = 0;
    return out;
}

IoBytes http_failure_bytes(Allocator* alloc, HttpStage stage, u16 code, i32 err, const char* why, const char* url) {
    if (!alloc) alloc = mem_general();
    usize at = rec_at(0);
    usize strings = 0;
    rec_put(nullptr, &strings, why);
    rec_put(nullptr, &strings, url);
    usize total = at + sizeof(HttpRec) + strings;
    u8* b = (u8*)alloc_in(alloc, total);
    if (!b) return IoBytes{};
    b[0] = 0;
    HttpRec* r = new (b + at) HttpRec{};
    r->magic = kRecMagic;
    r->kind = 2;
    usize sat = at + sizeof(HttpRec);
    r->fail.stage = stage;
    r->fail.code = code;
    r->fail.error = err;
    r->fail.why = rec_put(b, &sat, why);
    r->fail.url = rec_put(b, &sat, url);
    IoBytes out;
    out.data = b;
    out.alloc = alloc;
    out.cap = total;
    return out;
}

namespace {
const HttpRec* rec_of(const IoBytes& b, u32 kind) {
    if (!b.data || !b.cap) return nullptr;
    usize at = rec_at(b.size);
    if (at + sizeof(HttpRec) > b.cap) return nullptr;
    const HttpRec* r = (const HttpRec*)(b.data + at);
    return r->magic == kRecMagic && r->kind == kind ? r : nullptr;
}
} // namespace

bool http_bytes_result(const IoBytes& b, HttpResponse* out) {
    const HttpRec* r = rec_of(b, 1);
    if (!r) { *out = HttpResponse{}; return false; }
    *out = r->resp;
    return true;
}

bool http_result(const IoCompletion& c, HttpResponse* out) {
    if (c.status != IoStatus::Done) { *out = HttpResponse{}; return false; }
    return http_bytes_result(c.bytes, out);
}

bool http_failure(const IoCompletion& c, HttpFailure* out) {
    *out = HttpFailure{};
    if (c.status != IoStatus::Failed) return false;
    const HttpRec* r = rec_of(c.bytes, 2);
    if (!r) return false;
    *out = r->fail;
    return true;
}

} // namespace kv
