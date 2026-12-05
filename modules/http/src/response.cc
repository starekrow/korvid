// The response machine (net slice 4, H4, H5, H11): the status line and the head, the
// framing in RFC 9112's order, chunked, the codings, the caps, and the connection's end.
//
// The rule for all of it: a response is taken only if it can be read one way. Where a
// server's mistake leaves one reading, it is taken and recorded in `tolerated`, and the
// connection is not reused after it; where two readings are possible, it is Err::Malformed
// with the rule in `why`.
//
// Memory follows bytes received, never bytes promised: the head's buffer grows as the head
// arrives, to head_bytes; a Content-Length reserves nothing here (the sink's room is the
// caller's); a chunk's size reserves nothing; one inflate window when the body is coded.
// The body goes straight from the input into the caller's room, decoded on the way, so
// nothing of it is held here.
//
// Every decision is made on bytes, one at a time where a line is being read, so a response
// gives the same result however it is cut.
#include "http_internal.h"
#include "korvid/core/os_error.h"
#include <string.h>

namespace kv {

namespace {

enum HttpPhase : u8 { PHead, PBodyStart, PBody, PTrailer, PFinish, PDone, PFailed };
enum CState : u8 { CSize, CPad, CExt, CLineLf, CData, CDataCr, CDataLf };
constexpr u64 kMax63 = 0x7FFFFFFFFFFFFFFFull;

bool is_ows(u8 b) { return b == ' ' || b == '\t'; }
bool is_ctl(u8 b) { return (b < 0x20 && b != '\t') || b == 0x7F; }
i32 hexval(u8 b) {
    if (b >= '0' && b <= '9') return b - '0';
    if (b >= 'a' && b <= 'f') return b - 'a' + 10;
    if (b >= 'A' && b <= 'F') return b - 'A' + 10;
    return -1;
}

HttpStep fail(HttpParse& p, i32 err, HttpStage st, const char* why) {
    p.phase = PFailed;
    p.err   = err;
    p.stage = st;
    p.why   = why;
    return HttpStep::Failed;
}

// ---- lines --------------------------------------------------------------------------------

bool lines_put(HttpParse& p, HttpLines& L, u8 b, bool trailer) {
    if (L.len + 1 > L.limit) {
        fail(p, Err::TooBig, trailer ? HttpStage::Body : HttpStage::Head, trailer ? "trailers past trailer_bytes" : "a head past head_bytes");
        return false;
    }
    if (L.len == L.cap) {
        u32 grown = L.cap ? L.cap * 2 : 256;
        if (grown > L.limit) grown = L.limit;
        u8* nb = (u8*)alloc_in(p.alloc, grown, 8);
        if (!nb) { fail(p, Err::NoMemory, trailer ? HttpStage::Body : HttpStage::Head, "out of memory for the head"); return false; }
        if (L.len) memcpy(nb, L.buf, L.len);
        free_in(p.alloc, L.buf, L.cap);
        L.buf = nb;
        L.cap = grown;
    }
    L.buf[L.len++] = b;
    return true;
}

// Reads lines into L until a blank line ends the section: 1 then, 0 when the input is all
// used, -1 refused. A head's first line must be HTTP/'s from its first byte, so a stranger
// that is not speaking HTTP is refused before it fills a buffer.
int lines_feed(HttpParse& p, HttpLines& L, const u8* in, u32 n, u32* used, bool trailer) {
    const HttpStage st = trailer ? HttpStage::Body : HttpStage::Head;
    for (u32 i = 0; i < n; ++i) {
        u8 b = in[i];
        bool end = false;
        if (L.prev_cr) {
            if (b != '\n') { *used = i; fail(p, Err::Malformed, st, "a bare CR in the head"); return -1; }
            L.prev_cr = false;
            end = true;
        } else if (b == '\r') {
            L.prev_cr = true;
        } else if (b == '\n') {
            if (!p.spec.lenient_lines) { *used = i; fail(p, Err::Malformed, st, "a bare line feed ending a line (kHttpLenientLines takes it)"); return -1; }
            p.tolerated |= kHttpTolBareLf;
            end = true;
        } else {
            ++L.line_len;
        }
        if (!lines_put(p, L, b, trailer)) { *used = i; return -1; }
        if (!trailer && !end && L.lines == 0 && !L.prev_cr && L.line_len <= 5 && b != (u8)"HTTP/"[L.line_len - 1]) {
            *used = i;
            fail(p, Err::Malformed, st, "not HTTP/1: the status line does not begin HTTP/");
            return -1;
        }
        if (!end) continue;
        if (L.line_len == 0) {
            if (L.lines == 0 && !trailer) {
                if (p.spec.reused && L.blanks < 2) { // an old server's stray CRLF after a POST
                    ++L.blanks;
                    p.tolerated |= kHttpTolBlankLines;
                    L.len = 0;
                    continue;
                }
                *used = i + 1;
                fail(p, Err::Malformed, st, "a blank line before the status line");
                return -1;
            }
            *used = i + 1;
            return 1;
        }
        ++L.lines;
        L.line_len = 0;
    }
    *used = n;
    return 0;
}

void lines_reset(HttpLines& L) {
    L.len = L.line_len = L.lines = 0;
    L.prev_cr = false;
}

// The next line of a finished section from `at`: its bytes without the line's end, and
// where the next begins. False past the end.
bool next_line(const u8* buf, u32 len, u32& at, u32& start, u32& n) {
    if (at >= len) return false;
    const u8* nl = (const u8*)memchr(buf + at, '\n', len - at);
    u32 e = nl ? (u32)(nl - buf) : len;
    start = at;
    n = e - at;
    if (n && buf[start + n - 1] == '\r') --n;
    at = nl ? e + 1 : len;
    return true;
}

// The header fields of a finished section from `from` on, written in place as
// name\0value\0 (a folded line joined to its field with one space), into a new array.
HttpStep parse_fields(HttpParse& p, u8* buf, u32 len, u32 from, u32 max, bool trailer, HttpHeader** out, u32* count) {
    const HttpStage st = trailer ? HttpStage::Body : HttpStage::Head;
    // Counted first, so the array is allocated once, to its size.
    u32 at = from, s = 0, n = 0, fields = 0;
    while (next_line(buf, len, at, s, n) && n) {
        if (!is_ows(buf[s])) ++fields;
    }
    if (fields > max) return fail(p, Err::TooBig, st, trailer ? "more trailers than trailers allows" : "more header fields than headers allows");
    HttpHeader* h = nullptr;
    if (fields) {
        h = alloc_items<HttpHeader>(p.alloc, fields);
        if (!h) return fail(p, Err::NoMemory, st, "out of memory for the headers");
    }
    *out   = h;
    *count = fields;
    u32 w = from, k = 0;
    bool framing_prev = false;
    at = from;
    while (next_line(buf, len, at, s, n) && n) {
        u32 e = s + n;
        if (is_ows(buf[s])) {
            if (!k) return fail(p, Err::Malformed, st, "a folded line where the first header should be");
            if (framing_prev) return fail(p, Err::Malformed, st, "a folded Content-Length or Transfer-Encoding");
            p.tolerated |= kHttpTolFolded;
            while (s < e && is_ows(buf[s])) ++s;
            while (e > s && is_ows(buf[e - 1])) --e;
            for (u32 i = s; i < e; ++i)
                if (is_ctl(buf[i])) return fail(p, Err::Malformed, st, "a control byte in a header value");
            if (e == s) continue;
            bool empty = h[k - 1].value[0] == 0;
            --w; // the value's NUL
            if (!empty) buf[w++] = ' ';
            memmove(buf + w, buf + s, e - s);
            w += e - s;
            buf[w++] = 0;
            continue;
        }
        u32 colon = s;
        while (colon < e && buf[colon] != ':') ++colon;
        if (colon == e) return fail(p, Err::Malformed, st, "a header line with no colon");
        if (colon == s) return fail(p, Err::Malformed, st, "an empty header name");
        for (u32 i = s; i < colon; ++i) {
            if (is_ows(buf[i])) return fail(p, Err::Malformed, st, "a space between a header's name and its colon");
            if (!http_tchar(buf[i])) return fail(p, Err::Malformed, st, "a header name with a byte that is not a token's");
        }
        u32 vs = colon + 1, ve = e;
        while (vs < ve && is_ows(buf[vs])) ++vs;
        while (ve > vs && is_ows(buf[ve - 1])) --ve;
        for (u32 i = vs; i < ve; ++i)
            if (is_ctl(buf[i])) return fail(p, Err::Malformed, st, "a control byte in a header value");
        u32 nn = colon - s, vn = ve - vs;
        memmove(buf + w, buf + s, nn);
        buf[w + nn] = 0;
        h[k].name = (const char*)buf + w;
        w += nn + 1;
        memmove(buf + w, buf + vs, vn);
        buf[w + vn] = 0;
        h[k].value  = (const char*)buf + w;
        h[k].secret = false;
        w += vn + 1;
        framing_prev = http_ieq(h[k].name, "Content-Length") || http_ieq(h[k].name, "Transfer-Encoding");
        ++k;
    }
    return HttpStep::More;
}

// The elements of a comma-separated list, trimmed; empty ones included (the caller decides).
bool next_elem(const char*& s, const char** e, u32* en) {
    if (!*s) return false;
    const char* c = s;
    while (*c && *c != ',') ++c;
    const char* a = s;
    const char* b = c;
    while (a < b && is_ows((u8)*a)) ++a;
    while (b > a && is_ows((u8)b[-1])) --b;
    *e  = a;
    *en = (u32)(b - a);
    s = *c ? c + 1 : c;
    return true;
}

bool elem_is(const char* e, u32 n, const char* word) { return strlen(word) == n && http_ieqn(e, word, n); }

bool all_tchar(const char* e, u32 n) {
    if (!n) return false;
    for (u32 i = 0; i < n; ++i)
        if (!http_tchar((u8)e[i])) return false;
    return true;
}

// ---- the head -----------------------------------------------------------------------------

HttpStep parse_status(HttpParse& p, u8* buf, u32 len, u32* after) {
    u32 at = 0, s = 0, n = 0;
    next_line(buf, len, at, s, n);
    const u8* l = buf + s;
    if (n < 8 || memcmp(l, "HTTP/1.", 7) != 0 || l[7] < '0' || l[7] > '9')
        return fail(p, Err::Malformed, HttpStage::Head, "not HTTP/1: the status line's version");
    p.resp.version = l[7] == '0' ? HttpVersion::V10 : HttpVersion::V11;
    if (n < 9 || l[8] != ' ') return fail(p, Err::Malformed, HttpStage::Head, "not HTTP/1: the status line's version");
    if (n < 12 || l[9] < '0' || l[9] > '9' || l[10] < '0' || l[10] > '9' || l[11] < '0' || l[11] > '9' || (n > 12 && l[12] != ' '))
        return fail(p, Err::Malformed, HttpStage::Head, "a status code that is not three digits");
    u16 code = (u16)((l[9] - '0') * 100 + (l[10] - '0') * 10 + (l[11] - '0'));
    if (code < 100 || code > 599) return fail(p, Err::Malformed, HttpStage::Head, "a status code under 100 or over 599");
    p.resp.code = code;
    if (n == 12) {
        p.tolerated |= kHttpTolNoReasonSp;
        p.resp.reason = "";
    } else {
        for (u32 i = 13; i < n; ++i)
            if (is_ctl(l[i])) return fail(p, Err::Malformed, HttpStage::Head, "a control byte in the reason phrase");
        buf[s + n] = 0; // over the CR or the LF
        p.resp.reason = (const char*)buf + s + 13;
    }
    *after = at;
    return HttpStep::More;
}

HttpStep head_framing(HttpParse& p) {
    HttpResponse& r = p.resp;
    const u16 code = r.code;
    // RFC 9112, 6.3, in its order.
    if (p.spec.head_method || code == 204 || code == 304) { r.framing = HttpFraming::None; return HttpStep::More; }
    if (p.spec.connect_method && code >= 200 && code < 300) { p.tunnel = true; r.framing = HttpFraming::None; return HttpStep::More; }
    u32 te_count = 0, cl_count = 0;
    for (u32 i = 0; i < p.nhdrs; ++i) {
        if (http_ieq(p.hdrs[i].name, "Transfer-Encoding")) ++te_count;
        else if (http_ieq(p.hdrs[i].name, "Content-Length")) ++cl_count;
    }
    if (te_count && cl_count) return fail(p, Err::Malformed, HttpStage::Head, "Transfer-Encoding and Content-Length together");
    if (te_count) {
        if (r.version == HttpVersion::V10) return fail(p, Err::Malformed, HttpStage::Head, "Transfer-Encoding in an HTTP/1.0 response");
        if (te_count > 1) return fail(p, Err::Malformed, HttpStage::Head, "Transfer-Encoding twice");
        const char* v = nullptr;
        for (u32 i = 0; i < p.nhdrs && !v; ++i)
            if (http_ieq(p.hdrs[i].name, "Transfer-Encoding")) v = p.hdrs[i].value;
        bool chunked = false, other = false, any = false;
        const char* e;
        u32 en;
        while (next_elem(v, &e, &en)) {
            if (!en) continue;
            any = true;
            if (elem_is(e, en, "chunked")) {
                if (chunked) return fail(p, Err::Malformed, HttpStage::Head, "chunked named twice in Transfer-Encoding");
                chunked = true;
            } else if (all_tchar(e, en)) {
                other = true;
            } else {
                return fail(p, Err::Malformed, HttpStage::Head, "a Transfer-Encoding that is not a list of codings");
            }
        }
        if (!any) return fail(p, Err::Malformed, HttpStage::Head, "an empty Transfer-Encoding");
        if (other) return fail(p, Err::NotSupported, HttpStage::Head, "a transfer coding the client did not ask for");
        r.framing = HttpFraming::Chunked;
        p.cstate  = CSize;
        return HttpStep::More;
    }
    if (cl_count) {
        u64 len = 0;
        u32 seen = 0;
        for (u32 i = 0; i < p.nhdrs; ++i) {
            if (!http_ieq(p.hdrs[i].name, "Content-Length")) continue;
            const char* v = p.hdrs[i].value;
            const char* e;
            u32 en;
            if (!*v) return fail(p, Err::Malformed, HttpStage::Head, "a Content-Length with nothing in it");
            while (next_elem(v, &e, &en)) {
                if (!en) return fail(p, Err::Malformed, HttpStage::Head, "a Content-Length with nothing in it");
                u64 x = 0;
                for (u32 k = 0; k < en; ++k) {
                    if (e[k] < '0' || e[k] > '9') return fail(p, Err::Malformed, HttpStage::Head, "a Content-Length that is not digits");
                    u64 d = (u64)(e[k] - '0');
                    if (x > (kMax63 - d) / 10) return fail(p, Err::Malformed, HttpStage::Head, "a Content-Length past 2^63");
                    x = x * 10 + d;
                }
                if (seen && x != len) return fail(p, Err::Malformed, HttpStage::Head, "Content-Lengths that differ");
                len = x;
                ++seen;
            }
        }
        if (seen > 1) p.tolerated |= kHttpTolManyLengths;
        r.framing   = HttpFraming::Length;
        p.remaining = len;
        return HttpStep::More;
    }
    r.framing = HttpFraming::Close;
    return HttpStep::More;
}

HttpStep head_coding(HttpParse& p) {
    if (!p.spec.decode || p.resp.framing == HttpFraming::None) return HttpStep::More;
    u32 codings = 0;
    u8 c = 0;
    bool unknown = false;
    for (u32 i = 0; i < p.nhdrs; ++i) {
        if (!http_ieq(p.hdrs[i].name, "Content-Encoding")) continue;
        const char* v = p.hdrs[i].value;
        const char* e;
        u32 en;
        while (next_elem(v, &e, &en)) {
            if (!en || elem_is(e, en, "identity")) continue;
            ++codings;
            if (elem_is(e, en, "gzip") || elem_is(e, en, "x-gzip")) c = 1;
            else if (elem_is(e, en, "deflate")) c = 2;
            else unknown = true;
        }
    }
    if (!codings) return HttpStep::More;
    if (codings > 1) return fail(p, Err::NotSupported, HttpStage::Head, "two content codings on one response");
    if (unknown) return fail(p, Err::NotSupported, HttpStage::Head, "a content coding the client did not ask for");
    if (p.spec.coded_refused) return fail(p, Err::Malformed, HttpStage::Head, "a coded body to a range or a resume, which cannot be joined to anything");
    p.coding = c;
    p.resp.decoded = true;
    return HttpStep::More;
}

void drop_head(HttpParse& p) {
    free_items(p.alloc, p.hdrs, p.nhdrs);
    p.hdrs  = nullptr;
    p.nhdrs = 0;
}

// A head has been read whole: interim, or the final one.
HttpStep on_head(HttpParse& p) {
    u32 after = 0;
    if (parse_status(p, p.head.buf, p.head.len, &after) == HttpStep::Failed) return HttpStep::Failed;
    drop_head(p);
    if (parse_fields(p, p.head.buf, p.head.len, after, p.caps.headers, false, &p.hdrs, &p.nhdrs) == HttpStep::Failed) return HttpStep::Failed;
    HttpResponse& r = p.resp;
    r.headers = Span<const HttpHeader>(p.hdrs, p.nhdrs);
    if (r.code < 200) {
        if (r.code == 101) {
            if (!p.spec.upgrade) return fail(p, Err::Malformed, HttpStage::Head, "a 101 when no upgrade was asked");
            bool named = false;
            for (u32 i = 0; i < p.nhdrs && !named; ++i) {
                if (!http_ieq(p.hdrs[i].name, "Upgrade")) continue;
                const char* v = p.hdrs[i].value;
                const char* e;
                u32 en;
                while (next_elem(v, &e, &en))
                    if (elem_is(e, en, p.spec.upgrade)) named = true;
            }
            if (!named) return fail(p, Err::Malformed, HttpStage::Head, "a 101 that names another protocol");
            p.upgraded = true;
            r.framing  = HttpFraming::None;
            p.phase    = PBodyStart;
            return HttpStep::Head;
        }
        if (++p.interim > p.caps.interim) return fail(p, Err::TooBig, HttpStage::Head, "more 1xx responses than interim allows");
        p.interim_code = r.code;
        lines_reset(p.head);
        return HttpStep::Interim;
    }
    if (head_framing(p) == HttpStep::Failed) return HttpStep::Failed;
    if (head_coding(p) == HttpStep::Failed) return HttpStep::Failed;
    bool close = false, keep_alive = false;
    for (u32 i = 0; i < p.nhdrs; ++i) {
        if (!http_ieq(p.hdrs[i].name, "Connection")) continue;
        const char* v = p.hdrs[i].value;
        const char* e;
        u32 en;
        while (next_elem(v, &e, &en)) {
            if (elem_is(e, en, "close")) close = true;
            else if (elem_is(e, en, "keep-alive")) keep_alive = true;
        }
    }
    if (r.version == HttpVersion::V11) p.keep = !close;
    else p.keep = keep_alive && !close && r.framing == HttpFraming::Length;
    if (r.framing == HttpFraming::Close || p.tunnel || p.upgraded) p.keep = false;
    p.phase = PBodyStart;
    return HttpStep::Head;
}

// ---- the body -------------------------------------------------------------------------------

// A chunk's size line, or the CRLF after its data: 1 when data follows, 2 at the last chunk,
// 0 when the input is all used, -1 refused.
int chunk_feed(HttpParse& p, const u8* in, u32 n, u32* used) {
    for (u32 i = 0; i < n; ++i) {
        u8 b = in[i];
        bool end = false;
        if (p.cstate == CDataCr || p.cstate == CDataLf) {
            if (p.cstate == CDataCr && b == '\r') { p.cstate = CDataLf; continue; }
            if (b == '\n' && (p.cstate == CDataLf || p.spec.lenient_lines)) {
                if (p.cstate == CDataCr) p.tolerated |= kHttpTolBareLf;
                p.cstate = CSize;
                continue;
            }
            *used = i;
            fail(p, Err::Malformed, HttpStage::Body, "a byte other than CRLF after a chunk's data");
            return -1;
        }
        if (++p.cline > p.caps.chunk_line) { *used = i; fail(p, Err::TooBig, HttpStage::Body, "a chunk size line past chunk_line"); return -1; }
        i32 h = hexval(b);
        switch (p.cstate) {
        case CSize:
            if (h >= 0) {
                if (p.remaining > (kMax63 >> 4)) { *used = i; fail(p, Err::Malformed, HttpStage::Body, "a chunk size past 2^63"); return -1; }
                p.remaining = p.remaining * 16 + (u64)h;
                p.cdigit = true;
                break;
            }
            if (!p.cdigit) { *used = i; fail(p, Err::Malformed, HttpStage::Body, "a chunk size with no digits"); return -1; }
            if (is_ows(b)) { p.cstate = CPad; p.tolerated |= kHttpTolChunkPad; break; }
            [[fallthrough]];
        case CPad:
            if (is_ows(b)) break;
            if (b == ';') { p.cstate = CExt; break; }
            if (b == '\r') { p.cstate = CLineLf; break; }
            if (b == '\n') {
                if (!p.spec.lenient_lines) { *used = i; fail(p, Err::Malformed, HttpStage::Body, "a bare line feed ending a chunk size line"); return -1; }
                p.tolerated |= kHttpTolBareLf;
                end = true;
                break;
            }
            *used = i;
            fail(p, Err::Malformed, HttpStage::Body, "a byte after a chunk size that is not one");
            return -1;
        case CExt:
            if (b == '\r') { p.cstate = CLineLf; break; }
            if (b == '\n') {
                if (!p.spec.lenient_lines) { *used = i; fail(p, Err::Malformed, HttpStage::Body, "a bare line feed ending a chunk size line"); return -1; }
                p.tolerated |= kHttpTolBareLf;
                end = true;
                break;
            }
            if (is_ctl(b)) { *used = i; fail(p, Err::Malformed, HttpStage::Body, "a control byte in a chunk extension"); return -1; }
            break;
        case CLineLf:
            if (b != '\n') { *used = i; fail(p, Err::Malformed, HttpStage::Body, "a bare CR in a chunk size line"); return -1; }
            end = true;
            break;
        default: break;
        }
        if (!end) continue;
        *used    = i + 1;
        p.cline  = 0;
        p.cdigit = false;
        if (!p.remaining) return 2;
        p.cstate = CData;
        return 1;
    }
    *used = n;
    return 0;
}

bool check_caps(HttpParse& p) {
    HttpResponse& r = p.resp;
    if (p.max_bytes && r.body_bytes > p.max_bytes) {
        fail(p, Err::TooBig, p.coding ? HttpStage::Decode : HttpStage::Body, "a body past max_bytes");
        return false;
    }
    if (p.coding && r.body_bytes > p.caps.ratio_after && r.body_bytes / (p.caps.ratio ? p.caps.ratio : 1) > r.wire_bytes) {
        fail(p, Err::TooBig, HttpStage::Decode, "a coded body that decodes past the ratio cap");
        return false;
    }
    return true;
}

const char* decode_why(InflateResult r) {
    switch (r) {
    case InflateResult::Truncated:   return "a coded body that ends before its stream does";
    case InflateResult::BadHeader:   return "a coded body whose header is not one (or bytes after its last member)";
    case InflateResult::BadChecksum: return "a coded body whose checksum or length does not match";
    default:                         return "a coded body that does not decode";
    }
}

} // namespace

void http_parse_init(HttpParse& p, const HttpParseSpec& spec) {
    p = HttpParse{};
    p.spec  = spec;
    p.caps  = spec.caps ? *spec.caps : HttpCaps{};
    p.alloc = spec.alloc ? spec.alloc : mem_general();
    p.head.limit  = p.caps.head_bytes;
    p.trail.limit = p.caps.trailer_bytes;
    p.phase = PHead;
}

void http_parse_set_max(HttpParse& p, u64 max_bytes) { p.max_bytes = max_bytes; }

void http_parse_extra(HttpParse& p) { p.tolerated |= kHttpTolExtraBytes; }

bool http_parse_reusable(const HttpParse& p) { return p.phase == PDone && p.keep && !p.tolerated; }

void http_parse_free(HttpParse& p) {
    drop_head(p);
    free_items(p.alloc, p.trs, p.ntrs);
    free_in(p.alloc, p.head.buf, p.head.cap);
    free_in(p.alloc, p.trail.buf, p.trail.cap);
    if (p.win) free_in(p.alloc, p.win, sizeof(InflateWindow));
    p.trs = nullptr;
    p.ntrs = 0;
    p.head.buf = p.trail.buf = nullptr;
    p.head.cap = p.trail.cap = 0;
    p.win = nullptr;
    p.resp.headers = p.resp.trailers = Span<const HttpHeader>();
    p.resp.reason = "";
}

u64 http_parse_bound(const HttpCaps& caps) {
    // A buffer's growth holds the old block and the new one for the copy.
    return 2ull * caps.head_bytes + (u64)caps.headers * sizeof(HttpHeader) + 2ull * caps.trailer_bytes +
           (u64)caps.trailers * sizeof(HttpHeader) + sizeof(InflateWindow);
}

HttpStep http_parse(HttpParse& p, const u8* in, u32 in_n, HttpEnd end, u8* dst, u32 dst_cap, u32* consumed, u32* produced) {
    u32 used = 0, made = 0;
    HttpResponse& r = p.resp;
    auto out = [&](HttpStep s) {
        *consumed = used;
        *produced = made;
        return s;
    };
    // `avail` body bytes from the input (0: only what the window holds) into the room, as
    // they are or decoded. 0 to go on, 1 when the room is full, -1 failed.
    auto deliver = [&](u32 avail) -> int {
        u32 room = dst_cap - made;
        if (p.max_bytes && p.max_bytes - r.body_bytes + 1 < room) room = (u32)(p.max_bytes - r.body_bytes + 1);
        u32 took = 0, gave = 0;
        InflateResult ir = InflateResult::Ok;
        if (!p.coding) {
            took = gave = avail < room ? avail : room;
            if (took) memcpy(dst + made, in + used, took);
        } else {
            InflateOut o = inflate_window(*p.win, in + used, avail, dst + made, room, true);
            took = (u32)o.consumed;
            gave = (u32)o.produced;
            ir   = o.result;
        }
        used += took;
        made += gave;
        r.wire_bytes += took;
        r.body_bytes += gave;
        if (r.framing != HttpFraming::Close) p.remaining -= took;
        if (!check_caps(p)) return -1;
        if (!p.coding) return took < avail ? 1 : 0;
        if (ir == InflateResult::Overflow) return 1;
        if (ir == InflateResult::Ok) {
            p.coded_done = true;
            if (p.win->over) { fail(p, Err::Malformed, HttpStage::Decode, "bytes after the coded body's end"); return -1; }
            return 0;
        }
        if (ir != InflateResult::Truncated) { fail(p, Err::Malformed, HttpStage::Decode, decode_why(ir)); return -1; }
        return 0;
    };
    for (;;) {
        switch ((HttpPhase)p.phase) {
        case PDone: return out(HttpStep::Done);
        case PFailed: return out(HttpStep::Failed);

        case PHead: {
            u32 k = 0;
            int got = lines_feed(p, p.head, in + used, in_n - used, &k, false);
            used += k;
            if (got < 0) return out(HttpStep::Failed);
            if (got == 0) {
                if (end == HttpEnd::No) return out(HttpStep::More);
                bool none = !p.head.len && !p.interim && !p.head.blanks;
                return out(fail(p, Err::HttpTruncated, HttpStage::Head, none ? "the connection ended before a response" : "the connection ended inside the head"));
            }
            return out(on_head(p));
        }

        case PBodyStart:
            if (r.framing == HttpFraming::None) { p.phase = PDone; continue; }
            if (r.framing == HttpFraming::Length && !p.coding && p.max_bytes && p.remaining > p.max_bytes)
                return out(fail(p, Err::TooBig, HttpStage::Body, "a Content-Length past max_bytes"));
            if (p.coding) {
                p.win = (InflateWindow*)alloc_in(p.alloc, sizeof(InflateWindow), 8);
                if (!p.win) return out(fail(p, Err::NoMemory, HttpStage::Decode, "out of memory for the inflate window"));
                inflate_window_init(*p.win, p.coding == 1 ? InflateFraming::Gzip : InflateFraming::ZlibOrRaw);
            }
            p.phase = (r.framing == HttpFraming::Length && !p.remaining) ? PFinish : PBody;
            continue;

        case PBody: {
            // Decoded bytes waiting in the window go out before anything after them is judged
            // (a chunk's CRLF, the end of the input), so a response fails the same way
            // however it is cut.
            if (p.coding && p.win->pend_n) {
                int d = deliver(0);
                if (d) return out(d < 0 ? HttpStep::Failed : HttpStep::Full);
            }
            // A chunk's data all taken: its CRLF comes next.
            if (r.framing == HttpFraming::Chunked && p.cstate == CData && !p.remaining) p.cstate = CDataCr;
            if (r.framing == HttpFraming::Chunked && p.cstate != CData) {
                u32 k = 0;
                int got = chunk_feed(p, in + used, in_n - used, &k);
                used += k;
                if (got < 0) return out(HttpStep::Failed);
                if (got == 2) { p.phase = PTrailer; continue; }
                if (got == 0) {
                    if (end == HttpEnd::No) return out(HttpStep::More);
                    return out(fail(p, Err::HttpTruncated, HttpStage::Body, "the connection ended inside a chunked body"));
                }
            }
            u32 avail = in_n - used;
            if (r.framing != HttpFraming::Close && p.remaining < avail) avail = (u32)p.remaining;
            if (!avail) {
                if (r.framing == HttpFraming::Length && !p.remaining) { p.phase = PFinish; continue; }
                if (end == HttpEnd::No) return out(HttpStep::More);
                if (r.framing != HttpFraming::Close)
                    return out(fail(p, Err::HttpTruncated, HttpStage::Body, "the connection ended inside a body whose length was stated"));
                if (end == HttpEnd::Unclean && !p.spec.end_settled)
                    return out(fail(p, Err::TlsTruncated, HttpStage::Body, "the connection ended without TLS's close, and its end is what ends the body"));
                p.phase = PFinish;
                continue;
            }
            if (p.coded_done) return out(fail(p, Err::Malformed, HttpStage::Decode, "bytes after the coded body's end"));
            int d = deliver(avail);
            if (d) return out(d < 0 ? HttpStep::Failed : HttpStep::Full);
            continue;
        }

        case PTrailer: {
            u32 k = 0;
            int got = lines_feed(p, p.trail, in + used, in_n - used, &k, true);
            used += k;
            if (got < 0) return out(HttpStep::Failed);
            if (got == 0) {
                if (end == HttpEnd::No) return out(HttpStep::More);
                if (p.trail.line_len || p.trail.prev_cr)
                    return out(fail(p, Err::HttpTruncated, HttpStage::Body, "the connection ended inside the trailers"));
                p.tolerated |= kHttpTolNoFinalCrlf; // the body is whole: the last chunk came
            }
            if (p.trail.len &&
                parse_fields(p, p.trail.buf, p.trail.len, 0, p.caps.trailers, true, &p.trs, &p.ntrs) == HttpStep::Failed)
                return out(HttpStep::Failed);
            r.trailers = Span<const HttpHeader>(p.trs, p.ntrs);
            p.phase = PFinish;
            continue;
        }

        case PFinish:
            if (p.coding && !p.coded_done) {
                if (!r.wire_bytes) {
                    p.tolerated |= kHttpTolEmptyCoded;
                    p.coded_done = true;
                } else {
                    u32 room = dst_cap - made;
                    if (p.max_bytes && p.max_bytes - r.body_bytes + 1 < room) room = (u32)(p.max_bytes - r.body_bytes + 1);
                    InflateOut o = inflate_window(*p.win, nullptr, 0, dst + made, room, false);
                    made += (u32)o.produced;
                    r.body_bytes += o.produced;
                    if (!check_caps(p)) return out(HttpStep::Failed);
                    if (o.result == InflateResult::Overflow) return out(HttpStep::Full);
                    if (o.result != InflateResult::Ok) return out(fail(p, Err::Malformed, HttpStage::Decode, decode_why(o.result)));
                    if (p.win->over) return out(fail(p, Err::Malformed, HttpStage::Decode, "bytes after the coded body's end"));
                    p.coded_done = true;
                }
            }
            p.phase = PDone;
            continue;
        }
    }
}

} // namespace kv
