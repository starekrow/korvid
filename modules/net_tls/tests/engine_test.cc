// net_tls in an engine (net slice 3 M5: T13, M1): its startup installs the backend; /net
// shows a TLS connection's version, cipher and ALPN, its handshake and its peer's
// certificate, a TLS listener's handshakes, the backend and its library at /net/tls; and no
// TLS step is made off the net thread.
#include "korvid/net_tls/module.h"
#include "korvid/net/module.h"
#include "korvid/platform/module.h"
#include "korvid/core/cli.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <stdlib.h>
#include <string.h>

namespace {

// What /net/tls says of this OS's backend: its name, then its own words.
#if defined(_WIN32)
constexpr const char* kBackendWords = "backend    schannel, SChannel, Windows";
#elif defined(__ANDROID__)
constexpr const char* kBackendWords = "backend    sslengine, SSLEngine (Conscrypt)";
#elif defined(__APPLE__)
constexpr const char* kBackendWords = "backend    network, Network.framework";
#else
constexpr const char* kBackendWords = "backend    openssl, OpenSSL 3";
#endif

using namespace kv;

// The version a handshake here comes to: TLS 1.3, or 1.2 where SChannel is told to stop at it
// (KV_NET_TLS13=0, Windows 10's path tested on 11: Decided 8).
bool tls12_only() {
    const char* v = getenv("KV_NET_TLS13");
    return v && v[0] == '0' && net_tls_os() && !strcmp(net_tls_os()->name, "schannel");
}
const char* tls_words() { return tls12_only() ? "1.2" : "1.3"; }

struct Lines { char text[8192]; usize len = 0; };
void take_line(void* user, const char* line) {
    Lines& l = *(Lines*)user;
    l.len += (usize)format(l.text + l.len, sizeof l.text - l.len, "%s\n", line);
}
bool list_line(void* user, const char* name, const char* summary) {
    Lines& l = *(Lines*)user;
    l.len += (usize)format(l.text + l.len, sizeof l.text - l.len, "%s  %s\n", name, summary);
    return true;
}

IoBytes load(const char* name) {
    char rel[128], path[1200];
    format(rel, sizeof rel, "modules/net_tls/tests/data/%s", name);
    test_source_path(path, sizeof path, rel);
    IoBytes b;
    io_read_file(path, &b);
    return b;
}

} // namespace

void test_tls_engine(TestCtx& c) {
    c.begin("net_tls in an engine");
    if (!net_tls_os()) return;
    net_tls_use(nullptr);
    const ModuleDesc* const list[] = {&platform_module, &net_module, &net_tls_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KV_CHECK(c, net_tls_backend_name() && !strcmp(net_tls_backend_name(), net_tls_os()->name)); // the module's startup
    const f64 dt = e.clock.tick_dt;
    auto frame = [&] { platform_pump(e); engine_frame(e, dt); };
    IoQueue& q = *platform_io(e);

    IoBytes id = load("server.p12"), root = load("root.pem");
    NetTls server;
    server.identity.pkcs12 = Span<const u8>((const u8*)id.data, (u32)id.size);
    server.identity.password = "korvid-test";
    server.alpn = "kv/1";
    int owner = 0;
    NetListenRequest lr;
    lr.tls = &server;
    lr.owner = &owner;
    Handle lreq = net_listen(q, lr);
    for (u32 i = 0; i < 2000 && q.is_pending(lreq); ++i) { frame(); time_sleep(0.001); }
    IoCompletion lc;
    KV_CHECK(c, q.take(lreq, &lc) && lc.status == IoStatus::Done);
    NetListenerInfo li;
    net_listener_info(q, lc.made, &li);
    NetTls trust;
    trust.trust = NetTrust::Only;
    trust.roots = Span<const u8>((const u8*)root.data, (u32)root.size);
    trust.alpn = "kv/1";
    NetConnectRequest r;
    r.host = "localhost";
    r.port = li.port;
    r.tls = &trust;
    Handle req = net_connect(q, r);
    for (u32 i = 0; i < 2000 && q.is_pending(req); ++i) { frame(); time_sleep(0.001); }
    IoCompletion done;
    KV_CHECK(c, q.take(req, &done) && done.status == IoStatus::Done);
    for (u32 i = 0; i < 200 && !q.completions(&owner).len; ++i) { frame(); time_sleep(0.001); }
    IoCompletion arrived{};
    if (q.completions(&owner).len) { arrived = q.completions(&owner)[0]; q.reap(arrived.request); }
    KV_CHECK(c, !arrived.made.is_null());

    const CliMountDesc* m = nullptr;
    for (const CliMountDesc& d : net_module.mounts) if (!strcmp(d.path, "/net")) m = &d;
    KV_CHECK(c, m != nullptr);
    if (m) {
        Lines out;
        CliContext cx;
        cx.engine = &e;
        cx.sink = take_line;
        cx.user = &out;
        m->list(cx, "", list_line, &out);
        char want[64];
        format(want, sizeof want, "tls  %s", net_tls_os()->name);
        KV_CHECK(c, strstr(out.text, want) != nullptr);
        out = Lines{};
        m->list(cx, "conns/", list_line, &out);
        char said[32];
        format(said, sizeof said, "tls%s TLS_", tls_words());
        KV_CHECK(c, strstr(out.text, said) && strstr(out.text, " kv/1"));
        KV_INFO("test", "ls /net/conns:\n%s", out.text);
        out = Lines{};
        m->list(cx, "listeners/", list_line, &out);
        KV_CHECK(c, strstr(out.text, " tls  0 handshaking, 0 failed,") && strstr(out.text, "1 accepted"));
        KV_INFO("test", "ls /net/listeners: %s", out.text);
        char node[48];
        format(node, sizeof node, "conns/%u", done.made.index());
        out = Lines{};
        format(said, sizeof said, "  tls      %s TLS_", tls_words());
        KV_CHECK(c, m->describe(cx, node) && strstr(out.text, said) && strstr(out.text, "alpn kv/1") &&
                    strstr(out.text, "  name     localhost") && strstr(out.text, "certificate sha256 "));
        KV_INFO("test", "print /net/%s:\n%s", node, out.text);
        out = Lines{};
        KV_CHECK(c, m->describe(cx, "tls") && strstr(out.text, kBackendWords) && strstr(out.text, "contexts   2 held"));
        KV_INFO("test", "print /net/tls:\n%s", out.text);
        out = Lines{};
        KV_CHECK(c, m->describe(cx, "stats") && strstr(out.text, "tls        2 handshakes, 0 failed") && strstr(out.text, ", 0 of them off the net thread"));
        KV_INFO("test", "print /net/stats:\n%s", out.text);
    }
    NetStats st;
    KV_CHECK(c, net_stats(q, &st) && st.thread && st.tls_steps > 0 && st.tls_steps_elsewhere == 0 && st.handshake_longest > 0.0);
    q.close(done.made);
    q.close(arrived.made);
    net_close_listener(q, lc.made);
    for (u32 i = 0; i < 20; ++i) { frame(); time_sleep(0.001); }
    id.free();
    root.free();
    engine_shutdown(e);
    net_tls_use(nullptr);
}
