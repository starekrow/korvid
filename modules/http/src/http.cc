// What is small and shared: names for stages and tolerated rules, finding a header, the
// case-insensitive compare every header name goes through.
#include "http_internal.h"
#include <string.h>

namespace kv {

namespace {
u8 lower(u8 b) { return b >= 'A' && b <= 'Z' ? (u8)(b + 32) : b; }
} // namespace

bool http_tchar(u8 b) {
    if ((b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z')) return true;
    return b && strchr("!#$%&'*+-.^_`|~", b) != nullptr;
}

bool http_ieqn(const char* a, const char* b, usize n) {
    for (usize i = 0; i < n; ++i) {
        if (lower((u8)a[i]) != lower((u8)b[i])) return false;
        if (!a[i]) return true;
    }
    return true;
}

bool http_ieq(const char* a, const char* b) {
    for (;; ++a, ++b) {
        if (lower((u8)*a) != lower((u8)*b)) return false;
        if (!*a) return true;
    }
}

bool http_secret_name(const char* name) {
    return http_ieq(name, "Authorization") || http_ieq(name, "Proxy-Authorization") || http_ieq(name, "Cookie");
}

const char* http_stage_name(HttpStage s) {
    static const char* const names[] = {"none", "url", "proxy", "lookup", "connect", "tls", "send", "head", "body", "decode", "sink", "hash", "redirect"};
    return (u32)s < KV_COUNTOF(names) ? names[(u32)s] : "?";
}

const char* http_tolerated_name(u32 bit) {
    static const char* const names[kHttpTolCount] = {
        "blank lines before the status line", "no space after the status code", "a bare line feed ending a line",
        "a folded header", "several equal Content-Lengths", "spaces after a chunk size",
        "no final CRLF after the last chunk", "a coded body with no bytes", "bytes after the body",
    };
    for (u32 i = 0; i < kHttpTolCount; ++i)
        if (bit == 1u << i) return names[i];
    return "?";
}

const char* http_find(const HttpResponse& r, const char* name) {
    for (u32 i = 0; i < r.headers.len; ++i)
        if (http_ieq(r.headers.data[i].name, name)) return r.headers.data[i].value;
    return nullptr;
}

u32 http_find_all(const HttpResponse& r, const char* name, const char** out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < r.headers.len; ++i)
        if (http_ieq(r.headers.data[i].name, name)) {
            if (n < cap) out[n] = r.headers.data[i].value;
            ++n;
        }
    return n;
}

} // namespace kv
