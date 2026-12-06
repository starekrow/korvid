// URLs (net slice 4, H1, H2): a table of taken and refused, what each is kept as; the
// helpers; and RFC 3986's own examples for resolving a reference, normal and abnormal.
// This binary links idna with no table, so a name beyond ASCII is refused in idna's words.
#include "../src/http_internal.h"
#include "korvid/core/log.h"
#include "korvid/core/test.h"
#include <string.h>

void test_url(kv::TestCtx& c) {
    using namespace kv;
    c.begin("http url");

    struct Taken { const char* url; HttpScheme scheme; const char* host; u16 port; bool given; const char* target; u32 path_len; };
    const Taken taken[] = {
        {"http://example.com", HttpScheme::Http, "example.com", 80, false, "/", 1},
        {"HTTPS://Example.COM:8443/a/b?x=1#frag", HttpScheme::Https, "example.com", 8443, true, "/a/b?x=1", 4},
        {"http://127.0.0.1:8080/", HttpScheme::Http, "127.0.0.1", 8080, true, "/", 1},
        {"http://[::1]/", HttpScheme::Http, "::1", 80, false, "/", 1},
        {"https://[2001:DB8:0:0::1]:81/x", HttpScheme::Https, "2001:db8::1", 81, true, "/x", 2},
        {"http://h/a b/\xC3\xBC?q=\xC3\xA4 b", HttpScheme::Http, "h", 80, false, "/a%20b/%C3%BC?q=%C3%A4%20b", 13},
        {"http://h/%41%zz%?%7e%", HttpScheme::Http, "h", 80, false, "/%41%25zz%25?%7e%25", 12},
        {"http://h?q", HttpScheme::Http, "h", 80, false, "/?q", 1},
        {"http://h#only", HttpScheme::Http, "h", 80, false, "/", 1},
        {"http://h/<\"`{}>?<\"`{}>", HttpScheme::Http, "h", 80, false, "/%3C%22%60%7B%7D%3E?%3C%22`{}%3E", 19},
        {"http://h/./a/../b?c/../d", HttpScheme::Http, "h", 80, false, "/./a/../b?c/../d", 9}, // dot segments sent as written
        {"http://h:/", HttpScheme::Http, "h", 80, false, "/", 1},
        {"http://h:080/", HttpScheme::Http, "h", 80, true, "/", 1},
        {"http://EXAMPLE.com./", HttpScheme::Http, "example.com.", 80, false, "/", 1},
        {"http://a.b.c.d1/", HttpScheme::Http, "a.b.c.d1", 80, false, "/", 1},
        {"http://[::ffff:1.2.3.4]/", HttpScheme::Http, "1.2.3.4", 80, false, "/", 1},
    };
    for (const Taken& t : taken) {
        HttpUrl u;
        const char* why = nullptr;
        bool ok = http_url_parse(t.url, &u, &why) && u.scheme == t.scheme && !strcmp(u.host, t.host) && u.port == t.port &&
                  u.port_given == t.given && !strcmp(u.target.c_str(), t.target) && u.path_len == t.path_len && u.userinfo.empty();
        if (!ok) KV_ERROR("test", "url \"%s\": host \"%s\" port %u target \"%s\" (%u) why \"%s\"", t.url, u.host, (unsigned)u.port, u.target.c_str(), u.path_len, why ? why : "");
        KV_CHECK(c, ok);
        u.free();
    }
    {
        HttpUrl u;
        KV_CHECK(c, http_url_parse("http://user:pa%40ss@h/x", &u) && !strcmp(u.userinfo.c_str(), "user:pa%40ss") && !strcmp(u.host, "h"));
        KV_CHECK(c, http_url_parse("https://trusted.example@evil.example/", &u) && !strcmp(u.host, "evil.example") && !strcmp(u.userinfo.c_str(), "trusted.example"));
        KV_CHECK(c, http_url_parse("http://[::1]:8080/a", &u) && u.host_v6 && u.host_addr);
        KV_CHECK(c, http_url_parse("http://10.0.0.1/a", &u) && !u.host_v6 && u.host_addr);
        KV_CHECK(c, http_url_parse("http://ten.example/a", &u) && !u.host_v6 && !u.host_addr);
        u.free();
    }

    const char* refused[] = {
        "", "ftp://x/", "http:/x", "http//x", "httpx://x/", " http://x/", "http:///path", "http://:80/", "http://user@/",
        "http://0x7f.1/", "http://2130706433/", "http://1.2.3/", "http://127.1/", "http://example.123/", "http://0x7f000001/",
        "http://example.0x1f./", "http://01.2.3.4/",
        "http://h:0/", "http://h:65536/", "http://h:99999999999/", "http://h:8a/", "http://h:-1/",
        "http://[::1/", "http://[fe80::1%25eth0]/", "http://[::1]x/", "http://[zz]/", "http://[]/", "http://[1.2.3.4]/x:",
        "http://h/a\tb", "http://h/\x01", "http://h/\x7f", "http://h\\@evil/", "http://h/a\\b",
        "http://exa%6dple.com/", "http://exa mple.com/", "http://b\xC3\xBC\x63her.example/", "http://a_b.com/", "http://-a.com/",
        "http://xn--a.com/", "http://xn--bcher-kva.example/", // the second needs tables this binary does not link
    };
    for (const char* r : refused) {
        HttpUrl u;
        const char* why = nullptr;
        bool no = !http_url_parse(r, &u, &why) && why && why[0] && u.target.empty() && !u.host[0];
        if (!no) KV_ERROR("test", "url \"%s\" was taken: host \"%s\"", r, u.host);
        KV_CHECK(c, no);
        u.free();
    }
    {
        HttpUrl u;
        const char* why = nullptr;
        KV_CHECK(c, !http_url_parse(nullptr, &u, &why) && why[0]);
        KV_CHECK(c, !http_url_parse("http://2130706433/", &u, &why) && strstr(why, "number"));
    }

    // Written back: the port when it is not the scheme's, never the userinfo, a query struck.
    {
        HttpUrl u;
        LocalPath f;
        http_url_parse("HTTPS://bob:pw@Example.com:8443/a/b?key=secret#x", &u);
        http_url_format(u, f);
        KV_CHECK(c, !strcmp(f.c_str(), "https://example.com:8443/a/b?key=secret"));
        http_url_format(u, f, false);
        KV_CHECK(c, !strcmp(f.c_str(), "https://example.com:8443/a/b?[struck]"));
        http_url_parse("http://[::1]:80/", &u);
        http_url_format(u, f, false);
        KV_CHECK(c, !strcmp(f.c_str(), "http://[::1]/"));
        u.free();
    }

    // The helpers.
    {
        LocalPath e, url;
        http_url_escape("a b/c?d=\xC3\xA9~-._&", e);
        KV_CHECK(c, !strcmp(e.c_str(), "a%20b%2Fc%3Fd%3D%C3%A9~-._%26"));
        http_url_escape(nullptr, e);
        KV_CHECK(c, e.empty());
        url.set("http://h/p");
        http_url_query(url, "q", "a b");
        http_url_query(url, "r&", "=");
        KV_CHECK(c, !strcmp(url.c_str(), "http://h/p?q=a%20b&r%26=%3D"));
        url.set("http://h/p#frag");
        http_url_query(url, "q", "1");
        KV_CHECK(c, !strcmp(url.c_str(), "http://h/p?q=1#frag"));
    }

    // RFC 3986, 5.4.1 and 5.4.2.
    struct Res { const char* ref; const char* want; };
    const Res res[] = {
        {"g:h", "g:h"}, {"g", "http://a/b/c/g"}, {"./g", "http://a/b/c/g"}, {"g/", "http://a/b/c/g/"}, {"/g", "http://a/g"},
        {"//g", "http://g"}, {"?y", "http://a/b/c/d;p?y"}, {"g?y", "http://a/b/c/g?y"}, {"#s", "http://a/b/c/d;p?q#s"},
        {"g#s", "http://a/b/c/g#s"}, {"g?y#s", "http://a/b/c/g?y#s"}, {";x", "http://a/b/c/;x"}, {"g;x", "http://a/b/c/g;x"},
        {"g;x?y#s", "http://a/b/c/g;x?y#s"}, {"", "http://a/b/c/d;p?q"}, {".", "http://a/b/c/"}, {"./", "http://a/b/c/"},
        {"..", "http://a/b/"}, {"../", "http://a/b/"}, {"../g", "http://a/b/g"}, {"../..", "http://a/"}, {"../../", "http://a/"},
        {"../../g", "http://a/g"},
        {"../../../g", "http://a/g"}, {"../../../../g", "http://a/g"}, {"/./g", "http://a/g"}, {"/../g", "http://a/g"},
        {"g.", "http://a/b/c/g."}, {".g", "http://a/b/c/.g"}, {"g..", "http://a/b/c/g.."}, {"..g", "http://a/b/c/..g"},
        {"./../g", "http://a/b/g"}, {"./g/.", "http://a/b/c/g/"}, {"g/./h", "http://a/b/c/g/h"}, {"g/../h", "http://a/b/c/h"},
        {"g;x=1/./y", "http://a/b/c/g;x=1/y"}, {"g;x=1/../y", "http://a/b/c/y"}, {"g?y/./x", "http://a/b/c/g?y/./x"},
        {"g?y/../x", "http://a/b/c/g?y/../x"}, {"g#s/./x", "http://a/b/c/g#s/./x"}, {"g#s/../x", "http://a/b/c/g#s/../x"},
        {"http:g", "http:g"},
    };
    for (const Res& r : res) {
        LocalPath out;
        bool ok = http_url_resolve("http://a/b/c/d;p?q", r.ref, out) && !strcmp(out.c_str(), r.want);
        if (!ok) KV_ERROR("test", "resolve \"%s\": \"%s\", wanted \"%s\"", r.ref, out.c_str(), r.want);
        KV_CHECK(c, ok);
    }
    {
        LocalPath out;
        const char* why = nullptr;
        KV_CHECK(c, http_url_resolve("http://h", "x/y", out) && !strcmp(out.c_str(), "http://h/x/y")); // a base with no path
        KV_CHECK(c, http_url_resolve("https://h/a/b", "//other/p?q", out) && !strcmp(out.c_str(), "https://other/p?q"));
        KV_CHECK(c, !http_url_resolve("/no/scheme", "x", out, &why) && why[0]);
        // A Location with spaces and bytes past ASCII resolves as written; reading it encodes them.
        HttpUrl u;
        KV_CHECK(c, http_url_resolve("http://h/a/b", "c d/\xC3\xA9", out) && http_url_parse(out.c_str(), &u) &&
                        !strcmp(u.target.c_str(), "/a/c%20d/%C3%A9"));
        u.free();
    }
}
