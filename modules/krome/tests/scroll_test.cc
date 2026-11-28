// A scroll box's offset from outside (Krome slice 9, KR44): read and set by id, held to what
// there is to see at the next layout, set before the first layout and kept for it, put back
// after the screen is closed and opened again, a row brought into view, and the same from a
// screen's Lua (scroll(id), scroll(id, x, y)).
#include "korvid/krome/krome.h"
#include "../src/internal.h"
#include "korvid/asset/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"
#include "korvid/platform/module.h"
#include "korvid/platform_hid/module.h"
#include <string.h>

namespace {

using namespace kv;

// Fifty rows of 20 in a list 100 high: 900 to scroll.
const char* k_script = R"lua(
local rows = {}
for i = 1, 50 do rows[i] = box { id = "r" .. i, w = 200, h = 20, bg = "#222222" } end
return {
  model = { at = -1 },
  on = {
    jump = function() scroll("list", 0, 300) end,
    look = function() local x, y = scroll("list"); model.at = y; if scroll("plain") == nil then model.plain = "none" end end,
  },
  root = col {
    hit { id = "jump", event = "jump", w = 10, h = 10 },
    hit { id = "look", event = "look", w = 10, h = 10 },
    box { id = "plain", w = 10, h = 10 },
    col { id = "list", scroll = true, w = 200, h = 100, table.unpack(rows) },
  },
}
)lua";

void frames(Engine& e, u32 n) {
    for (u32 i = 0; i < n; ++i) { platform_pump(e); engine_frame(e, 1.0 / 60.0); engine_frame_cycle(e, 1.0 / 60.0); }
}

f32 at_y(Engine& e, Name sc) {
    vec2 v{-1.0f, -1.0f};
    return krome_scroll(e, sc, "list", &v) ? v.y : -1.0f;
}

} // namespace

void test_scroll(kv::TestCtx& c) {
    using namespace kv;
    c.begin("krome scroll");
    const ModuleDesc* const list[] = {&platform_module, &platform_hid_module, &asset_module, &krome_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    krome_viewport(e, 640, 480, 1.0f);
    krome_provide(e, "t/scroll.lua", k_script, strlen(k_script));

    // Set once the screen is built: kept for its layout.
    Name sc = krome_open(e, "t/scroll.lua");
    for (u32 i = 0; i < 10 && !krome_ready(e, sc); ++i) frames(e, 1);
    KV_CHECK(c, krome_ready(e, sc));
    KV_CHECK(c, krome_set_scroll(e, sc, "list", vec2{0, 120}));
    frames(e, 2);
    KV_CHECK(c, at_y(e, sc) == 120.0f);

    // Held to what there is to see, and never below 0.
    KV_CHECK(c, krome_set_scroll(e, sc, "list", vec2{0, 99999}));
    frames(e, 2);
    KV_CHECK(c, at_y(e, sc) == 900.0f);
    KV_CHECK(c, krome_set_scroll(e, sc, "list", vec2{0, -50}));
    frames(e, 2);
    KV_CHECK(c, at_y(e, sc) == 0.0f);

    // Not a scroll box, or no such node.
    vec2 v;
    KV_CHECK(c, !krome_scroll(e, sc, "plain", &v) && !krome_set_scroll(e, sc, "plain", vec2{0, 1}) && !krome_scroll(e, sc, "nope", &v));

    // A row brought into view: row 40 (y 780 to 800 in the list) at the bottom.
    KV_CHECK(c, krome_scroll_to(e, sc, "r40"));
    frames(e, 2);
    KV_CHECK(c, at_y(e, sc) == 700.0f);
    rect2 r40, box;
    KV_CHECK(c, krome_find_rect(e, sc, "r40", &r40) && krome_find_rect(e, sc, "list", &box) && r40.y + r40.h <= box.y + box.h + 0.5f && r40.y >= box.y);
    KV_CHECK(c, !krome_scroll_to(e, sc, "nope"));

    // From the screen's Lua.
    KV_CHECK(c, krome_press(e, sc, "jump"));
    frames(e, 2);
    KV_CHECK(c, at_y(e, sc) == 300.0f);
    KV_CHECK(c, krome_press(e, sc, "look"));
    frames(e, 1);
    KV_CHECK(c, !strcmp(krome_model_text(e, sc, "at"), "300") && !strcmp(krome_model_text(e, sc, "plain"), "none"));

    // A session: read at close, given back after open.
    f32 kept = at_y(e, sc);
    krome_close(e, sc);
    frames(e, 1);
    Name again = krome_open(e, "t/scroll.lua");
    for (u32 i = 0; i < 10 && !krome_ready(e, again); ++i) frames(e, 1);
    KV_CHECK(c, at_y(e, again) == 0.0f);
    KV_CHECK(c, krome_set_scroll(e, again, "list", vec2{0, kept}));
    frames(e, 2);
    KV_CHECK(c, at_y(e, again) == 300.0f);
    engine_shutdown(e);
}
