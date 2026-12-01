// Keep-awake (power.h, engine slice 14 KR47): a hold of each kind is held by the OS within a
// few seconds where the desktop offers it, counted while taken, and let go when released.
// Where there is no bus to ask (a build machine), the state says why and the rest is skipped.
//
// The machine's sleep (KR46), on Linux, against a stand-in logind on a private dbus-daemon
// given as the system bus: the platform takes a delay inhibitor at startup, a
// PrepareForSleep(true) is a SystemSleeping in the next tick and the delay is let go the tick
// after, well inside the grace; PrepareForSleep(false) is a SystemWoke, and a new delay is
// taken.
#include "korvid/platform/power.h"
#include "korvid/platform/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "korvid/platform/dbus.h"
#include "korvid/platform/net.h"
#include "korvid/platform/process.h"
#include <stdlib.h>
#include <string.h>

namespace {

// The state once `done` says so, or after `seconds`.
template <typename F>
kv::AwakeState wait_for(kv::Engine& e, kv::f64 seconds, F done) {
    kv::f64 end = kv::time_now() + seconds;
    kv::AwakeState s = kv::platform_awake_state(e);
    while (!done(s) && kv::time_now() < end) {
        kv::time_sleep(0.02);
        s = kv::platform_awake_state(e);
    }
    return s;
}

} // namespace

void test_keep_awake(kv::TestCtx& c) {
    using namespace kv;
    c.begin("keep awake");
    const ModuleDesc* const list[] = {&platform_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    AwakeState none = platform_awake_state(e);
    KV_CHECK(c, none.system_holds == 0 && none.display_holds == 0 && !none.system && !none.display);

    AwakeHold a = platform_keep_awake(e, KeepAwake::System, "korvid's platform test: the machine");
    AwakeHold b = platform_keep_awake(e, KeepAwake::System, "a second hold of the same kind");
    KV_CHECK(c, a.id && b.id && a.id != b.id);
    AwakeState s = wait_for(e, 6.0, [](const AwakeState& st) { return st.system || st.why_not[0]; });
    KV_CHECK(c, s.system_holds == 2 && s.display_holds == 0);
    bool offered = s.system;
    if (!offered) KV_INFO("test", "skipped: the machine is not held here (%s)", s.why_not);
    else {
        KV_INFO("test", "the machine held through %s", s.system_how);
        KV_CHECK(c, s.system_how[0] != 0);
        // One of two released: still held. Both: let go.
        platform_release_awake(e, a);
        platform_release_awake(e, a); // twice is nothing
        time_sleep(0.2);
        s = platform_awake_state(e);
        KV_CHECK(c, s.system_holds == 1 && s.system);
        platform_release_awake(e, b);
        s = wait_for(e, 6.0, [](const AwakeState& st) { return !st.system; });
        KV_CHECK(c, s.system_holds == 0 && !s.system);

        AwakeHold d = platform_keep_awake(e, KeepAwake::Display, "korvid's platform test: the display");
        s = wait_for(e, 6.0, [](const AwakeState& st) { return st.display || st.why_not[0]; });
        KV_CHECK(c, s.display_holds == 1);
        if (s.display) KV_INFO("test", "the display held through %s", s.display_how);
        else KV_INFO("test", "the display is not held here (%s)", s.why_not);
        platform_release_awake(e, d);
        s = wait_for(e, 6.0, [](const AwakeState& st) { return !st.display; });
        KV_CHECK(c, s.display_holds == 0 && !s.display);
    }
    if (!offered) { platform_release_awake(e, a); platform_release_awake(e, b); }
    KV_CHECK(c, platform_keep_awake(e, KeepAwake::System, "left for shutdown").id != 0); // shutdown lets it go
    engine_shutdown(e); // lets go of what is held
}

#if defined(__linux__) // the stand-in logind is Linux's; test_sleep skips elsewhere
namespace {

using namespace kv;

struct SleepSeen { u32 sleeping = 0, woke = 0; f64 asleep = -1.0; };
SleepSeen g_sleep;
void on_sleeping(TickContext&, Span<const SystemSleeping> s) { g_sleep.sleeping += s.len; }
void on_woke(TickContext&, Span<const SystemWoke> w) { g_sleep.woke += w.len; if (w.len) g_sleep.asleep = w[0].asleep; }
constinit const HandlerDesc k_sleep_handlers[] = {
    {.name = "sleepy.sleeping", KV_ON(SystemSleeping, on_sleeping), .phase = Phase::Sim},
    {.name = "sleepy.woke", KV_ON(SystemWoke, on_woke), .phase = Phase::Sim},
};
KV_MODULE_DEFINE(k_sleepy) = {.name = "sleepy", .handlers = k_sleep_handlers};

const DbusMethodDesc kInhibit[] = {{"Inhibit", "ssss", "h"}};
const DbusSignalDesc kManagerSignals[] = {{"PrepareForSleep", "b"}};
const DbusInterfaceDesc kManager = {"org.freedesktop.login1.Manager", kInhibit, 1, nullptr, 0, kManagerSignals, 1};

// The stand-in's answer to the next Inhibit, within `seconds`: one end of a pair given, the
// other kept to see when the platform closes its copy. Its `what` and mode, into out.
bool answer_inhibit(DbusConnection* l, f64 seconds, NetSocket* kept, char* what, u32 cap) {
    f64 end = time_now() + seconds;
    while (time_now() < end) {
        DbusMessage m;
        if (!dbus_next(l, &m)) { time_sleep(0.005); continue; }
        bool ours = m.kind == DbusKind::Call && m.member && strcmp(m.member, "Inhibit") == 0;
        if (ours) {
            const char *w = "", *who = "", *why = "", *mode = "";
            DbusReader r = m.reader();
            r.str(&w); r.str(&who); r.str(&why); r.str(&mode);
            format(what, cap, "%s %s", w, mode);
            NetSocket give;
            net_socket_pair(&give, kept);
            DbusWriter body;
            body.begin("h");
            body.fd(give.fd);
            dbus_reply(l, m, &body);
            body.free();
            time_sleep(0.3); // the connection's thread has sent it: our copy can go
            give.close();
        }
        dbus_message_free(&m);
        if (ours) return true;
    }
    return false;
}

bool prepare(DbusConnection* l, bool going) {
    DbusWriter w;
    w.begin("b");
    w.boolean(going);
    bool ok = dbus_signal(l, "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "PrepareForSleep", &w) != 0;
    w.free();
    return ok;
}

// Whether the platform has closed its copy of the delay: the kept end reads its end.
bool closed_within(NetSocket& kept, f64 seconds) {
    char b[4];
    return kept.read(b, sizeof b, seconds) < 0;
}

} // namespace
#endif

void test_sleep(kv::TestCtx& c) {
    using namespace kv;
    c.begin("the machine's sleep");
#if !defined(__linux__)
    KV_INFO("test", "skipped: the stand-in logind is Linux's");
#else
    const char* argv[] = {"dbus-daemon", "--session", "--nofork", "--print-address=1"};
    Process daemon;
    ProcessDesc d;
    d.argv = Span<const char* const>(argv, 4);
    char address[512] = {};
    bool up = daemon.spawn(d);
    for (u32 n = 0; up && !strchr(address, '\n') && n < 50; ++n) {
        daemon.wait(0.1);
        usize at = strlen(address);
        if (daemon.read_out(address + at, (u32)(sizeof address - 1 - at)) < 0) break;
    }
    if (char* nl = strchr(address, '\n')) *nl = 0;
    else up = false;
    if (!up) {
        KV_INFO("test", "skipped: dbus-daemon would not start here (%s)", daemon.error);
        daemon.close();
        return;
    }
    char saved[512] = {};
    bool had = false;
    if (const char* v = getenv("DBUS_SYSTEM_BUS_ADDRESS")) { had = true; format(saved, sizeof saved, "%s", v); }
    setenv("DBUS_SYSTEM_BUS_ADDRESS", address, 1);

    char why[200] = {};
    DbusConnection* l = dbus_open_address(address, 5.0, why, sizeof why);
    KV_CHECK(c, l != nullptr);
    if (l) {
        KV_CHECK(c, dbus_request_name(l, "org.freedesktop.login1", kDbusNameDoNotQueue, 2.0) == DbusNameReply::PrimaryOwner);
        const DbusInterfaceDesc* ifaces[] = {&kManager};
        KV_CHECK(c, dbus_export(l, "/org/freedesktop/login1", ifaces, 1));

        g_sleep = SleepSeen{};
        const ModuleDesc* const list[] = {&platform_module, &k_sleepy};
        Engine e;
        KV_CHECK(c, engine_init(e, list));
        const f64 dt = e.clock.tick_dt;
        auto frame = [&] { platform_pump(e); engine_frame(e, dt); };

        // At startup: a delay, in delay mode.
        NetSocket delay;
        char what[64] = "";
        KV_CHECK(c, answer_inhibit(l, 4.0, &delay, what, sizeof what) && strcmp(what, "sleep delay") == 0);
        time_sleep(0.2); // the match is in before the signal

        // Going to sleep: told in a tick, and the delay let go by the tick after, not the grace.
        KV_CHECK(c, prepare(l, true));
        f64 t0 = time_now();
        for (u32 i = 0; i < 100 && !g_sleep.sleeping; ++i) { time_sleep(0.01); frame(); }
        KV_CHECK(c, g_sleep.sleeping == 1 && g_sleep.woke == 0);
        frame();
        frame();
        bool let_go = closed_within(delay, 2.0);
        f64 took = time_now() - t0;
        KV_CHECK(c, let_go && took < 2.0);
        KV_INFO("test", "told, and the delay let go, %.0f ms after PrepareForSleep", took * 1e3);
        delay.close();

        // Woken: told, and a new delay taken for the next.
        KV_CHECK(c, prepare(l, false));
        NetSocket again;
        KV_CHECK(c, answer_inhibit(l, 4.0, &again, what, sizeof what) && strcmp(what, "sleep delay") == 0);
        for (u32 i = 0; i < 100 && !g_sleep.woke; ++i) { time_sleep(0.01); frame(); }
        KV_CHECK(c, g_sleep.woke == 1 && g_sleep.asleep >= 0.0 && g_sleep.asleep < 1.0); // no real sleep: about none
        engine_shutdown(e);
        KV_CHECK(c, closed_within(again, 2.0)); // shutdown lets the delay go
        again.close();
        dbus_close(l);
    }
    if (had) setenv("DBUS_SYSTEM_BUS_ADDRESS", saved, 1); else unsetenv("DBUS_SYSTEM_BUS_ADDRESS");
    daemon.kill();
    daemon.close();
#endif
}
