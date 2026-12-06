// What the response tests share: an allocator that counts, and a driver that feeds the
// machine a response in the pieces it is told, with the room it is told, and writes down
// everything a caller could see.
#pragma once
#include "../src/http_internal.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_error.h"
#include "korvid/core/test.h"
#include <stdlib.h>
#include <string.h>

namespace kv {

// Counts what is live and its high-water mark; every block also checked to be freed with
// the size it was given.
struct CountAlloc : Allocator {
    u64 now = 0, peak = 0, blocks = 0;
    CountAlloc() {
        alloc = [](Allocator* a, usize size, u32 align) -> void* {
            CountAlloc* c = (CountAlloc*)a;
            void* p = mem_alloc_aligned(size, align);
            if (p) { c->now += size; ++c->blocks; if (c->now > c->peak) c->peak = c->now; }
            return p;
        };
        free = [](Allocator* a, void* p, usize size) {
            CountAlloc* c = (CountAlloc*)a;
            c->now -= size;
            --c->blocks;
            mem_free(p);
        };
        name = "count";
    }
};

// A growable run of bytes, NULs and all.
struct TestBytes {
    u8* data = nullptr;
    u32 len = 0, cap = 0;
    void add(const void* p, u32 n) {
        if (!n) return;
        if (len + n > cap) {
            cap = (len + n) * 2;
            data = (u8*)realloc(data, cap);
            KV_TEST_HAVE(data);
        }
        memcpy(data + len, p, n);
        len += n;
    }
    void clear() { len = 0; }
    void release() { ::free(data); data = nullptr; len = cap = 0; }
    bool equals(const void* p, u32 n) const { return n == len && (!n || memcmp(data, p, n) == 0); }
};

// Everything a caller could see of one exchange.
struct Outcome {
    HttpStep    step = HttpStep::More; // Done or Failed, or More if the machine stopped without either (a bug)
    i32         err = 0;
    HttpStage   stage = HttpStage::None;
    const char* why = "";
    u16         code = 0;
    HttpVersion version = HttpVersion::V11;
    HttpFraming framing = HttpFraming::None;
    u32         interims = 0, heads = 0, headers = 0, trailers = 0;
    bool        reusable = false, tunnel = false, upgraded = false, decoded = false;
    u32         tolerated = 0;
    u32         extra = 0;             // bytes after Done
    u64         wire = 0;
    TestBytes   body;
    TestBytes   names;                 // the head's names and values, then the trailers', each NUL-ended
    u64         peak = 0, bound = 0;   // the allocator's high-water mark, and what it may be

    bool same(const Outcome& o) const {
        return step == o.step && err == o.err && stage == o.stage && why == o.why && code == o.code && version == o.version &&
               framing == o.framing && interims == o.interims && heads == o.heads && headers == o.headers &&
               trailers == o.trailers && reusable == o.reusable && tunnel == o.tunnel && upgraded == o.upgraded &&
               decoded == o.decoded && tolerated == o.tolerated && extra == o.extra && wire == o.wire &&
               names.equals(o.names.data, o.names.len) &&
               (step != HttpStep::Done || body.equals(o.body.data, o.body.len)); // what came before a failure is the caller's to drop
    }
};

inline void record_fields(TestBytes& t, Span<const HttpHeader> h) {
    for (u32 i = 0; i < h.len; ++i) {
        t.add(h.data[i].name, (u32)strlen(h.data[i].name) + 1);
        t.add(h.data[i].value, (u32)strlen(h.data[i].value) + 1);
    }
}

// Feeds `data` cut at `cuts` (ascending, each inside it), with `room` bytes of room a call,
// then the end. `max` is set as the body's cap when the head comes.
inline void drive(const HttpParseSpec& spec_in, const u8* data, u32 n, const u32* cuts, u32 ncuts, HttpEnd end, u32 room,
                  u64 max, Outcome& o) {
    CountAlloc ca;
    HttpParseSpec spec = spec_in;
    spec.alloc = &ca;
    HttpParse p;
    http_parse_init(p, spec);
    u8* buf = (u8*)malloc(room ? room : 1);
    KV_TEST_HAVE(buf);
    u32 total = 0;
    bool finished = false;
    auto step = [&](const u8* in, u32 len, HttpEnd e) -> u32 { // the bytes used of `in`
        u32 off = 0;
        for (u32 guard = 0; guard < 100000000u; ++guard) {
            u32 c = 0, m = 0;
            HttpStep s = http_parse(p, in + off, len - off, e, buf, room, &c, &m);
            off += c;
            o.body.add(buf, m);
            if (s == HttpStep::Interim) { ++o.interims; continue; }
            if (s == HttpStep::Head) {
                ++o.heads;
                o.code = p.resp.code;
                o.version = p.resp.version;
                o.headers = p.resp.headers.len;
                record_fields(o.names, p.resp.headers);
                http_parse_set_max(p, max);
                continue;
            }
            if (s == HttpStep::Full) continue;
            if (s == HttpStep::Done || s == HttpStep::Failed) { o.step = s; finished = true; return off; }
            return off; // More
        }
        return off;
    };
    u32 at = 0;
    for (u32 i = 0; i <= ncuts && !finished; ++i) {
        u32 to = i < ncuts ? cuts[i] : n;
        u32 used = step(data + at, to - at, HttpEnd::No);
        total += used;
        if (finished && o.step == HttpStep::Done) o.extra = n - total;
        at = to;
    }
    if (!finished) step(nullptr, 0, end);
    if (o.step == HttpStep::Done) {
        if (o.extra && !p.tunnel && !p.upgraded) http_parse_extra(p); // a tunnel's bytes are its own
        o.framing = p.resp.framing;
        o.trailers = p.resp.trailers.len;
        record_fields(o.names, p.resp.trailers);
        o.tunnel = p.tunnel;
        o.upgraded = p.upgraded;
        o.decoded = p.resp.decoded;
        o.wire = p.resp.wire_bytes;
        o.reusable = http_parse_reusable(p);
    } else if (o.step == HttpStep::Failed) {
        o.decoded = p.resp.decoded;
        o.err = p.err;
        o.stage = p.stage;
        o.why = p.why;
        o.framing = p.resp.framing;
    }
    o.tolerated = p.tolerated;
    http_parse_free(p);
    o.peak = ca.peak;
    o.bound = http_parse_bound(p.caps);
    if (ca.now || ca.blocks) o.step = HttpStep::More; // a leak is never a result
    ::free(buf);
}

} // namespace kv
