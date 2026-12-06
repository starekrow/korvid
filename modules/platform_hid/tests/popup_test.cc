// Popups (engine slice 16, KR53): a window's popup and a popup's own, parented, placed at a
// point of their parent, and closed with it. Needs a display: skipped, said, without one.
// Where the platform says where a window is (X11, Windows, macOS), the popup is at its
// parent's point; where it may be moved to stay on screen, it is still wholly on a display.
#include "korvid/platform_hid/module.h"
#include "korvid/platform_hid/host_window.h"
#include "korvid/platform/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"

void test_popups(kv::TestCtx& c) {
    using namespace kv;
    c.begin("popup windows");
#if defined(KV_SANITIZE_ADDRESS)
    // Real windows bring in the desktop's libraries (libdecor, fontconfig), which leak at exit
    // where the leak checker sees it. What this checks is the windows', not memory: skipped.
    KV_INFO("test", "popup windows: skipped under the address sanitizer (the desktop's libraries leak)");
    return;
#endif
    const ModuleDesc* const list[] = {&platform_module, &platform_hid_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    if (!platform_video_up(e)) { KV_INFO("test", "popup windows: no display, skipped"); engine_shutdown(e); return; }
    auto pump = [&](u32 n) { for (u32 i = 0; i < n; ++i) { platform_pump(e); engine_frame(e, 1.0 / 60.0); time_sleep(0.01); } };
    WindowDesc d;
    d.title = "popup test";
    d.width = 275; d.height = 116;
    d.borderless = true;
    HostWindow* main = platform_open_window(e, d);
    KV_CHECK(c, main != nullptr);
    if (!main) { engine_shutdown(e); return; }
    pump(10);
    // A second window of its own, its menu 600 high from a point near its top-left, and a submenu.
    HostWindow* win = platform_open_window(e, d);
    KV_CHECK(c, win && !win->popup());
    pump(10);
    // Near the display's top, so the menu (1,200 pixels at a scale of 2) fits below its point
    // and is placed there, not moved up to stay on the display. Where a program cannot place a
    // window (Wayland), there are no positions to compare below.
    rect2 top;
    if (win && win->display_bounds(&top)) { win->move_to((i32)top.x + 40, (i32)top.y + 40); pump(10); }
    WindowDesc m;
    m.width = 160; m.height = 600;
    m.parent = win;
    m.x = 20; m.y = 30;
    HostWindow* menu = win ? platform_open_window(e, m) : nullptr;
    KV_CHECK(c, menu && menu->popup() && menu->parent() == win);
    pump(10);
    WindowDesc sm = m;
    sm.width = 120; sm.height = 80;
    sm.parent = menu;
    sm.x = 150; sm.y = 40;
    HostWindow* sub = menu ? platform_open_window(e, sm) : nullptr;
    KV_CHECK(c, sub && sub->parent() == menu);
    pump(10);
    i32 wx = 0, wy = 0, mx = 0, my = 0;
    if (win && menu && win->position(&wx, &wy) && menu->position(&mx, &my)) {
        f32 k = win->pixel_scale();
        KV_INFO("test", "popup windows: window at (%d, %d), its menu at (%d, %d)", wx, wy, mx, my);
        // At the point asked (this window is small and far from the screen's edges).
        KV_CHECK(c, mx == wx + (i32)(20 * k) && my == wy + (i32)(30 * k));
        i32 sx = 0, sy = 0;
        KV_CHECK(c, sub->position(&sx, &sy) && sx == mx + (i32)(150 * k) && sy == my + (i32)(40 * k));
    } else {
        KV_INFO("test", "popup windows: the platform gives no positions here (Wayland): placement is the compositor's");
    }
    // Near the display's bottom: the 600-high menu is kept on it, moved up rather than cut.
    rect2 db;
    if (win && win->position(&wx, &wy) && win->display_bounds(&db) && menu) {
        platform_close_window(e, menu);
        f32 k = win->pixel_scale();
        KV_CHECK(c, win->move_to((i32)db.x + 40, (i32)(db.y + db.h) - 200));
        pump(10);
        menu = platform_open_window(e, m);
        pump(10);
        i32 my2 = 0, mx2 = 0;
        if (menu && menu->position(&mx2, &my2)) {
            KV_INFO("test", "popup windows: near the bottom (%g), the menu at y %d, %d high", db.y + db.h, my2, menu->height());
            KV_CHECK(c, (f32)my2 + (f32)menu->height() <= db.y + db.h + 1.0f && my2 >= (i32)db.y);
        }
        (void)k;
    }
    // A popup of a window that is not open, and of a pointer that is not a window: refused.
    WindowDesc bad = m;
    HostWindow stray;
    bad.parent = &stray;
    KV_CHECK(c, platform_open_window(e, bad) == nullptr);
    // Closed with its parent, at any depth.
    u32 menu_id = menu ? menu->id() : 0, sub_id = sub ? sub->id() : 0;
    if (win) platform_close_window(e, win);
    pump(5);
    KV_CHECK(c, !platform_window_by_id(e, menu_id) && !platform_window_by_id(e, sub_id));
    engine_shutdown(e);
}

// A window's own whole scale (engine slice 16, KR54): 275 x 116 asked for 2 is 550 x 232 of
// the OS's units, so its framebuffer is that times the display's scale; pixel_scale() is the
// display's times 2; changed while it is up, it is a resize. A popup of it takes its point in
// the parent's units, its scale included.
void test_window_scale(kv::TestCtx& c) {
    using namespace kv;
    c.begin("a window's own scale");
#if defined(KV_SANITIZE_ADDRESS)
    KV_INFO("test", "a window's own scale: skipped under the address sanitizer (the desktop's libraries leak)");
    return;
#endif
    const ModuleDesc* const list[] = {&platform_module, &platform_hid_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    if (!platform_video_up(e)) { KV_INFO("test", "a window's own scale: no display, skipped"); engine_shutdown(e); return; }
    auto pump = [&](u32 n) { for (u32 i = 0; i < n; ++i) { platform_pump(e); engine_frame(e, 1.0 / 60.0); time_sleep(0.01); } };
    WindowDesc d;
    d.title = "scale test";
    d.width = 275; d.height = 116;
    d.borderless = true;
    d.scale = 2;
    HostWindow* w = platform_open_window(e, d);
    KV_CHECK(c, w != nullptr);
    if (!w) { engine_shutdown(e); return; }
    pump(10);
    f32 k = w->backend_scale();
    KV_INFO("test", "a window's own scale: %ux%u px, the display's scale %g, pixel_scale %g", w->width(), w->height(), k, w->pixel_scale());
    auto near = [](f32 a, f32 b) { return a > b - 2.5f && a < b + 2.5f; };
    KV_CHECK(c, w->scale() == 2 && near(w->pixel_scale(), 2 * k) && near((f32)w->width(), 550 * k) && near((f32)w->height(), 232 * k));
    // Logical pixels, the window's framebuffer over pixel_scale: the 275 x 116 asked.
    KV_CHECK(c, near((f32)w->width() / w->pixel_scale(), 275) && near((f32)w->height() / w->pixel_scale(), 116));
    // A popup at (20, 30) of it: (40, 60) of the OS's units on X11, where positions are known.
    WindowDesc m;
    m.width = 100; m.height = 50;
    m.parent = w;
    m.x = 20; m.y = 30;
    HostWindow* menu = platform_open_window(e, m);
    pump(10);
    i32 wx = 0, wy = 0, mx = 0, my = 0;
    if (menu && w->position(&wx, &wy) && menu->position(&mx, &my)) KV_CHECK(c, near((f32)(mx - wx), 40 * k) && near((f32)(my - wy), 60 * k));
    if (menu) platform_close_window(e, menu);
    // Back to 1, while it is up: half the size, the same logical size.
    KV_CHECK(c, w->set_scale(1) && !w->set_scale(0) && !w->set_scale(9));
    for (f64 until = time_now() + 5.0; !near((f32)w->width(), 275 * k) && time_now() < until;) pump(1); // the OS's resize, waited for
    pump(10);
    KV_CHECK(c, w->scale() == 1 && near((f32)w->width(), 275 * k) && near((f32)w->width() / w->pixel_scale(), 275));
    // Bounds given once (KR71): a least alone, then held to one size, through 1, 2, 3 and 1.
    // At each the window is its size at that scale, stays it, and is held to it.
    auto sized = [&](u32 n) { return near((f32)w->width(), 275 * k * (f32)n) && near((f32)w->height(), 116 * k * (f32)n); };
    auto shown = [&](u32 n) { for (u32 i = 0; i < n; ++i) { w->present_blank(); pump(1); } }; // drawn: Wayland maps it
    shown(10);
    for (u32 pass = 0; pass < 2; ++pass) {
        u32 bw = (u32)(275 * k), bh = (u32)(116 * k);
        w->bounds(bw, bh, pass ? bw : 0, pass ? bh : 0);
        const u32 steps[] = {2, 1, 2, 3, 1};
        for (u32 n : steps) {
            KV_CHECK(c, w->set_scale(n));
            // Its size at n once the OS has resized it: waited for, not a count of frames,
            // which a loaded machine (every suite at once) outlasts. Then held for 60 more.
            f64 until = time_now() + 5.0;
            do shown(1); while (!sized(n) && time_now() < until);
            bool then = sized(n);
            if (!then) KV_ERROR("test", "a window's own scale: at %u, %ux%u px after 5 s, wanted %gx%g", n, w->width(), w->height(), 275 * k * (f32)n, 116 * k * (f32)n);
            shown(60);
            KV_CHECK(c, then && sized(n));
            KV_CHECK(c, w->bounds_[0] == bw * n && w->bounds_[1] == bh * n && w->bounds_[2] == (pass ? bw * n : 0) && w->bounds_settle_by_ == 0.0);
            // Given again at what they are, as Krome does: nothing moves.
            w->bounds(bw * n, bh * n, pass ? bw * n : 0, pass ? bh * n : 0);
            shown(10);
            KV_CHECK(c, sized(n));
        }
        // And back to what was given at 1, whatever was given on the way.
        w->bounds(0, 0, 0, 0);
        pump(10);
    }
    engine_shutdown(e);
}
