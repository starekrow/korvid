// The request's head (net slice 4, H2). The client is held to the grammar it holds servers
// to, because a game builds requests from what players type: nothing that fails a check
// reaches the wire. The engine's headers come first (Host, User-Agent, Accept,
// Accept-Encoding, an Authorization from the URL), then the caller's in their order and
// spelling, then the framing, which is never the caller's to write.
#include "http_internal.h"
#include "korvid/core/base64.h"
#include <string.h>

namespace kv {

namespace {


bool is_token(const char* s, usize max) {
    usize n = 0;
    for (; s[n]; ++n)
        if (!http_tchar((u8)s[n]) || n >= max) return false;
    return n > 0;
}

bool value_ok(const char* v) {
    for (; *v; ++v)
        if (*v == '\r' || *v == '\n') return false;
    return true; // a NUL ends the string: the value cannot hold one
}

// A caller's header that says what a field of the request says: its name, and the field.
const char* framing_field(const char* name) {
    if (http_ieq(name, "Content-Length") || http_ieq(name, "Transfer-Encoding")) return "body";
    if (http_ieq(name, "Expect")) return "expect";
    if (http_ieq(name, "Connection") || http_ieq(name, "Keep-Alive")) return "reuse";
    if (http_ieq(name, "Upgrade")) return "upgrade";
    return nullptr;
}

// Percent-decoding of a userinfo's part, for Basic. False for a `%` not followed by two hex digits.
bool pct_decode(const char* s, usize n, PathBuf& out) {
    auto hex = [](u8 b) -> i32 {
        if (b >= '0' && b <= '9') return b - '0';
        if (b >= 'a' && b <= 'f') return b - 'a' + 10;
        if (b >= 'A' && b <= 'F') return b - 'A' + 10;
        return -1;
    };
    for (usize i = 0; i < n; ++i) {
        if (s[i] != '%') { out.append(s[i]); continue; }
        if (i + 2 >= n) return false;
        i32 h = hex((u8)s[i + 1]), l = hex((u8)s[i + 2]);
        if (h < 0 || l < 0) return false;
        out.append((char)(h * 16 + l));
        i += 2;
    }
    return true;
}

// `user:password` (encoded) as Basic's credentials, "Basic dXNlcjpwYXNz", into `out`.
bool basic(const char* userinfo, PathBuf& out) {
    LocalPath plain;
    const char* colon = strchr(userinfo, ':');
    usize un = colon ? (usize)(colon - userinfo) : strlen(userinfo);
    if (!pct_decode(userinfo, un, plain)) return false;
    plain.append(':');
    if (colon && !pct_decode(colon + 1, strlen(colon + 1), plain)) return false;
    for (u32 i = 0; i < plain.len(); ++i)
        if (plain.c_str()[i] == '\r' || plain.c_str()[i] == '\n' || plain.c_str()[i] == 0) return false;
    LocalPath enc;
    enc.reserve(base64_encoded_len(plain.len()) + 1);
    base64_encode(plain.c_str(), plain.len(), enc.data());
    enc.data()[base64_encoded_len(plain.len())] = 0;
    out.set("Basic ");
    out.append(enc.data(), base64_encoded_len(plain.len()));
    return true;
}

bool refuse(const char** why, const char* w) {
    if (why) *why = w;
    return false;
}

void line(PathBuf& out, const char* name, const char* value) {
    out.append(name);
    out.append(": ");
    out.append(value);
    out.append("\r\n");
}

} // namespace

u32 http_chunk_line(u64 size, char out[24]) {
    char tmp[17];
    u32 n = 0;
    do { tmp[n++] = "0123456789abcdef"[size & 15]; size >>= 4; } while (size);
    for (u32 i = 0; i < n; ++i) out[i] = tmp[n - 1 - i];
    out[n] = '\r'; out[n + 1] = '\n'; out[n + 2] = 0;
    return n + 2;
}

bool http_write_head(const HttpHeadSpec& s, PathBuf& out, const char** why) {
    if (!s.url) return refuse(why, "no URL");
    const HttpUrl& u = *s.url;
    const char* method = s.method ? s.method : "GET";
    if (!is_token(method, 32)) return refuse(why, "a method that is not a token of 32 bytes at most");
    bool bare = (s.flags & kHttpBare) != 0;
    bool has_auth = false;
    // The caller's headers, checked before a byte is written.
    for (u32 i = 0; i < s.headers.len; ++i) {
        const HttpHeader& h = s.headers.data[i];
        if (!h.name || !is_token(h.name, 1024)) return refuse(why, "a header name that is not a token");
        if (!h.value || !value_ok(h.value)) return refuse(why, "a header value with a line break in it");
        if (const char* f = framing_field(h.name)) {
            if (!strcmp(f, "body")) return refuse(why, "a framing header in headers: the body says it (HttpRequest::body)");
            if (!strcmp(f, "expect")) return refuse(why, "Expect in headers: HttpRequest::expect says it");
            if (!strcmp(f, "reuse")) return refuse(why, "Connection in headers: HttpRequest::reuse and upgrade say it");
            return refuse(why, "Upgrade in headers: HttpRequest::upgrade says it");
        }
        if (http_ieq(h.name, "Host") && !(s.flags & kHttpOwnHost)) return refuse(why, "Host in headers without kHttpOwnHost");
        if (http_ieq(h.name, "Authorization")) has_auth = true;
    }
    if (s.body == HttpBodyKind::Chunked && s.version == HttpVersion::V10)
        return refuse(why, "a body of no stated size to an HTTP/1.0 peer: it cannot be chunked");
    if (s.upgrade && (!is_token(s.upgrade, 256))) return refuse(why, "an upgrade that is not a token");
    if (s.user_agent && !value_ok(s.user_agent)) return refuse(why, "a User-Agent with a line break in it");
    LocalPath auth, proxy_auth;
    if (!u.userinfo.empty()) {
        if (!(s.flags & kHttpAllowUserinfo))
            return refuse(why, "user:password@ in the URL (kHttpAllowUserinfo sends it as Authorization)");
        if (!has_auth && !basic(u.userinfo.c_str(), auth)) return refuse(why, "user:password@ in the URL that does not decode");
    }
    if (s.proxy_userinfo && s.proxy_userinfo[0] && !basic(s.proxy_userinfo, proxy_auth))
        return refuse(why, "the proxy's user:password@ does not decode");

    // The request target.
    LocalPath target;
    if (s.target) {
        if (!s.target[0]) return refuse(why, "an empty target");
        for (const char* t = s.target; *t; ++t)
            if ((u8)*t <= 0x20 || (u8)*t == 0x7F) return refuse(why, "a target with a space or a control byte in it");
        target.set(s.target);
    } else if (http_ieq(method, "CONNECT")) {
        target.setf(u.host_v6 ? "[%s]:%u" : "%s:%u", u.host, (unsigned)u.port);
    } else if (s.absolute) {
        http_url_format(u, target, true);
    } else {
        target.set(u.target.c_str(), u.target.len());
    }

    // Written whole, then appended: a refusal leaves `out` as it was.
    LocalPath w;
    w.appendf("%s %s %s\r\n", method, target.c_str(), s.version == HttpVersion::V10 ? "HTTP/1.0" : "HTTP/1.1");
    // The engine's own, each unless the caller's replaces it (by name: an empty value drops it).
    auto given = [&](const char* name) {
        for (u32 i = 0; i < s.headers.len; ++i)
            if (http_ieq(s.headers.data[i].name, name)) return true;
        return false;
    };
    if (!((s.flags & kHttpOwnHost) && given("Host"))) {
        LocalPath host;
        host.setf(u.host_v6 ? "[%s]" : "%s", u.host);
        if (u.port != u.default_port()) host.appendf(":%u", (unsigned)u.port);
        line(w, "Host", host.c_str());
    }
    if (!bare) {
        if (!given("User-Agent") && s.user_agent && s.user_agent[0]) line(w, "User-Agent", s.user_agent);
        if (!given("Accept")) line(w, "Accept", "*/*");
        if (!given("Accept-Encoding") && s.accept_encoding && !(s.flags & kHttpNoDecode)) line(w, "Accept-Encoding", "gzip, deflate");
    }
    if (auth.len()) line(w, "Authorization", auth.c_str());
    if (proxy_auth.len()) line(w, "Proxy-Authorization", proxy_auth.c_str());
    for (u32 i = 0; i < s.headers.len; ++i) {
        const HttpHeader& h = s.headers.data[i];
        bool engines = http_ieq(h.name, "User-Agent") || http_ieq(h.name, "Accept") || http_ieq(h.name, "Accept-Encoding") || http_ieq(h.name, "Host");
        if (engines && !h.value[0]) continue; // removes the engine's
        if (!h.value[0]) { w.append(h.name); w.append(":\r\n"); continue; }
        line(w, h.name, h.value);
    }
    // The framing.
    if (s.body == HttpBodyKind::Length) w.appendf("Content-Length: %llu\r\n", (unsigned long long)s.body_size);
    else if (s.body == HttpBodyKind::Chunked) line(w, "Transfer-Encoding", "chunked");
    else if (http_ieq(method, "POST") || http_ieq(method, "PUT") || http_ieq(method, "PATCH")) line(w, "Content-Length", "0");
    if (s.expect && s.body != HttpBodyKind::None) line(w, "Expect", "100-continue");
    if (s.upgrade) { line(w, "Connection", "Upgrade"); line(w, "Upgrade", s.upgrade); }
    else if (s.close) line(w, "Connection", "close");
    w.append("\r\n");
    out.append(w.c_str(), w.len());
    if (why) *why = "";
    return true;
}

} // namespace kv
