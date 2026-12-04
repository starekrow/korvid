// The net module in an engine (net slice 2, N13, N22): its startup adds the provider to the
// platform's queue and starts no thread; a connection's stream named by an Alertable alerts
// its entity while it has something unread, and a loop asleep in platform_wait is woken by
// the thread when the bytes come.
#include "korvid/net/net.h"
#include "korvid/net_peer/peer.h"
#include "korvid/platform/alert.h"
#include "korvid/platform/module.h"
#include "korvid/core/atomic.h"
#include "korvid/core/cli.h"
#include "korvid/core/format.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include <string.h>

namespace {

using namespace kv;

struct Lines { char text[4096]; usize len = 0; };
void take_line(void* user, const char* line) {
    Lines& l = *(Lines*)user;
    l.len += (usize)format(l.text + l.len, sizeof l.text - l.len, "%s\n", line);
}
bool list_line(void* user, const char* name, const char* summary) {
    Lines& l = *(Lines*)user;
    l.len += (usize)format(l.text + l.len, sizeof l.text - l.len, "%s  %s\n", name, summary);
    return true;
}

struct Seen { u32 alerts = 0; Handle entity, source; };
Seen g_seen;

void on_alerted(TickContext&, Span<const Alerted> alerts) {
    for (const Alerted& a : alerts) { ++g_seen.alerts; g_seen.entity = a.entity; g_seen.source = a.source; }
}

constinit const KTableDesc k_ktables[] = {{.name = "nt.peer", .components = "Alertable", .capacity = 8}};
constinit const HandlerDesc k_handlers[] = {{.name = "nt.heard", KV_ON(Alerted, on_alerted), .phase = Phase::Input}};
KV_MODULE_DEFINE(k_nt) = {.name = "nt", .ktables = k_ktables, .handlers = k_handlers};

} // namespace

void test_engine(TestCtx& c) {
    c.begin("engine");
    const ModuleDesc* const list[] = {&platform_module, &net_module, &k_nt};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    const f64 dt = e.clock.tick_dt;
    auto frame = [&] { platform_pump(e); engine_frame(e, dt); };
    IoQueue& q = *platform_io(e);
    NetStats st;
    for (u32 i = 0; i < 3; ++i) frame();
    KV_CHECK(c, net_attached(q) && net_stats(q, &st) && !st.thread); // linked, and no request: no thread

    NetPeer peer;
    NetPeerStep steps[] = {peer_wait(0.3), peer_send("news"), peer_expect_end()};
    KV_CHECK(c, peer.start(steps, 3));
    NetConnectRequest r;
    r.to = peer.at(NetFamily::V4);
    Handle req = net_connect(q, r);
    IoCompletion done;
    for (u32 i = 0; i < 2000 && q.is_pending(req); ++i) { frame(); time_sleep(0.001); }
    KV_CHECK(c, q.take(req, &done) && done.status == IoStatus::Done && net_stats(q, &st) && st.thread);
    Handle stream = done.made;

    // /net in the CLI's tree (N21): the connection, a listener, a request out, the stats.
    {
        const CliMountDesc* m = nullptr;
        for (const CliMountDesc& d : net_module.mounts) if (!strcmp(d.path, "/net")) m = &d;
        KV_CHECK(c, m && m->list && m->describe && !m->patch);
        NetListenRequest lr;
        Handle lreq = net_listen(q, lr);
        NetLookupRequest kr;
        kr.host = "example.test";
        NetSeams seams;
        seams.answer = [](void*, const char*, u16, NetFamily, NetAddrs*, f64* after) { *after = 60.0; return 0; };
        net_set_seams(q, seams);
        Handle look = net_lookup(q, kr);
        for (u32 i = 0; i < 2000 && q.is_pending(lreq); ++i) { frame(); time_sleep(0.001); }
        IoCompletion lc;
        KV_CHECK(c, q.take(lreq, &lc) && lc.status == IoStatus::Done);
        Lines out;
        CliContext cx;
        cx.engine = &e;
        cx.sink = take_line;
        cx.user = &out;
        m->list(cx, "", list_line, &out);
        KV_CHECK(c, strstr(out.text, "conns/") && strstr(out.text, "listeners/") && strstr(out.text, "requests/") && strstr(out.text, "stats  the net thread running"));
        out = Lines{};
        m->list(cx, "conns/", list_line, &out);
        char where[kNetAddrText];
        net_addr_format(peer.at(NetFamily::V4), where, sizeof where);
        KV_CHECK(c, strstr(out.text, where) && strstr(out.text, "opened by nt"));
        KV_INFO("test", "ls /net/conns: %s", out.text);
        out = Lines{};
        m->list(cx, "listeners/", list_line, &out);
        KV_CHECK(c, strstr(out.text, "0 accepted, 0 waiting"));
        out = Lines{};
        m->list(cx, "requests/", list_line, &out);
        KV_CHECK(c, strstr(out.text, "lookup example.test") && strstr(out.text, "of 10"));
        KV_INFO("test", "ls /net/requests: %s", out.text);
        out = Lines{};
        KV_CHECK(c, m->describe(cx, "stats") && strstr(out.text, "lookups") && strstr(out.text, "pumps"));
        KV_INFO("test", "print /net/stats:\n%s", out.text);
        char node[48];
        format(node, sizeof node, "conns/%u", stream.index());
        out = Lines{};
        KV_CHECK(c, m->describe(cx, node) && strstr(out.text, "platform.stream#") && strstr(out.text, "queues"));
        KV_CHECK(c, !m->describe(cx, "conns/9999") && !m->describe(cx, "nothing"));
        q.cancel(look);
        net_close_listener(q, lc.made);
        for (u32 i = 0; i < 2000 && q.is_pending(look); ++i) { frame(); time_sleep(0.001); }
        KV_CHECK(c, q.take(look, nullptr));
        net_set_seams(q, NetSeams{});
    }

    KTable* peers = engine_ktable(e, "nt.peer");
    Handle ent = peers->spawn(Alertable{stream});
    g_seen = Seen{};
    frame();
    KV_CHECK(c, g_seen.alerts == 0); // nothing to read yet

    // Asleep until the bytes come: the thread wakes the loop. (The connect's completion woke
    // it already, and wakes before a wait are one wake: a short wait takes that.)
    for (u32 i = 0; i < 10 && platform_wait(e, 0.001) == PlatformWoken::Wake; ++i) {}
    f64 t0 = time_now();
    PlatformWoken w = platform_wait(e, 5.0);
    f64 took = time_now() - t0;
    KV_INFO("test", "asleep until the thread's wake: %.3f s", took);
    KV_CHECK(c, w == PlatformWoken::Wake && took > 0.2 && took < 2.0);
    // The tick after: alerted, by the stream; a level until read.
    frame();
    KV_CHECK(c, g_seen.alerts == 1 && g_seen.entity == ent && g_seen.source == stream);
    frame();
    KV_CHECK(c, g_seen.alerts == 2);
    char buf[8] = {};
    KV_CHECK(c, q.read(stream, buf, sizeof buf) == 4 && !memcmp(buf, "news", 4));
    frame();
    KV_CHECK(c, g_seen.alerts == 2);
    // The end is something to read too, until read says -1.
    q.shut_write(stream);
    for (u32 i = 0; i < 2000 && g_seen.alerts == 2; ++i) { frame(); time_sleep(0.001); }
    KV_CHECK(c, g_seen.alerts == 3 && q.read(stream, buf, sizeof buf) == -1);
    u32 seen = g_seen.alerts;
    frame();
    KV_CHECK(c, g_seen.alerts == seen);
    q.close(stream);
    frame();
    KV_CHECK(c, g_seen.alerts == seen); // stale: asks for nothing
    KV_CHECK(c, peer.finish(5.0));
    engine_shutdown(e);
}
