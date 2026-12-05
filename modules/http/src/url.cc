// URLs (net slice 4, H1 and H2): read, written, escaped, and a Location resolved against the
// URL it answered. The host is the one part treated as a name; the path and query are
// bytes, encoded where they must be and otherwise sent as written.
#include "http_internal.h"
#include "korvid/idna/idna.h"
#include <string.h>

namespace kv {

namespace {

bool is_hex(u8 b) { return (b >= '0' && b <= '9') || (b >= 'a' && b <= 'f') || (b >= 'A' && b <= 'F'); }
bool is_digit(u8 b) { return b >= '0' && b <= '9'; }
bool is_alpha(u8 b) { return (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z'); }

const char k_hex[] = "0123456789ABCDEF";

void put_pct(PathBuf& out, u8 b) {
    char e[3] = {'%', k_hex[b >> 4], k_hex[b & 15]};
    out.append(e, 3);
}

// Bytes encoded in a path, and in a query (WHATWG's sets, short of what RFC 3986 reserves:
// what is not encoded is sent as written, since some servers mean it).
bool enc_path(u8 b) { return b >= 0x80 || b == ' ' || b == '"' || b == '<' || b == '>' || b == '`' || b == '{' || b == '}'; }
bool enc_query(u8 b) { return b >= 0x80 || b == ' ' || b == '"' || b == '<' || b == '>'; }

void encode(PathBuf& out, const char* s, usize n, bool (*must)(u8)) {
    for (usize i = 0; i < n; ++i) {
        u8 b = (u8)s[i];
        if (b == '%') {
            if (i + 2 < n && is_hex((u8)s[i + 1]) && is_hex((u8)s[i + 2])) out.append('%'); // already encoded
            else
                out.append("%25", 3);
            continue;
        }
        if (must(b)) put_pct(out, b);
        else out.append((char)b);
    }
}

// The last label of a name (a trailing dot, the root's, not counted) is a number in any of
// the forms inet_aton takes: digits, or 0x and hex digits.
bool last_label_numeric(const char* h, usize n) {
    if (n && h[n - 1] == '.') --n;
    usize s = n;
    while (s > 0 && h[s - 1] != '.') --s;
    const char* l = h + s;
    usize ln = n - s;
    if (!ln) return false;
    usize i = 0;
    bool hex = ln >= 2 && l[0] == '0' && (l[1] == 'x' || l[1] == 'X');
    if (hex) i = 2;
    for (; i < ln; ++i)
        if (hex ? !is_hex((u8)l[i]) : !is_digit((u8)l[i])) return false;
    return true;
}

bool url_fail(const char** why, const char* w, HttpUrl* out) {
    if (why) *why = w;
    out->target.clear();
    out->userinfo.clear();
    out->host[0] = 0;
    out->port = 0;
    out->port_given = out->host_v6 = out->host_addr = false;
    out->path_len = 0;
    return false;
}

} // namespace

bool http_url_parse(const char* url, HttpUrl* out, const char** why) {
    out->target.clear();
    out->userinfo.clear();
    if (!url) return url_fail(why, "no URL", out);
    usize n = strlen(url);
    for (usize i = 0; i < n; ++i) {
        u8 b = (u8)url[i];
        if (b < 0x20 || b == 0x7F) return url_fail(why, "a control byte in the URL", out);
        if (b == '\\') return url_fail(why, "a backslash in the URL (read as a slash by some, not by others)", out);
    }
    usize at;
    if (http_ieqn(url, "http://", 7)) { out->scheme = HttpScheme::Http; at = 7; }
    else if (http_ieqn(url, "https://", 8)) { out->scheme = HttpScheme::Https; at = 8; }
    else return url_fail(why, "not an http or https URL", out);

    usize auth_end = at;
    while (auth_end < n && url[auth_end] != '/' && url[auth_end] != '?' && url[auth_end] != '#') ++auth_end;
    usize host_at = at;
    for (usize i = auth_end; i > at; --i)
        if (url[i - 1] == '@') { host_at = i; break; }
    if (host_at > at) out->userinfo.set(url + at, host_at - 1 - at);

    // The host and the port.
    usize host_end, port_at = 0;
    bool has_port = false;
    out->host_v6 = out->host_addr = false;
    if (host_at < auth_end && url[host_at] == '[') {
        usize close = host_at + 1;
        while (close < auth_end && url[close] != ']') ++close;
        if (close == auth_end) return url_fail(why, "an IPv6 address with no closing bracket", out);
        usize len = close - host_at - 1;
        char text[kHttpHostMax];
        if (!len || len >= sizeof text) return url_fail(why, "an IPv6 address that is not one", out);
        memcpy(text, url + host_at + 1, len);
        text[len] = 0;
        if (memchr(text, '%', len)) return url_fail(why, "a zone in an IPv6 address", out);
        NetAddr a;
        if (!memchr(text, ':', len) || !net_addr_parse(text, &a) || a.family == NetFamily::None) return url_fail(why, "an IPv6 address that is not one", out);
        char f[kNetAddrText];
        net_addr_format(a, f, sizeof f, false);
        memcpy(out->host, f, strlen(f) + 1);
        out->host_v6   = a.family == NetFamily::V6;
        out->host_addr = true;
        host_end = close + 1;
        if (host_end < auth_end) {
            if (url[host_end] != ':') return url_fail(why, "bytes after an IPv6 address's bracket", out);
            has_port = true;
            port_at  = host_end + 1;
        }
    } else {
        host_end = host_at;
        while (host_end < auth_end && url[host_end] != ':') ++host_end;
        if (host_end < auth_end) { has_port = true; port_at = host_end + 1; }
        usize len = host_end - host_at;
        if (!len) return url_fail(why, "no host", out);
        if (len >= kIdnaMaxName) return url_fail(why, "a host name too long", out);
        char text[kIdnaMaxName];
        memcpy(text, url + host_at, len);
        text[len] = 0;
        if (memchr(text, '%', len)) return url_fail(why, "a percent sign in the host", out);
        NetAddr a;
        if (net_addr_parse(text, &a) && a.family == NetFamily::V4 && !memchr(text, ':', len)) {
            char f[kNetAddrText];
            net_addr_format(a, f, sizeof f, false);
            memcpy(out->host, f, strlen(f) + 1);
            out->host_addr = true;
        } else {
            if (last_label_numeric(text, len)) return url_fail(why, "a host whose last label is a number (an address written in a form some read and others do not)", out);
            LocalPath ascii;
            const char* iw = nullptr;
            if (!idna_from_utf8(text, ascii, &iw)) return url_fail(why, iw ? iw : "a host name that is not one", out);
            if (ascii.len() >= kHttpHostMax) return url_fail(why, "a host name too long", out);
            memcpy(out->host, ascii.c_str(), ascii.len() + 1);
        }
    }
    out->port_given = false;
    out->port = out->default_port();
    if (has_port && port_at < auth_end) {
        u32 port = 0;
        for (usize i = port_at; i < auth_end; ++i) {
            if (!is_digit((u8)url[i])) return url_fail(why, "a port that is not a number", out);
            port = port * 10 + (u32)(url[i] - '0');
            if (port > 65535) return url_fail(why, "a port past 65535", out);
        }
        if (!port) return url_fail(why, "port 0", out);
        out->port = (u16)port;
        out->port_given = true;
    }

    // The path and the query; the fragment is never sent.
    usize frag = auth_end;
    while (frag < n && url[frag] != '#') ++frag;
    usize q = auth_end;
    while (q < frag && url[q] != '?') ++q;
    if (q == auth_end) out->target.append('/');
    else encode(out->target, url + auth_end, q - auth_end, enc_path);
    out->path_len = out->target.len();
    if (q < frag) {
        out->target.append('?');
        encode(out->target, url + q + 1, frag - q - 1, enc_query);
    }
    if (why) *why = "";
    return true;
}

void http_url_format(const HttpUrl& u, PathBuf& out, bool query) {
    out.clear();
    out.append(u.tls() ? "https://" : "http://");
    if (u.host_v6) out.append('[');
    out.append(u.host);
    if (u.host_v6) out.append(']');
    if (u.port != u.default_port()) out.appendf(":%u", (unsigned)u.port);
    if (query || u.target.len() == u.path_len) out.append(u.target.c_str(), u.target.len());
    else {
        out.append(u.target.c_str(), u.path_len);
        out.append("?[struck]");
    }
}

void http_url_escape(const char* text, PathBuf& out) {
    out.clear();
    for (const char* p = text ? text : ""; *p; ++p) {
        u8 b = (u8)*p;
        if (is_alpha(b) || is_digit(b) || b == '-' || b == '.' || b == '_' || b == '~') out.append((char)b);
        else put_pct(out, b);
    }
}

void http_url_query(PathBuf& url, const char* name, const char* value) {
    LocalPath tail, e;
    const char* s = url.c_str();
    const char* hash = strchr(s, '#');
    u32 cut = hash ? (u32)(hash - s) : url.len();
    tail.set(s + cut, url.len() - cut);
    url.truncate(cut);
    url.append(memchr(url.c_str(), '?', url.len()) ? '&' : '?');
    http_url_escape(name, e);
    url.append(e.c_str(), e.len());
    url.append('=');
    http_url_escape(value, e);
    url.append(e.c_str(), e.len());
    url.append(tail.c_str(), tail.len());
}

// ---- RFC 3986, section 5.2 ------------------------------------------------------------------

namespace {

struct Ref {
    const char* scheme = nullptr; usize scheme_n = 0;
    const char* auth = nullptr;   usize auth_n = 0;   // auth != null: defined (maybe empty)
    const char* path = "";        usize path_n = 0;
    const char* query = nullptr;  usize query_n = 0;
    const char* frag = nullptr;   usize frag_n = 0;
};

// Appendix B's split, without the regular expression.
void split(const char* s, Ref& r) {
    usize n = strlen(s), at = 0;
    if (n && is_alpha((u8)s[0])) {
        usize i = 1;
        while (i < n && (is_alpha((u8)s[i]) || is_digit((u8)s[i]) || s[i] == '+' || s[i] == '-' || s[i] == '.')) ++i;
        if (i < n && s[i] == ':') { r.scheme = s; r.scheme_n = i; at = i + 1; }
    }
    if (at + 1 < n && s[at] == '/' && s[at + 1] == '/') {
        usize e = at + 2;
        while (e < n && s[e] != '/' && s[e] != '?' && s[e] != '#') ++e;
        r.auth = s + at + 2; r.auth_n = e - at - 2; at = e;
    }
    usize e = at;
    while (e < n && s[e] != '?' && s[e] != '#') ++e;
    r.path = s + at; r.path_n = e - at; at = e;
    if (at < n && s[at] == '?') {
        e = at + 1;
        while (e < n && s[e] != '#') ++e;
        r.query = s + at + 1; r.query_n = e - at - 1; at = e;
    }
    if (at < n && s[at] == '#') { r.frag = s + at + 1; r.frag_n = n - at - 1; }
}

// Section 5.2.4: "." and ".." removed from a path, into `out`.
void remove_dots(const char* in, usize n, PathBuf& out) {
    LocalPath buf;
    buf.set(in, n);
    out.clear();
    const char* p = buf.c_str();
    usize i = 0, len = buf.len();
    auto starts = [&](const char* pre) { usize k = strlen(pre); return len - i >= k && memcmp(p + i, pre, k) == 0; };
    auto pop = [&]() {
        const char* o = out.c_str();
        u32 k = out.len();
        while (k > 0 && o[k - 1] != '/') --k;
        out.truncate(k ? k - 1 : 0);
    };
    while (i < len) {
        if (starts("../")) i += 3;
        else if (starts("./")) i += 2;
        else if (starts("/./")) i += 2;
        else if (len - i == 2 && starts("/.")) { i += 1; buf.data()[i] = '/'; }
        else if (starts("/../")) { i += 3; pop(); }
        else if (len - i == 3 && starts("/..")) { i += 2; buf.data()[i] = '/'; pop(); }
        else if (len - i == 1 && p[i] == '.') i += 1;
        else if (len - i == 2 && starts("..")) i += 2;
        else {
            usize e = i + (p[i] == '/' ? 1 : 0);
            while (e < len && p[e] != '/') ++e;
            out.append(p + i, e - i);
            i = e;
        }
    }
}

} // namespace

bool http_url_resolve(const char* base, const char* ref, PathBuf& out, const char** why) {
    out.clear();
    if (!base || !ref) { if (why) *why = "no URL"; return false; }
    Ref b, r;
    split(base, b);
    split(ref, r);
    if (!b.scheme) { if (why) *why = "a base URL with no scheme"; return false; }
    LocalPath path;
    const char *scheme = b.scheme, *auth = b.auth, *query = r.query;
    usize scheme_n = b.scheme_n, auth_n = b.auth_n, query_n = r.query_n;
    if (r.scheme) {
        scheme = r.scheme; scheme_n = r.scheme_n;
        auth = r.auth; auth_n = r.auth_n;
        remove_dots(r.path, r.path_n, path);
    } else if (r.auth) {
        auth = r.auth; auth_n = r.auth_n;
        remove_dots(r.path, r.path_n, path);
    } else if (!r.path_n) {
        path.set(b.path, b.path_n);
        if (!r.query) { query = b.query; query_n = b.query_n; }
    } else if (r.path[0] == '/') {
        remove_dots(r.path, r.path_n, path);
    } else {
        LocalPath merged;
        if (b.auth && !b.path_n) merged.append('/');
        else {
            usize k = b.path_n;
            while (k > 0 && b.path[k - 1] != '/') --k;
            merged.set(b.path, k);
        }
        merged.append(r.path, r.path_n);
        remove_dots(merged.c_str(), merged.len(), path);
    }
    out.append(scheme, scheme_n);
    out.append(':');
    if (auth) { out.append("//"); out.append(auth, auth_n); }
    out.append(path.c_str(), path.len());
    if (query) { out.append('?'); out.append(query, query_n); }
    if (r.frag) { out.append('#'); out.append(r.frag, r.frag_n); }
    if (why) *why = "";
    return true;
}

} // namespace kv
