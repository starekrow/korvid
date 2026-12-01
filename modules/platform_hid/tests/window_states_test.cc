// A window's states (engine slice 17): a shape cleared before any was given and after one
// (KR62), a window opened hidden (KR65), and a window maximized and restored, or told the
// compositor would not (KR63). Real windows: needs a display, skipped, said, without one.
#include "korvid/platform_hid/module.h"
#include "korvid/platform_hid/host_window.h"
#include "korvid/platform/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#if defined(__linux__) && !defined(__ANDROID__)
#include <SDL3/SDL.h>
#endif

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

#if defined(__linux__) && !defined(__ANDROID__)
// X11's own word on a window, through SDL's Xlib: a window's or the root's property as longs.
u32 x11_longs(HostWindow* w, bool root, const char* prop, unsigned long* out, u32 cap, unsigned long* self) {
    SDL_PropertiesID props = SDL_GetWindowProperties((SDL_Window*)w->native_handle());
    void* dpy = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
    *self = (unsigned long)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    SDL_SharedObject* so = SDL_LoadObject("libX11.so.6");
    if (!dpy || !so) return 0;
    auto intern = (unsigned long (*)(void*, const char*, int))SDL_LoadFunction(so, "XInternAtom");
    auto rootw  = (unsigned long (*)(void*))SDL_LoadFunction(so, "XDefaultRootWindow");
    auto get    = (int (*)(void*, unsigned long, unsigned long, long, long, int, unsigned long, unsigned long*, int*, unsigned long*, unsigned long*, unsigned char**))SDL_LoadFunction(so, "XGetWindowProperty");
    unsigned long type = 0, n = 0, after = 0;
    int fmt = 0;
    unsigned char* data = nullptr;
    get(dpy, root ? rootw(dpy) : *self, intern(dpy, prop, 0), 0, 1024, 0, 0, &type, &fmt, &n, &after, &data);
    u32 k = 0;
    for (; data && k < n && k < cap; ++k) out[k] = ((unsigned long*)data)[k];
    return k;
}
bool x11_is_above(HostWindow* w) {
    unsigned long v[32], self;
    u32 n = x11_longs(w, false, "_NET_WM_STATE", v, 32, &self);
    SDL_PropertiesID props = SDL_GetWindowProperties((SDL_Window*)w->native_handle());
    void* dpy = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr);
    auto intern = (unsigned long (*)(void*, const char*, int))SDL_LoadFunction(SDL_LoadObject("libX11.so.6"), "XInternAtom");
    unsigned long above = intern(dpy, "_NET_WM_STATE_ABOVE", 0);
    for (u32 i = 0; i < n; ++i) if (v[i] == above) return true;
    return false;
}
// The window's place in the window manager's order, bottom first; -1 not listed.
i32 x11_order(HostWindow* w) {
    static unsigned long v[512];
    unsigned long self;
    u32 n = x11_longs(w, true, "_NET_CLIENT_LIST_STACKING", v, 512, &self);
    for (u32 i = 0; i < n; ++i) if (v[i] == self) return (i32)i;
    return -1;
}
#endif

// Kept above (KR68) and raised (KR72): what each platform answers, and, on X11, what the
// window manager then says.
void test_above_raise(TestCtx& c, Engine& e, void (*pump)(void*, u32), void* pu) {
    bool may = platform_can_place(e);
    WindowDesc d;
    d.title = "above test";
    d.width = 200; d.height = 100;
    HostWindow* a = platform_open_window(e, d);
    HostWindow* b = platform_open_window(e, d);
    d.above = true;
    d.hidden = true;
    HostWindow* top = platform_open_window(e, d);
    KV_CHECK(c, a && b && top);
    if (!a || !b || !top) return;
    auto draw = [&](u32 n) { for (u32 i = 0; i < n; ++i) { a->present_blank(); b->present_blank(); pump(pu, 1); } };
    draw(40);
    KV_CHECK(c, !top->raise()); // hidden
    if (!may) {
        KV_CHECK(c, !a->keep_above(true) && !a->kept_above() && !a->keep_above(false) && !top->kept_above() && !a->raise());
    } else if (!a->keep_above(false)) {
        KV_INFO("test", "kept above: the window manager offers it not");
        KV_CHECK(c, !a->keep_above(true) && !a->kept_above() && !top->kept_above());
    } else {
        KV_CHECK(c, top->kept_above() && !a->kept_above());
        KV_CHECK(c, a->keep_above(true) && a->kept_above());
        draw(30);
#if defined(__linux__) && !defined(__ANDROID__)
        KV_CHECK(c, x11_is_above(a) && !x11_is_above(b));
        // Above b, whatever is raised.
        b->raise();
        draw(30);
        KV_CHECK(c, x11_order(a) > x11_order(b));
        a->show(false);
        draw(20);
        a->show(true);
        draw(30);
        KV_CHECK(c, a->kept_above() && x11_is_above(a));
        top->show(true);
        for (u32 i = 0; i < 30; ++i) { top->present_blank(); draw(1); }
        KV_CHECK(c, x11_is_above(top));
        top->show(false);
#endif
        KV_CHECK(c, a->keep_above(false) && !a->kept_above());
        draw(30);
#if defined(__linux__) && !defined(__ANDROID__)
        KV_CHECK(c, !x11_is_above(a));
        // Raised, each in turn, and the focus where it was.
        bool fa = a->focused(), fb = b->focused();
        u32 raised = 0;
        for (u32 i = 0; i < 4; ++i) {
            HostWindow* w = i & 1 ? b : a;
            HostWindow* o = i & 1 ? a : b;
            KV_CHECK(c, w->raise());
            draw(20);
            raised += x11_order(w) > x11_order(o);
        }
        KV_CHECK(c, a->focused() == fa && b->focused() == fb);
        KV_INFO("test", "raised: the window manager put the window over its sibling %u times of 4 (the focus %s)", raised, fa ? "its first's" : fb ? "its second's" : "elsewhere");
        KV_CHECK(c, raised == 4 || !(fa || fb)); // a manager may refuse a program that has not the focus
#endif
    }
    platform_close_window(e, top);
    platform_close_window(e, b);
    platform_close_window(e, a);
}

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

    test_above_raise(c, e, [](void* p, u32 n) { (*(decltype(pump)*)p)(n); }, &pump);

    // A popup is not maximized.
    WindowDesc m;
    m.width = 50; m.height = 50;
    m.parent = main;
    HostWindow* menu = platform_open_window(e, m);
    KV_CHECK(c, menu && !menu->maximize(true) && !menu->keep_above(true) && !menu->raise());

    engine_shutdown(e);
}
