// The request's head (net slice 4, H2) against the bytes it must be: the engine's headers
// at each depth, the caller's in their order and spelling, the framing; and each refusal,
// which writes nothing.
#include "../src/http_internal.h"
#include "korvid/core/log.h"
#include "korvid/core/test.h"
#include <string.h>

namespace {

using namespace kv;

bool head_is(TestCtx& c, const HttpHeadSpec& s, const char* want) {
    LocalPath out;
    const char* why = nullptr;
    bool ok = http_write_head(s, out, &why) && !strcmp(out.c_str(), want);
    if (!ok) KV_ERROR("test", "request head (%s):\n%s\nwanted:\n%s", why ? why : "", out.c_str(), want);
    KV_CHECK(c, ok);
    return ok;
}

bool refused(TestCtx& c, const HttpHeadSpec& s, const char* word) {
    LocalPath out;
    out.set("kept");
    const char* why = nullptr;
    bool ok = !http_write_head(s, out, &why) && !strcmp(out.c_str(), "kept") && why && strstr(why, word);
    if (!ok) KV_ERROR("test", "request refusal \"%s\": why \"%s\", out \"%s\"", word, why ? why : "", out.c_str());
    KV_CHECK(c, ok);
    return ok;
}

} // namespace

void test_request(kv::TestCtx& c) {
    using namespace kv;
    c.begin("http request");
    HttpUrl u, v6, ui;
    http_url_parse("http://example.com/a%20b?x=1#f", &u);
    http_url_parse("https://[::1]:8443/", &v6);
    http_url_parse("http://us%65r:p%3Ass@h/", &ui);

    HttpHeadSpec s;
    s.url = &u;
    head_is(c, s, "GET /a%20b?x=1 HTTP/1.1\r\nHost: example.com\r\nUser-Agent: korvid\r\nAccept: */*\r\nAccept-Encoding: gzip, deflate\r\n\r\n");
    s.url = &v6;
    s.accept_encoding = false;
    head_is(c, s, "GET / HTTP/1.1\r\nHost: [::1]:8443\r\nUser-Agent: korvid\r\nAccept: */*\r\n\r\n");

    // The caller's, after the engine's; one of the engine's names replaces it where the
    // caller put it; an empty value removes it.
    s = HttpHeadSpec{};
    s.url = &u;
    HttpHeader mine[] = {{"X-First", "1"}, {"user-agent", "game/2"}, {"Accept-Encoding", ""}, {"X-Empty", ""}, {"Cookie", "a=b"}};
    s.headers = Span<const HttpHeader>(mine);
    head_is(c, s, "GET /a%20b?x=1 HTTP/1.1\r\nHost: example.com\r\nAccept: */*\r\nX-First: 1\r\nuser-agent: game/2\r\nX-Empty:\r\nCookie: a=b\r\n\r\n");
    // Bare: Host, the caller's and the framing.
    s.flags = kHttpBare;
    s.headers = Span<const HttpHeader>(mine, 1);
    s.method = "POST";
    s.body = HttpBodyKind::Length;
    s.body_size = 12;
    s.expect = true;
    head_is(c, s, "POST /a%20b?x=1 HTTP/1.1\r\nHost: example.com\r\nX-First: 1\r\nContent-Length: 12\r\nExpect: 100-continue\r\n\r\n");
    s.body = HttpBodyKind::Chunked;
    s.expect = false;
    s.close = true;
    head_is(c, s, "POST /a%20b?x=1 HTTP/1.1\r\nHost: example.com\r\nX-First: 1\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n");
    s.body = HttpBodyKind::None;
    s.close = false;
    s.headers = Span<const HttpHeader>();
    head_is(c, s, "POST /a%20b?x=1 HTTP/1.1\r\nHost: example.com\r\nContent-Length: 0\r\n\r\n");
    s.method = "PATCH";
    s.version = HttpVersion::V10;
    head_is(c, s, "PATCH /a%20b?x=1 HTTP/1.0\r\nHost: example.com\r\nContent-Length: 0\r\n\r\n");
    s.method = "GET";
    s.version = HttpVersion::V11;
    s.upgrade = "websocket";
    head_is(c, s, "GET /a%20b?x=1 HTTP/1.1\r\nHost: example.com\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n\r\n");
    s.upgrade = nullptr;
    // The target as given, the absolute form, CONNECT's authority.
    s.method = "OPTIONS";
    s.target = "*";
    head_is(c, s, "OPTIONS * HTTP/1.1\r\nHost: example.com\r\n\r\n");
    s.method = "GET";
    s.target = nullptr;
    s.absolute = true;
    head_is(c, s, "GET http://example.com/a%20b?x=1 HTTP/1.1\r\nHost: example.com\r\n\r\n");
    s.absolute = false;
    s.method = "CONNECT";
    s.url = &v6;
    head_is(c, s, "CONNECT [::1]:8443 HTTP/1.1\r\nHost: [::1]:8443\r\n\r\n");
    s.method = "GET";
    // Host given, with kHttpOwnHost, where the caller put it.
    HttpHeader host[] = {{"X", "1"}, {"Host", "virtual.test"}};
    s.url = &u;
    s.flags = kHttpBare | kHttpOwnHost;
    s.headers = Span<const HttpHeader>(host);
    head_is(c, s, "GET /a%20b?x=1 HTTP/1.1\r\nX: 1\r\nHost: virtual.test\r\n\r\n");
    // No decoding: no Accept-Encoding.
    s = HttpHeadSpec{};
    s.url = &u;
    s.flags = kHttpNoDecode;
    s.user_agent = "";
    head_is(c, s, "GET /a%20b?x=1 HTTP/1.1\r\nHost: example.com\r\nAccept: */*\r\n\r\n");

    // user:password@: refused without the flag; Basic with it; the caller's own wins.
    s = HttpHeadSpec{};
    s.url = &ui;
    s.flags = kHttpBare;
    refused(c, s, "kHttpAllowUserinfo");
    s.flags = kHttpBare | kHttpAllowUserinfo;
    head_is(c, s, "GET / HTTP/1.1\r\nHost: h\r\nAuthorization: Basic dXNlcjpwOnNz\r\n\r\n");
    HttpHeader own[] = {{"Authorization", "Bearer t", true}};
    s.headers = Span<const HttpHeader>(own);
    head_is(c, s, "GET / HTTP/1.1\r\nHost: h\r\nAuthorization: Bearer t\r\n\r\n");
    s.headers = Span<const HttpHeader>();
    s.url = &u;
    s.proxy_userinfo = "proxy:pw";
    head_is(c, s, "GET /a%20b?x=1 HTTP/1.1\r\nHost: example.com\r\nProxy-Authorization: Basic cHJveHk6cHc=\r\n\r\n");
    s.proxy_userinfo = "bad%zz";
    refused(c, s, "proxy");
    s.proxy_userinfo = nullptr;

    // Refusals: nothing reaches the wire.
    s = HttpHeadSpec{};
    s.url = &u;
    s.method = "GE T";
    refused(c, s, "method");
    s.method = "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFG"; // 33
    refused(c, s, "method");
    s.method = "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEF";  // 32
    head_is(c, s, "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEF /a%20b?x=1 HTTP/1.1\r\nHost: example.com\r\nUser-Agent: korvid\r\nAccept: */*\r\nAccept-Encoding: gzip, deflate\r\n\r\n");
    s.method = "";
    refused(c, s, "method");
    s.method = "GET";
    struct Bad { HttpHeader h; const char* word; };
    const Bad bad[] = {
        {{"X Y", "1"}, "token"}, {{"", "1"}, "token"}, {{"X:", "1"}, "token"}, {{"X", "a\r\nInjected: 1"}, "line break"},
        {{"X", "a\nb"}, "line break"}, {{"Content-Length", "5"}, "body"}, {{"transfer-encoding", "chunked"}, "body"},
        {{"Expect", "100-continue"}, "expect"}, {{"Connection", "close"}, "reuse"}, {{"Keep-Alive", "timeout=5"}, "reuse"},
        {{"Upgrade", "websocket"}, "upgrade"}, {{"Host", "other"}, "kHttpOwnHost"},
    };
    for (const Bad& b : bad) {
        s.headers = Span<const HttpHeader>(&b.h, 1);
        refused(c, s, b.word);
    }
    s.headers = Span<const HttpHeader>();
    s.body = HttpBodyKind::Chunked;
    s.version = HttpVersion::V10;
    refused(c, s, "HTTP/1.0");
    s.body = HttpBodyKind::None;
    s.version = HttpVersion::V11;
    s.target = "/a b";
    refused(c, s, "target");
    s.target = "";
    refused(c, s, "target");
    s.target = nullptr;
    s.upgrade = "web socket";
    refused(c, s, "upgrade");
    s.upgrade = nullptr;
    s.user_agent = "a\r\nb";
    refused(c, s, "User-Agent");
    s.user_agent = "korvid";
    s.url = nullptr;
    refused(c, s, "URL");

    // A chunk's size line; which names are secret without being marked.
    char line[24];
    KV_CHECK(c, http_chunk_line(0, line) == 3 && !strcmp(line, "0\r\n"));
    KV_CHECK(c, http_chunk_line(0x1a2b, line) == 6 && !strcmp(line, "1a2b\r\n"));
    KV_CHECK(c, http_chunk_line(~0ull, line) == 18 && !strcmp(line, "ffffffffffffffff\r\n"));
    KV_CHECK(c, http_secret_name("authorization") && http_secret_name("COOKIE") && http_secret_name("Proxy-Authorization") && !http_secret_name("Set-Cookie2"));
    u.free();
    v6.free();
    ui.free();
}
