// Keep-awake (power.h, engine slice 14 KR47): a hold of each kind is held by the OS within a
// few seconds where the desktop offers it, counted while taken, and let go when released.
// Where there is no bus to ask (a build machine), the state says why and the rest is skipped.
#include "korvid/platform/power.h"
#include "korvid/platform/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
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
