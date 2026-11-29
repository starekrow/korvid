// A window's states (engine slice 17): a shape cleared before any was given and after one
// (KR62), a window opened hidden (KR65), and a window maximized and restored, or told the
// compositor would not (KR63). Real windows: needs a display, skipped, said, without one.
#include "korvid/platform_hid/module.h"
#include "korvid/platform_hid/host_window.h"
#include "korvid/platform/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"

namespace {

using namespace kv;

struct Heard { u32 maximized_events; bool last_maximized; u32 last_w, last_h; };
Heard g_heard;

void sys_read(TickContext& ctx) {
    for (const WindowMaximized& m : ctx.received<WindowMaximized>()) {
        ++g_heard.maximized_events;
        g_heard.last_maximized = m.maximized;
        g_heard.last_w = m.width;
        g_heard.last_h = m.height;
    }
}
constinit const SystemDesc k_systems[] = {{.name = ".read", .phase = Phase::Frame, .fn = sys_read, .reads = "WindowMaximized"}};
KV_MODULE_DEFINE(k_states_reader) = {.name = "states", .systems = k_systems};

} // namespace

void test_window_states(kv::TestCtx& c) {
    using namespace kv;
    c.begin("a window's states");
#if defined(KV_SANITIZE_ADDRESS)
    KV_INFO("test", "a window's states: skipped under the address sanitizer (the desktop's libraries leak)");
    return;
#endif
    const ModuleDesc* const list[] = {&platform_module, &platform_hid_module, &k_states_reader};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    if (!platform_video_up(e)) { KV_INFO("test", "a window's states: no display, skipped"); engine_shutdown(e); return; }
    auto pump = [&](u32 n) {
        for (u32 i = 0; i < n; ++i) { platform_pump(e); engine_frame(e, 1.0 / 60.0); engine_frame_cycle(e, 1.0 / 60.0); time_sleep(0.01); }
    };

    // KR65: opened hidden, and stays so until shown.
    WindowDesc d;
    d.title = "states test";
    d.width = 275; d.height = 116;
    d.hidden = true;
    HostWindow* main = platform_open_window(e, d);
    KV_CHECK(c, main != nullptr);
    if (!main) { engine_shutdown(e); return; }
    pump(10);
    KV_CHECK(c, !main->visible() && main->hidden_why() == WindowHidden::Hidden);
    main->show(true);
    pump(10);
    KV_CHECK(c, main->hidden_why() != WindowHidden::Hidden);

    // KR62: a transparent window with no frame, given a null shape before any other, then a
    // real one, then null again, then resized: it keeps running. SDL 3.4 faulted on the first.
    WindowDesc t;
    t.title = "shape test";
    t.width = 64; t.height = 32;
    t.transparent = true;
    HostWindow* win = platform_open_window(e, t);
    KV_CHECK(c, win != nullptr);
    if (win && win->transparent()) {
        pump(5);
        KV_CHECK(c, win->shape(nullptr, 0, 0));
        pump(5);
        u8 mask[4] = {255, 0, 0, 255};
        KV_CHECK(c, win->shape(mask, 2, 2));
        pump(5);
        KV_CHECK(c, win->shape(nullptr, 0, 0));
        KV_CHECK(c, win->resize(96, 48));
        pump(10);
        KV_CHECK(c, win->shape(nullptr, 0, 0) && win->is_open());
    } else if (win) {
        KV_INFO("test", "a window's states: nothing composites here, so no shape to clear");
    }

    // KR63: maximized, then restored; each told once. A compositor may decline (a tiling
    // one, or GNOME for a window it will not), which is told too, as the state it is.
    g_heard = Heard{};
    u32 w0 = main->width(), h0 = main->height();
    KV_CHECK(c, main->maximize(true));
    for (u32 i = 0; i < 100 && !g_heard.maximized_events; ++i) pump(1);
    KV_CHECK(c, g_heard.maximized_events == 1 && g_heard.last_maximized == main->maximized());
    if (main->maximized()) {
        KV_INFO("test", "a window's states: maximized at %ux%u (was %ux%u)", g_heard.last_w, g_heard.last_h, w0, h0);
        KV_CHECK(c, g_heard.last_w >= w0 && g_heard.last_h >= h0 && (g_heard.last_w > w0 || g_heard.last_h > h0));
        g_heard = Heard{};
        KV_CHECK(c, main->maximize(false));
        for (u32 i = 0; i < 100 && !g_heard.maximized_events; ++i) pump(1);
        KV_CHECK(c, g_heard.maximized_events == 1 && !g_heard.last_maximized && !main->maximized());
    } else {
        KV_INFO("test", "a window's states: the compositor did not maximize the window, and said so");
    }
    pump(60); // nothing more said
    KV_CHECK(c, g_heard.maximized_events == 1);

    // Blackwing's overlay: the transparent window with no frame, maximized, told either way.
    if (win) {
        g_heard = Heard{};
        KV_CHECK(c, win->maximize(true));
        for (u32 i = 0; i < 100 && !g_heard.maximized_events; ++i) pump(1);
        KV_CHECK(c, g_heard.maximized_events == 1);
        rect2 wa{};
        bool known = win->display_bounds(&wa);
        KV_INFO("test", "a window's states: a transparent window with no frame %s, %ux%u; the work area %s %gx%g at (%g, %g)",
                win->maximized() ? "maximized" : "not maximized", win->width(), win->height(), known ? "is" : "is not known:", wa.w, wa.h, wa.x, wa.y);
    }

    // A popup is not maximized.
    WindowDesc m;
    m.width = 50; m.height = 50;
    m.parent = main;
    HostWindow* menu = platform_open_window(e, m);
    KV_CHECK(c, menu && !menu->maximize(true));

    engine_shutdown(e);
}
