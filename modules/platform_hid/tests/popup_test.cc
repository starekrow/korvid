// Popups (engine slice 16, KR53): a window's popup and a popup's own, parented, placed at a
// point of their parent, and closed with it. Needs a display: skipped, said, without one.
// Where the platform says where a window is (X11, Windows, macOS), the popup is at its
// parent's point; where it may be moved to stay on screen, it is still wholly on a display.
#include "korvid/platform_hid/module.h"
#include "korvid/platform_hid/host_window.h"
#include "korvid/platform/module.h"
#include "korvid/core/engine.h"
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
