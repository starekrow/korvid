// A window's grips as the backend reads them (HostWindow::grip_at): the last rect that holds
// a point answers, a rect of the program's (None) over a grip keeps the point the program's,
// and a window that is not open takes no shape and no grips.
#include "korvid/platform_hid/host_window.h"
#include "../src/hid_backend.h"
#include "korvid/core/test.h"

// Bounds at another scale (KR71): from what was given, whatever scales came between.
static void test_bounds_at(kv::TestCtx& c) {
    using namespace kv;
    c.begin("bounds across scales");
    const u32 given[4] = {1100, 464, 0, 1001};
    u32 out[4];
    hid_bounds_at(given, 2, 1, out);
    KV_CHECK(c, out[0] == 550 && out[1] == 232 && out[2] == 0 && out[3] == 501);
    hid_bounds_at(given, 2, 3, out);
    KV_CHECK(c, out[0] == 1650 && out[1] == 696 && out[2] == 0 && out[3] == 1502);
    hid_bounds_at(given, 2, 2, out);
    KV_CHECK(c, out[0] == 1100 && out[3] == 1001);
    const u32 small[4] = {1, 0, 1, 0};
    hid_bounds_at(small, 8, 1, out);
    KV_CHECK(c, out[0] == 1 && out[1] == 0 && out[2] == 1 && out[3] == 0);
}

void test_window_parts(kv::TestCtx& c) {
    test_bounds_at(c);
    using namespace kv;
    c.begin("window parts");
    HostWindow w;
    const u8 mask[4] = {255, 0, 0, 255};
    WindowGripRect one{rect2{0, 0, 10, 10}, WindowGrip::Move};
    KV_CHECK(c, !w.shape(mask, 2, 2) && !w.grips(&one, 1));
    KV_CHECK(c, w.grip_at(5, 5) == WindowGrip::None);

    // What grips() keeps, set as it keeps it: a title bar, a button in it, a corner.
    w.grips_[0] = WindowGripRect{rect2{0, 0, 300, 20}, WindowGrip::Move};
    w.grips_[1] = WindowGripRect{rect2{280, 2, 16, 16}, WindowGrip::None};
    w.grips_[2] = WindowGripRect{rect2{288, 188, 12, 12}, WindowGrip::SE};
    w.grip_count_ = 3;
    KV_CHECK(c, w.grip_at(10, 10) == WindowGrip::Move);
    KV_CHECK(c, w.grip_at(285, 10) == WindowGrip::None);
    KV_CHECK(c, w.grip_at(299.5f, 199.5f) == WindowGrip::SE);
    KV_CHECK(c, w.grip_at(300, 10) == WindowGrip::None); // the right edge is outside
    KV_CHECK(c, w.grip_at(150, 100) == WindowGrip::None);
}
