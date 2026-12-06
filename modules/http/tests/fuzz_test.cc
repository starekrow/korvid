// The response machine on mutated responses, a heavy test (KV_FUZZ_SECONDS, the seed
// printed, KV_FUZZ_SEED to run one again; docs/design/heavy-tests.md). Good responses of
// every framing and coding, mutated (bytes flipped, lines doubled, lengths changed, pieces
// cut and repeated, numbers made huge), each fed whole and then at random cuts with random
// room. What must hold (net slice 4, H20):
//
// - no crash and no sanitizer report;
// - the machine's memory within the bound its caps give (the counting allocator);
// - an outcome that does not depend on the cuts or the room;
// - Done only with a body equal to what a slow, independent reference decoder below makes of
//   the same bytes. The reference is lenient: it may take what the machine refuses, never
//   the other way about what a taken body is.
#include "drive.h"
#include "korvid/core/log.h"
#include "korvid/core/test.h"
#include "korvid/inflate/inflate.h"
#include <ctype.h>
#include <stdio.h>
#if defined(_WIN32)
#define strcasecmp _stricmp
#define strtok_r strtok_s // the same three arguments
#else
#include <strings.h>
#endif

namespace {

using namespace kv;

// ---- the reference: whole buffers, string searches, the one-call inflate --------------------

bool ref_ieq(const char* a, usize an, const char* b) { return strlen(b) == an && http_ieqn(a, b, an); }

struct RefHead { const char* name; usize nn; char value[512]; };

// The body `r` (n bytes) carries, decoded, into `out`; false where the reference cannot say.
bool reference(const u8* r, usize n, bool head_method, TestBytes& out) {
    usize at = 0;
    u32 code = 0;
    RefHead h[128];
    u32 nh = 0;
    for (u32 heads = 0; heads < 64; ++heads) {
        while (n - at >= 2 && r[at] == '\r' && r[at + 1] == '\n') at += 2; // blank lines before a status line
        const u8* end = nullptr;
        for (usize i = at; i + 3 < n; ++i)
            if (!memcmp(r + i, "\r\n\r\n", 4)) { end = r + i; break; }
        if (!end || n - at < 12) return false;
        code = (u32)(r[at + 9] - '0') * 100 + (u32)(r[at + 10] - '0') * 10 + (u32)(r[at + 11] - '0');
        // The fields, folded lines joined.
        nh = 0;
        const u8* p = r + at;
        while (p < end + 2 && *p != '\n') ++p;
        ++p;
        while (p < end + 2) {
            const u8* e = p;
            while (e < end + 2 && *e != '\r') ++e;
            if (*p == ' ' || *p == '\t') {
                if (!nh) return false;
                const u8* s = p;
                while (s < e && (*s == ' ' || *s == '\t')) ++s;
                usize have = strlen(h[nh - 1].value);
                if (have + 1 + (usize)(e - s) >= sizeof h[0].value) return false;
                if (have && e > s) h[nh - 1].value[have++] = ' ';
                memcpy(h[nh - 1].value + have, s, e - s);
                h[nh - 1].value[have + (e - s)] = 0;
            } else {
                const u8* colon = p;
                while (colon < e && *colon != ':') ++colon;
                if (colon == e || nh == 128) return false;
                const u8* vs = colon + 1;
                while (vs < e && (*vs == ' ' || *vs == '\t')) ++vs;
                const u8* ve = e;
                while (ve > vs && (ve[-1] == ' ' || ve[-1] == '\t')) --ve;
                if ((usize)(ve - vs) >= sizeof h[0].value) return false;
                h[nh].name = (const char*)p;
                h[nh].nn = (usize)(colon - p);
                memcpy(h[nh].value, vs, ve - vs);
                h[nh].value[ve - vs] = 0;
                ++nh;
            }
            p = e + 2;
        }
        at = (usize)(end - r) + 4;
        if (code >= 200 || code < 100) break;
    }
    auto find = [&](const char* name) -> const char* {
        for (u32 i = 0; i < nh; ++i)
            if (ref_ieq(h[i].name, h[i].nn, name)) return h[i].value;
        return nullptr;
    };
    TestBytes raw;
    if (head_method || code == 204 || code == 304 || code < 200) { out.clear(); return true; }
    const char* te = find("Transfer-Encoding");
    const char* cl = find("Content-Length");
    if (te) {
        usize p = at;
        for (;;) {
            u64 size = 0;
            usize d = p;
            while (p < n && isxdigit(r[p])) { size = size * 16 + (u64)(isdigit(r[p]) ? r[p] - '0' : (r[p] | 32) - 'a' + 10); ++p; if (size > (1ull << 40)) return false; }
            if (p == d) return false;
            while (p + 1 < n && !(r[p] == '\r' && r[p + 1] == '\n')) ++p;
            p += 2;
            if (p > n) return false;
            if (!size) break;
            if (size > n - p) return false;
            raw.add(r + p, (u32)size);
            p += size + 2;
        }
    } else if (cl) {
        u64 len = strtoull(cl, nullptr, 10);
        if (len > n - at) return false;
        raw.add(r + at, (u32)len);
    } else {
        raw.add(r + at, (u32)(n - at));
    }
    // Every Content-Encoding, as one list: the one coding named, if one is.
    const char* ce = nullptr;
    u32 codings = 0;
    for (u32 i = 0; i < nh; ++i) {
        if (!ref_ieq(h[i].name, h[i].nn, "Content-Encoding")) continue;
        char* v = h[i].value;
        char* rest = nullptr; // strtok_r: bionic marks strtok deprecated, and -Werror makes that an error
        for (char* t = strtok_r(v, ", \t", &rest); t; t = strtok_r(nullptr, ", \t", &rest)) {
            if (!strcasecmp(t, "identity")) continue;
            ++codings;
            ce = !strcasecmp(t, "gzip") || !strcasecmp(t, "x-gzip") ? "gzip" : !strcasecmp(t, "deflate") ? "deflate" : "other";
        }
    }
    if (codings > 1) return false;
    bool ok = true;
    if (ce && raw.len) {
        if (!strcmp(ce, "other")) return false;
        const usize cap = 2u << 20;
        u8* dec = (u8*)malloc(cap);
        KV_TEST_HAVE(dec);
        out.clear();
        if (!strcmp(ce, "gzip")) {
            usize p = 0;
            while (ok && p < raw.len) {
                InflateOut o = inflate_gzip(raw.data + p, raw.len - p, dec, cap);
                ok = o.result == InflateResult::Ok;
                if (ok) { out.add(dec, (u32)o.produced); p += o.consumed; }
            }
        } else {
            const u8* z = raw.data;
            bool zlib = raw.len >= 2 && (z[0] & 0x0F) == 8 && (z[0] >> 4) <= 7 && (((u32)z[0] << 8) | z[1]) % 31 == 0 && !(z[1] & 0x20);
            InflateOut o = zlib ? inflate_zlib(z, raw.len, dec, cap) : inflate_raw(z, raw.len, dec, cap);
            ok = o.result == InflateResult::Ok && o.consumed == raw.len;
            if (ok) out.add(dec, (u32)o.produced);
        }
        free(dec);
    } else {
        out.clear();
        out.add(raw.data, raw.len);
    }
    raw.release();
    return ok;
}

// ---- the seeds ---------------------------------------------------------------------------------

struct Seeds {
    TestBytes all[16];
    u32 count = 0;
    void add(const char* s) { all[count++].add(s, (u32)strlen(s)); }
};

void make_seeds(Seeds& s) {
    s.add("HTTP/1.1 200 OK\r\nContent-Length: 11\r\nX-A: b\r\n\r\nhello world");
    s.add("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5;e=1\r\nhello\r\n6\r\n world\r\n0\r\nT: 1\r\n\r\n");
    s.add("HTTP/1.0 200 OK\r\nServer: x\r\n\r\nread until the end");
    s.add("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 404 Not Found\r\nContent-Length: 4\r\nConnection: close\r\n\r\nnope");
    s.add("HTTP/1.1 204 No Content\r\nX: y\r\n\r\n");
    s.add("HTTP/1.1 200 OK\r\nFolded: a\r\n b\r\nContent-Length: 2\r\n\r\nok");
    // Coded, by length and chunked.
    void* st = malloc(KV_DEFLATE_STATE_BYTES);
    KV_TEST_HAVE(st);
    char plain[2000];
    for (u32 i = 0; i < sizeof plain; ++i) plain[i] = "the quick brown fox "[(i * 7) % 20];
    u8 z[4096];
    usize zn = deflate_zlib(plain, sizeof plain, z, sizeof z, st, 6);
    free(st);
    TestBytes gz;
    const u8 gh[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 3};
    gz.add(gh, 10);
    gz.add(z + 2, (u32)zn - 6);
    u32 crc = crc32(0, plain, sizeof plain);
    u8 t[8];
    for (u32 i = 0; i < 4; ++i) { t[i] = (u8)(crc >> (8 * i)); t[4 + i] = (u8)((u32)sizeof plain >> (8 * i)); }
    gz.add(t, 8);
    char line[128];
    TestBytes& a = s.all[s.count++];
    snprintf(line, sizeof line, "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: %u\r\n\r\n", gz.len);
    a.add(line, (u32)strlen(line));
    a.add(gz.data, gz.len);
    TestBytes& b = s.all[s.count++];
    snprintf(line, sizeof line, "HTTP/1.1 200 OK\r\nContent-Encoding: deflate\r\nContent-Length: %u\r\n\r\n", (u32)zn);
    b.add(line, (u32)strlen(line));
    b.add(z, (u32)zn);
    TestBytes& d = s.all[s.count++];
    const char* hd = "HTTP/1.1 200 OK\r\nContent-Encoding: deflate\r\nTransfer-Encoding: chunked\r\n\r\n";
    d.add(hd, (u32)strlen(hd));
    for (u32 at = 2; at < zn - 4; at += 50) { // raw deflate, in chunks
        u32 k = (u32)(zn - 4 - at) < 50 ? (u32)(zn - 4 - at) : 50;
        snprintf(line, sizeof line, "%x\r\n", k);
        d.add(line, (u32)strlen(line));
        d.add(z + at, k);
        d.add("\r\n", 2);
    }
    d.add("0\r\n\r\n", 5);
    gz.release();
}

void mutate(TestFuzz& f, TestBytes& b) {
    for (u32 m = 0, n = 1 + f.below(4); m < n; ++m) {
        u32 len = b.len;
        u32 at = len ? f.below(len) : 0;
        switch (f.below(8)) {
        case 0: if (len) b.data[at] = (u8)f.below(256); break;                        // a byte changed
        case 1: if (len) b.data[at] ^= (u8)(1u << f.below(8)); break;                 // a bit flipped
        case 2: { u8 x = (u8)f.below(256); b.add(&x, 1); memmove(b.data + at + 1, b.data + at, len - at); b.data[at] = x; break; } // inserted
        case 3: { u32 k = f.below(8); if (at + k <= len) { memmove(b.data + at, b.data + at + k, len - at - k); b.len -= k; } break; } // deleted
        case 4: { // a line doubled
            u32 s = at;
            while (s > 0 && b.data[s - 1] != '\n') --s;
            u32 e = at;
            while (e < len && b.data[e] != '\n') ++e;
            if (e < len) {
                u32 k = e + 1 - s;
                TestBytes copy;
                copy.add(b.data + s, k);
                b.add(copy.data, k);
                memmove(b.data + e + 1 + k, b.data + e + 1, len - e - 1);
                memcpy(b.data + e + 1, copy.data, k);
                copy.release();
            }
            break;
        }
        case 5: { // a number changed: made huge, or one more or less
            u32 s = at;
            while (s < len && !isdigit(b.data[s]) && !isxdigit(b.data[s])) ++s;
            if (s == len) break;
            const char* huge[] = {"99999999999999999999", "18446744073709551616", "ffffffffffffffffff", "0", "1"};
            const char* h = huge[f.below(5)];
            u32 k = (u32)strlen(h);
            b.add(h, k);
            memmove(b.data + s + k, b.data + s, len - s);
            memcpy(b.data + s, h, k);
            break;
        }
        case 6: { // a piece repeated
            u32 k = 1 + f.below(31);
            if (at + k <= len) {
                TestBytes copy;
                copy.add(b.data + at, k);
                b.add(copy.data, k);
                memmove(b.data + at + k, b.data + at, len - at);
                memcpy(b.data + at, copy.data, k);
                copy.release();
            }
            break;
        }
        default: b.len = at; break; // cut
        }
    }
}

} // namespace

namespace {

// A case written out for replay (KV_HTTP_FUZZ_DUMP=dir): the spec's bits, the end, max,
// the room, the cuts, then the bytes.
struct CaseHead { u32 head, reused, unclean; u64 max; u32 room, ncuts, cuts[8], len; };

void dump_case(const CaseHead& h, const u8* data, u64 number) {
    const char* dir = getenv("KV_HTTP_FUZZ_DUMP");
    if (!dir) return;
    char path[512];
    snprintf(path, sizeof path, "%s/http-case-%llu.bin", dir, (unsigned long long)number);
    FILE* fp = fopen(path, "wb");
    if (!fp) return;
    fwrite(&h, sizeof h, 1, fp);
    fwrite(data, 1, h.len, fp);
    fclose(fp);
    KV_ERROR("test", "  written to %s (KV_HTTP_CASE=%s runs it again)", path, path);
}

} // namespace

// KV_HTTP_CASE=file: one dumped case, whole and as it was cut, every step's outcome logged.
void test_http_case(kv::TestCtx& c) {
    using namespace kv;
    const char* path = getenv("KV_HTTP_CASE");
    if (!path) return;
    c.begin("http case");
    FILE* fp = fopen(path, "rb");
    CaseHead h;
    if (!fp || fread(&h, sizeof h, 1, fp) != 1) { KV_ERROR("test", "%s: not a case", path); KV_CHECK(c, false); if (fp) fclose(fp); return; }
    u8* data = (u8*)malloc(h.len ? h.len : 1);
    KV_TEST_HAVE(data);
    size_t got = fread(data, 1, h.len, fp);
    fclose(fp);
    KV_CHECK(c, got == h.len);
    HttpParseSpec spec;
    spec.head_method = h.head;
    spec.reused = h.reused;
    HttpEnd end = h.unclean ? HttpEnd::Unclean : HttpEnd::Clean;
    Outcome whole, cut;
    drive(spec, data, h.len, nullptr, 0, end, 1 << 16, h.max, whole);
    drive(spec, data, h.len, h.cuts, h.ncuts, end, h.room, h.max, cut);
    KV_INFO("test", "case: %u bytes, max %llu, room %u, %u cuts", h.len, (unsigned long long)h.max, h.room, h.ncuts);
    KV_INFO("test", "whole: step %d err %s why \"%s\" body %u wire %llu", (int)whole.step, os_error_name(whole.err), whole.why, whole.body.len, (unsigned long long)whole.wire);
    KV_INFO("test", "cut:   step %d err %s why \"%s\" body %u wire %llu", (int)cut.step, os_error_name(cut.err), cut.why, cut.body.len, (unsigned long long)cut.wire);
    TestBytes ref;
    bool rok = reference(data, h.len, spec.head_method, ref);
    KV_INFO("test", "reference: %s, %u bytes", rok ? "ok" : "fails", ref.len);
    // As the fuzz loop: a coded body that fails may fail for another reason at another cut.
    bool coded_fail = whole.step == HttpStep::Failed && whole.decoded && cut.step == HttpStep::Failed;
    KV_CHECK(c, coded_fail || cut.same(whole));
    ref.release();
    whole.body.release(); whole.names.release(); cut.body.release(); cut.names.release();
    free(data);
}

void test_http_fuzz(kv::TestCtx& c) {
    using namespace kv;
    TestFuzz f("http response");
    if (!f.on) return;
    c.begin("http fuzz");
    Seeds seeds;
    make_seeds(seeds);
    u64 cases = 0, done = 0, failed = 0, bad = 0;
    while (f.more()) {
        const TestBytes& seed = seeds.all[f.below(seeds.count)];
        TestBytes b;
        b.add(seed.data, seed.len);
        mutate(f, b);
        u8* exact = (u8*)malloc(b.len ? b.len : 1); // exact size: a read past it is the sanitizer's
        KV_TEST_HAVE(exact);
        memcpy(exact, b.data, b.len);
        HttpParseSpec spec;
        spec.head_method = f.below(16) == 0;
        spec.reused = f.below(2);
        HttpEnd end = f.below(4) ? HttpEnd::Clean : HttpEnd::Unclean;
        u64 max = f.below(2) ? 1u << 20 : 100;
        Outcome whole;
        drive(spec, exact, b.len, nullptr, 0, end, 1 << 16, max, whole);
        ++cases;
        bool wrong = whole.step != HttpStep::Done && whole.step != HttpStep::Failed;
        wrong = wrong || whole.peak > whole.bound;
        if (whole.step == HttpStep::Failed && !whole.why[0]) wrong = true;
        if (whole.step == HttpStep::Done) {
            ++done;
            TestBytes ref;
            if (!reference(exact, b.len, spec.head_method, ref) || !ref.equals(whole.body.data, whole.body.len)) {
                CaseHead ch{spec.head_method, spec.reused, end == HttpEnd::Unclean, max, 1 << 16, 0, {}, b.len};
                dump_case(ch, exact, cases);
                KV_ERROR("test", "http fuzz: case %llu: Done with %u bytes the reference does not make", (unsigned long long)cases, whole.body.len);
                wrong = true;
            }
            ref.release();
        } else {
            ++failed;
        }
        for (u32 k = 0; k < 3 && !wrong; ++k) {
            u32 cuts[8];
            u32 nc = b.len > 1 ? 1 + f.below(8) : 0;
            for (u32 i = 0; i < nc; ++i) cuts[i] = 1 + f.below(b.len - 1);
            for (u32 i = 1; i < nc; ++i) // sorted, by insertion
                for (u32 j = i; j > 0 && cuts[j - 1] > cuts[j]; --j) { u32 t = cuts[j]; cuts[j] = cuts[j - 1]; cuts[j - 1] = t; }
            u32 w = 0;
            for (u32 i = 0; i < nc; ++i)
                if (!w || cuts[i] != cuts[w - 1]) cuts[w++] = cuts[i];
            Outcome o;
            u32 room = 1 + f.below(4096);
            drive(spec, exact, b.len, cuts, w, end, room, max, o);
            // A coded body that fails may fail for another reason when cut otherwise: tinfl's
            // fast path reads a corrupt one-code table as zero-length literals where its slow
            // path refuses it (net slice 4, Status). It fails every way, within the caps.
            bool coded_fail = whole.step == HttpStep::Failed && whole.decoded && o.step == HttpStep::Failed;
            if ((!coded_fail && !o.same(whole)) || o.peak > o.bound) {
                CaseHead ch{spec.head_method, spec.reused, end == HttpEnd::Unclean, max, room, w, {}, b.len};
                memcpy(ch.cuts, cuts, sizeof cuts);
                dump_case(ch, exact, cases);
                KV_ERROR("test", "http fuzz: case %llu: cut %u ways gives %d (%s), whole gives %d (%s)", (unsigned long long)cases, w,
                         (int)o.step, o.why, (int)whole.step, whole.why);
                wrong = true;
            }
            o.body.release();
            o.names.release();
        }
        if (wrong) {
            ++bad;
            if (bad <= 3) {
                char hex[3 * 96 + 1] = {};
                for (u32 i = 0; i < b.len && i < 96; ++i) snprintf(hex + 3 * i, 4, "%02x ", b.data[i]);
                KV_ERROR("test", "  the case's first bytes: %s", hex);
            }
        }
        whole.body.release();
        whole.names.release();
        b.release();
        free(exact);
    }
    for (TestBytes& s : seeds.all) s.release();
    KV_INFO("test", "http fuzz: %llu cases, %llu done, %llu failed, %llu wrong", (unsigned long long)cases, (unsigned long long)done,
            (unsigned long long)failed, (unsigned long long)bad);
    KV_CHECK(c, bad == 0);
}
