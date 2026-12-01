// Placed, moving, and not a rectangle (docs/PRDs/Krome-Slice-8-PRD.md), through a running
// Krome: edges and offsets written in .kim and bound to the model.
#include "korvid/krome/krome.h"
#include "../src/internal.h"
#include "korvid/asset/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"
#include "korvid/core/format.h"
#include "korvid/core/kbor.h"
#include "korvid/core/time.h"
#include "korvid/kim/kim.h"
#include "korvid/image/png.h"
#include "../../image/tests/png_data.h" // k_png_pal4: a palette image whose indexes are known
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"
#include "korvid/platform_hid/module.h"
#include "korvid/render/renderer.h"
#include "korvid/asset_render/texture.h"
#include "korvid/asset_render/module.h"
#include "korvid/renderer-cpu/module.h"
#include <stdlib.h>
#include <string.h>

namespace {

using namespace kv;

void frames(Engine& e, u32 n) {
    for (u32 i = 0; i < n; ++i) { platform_pump(e); engine_frame(e, 1.0 / 60.0); engine_frame_cycle(e, 1.0 / 60.0); }
}

bool has_error(Engine& e, const char* want) {
    const KimErrors* errs = krome_errors(e);
    char line[300];
    for (u32 i = 0; errs && i < errs->count; ++i) {
        errs->format_one(i, line, sizeof line);
        if (strstr(line, want)) return true;
    }
    KV_ERROR("test", "no error '%s' among:", want);
    for (u32 i = 0; errs && i < errs->count; ++i) { errs->format_one(i, line, sizeof line); KV_ERROR("test", "  %s", line); }
    return false;
}

bool rect_is(const rect2& r, f32 x, f32 y, f32 w, f32 h) {
    auto near = [](f32 a, f32 b) { return a - b < 0.001f && b - a < 0.001f; };
    if (near(r.x, x) && near(r.y, y) && near(r.w, w) && near(r.h, h)) return true;
    KV_ERROR("test", "rect (%g, %g, %g, %g), wanted (%g, %g, %g, %g)", r.x, r.y, r.w, r.h, x, y, w, h);
    return false;
}

const rect2& rect_of(Engine& e, Name screen, const char* id) {
    static const rect2 none{-1, -1, -1, -1};
    const KromeTree* t = krome_tree(e, screen);
    u32 n = t ? krome_find(*t, name_intern(id)) : KROME_NONE;
    return n == KROME_NONE ? none : t->nodes[n].rect;
}

// Compiled from .kim text, given to Krome, opened.
Name open_kim(TestCtx& c, Engine& e, const char* file, const char* text, const char* screen) {
    Array<u8> k{};
    KimErrors errs;
    KV_CHECK(c, kim_compile(text, strlen(text), file, k, errs) && errs.count == 0);
    char path[128];
    usize n = strlen(file);
    memcpy(path, file, n);
    memcpy(path + n, "b", 2); // t/x.kim -> t/x.kimb
    krome_provide(e, path, k.data, k.len);
    k.free();
    return krome_open(e, path, screen);
}

void provide_json(Engine& e, const char* path, const char* json) {
    JsonDoc doc;
    if (!json_parse(json, strlen(json), mem_scratch(), doc)) { KV_ERROR("test", "%s: %s at line %u", path, doc.error, doc.error_line); return; }
    Array<u8> k{};
    kbor_write(doc, k);
    krome_provide(e, path, k.data, k.len);
    k.free();
}

const ModuleDesc* const k_list[] = {&platform_module, &platform_hid_module, &asset_module, &krome_module};

void test_edges_kim(TestCtx& c) {
    c.begin("krome placed: edges in .kim");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    krome_viewport(e, 300, 200, 1.0f);
    // A drawer bound to the model, a bar across, a badge at a corner, a mark two thirds along.
    const char* text =
        "screen main { box dir=stack pad=10 {\n"
        "  box id=bar l=10 r=10 h=20\n"
        "  box id=badge r=30 b=8 w=16 h=16\n"
        "  box id=mark l=66.7% t=100%-12 w=4 h=12\n"
        "  box id=drawer w=100 h=50 x=@drawer\n"
        "} }\n";
    Name scn = open_kim(c, e, "t/edges.kim", text, "main");
    frames(e, 3);
    KV_CHECK(c, krome_ready(e, scn));
    KV_CHECK(c, rect_is(rect_of(e, scn, "bar"), 20, 10, 260, 20));
    KV_CHECK(c, rect_is(rect_of(e, scn, "badge"), 244, 166, 16, 16));
    KV_CHECK(c, rect_is(rect_of(e, scn, "mark"), 10 + 280 * 0.667f, 178, 4, 12));
    KV_CHECK(c, rect_is(rect_of(e, scn, "drawer"), 10, 10, 100, 50)); // nothing in the model: no offset
    // The window resized: each follows its edge.
    krome_viewport(e, 400, 250, 1.0f);
    frames(e, 1);
    KV_CHECK(c, rect_is(rect_of(e, scn, "bar"), 20, 10, 360, 20));
    KV_CHECK(c, rect_is(rect_of(e, scn, "badge"), 344, 216, 16, 16));
    // Bound: the model moves it.
    krome_set(e, scn, "drawer", -120.0);
    frames(e, 2);
    KV_CHECK(c, rect_is(rect_of(e, scn, "drawer"), -110, 10, 100, 50));

    // In a row or a column, or at the root, each is a mistake naming why.
    krome_clear_errors(e);
    const char* bad =
        "screen main { box dir=row {\n"
        "  box id=a l=4 w=10\n"
        "  box dir=col { box id=b y=3 }\n"
        "} }\n";
    Name b = open_kim(c, e, "t/notstack.kim", bad, "main");
    frames(e, 3);
    KV_CHECK(c, krome_ready(e, b));
    KV_CHECK(c, has_error(e, "t/notstack.kim:2: l= places a child of a stack, and this one's parent is a row"));
    KV_CHECK(c, has_error(e, "t/notstack.kim:3: y= places a child of a stack, and this one's parent is a col"));
    KV_CHECK(c, rect_is(rect_of(e, b, "a"), 0, 0, 10, 0));
    engine_shutdown(e);
}

// Easing (KR35): a drawer bound to the model slides 120 pixels in 0.2 s, a frame asked for
// each frame while it moves and none after; its handler is told once when it arrives.
const char* k_drawer = R"lua(
return {
  model = { drawer = 0, wide = 40, count = 0, who = "", snap = 0, snapped = 0 },
  on = {
    opened = function(id) model.count = model.count + 1; model.who = id end,
    snapped = function(id) model.snapped = model.snapped + 1 end,
  },
  root = box { dir = "stack",
    box { id = "panel", w = "@wide", h = 50, x = "@drawer", transition = 0.2, arrived = "opened" },
    box { id = "quick", w = 10, h = 10, y = "@snap", arrived = "snapped" },
    box { id = "bar", l = 10, r = 10, h = 4, transition = 0.2 },
  },
}
)lua";

void test_easing(TestCtx& c) {
    c.begin("krome placed: easing");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    KromeModule& s = *krome_state(e);
    krome_viewport(e, 300, 200, 1.0f);
    Name scn = krome_open_source(e, "t/drawer", k_drawer);
    for (u32 i = 0; i < 100 && !(krome_ready(e, scn) && krome_settled(e)); ++i) frames(e, 1);
    KV_CHECK(c, krome_ready(e, scn) && krome_settled(e));
    KV_CHECK(c, rect_is(rect_of(e, scn, "panel"), 0, 0, 40, 50));
    frames(e, 30); // the colours' transitions from the first paint, over

    // 120 pixels in 0.2 s at 60 frames a second: twelve frames that move, always further, the
    // last at 120; a frame asked for until then, none after, and nothing painted.
    krome_set(e, scn, "drawer", 120.0);
    f32 last = 0.0f;
    u32 moving = 0, asked = 0, asked_after = 0, backwards = 0;
    bool arrived = false;
    for (u32 i = 0; i < 40; ++i) {
        e.frame_wanted = false;
        frames(e, 1);
        f32 x = rect_of(e, scn, "panel").x;
        if (x < last) ++backwards;
        if (!arrived && x != last) ++moving;
        if (e.frame_wanted) (arrived ? asked_after : asked) += 1;
        last = x;
        if (!arrived && s.motions.len == 0) arrived = true;
    }
    KV_CHECK(c, last == 120.0f && backwards == 0 && moving >= 11 && moving <= 13 && asked >= 11 && asked <= 13 && asked_after == 0);
    if (moving < 11 || moving > 13 || asked_after) KV_ERROR("test", "moved on %u frames, asked %u while moving, %u after", moving, asked, asked_after);
    KV_CHECK(c, !strcmp(krome_model_text(e, scn, "count"), "1") && !strcmp(krome_model_text(e, scn, "who"), "panel"));
    KV_CHECK(c, s.motions.len == 0 && krome_settled(e));
    // Asleep: nothing laid out, painted or asked for.
    u64 paints = krome_stats(e).paints, layouts = krome_stats(e).layouts;
    u32 woke = 0;
    for (u32 i = 0; i < 30; ++i) { e.frame_wanted = false; e.frame_due = 0.0; frames(e, 1); if (e.frame_wanted || e.frame_due > 0.0) ++woke; }
    KV_CHECK(c, krome_stats(e).paints == paints && krome_stats(e).layouts == layouts && woke == 0);

    // Turned around mid-way: back to 0 from where it was, arriving once, at 0.
    krome_set(e, scn, "drawer", 0.0);
    frames(e, 6);
    f32 mid = rect_of(e, scn, "panel").x;
    KV_CHECK(c, mid > 0.0f && mid < 120.0f);
    krome_set(e, scn, "drawer", 120.0);
    frames(e, 2);
    KV_CHECK(c, rect_of(e, scn, "panel").x > mid); // from where it was, not from 0 nor 120
    krome_set(e, scn, "drawer", 0.0);
    frames(e, 40);
    KV_CHECK(c, rect_of(e, scn, "panel").x == 0.0f && !strcmp(krome_model_text(e, scn, "count"), "2"));

    // A size and an offset together, one arrival when both are there.
    krome_set(e, scn, "drawer", 60.0);
    frames(e, 3);
    krome_set(e, scn, "wide", 80.0);
    frames(e, 3);
    const rect2& p = rect_of(e, scn, "panel");
    KV_CHECK(c, p.w > 40.0f && p.w < 80.0f && p.x > 0.0f && p.x < 60.0f);
    frames(e, 40);
    KV_CHECK(c, rect_is(rect_of(e, scn, "panel"), 60, 0, 80, 50) && !strcmp(krome_model_text(e, scn, "count"), "3"));

    // With no transition it is there at once, and arrived.
    krome_set(e, scn, "snap", 30.0);
    frames(e, 1);
    KV_CHECK(c, rect_of(e, scn, "quick").y == 30.0f && !strcmp(krome_model_text(e, scn, "snapped"), "1"));

    // A change made by layout (the window resized) does not ease.
    krome_viewport(e, 500, 200, 1.0f);
    frames(e, 1);
    KV_CHECK(c, rect_is(rect_of(e, scn, "bar"), 10, 0, 480, 4) && s.motions.len == 0);
    engine_shutdown(e);
}

// Timers (KR35): a 500 ms timer costs two wakes a second in a window paced on demand, run
// here on a clock of the test's own: a frame cycle only when Krome asked for one (or a
// frame), at the time it asked for.
const char* k_timers = R"lua(
local h
return {
  model = { ticks = 0, once = 0, after_cancel = 0, bad = 0 },
  on = {
    stop = function() cancel(h) end,
    start = function() h = every(0.5, function() model.ticks = model.ticks + 1 end) end,
    once = function()
      after(0.25, function() model.once = model.once + 1 end)
      local gone = after(0.1, function() model.after_cancel = 1 end)
      cancel(gone)
      cancel(gone) -- nothing, a second time
    end,
    bad = function() every(0.1, function() model.bad = model.bad + 1; error("no") end) end,
    many = function() for i = 1, 300 do after(100, function() end) end end,
  },
  root = col {
    text { id = "shown", "{ticks}" },
    hit { id = "start", event = "start", w = 10, h = 10 },
    hit { id = "stop", event = "stop", w = 10, h = 10 },
    hit { id = "once", event = "once", w = 10, h = 10 },
    hit { id = "bad", event = "bad", w = 10, h = 10 },
    hit { id = "many", event = "many", w = 10, h = 10 },
  },
}
)lua";

struct Loop {
    Engine& e;
    u64 ms = 0;
    f64 vt = 0.0, last = 0.0, vdue = 0.0;
    u32 wakes = 0;
    void frame(f64 dt) { platform_pump(e); engine_frame(e, dt); engine_frame_cycle(e, dt); }
    void note() { vdue = e.frame_due > 0.0 ? vt + (e.frame_due - time_now()) : 0.0; e.frame_due = 0.0; }
    // `secs` of the clock at 1 ms: a frame whenever one is wanted or due.
    void run(f64 secs) {
        u64 end = ms + (u64)(secs * 1000.0 + 0.5);
        while (ms < end) {
            vt = (f64)++ms * 0.001;
            if (!e.frame_wanted && !(vdue > 0.0 && vt >= vdue - 1e-9)) continue;
            e.frame_wanted = false;
            frame(vt - last);
            last = vt;
            ++wakes;
            note();
        }
    }
    // Hidden: no frame at all for `secs`, then the one it is seen again.
    void hidden(f64 secs) { ms += (u64)(secs * 1000.0 + 0.5); vt = (f64)ms * 0.001; e.frame_wanted = false; frame(vt - last); last = vt; note(); }
};

void test_timers(TestCtx& c) {
    c.begin("krome placed: timers");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    KromeModule& s = *krome_state(e);
    krome_viewport(e, 300, 200, 1.0f);
    krome_provide(e, "t/timers.lua", k_timers, strlen(k_timers));
    Name scn = krome_open(e, "t/timers.lua");
    for (u32 i = 0; i < 200 && !(krome_ready(e, scn) && krome_settled(e)); ++i) frames(e, 1);
    frames(e, 30);
    KV_CHECK(c, krome_ready(e, scn) && krome_settled(e));
    Loop lp{e};
    // Nothing set: no wakes.
    e.frame_due = 0.0;
    e.frame_wanted = false;
    lp.run(2.0);
    KV_CHECK(c, lp.wakes == 0);

    // Ten seconds shown: twenty ticks, and a wake for each (the press's own frame aside).
    KV_CHECK(c, krome_press(e, scn, "start"));
    lp.wakes = 0;
    lp.run(10.0);
    u32 ticks = (u32)atoi(krome_model_text(e, scn, "ticks"));
    KV_INFO("test", "a 500 ms timer: %u wakes, %u ticks in ten seconds on demand", lp.wakes, ticks);
    KV_CHECK(c, ticks >= 19 && ticks <= 20 && lp.wakes >= ticks && lp.wakes <= ticks + 2);
    KV_CHECK(c, !strcmp(krome_tree(e, scn)->text(krome_find(*krome_tree(e, scn), name_intern("shown"))), krome_model_text(e, scn, "ticks")));
    // Ten seconds hidden: nothing runs, and once seen it fires once, not twenty times.
    lp.hidden(10.0);
    KV_CHECK(c, (u32)atoi(krome_model_text(e, scn, "ticks")) == ticks + 1);
    lp.run(1.0);
    KV_CHECK(c, (u32)atoi(krome_model_text(e, scn, "ticks")) == ticks + 3);
    // Cancelled: no more ticks, no more wakes.
    KV_CHECK(c, krome_press(e, scn, "stop"));
    ticks = (u32)atoi(krome_model_text(e, scn, "ticks"));
    lp.run(0.6); // the frame the timer had already asked for, which the loop keeps
    lp.wakes = 0;
    lp.run(3.0);
    KV_CHECK(c, (u32)atoi(krome_model_text(e, scn, "ticks")) == ticks && lp.wakes == 0 && s.timers.len == 0);

    // after: once; one cancelled before it fired never does.
    KV_CHECK(c, krome_press(e, scn, "once"));
    lp.run(1.0);
    KV_CHECK(c, !strcmp(krome_model_text(e, scn, "once"), "1") && !strcmp(krome_model_text(e, scn, "after_cancel"), "0") && s.timers.len == 0);

    // One that throws is cancelled after its first call, and named by the line it was set at.
    krome_clear_errors(e);
    KV_CHECK(c, krome_press(e, scn, "bad"));
    lp.run(1.0);
    KV_CHECK(c, !strcmp(krome_model_text(e, scn, "bad"), "1") && s.timers.len == 0);
    KV_CHECK(c, has_error(e, "a timer set at /assets/t/timers.lua:14 raised, and is cancelled"));

    // At most 256 a screen: the 257th is refused (the handler raises), the rest stand.
    KV_CHECK(c, krome_press(e, scn, "many"));
    KV_CHECK(c, s.timers.len == KROME_MAX_TIMERS);
    // A reload runs the script again: the old run's timers go.
    {
        char again[4096];
        format(again, sizeof again, "%s-- again\n", k_timers);
        krome_provide(e, "t/timers.lua", again, strlen(again));
    }
    for (u32 i = 0; i < 10; ++i) frames(e, 1);
    KV_CHECK(c, s.timers.len == 0);
    // And a screen's go when it closes.
    KV_CHECK(c, krome_press(e, scn, "start"));
    KV_CHECK(c, s.timers.len == 1);
    krome_close(e, scn);
    frames(e, 2);
    KV_CHECK(c, s.timers.len == 0);
    engine_shutdown(e);
}

// A behaviour's timer is its screen's: set from update, fired later, closed with it.
const char* k_blink_prelude = R"({"kim": 1, "file": "t/blink.kim", "scripts": ["t/blink.lua"]})";
const char* k_blink_script = R"lua(
return {
  blink = {
    update = function(w)
      if w.state.t then return end
      w.state.t = every(0.25, function() w:set((w.value or 0) + 1) end)
    end,
  },
}
)lua";
const char* k_blink_screen = R"({"kim": 1, "file": "t/bs.kim", "uses": ["t/blink"],
  "screens": { "main": { "w": "box", "c": [ { "w": "box", "id": "b", "b": "n", "p": { "behave": "blink", "w": 10, "h": 10 } } ] } } })";

void test_behaviour_timers(TestCtx& c) {
    c.begin("krome placed: a behaviour's timer");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    KromeModule& s = *krome_state(e);
    krome_viewport(e, 300, 200, 1.0f);
    provide_json(e, "t/blink.kimb", k_blink_prelude);
    krome_provide(e, "t/blink.lua", k_blink_script, strlen(k_blink_script));
    provide_json(e, "t/bs.kimb", k_blink_screen);
    Name scn = krome_open(e, "t/bs.kimb", "main");
    for (u32 i = 0; i < 100 && !krome_ready(e, scn); ++i) frames(e, 1);
    KV_CHECK(c, krome_ready(e, scn) && s.timers.len == 1 && s.timers.len && s.timers[0].screen == krome_screen(s, scn)->id);
    frames(e, 60);
    i32 n = atoi(krome_model_text(e, scn, "n"));
    KV_CHECK(c, n >= 3 && n <= 4);
    krome_close(e, scn);
    frames(e, 2);
    KV_CHECK(c, s.timers.len == 0);
    engine_shutdown(e);
}

// Text that scrolls (KR37): the timeline by hand, then wakes counted through a running Krome.
void test_marquee_offsets(TestCtx& c) {
    c.begin("krome placed: a marquee's timeline");
    KromeNode n;
    n.marquee = 10.0f;     // 10 pixels a second
    n.marquee_gap = 20.0f; // a 100-wide text in 60: a loop is 120 long, 12 s
    f64 next = 0.0;
    auto near = [](f64 a, f64 b) { return a - b < 1e-6 && b - a < 1e-6; };
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 0.0, 1.0f, &next) == 0.0f && near(next, 0.1));
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 2.55, 1.0f, &next) == 25.0f && near(next, 2.6));
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 11.95, 1.0f, &next) == 119.0f && near(next, 12.0));
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 12.0, 1.0f, &next) == 0.0f && near(next, 12.1)); // round again
    // It fits: still, and nothing next.
    KV_CHECK(c, krome_marquee_offset(n, 50, 60, 3.0, 1.0f, &next) == 0.0f && next == 0.0);
    // Stepped by 8: moves every 0.8 s.
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 1.7, 8.0f, &next) == 16.0f && near(next, 2.4));
    // A rest of 1.5 s before it starts and at each end of a loop.
    n.marquee_pause = 1.5f;
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 1.0, 1.0f, &next) == 0.0f && near(next, 1.6));
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 3.5, 1.0f, &next) == 20.0f && near(next, 3.6));
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 14.0, 1.0f, &next) == 0.0f && near(next, 15.1)); // resting again
    // Bounced: 40 to travel (100 in 60), 4 s each way, a rest at each end.
    n.marquee_bounce = true;
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 3.5, 1.0f, &next) == 20.0f);
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 5.6, 1.0f, &next) == 40.0f && near(next, 7.1)); // at the far end, resting
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 8.0, 1.0f, &next) == 30.0f);                   // on its way back
    KV_CHECK(c, krome_marquee_offset(n, 100, 60, 11.2, 1.0f, &next) == 0.0f);                   // home, resting
}

const char* k_marquee = R"lua(
return {
  model = { title = "A title far too long for its box, which scrolls", short = "Short" },
  root = col { gap = 4,
    text { id = "long", "{title}", nowrap = true, w = 120, marquee = 30, ["marquee-gap"] = 40 },
    text { id = "short", "{short}", nowrap = true, w = 120, marquee = 30 },
    col { id = "list", scroll = true, h = 30, w = 200,
      box { h = 60 },
      text { id = "below", "{title}", nowrap = true, w = 120, marquee = 30 },
    },
  },
}
)lua";

void test_marquee(TestCtx& c) {
    c.begin("krome placed: marquees");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    KromeModule& s = *krome_state(e);
    krome_viewport(e, 400, 300, 1.0f);
    krome_provide(e, "t/marquee.lua", k_marquee, strlen(k_marquee));
    Name scn = krome_open(e, "t/marquee.lua");
    for (u32 i = 0; i < 200 && !(krome_ready(e, scn) && krome_settled(e)); ++i) frames(e, 1);
    frames(e, 30);
    KV_CHECK(c, krome_ready(e, scn));
    // The long one moves; the short one fits and has no record; the one scrolled out of view
    // has one that asks for nothing.
    KromeScreen& sc = *krome_screen(s, scn);
    u32 lng = krome_find(sc.tree, name_intern("long")), below = krome_find(sc.tree, name_intern("below"));
    auto rec = [&](u32 node) -> KromeModule::Marquee* { for (KromeModule::Marquee& m : s.marquees) if (m.node == node) return &m; return nullptr; };
    KV_CHECK(c, s.marquees.len == 2 && rec(lng) && rec(below) && rec(below)->due == 0.0 && rec(lng)->due > 0.0);

    // 30 pixels a second at scale 1: about 30 wakes a second, not the display's 60.
    Loop lp{e};
    e.frame_wanted = false;
    lp.note();
    lp.run(0.1);
    lp.wakes = 0;
    f32 was = rec(lng)->off;
    lp.run(2.0);
    f32 moved = rec(lng)->off - was;
    KV_INFO("test", "a marquee at 30 px/s: %u wakes in 2 s, moved %.0f px", lp.wakes, (f64)moved);
    KV_CHECK(c, lp.wakes >= 58 && lp.wakes <= 62 && moved > 58.0f && moved < 62.0f);
    // Stepped: 8 pixels at a time, a wake each, 30 / 8 a second.
    krome_set(e, scn, "title", "Another title far too long for its box, stepped by eight");
    sc.tree.nodes[lng].marquee_step = 8.0f;
    lp.run(0.1);
    lp.wakes = 0;
    lp.run(4.0);
    KV_CHECK(c, lp.wakes >= 14 && lp.wakes <= 16 && (u32)rec(lng)->off % 8 == 0);
    // Hidden: no record, no wakes. Shown again, it begins from its rest.
    sc.tree.set_flag(lng, "hidden", true);
    e.frame_wanted = true; // as a binding or a behaviour's change asks
    lp.run(0.2);
    lp.wakes = 0;
    lp.run(3.0);
    KV_CHECK(c, lp.wakes == 0 && !rec(lng));
    sc.tree.set_flag(lng, "hidden", false);
    sc.tree.nodes[lng].marquee_step = 0.0f;
    e.frame_wanted = true;
    lp.run(0.5);
    KV_CHECK(c, rec(lng) && rec(lng)->off > 10.0f && rec(lng)->off < 20.0f);

    // Dragged (marquee-drag): held where the pointer leaves it, and on from there when released.
    sc.tree.flag(lng, "marquee-drag");
    const rect2& r = sc.tree.nodes[lng].rect;
    f32 px = r.x + 60.0f, py = r.y + r.h * 0.5f;
    krome_pointer(s, px, py, false, 0.0f, false);
    krome_pointer(s, px, py, true, 0.0f, false);
    f32 held = rec(lng)->off;
    KV_CHECK(c, rec(lng)->held);
    KV_CHECK(c, rec(lng)->due == 0.0); // asking for nothing while held
    krome_pointer(s, px - 25.0f, py, true, 0.0f, false);
    KV_CHECK(c, rec(lng)->off == held + 25.0f);
    // (No frame while it is held here: a frame's input pass reads the real pointer, which is up.)
    krome_pointer(s, px - 25.0f, py, false, 0.0f, false);
    lp.run(0.5);
    KV_CHECK(c, !rec(lng)->held && rec(lng)->off > held + 33.0f && rec(lng)->off < held + 42.0f);
    engine_shutdown(e);
}

// The mistakes: a marquee on what is not a one-line text.
void test_marquee_kim(TestCtx& c) {
    c.begin("krome placed: marquees in .kim");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    krome_viewport(e, 300, 200, 1.0f);
    krome_clear_errors(e);
    const char* text =
        "screen main { box dir=col {\n"
        "  text \"a long title\" nowrap marquee=30 marquee-mode=bounce marquee-pause=1.5 marquee-step=2 marquee-gap=10 marquee-drag w=40\n"
        "  text \"wraps\" marquee=30\n"
        "  box marquee=30\n"
        "} }\n";
    Name scn = open_kim(c, e, "t/mq.kim", text, "main");
    frames(e, 3);
    KV_CHECK(c, krome_ready(e, scn));
    KV_CHECK(c, has_error(e, "t/mq.kim:3: marquee= moves a one-line text, and this is a text without nowrap"));
    KV_CHECK(c, has_error(e, "t/mq.kim:4: marquee= moves a one-line text, and this is not a text"));
    const KromeTree* t = krome_tree(e, scn);
    const KromeNode& n = t->nodes[t->nodes[t->root].first];
    KV_CHECK(c, n.marquee == 30.0f && n.marquee_bounce && n.marquee_pause == 1.5f && n.marquee_step == 2.0f && n.marquee_gap == 10.0f && (n.flags & KROME_MARQUEE_DRAG));
    engine_shutdown(e);
}

// Masks (KR33): presses by coordinate on a shared mask's colours, a value and a palette's
// index, and on an image's own alpha.
void provide_png(Engine& e, const char* path, const u8* rgba, u32 w, u32 h) {
    Array<u8> png{};
    const char* why = nullptr;
    if (!png_encode(rgba, w, h, 4, png, &why)) KV_ERROR("test", "%s: %s", path, why);
    krome_provide(e, path, png.data, png.len);
    png.free();
}

const char* k_masks = R"lua(
return {
  model = { pressed = "" },
  on = { hit = function(id) model.pressed = id end },
  root = box { dir = "stack",
    box { id = "under", event = "hit", w = 200, h = 200 },
    box { id = "map", mask = "map.png", w = 40, h = 20, dir = "stack",
      hit { id = "play", ["mask-color"] = "#ff0000", event = "hit", w = 40, h = 20 },
      hit { id = "stop", ["mask-color"] = "#00ff00", event = "hit", w = 40, h = 20 },
      hit { id = "seek", ["mask-value"] = 200, event = "hit" },
    },
    box { id = "pal", mask = "pal.png", y = 40, w = 50, h = 30, dir = "stack",
      hit { id = "five", ["mask-index"] = 5, event = "hit" },
    },
    box { id = "again", mask = "map.png", y = 100, w = 40, h = 20,
      hit { id = "play2", ["mask-color"] = "#ff0000", event = "hit" },
    },
    image { id = "round", image = "round.png", ["mask-alpha"] = true, event = "hit", x = 100, w = 40, h = 40,
            hover = { gain = 1.2 } },
  },
}
)lua";

void test_masks(TestCtx& c) {
    c.begin("krome placed: masks for the pointer");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    KromeModule& s = *krome_state(e);
    krome_viewport(e, 300, 200, 1.0f);
    // The map: 4 x 2, two columns red, one green, one (200, 10, 10) for mask-value.
    u8 map[4 * 2 * 4];
    for (u32 y = 0; y < 2; ++y)
        for (u32 x = 0; x < 4; ++x) {
            u8* p = map + (y * 4 + x) * 4;
            p[0] = x < 2 ? 255 : x == 2 ? 0 : 200; p[1] = x == 2 ? 255 : x == 3 ? 10 : 0; p[2] = x == 3 ? 10 : 0; p[3] = 255;
        }
    provide_png(e, "t/map.png", map, 4, 2);
    // A palette image, 5 x 3, its indexes 0 1 2 3 4 / 3 4 5 6 7 / 6 7 8 9 10.
    krome_provide(e, "t/pal.png", k_png_pal4, sizeof k_png_pal4);
    // A round button's image, 4 x 4: its corners clear.
    u8 round[4 * 4 * 4];
    for (u32 i = 0; i < 16; ++i) {
        u32 x = i % 4, y = i / 4;
        bool corner = (x == 0 || x == 3) && (y == 0 || y == 3);
        round[i * 4] = 200; round[i * 4 + 1] = 200; round[i * 4 + 2] = 200; round[i * 4 + 3] = corner ? 0 : 255;
    }
    provide_png(e, "t/round.png", round, 4, 4);
    krome_provide(e, "t/masks.lua", k_masks, strlen(k_masks));
    Name scn = krome_open(e, "t/masks.lua");
    for (u32 i = 0; i < 100 && !krome_ready(e, scn); ++i) frames(e, 1);
    frames(e, 3);
    KV_CHECK(c, krome_ready(e, scn));
    KromeScreen& sc = *krome_screen(s, scn);
    auto under = [&](f32 x, f32 y) -> const char* {
        krome_pointer(s, x, y, false, 0.0f, false);
        u32 n = s.under.node;
        return s.under.screen == sc.id && n != KROME_NONE && !sc.tree.nodes[n].id.is_null() ? name_str(sc.tree.nodes[n].id) : "";
    };
    auto press = [&](f32 x, f32 y) -> const char* {
        krome_pointer(s, x, y, false, 0.0f, false);
        krome_pointer(s, x, y, true, 0.0f, false);
        krome_pointer(s, x, y, false, 0.0f, false);
        return krome_model_text(e, scn, "pressed");
    };
    // Two buttons with the same rect, and one with none: each takes what its colour covers.
    KV_CHECK(c, !strcmp(press(5, 5), "play") && !strcmp(press(15, 15), "play"));
    KV_CHECK(c, !strcmp(press(25, 5), "stop"));
    KV_CHECK(c, !strcmp(press(35, 15), "seek"));
    // A palette's index: texel (2, 1) of the 50 x 30 is index 5; (1, 1) is 4, no one's.
    KV_CHECK(c, !strcmp(press(25, 55), "five"));
    KV_CHECK(c, !strcmp(under(15, 55), "pal") && !strcmp(press(15, 55), "five")); // the mask's own box: nothing pressed
    // One copy a path, however many nodes name it; the image's alpha its own.
    KV_CHECK(c, !strcmp(press(5, 105), "play2"));
    u32 maps = 0;
    for (const KromeModule::Mask& m : s.masks) if (m.path == name_intern("/assets/t/map.png")) ++maps; // kept by its place
    KV_CHECK(c, maps == 1 && s.masks.len == 3);
    // A press on the round button's clear corner goes to what is under it.
    KV_CHECK(c, !strcmp(press(104, 4), "under"));
    KV_CHECK(c, !strcmp(press(120, 20), "round"));
    KV_CHECK(c, !strcmp(press(136, 36), "under"));
    // Hovered over its shape, not its rect: the brightened look only there.
    KV_CHECK(c, !strcmp(under(120, 20), "round"));
    u32 rn = krome_find(sc.tree, name_intern("round"));
    KV_CHECK(c, sc.tree.resolve_look(rn, KromeState::Hover, nullptr).gain[0] > 1.19f);
    KV_CHECK(c, !strcmp(under(103, 37), "under"));
    engine_shutdown(e);
}

// Mistakes: a share of a mask with none above it, and mask-alpha on what is not an image.
void test_masks_kim(TestCtx& c) {
    c.begin("krome placed: masks in .kim");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    krome_viewport(e, 300, 200, 1.0f);
    krome_clear_errors(e);
    const char* good =
        "screen main { box dir=stack {\n"
        "  box mask=\"map.png\" { hit mask-color=#ff0000 -> play }\n"
        "  hit mask-value=7\n"
        "  box mask-alpha\n"
        "} }\n";
    Name scn = open_kim(c, e, "t/mk.kim", good, "main");
    frames(e, 3);
    KV_CHECK(c, krome_ready(e, scn));
    KV_CHECK(c, has_error(e, "t/mk.kim:3: mask-value= is a share of a mask, and no node above this one has mask="));
    KV_CHECK(c, has_error(e, "t/mk.kim:4: mask-alpha is an image's own alpha, and this is not an image"));
    engine_shutdown(e);
}

// Screens that share a window (KR69): each pressed, dragged, hovered and wheeled where it draws.
void test_passthrough(TestCtx& c) {
    c.begin("krome placed: passthrough");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    KromeModule& s = *krome_state(e);
    krome_viewport(e, 300, 200, 1.0f);
    krome_clear_errors(e);
    Name a = open_kim(c, e, "t/pa.kim",
        "screen main { box dir=stack passthrough {\n"
        "  box x=10 y=10 w=80 h=60 scroll id=roll { box w=80 h=300 { hit id=one w=80 h=300 -> one } }\n"
        "} }\n", "main");
    Name b = open_kim(c, e, "t/pb.kim",
        "screen main { box dir=stack passthrough {\n"
        "  box x=150 y=10 w=100 h=100 passthrough dir=stack { hit id=two x=20 y=20 w=40 h=40 -> two }\n"
        "} }\n", "main");
    frames(e, 3);
    KV_CHECK(c, krome_ready(e, a) && krome_ready(e, b));
    u32 sa = krome_screen(s, a)->id, sb = krome_screen(s, b)->id;
    auto under = [&](f32 x, f32 y) { krome_pointer(s, x, y, false, 0.0f, false); return s.under; };
    auto is = [&](const KromeTarget& t, Name scn, const char* id) {
        KromeScreen* sc = krome_screen(s, scn);
        return t.screen == sc->id && t.node != KROME_NONE && sc->tree.nodes[t.node].id == name_intern(id);
    };
    // Each where it draws; neither anywhere else, b's clear box (over nothing) included.
    KV_CHECK(c, is(under(40, 40), a, "one"));       // under b, which is on top
    KV_CHECK(c, is(under(185, 45), b, "two"));
    KV_CHECK(c, !under(120, 150).screen);
    KV_CHECK(c, !under(155, 15).screen);
    // Pressed and dragged across the other: the press's own, to the release.
    krome_pointer(s, 40, 40, true, 0.0f, false);
    KV_CHECK(c, s.captured.screen == sa && is(s.captured, a, "one"));
    krome_pointer(s, 185, 45, true, 0.0f, false);
    KV_CHECK(c, is(s.captured, a, "one"));
    krome_pointer(s, 185, 45, false, 0.0f, false);
    krome_pointer(s, 185, 45, true, 0.0f, false);
    KV_CHECK(c, s.captured.screen == sb && is(s.captured, b, "two"));
    krome_pointer(s, 185, 45, false, 0.0f, false);
    // A press on neither captures nothing.
    krome_pointer(s, 120, 150, true, 0.0f, false);
    KV_CHECK(c, !s.captured.screen);
    krome_pointer(s, 120, 150, false, 0.0f, false);
    // The wheel over a's, with b on top.
    under(40, 40);
    krome_pointer(s, 40, 40, false, -1.0f, false);
    frames(e, 2);
    f32 rolled = rect_of(e, a, "one").y;
    KV_CHECK(c, rolled < 10.0f);
    // A modal over b, its root passthrough, hides what is under it all the same.
    KimErrors errs;
    Array<u8> k{};
    const char* modal = "screen m { box dir=stack passthrough { box id=mod x=200 y=150 w=40 h=20 } }\n";
    KV_CHECK(c, kim_compile(modal, strlen(modal), "t/pm.kim", k, errs) && errs.count == 0);
    krome_provide(e, "t/pm.kimb", k.data, k.len);
    k.free();
    const char* lua = "return { on = { go = function() open_overlay(kim('t/pm.kimb', 'm'), { modal = true }) end },\n"
                      "  root = box { dir = 'stack', passthrough = true, hit { id = 'go', event = 'go', x = 260, y = 150, w = 30, h = 30 } } }";
    krome_provide(e, "t/pl.lua", lua, strlen(lua));
    Name l = krome_open(e, "t/pl.lua");
    for (u32 i = 0; i < 100 && !krome_ready(e, l); ++i) frames(e, 1);
    frames(e, 3);
    KV_CHECK(c, krome_ready(e, l) && is(under(275, 165), l, "go") && is(under(185, 45), b, "two"));
    krome_pointer(s, 275, 165, true, 0.0f, false);
    krome_pointer(s, 275, 165, false, 0.0f, false);
    frames(e, 3);
    KV_CHECK(c, krome_screen(s, l)->overlays.len == 1);
    KromeTarget m = under(185, 45);
    KV_CHECK(c, m.screen == krome_screen(s, l)->id && m.overlay && m.node == KROME_NONE);
    krome_close(e, l);
    krome_close(e, b);
    krome_close(e, a);
    frames(e, 2);
    // What could never be pressed.
    Name bad = open_kim(c, e, "t/pe.kim",
        "screen main { box dir=stack {\n"
        "  box passthrough -> no\n"
        "  box passthrough scroll\n"
        "  hit passthrough\n"
        "} }\n", "main");
    frames(e, 3);
    KV_CHECK(c, krome_ready(e, bad));
    KV_CHECK(c, has_error(e, "t/pe.kim:2: passthrough lets the pointer through, and its event needs a press"));
    KV_CHECK(c, has_error(e, "t/pe.kim:3: passthrough lets the pointer through, and what scrolls takes the wheel"));
    KV_CHECK(c, has_error(e, "t/pe.kim:4: passthrough lets the pointer through, and a hit is pressed"));
    engine_shutdown(e);
}

// What a press may hold the pointer in its window for (KR73): what has a drag, or says so.
void test_holds(TestCtx& c) {
    c.begin("krome placed: what holds the pointer");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    KromeModule& s = *krome_state(e);
    krome_viewport(e, 300, 200, 1.0f);
    krome_clear_errors(e);
    static const KromeBehaviourDesc drags = {.drag = [](KromeWidget&, f32, f32) {}};
    static const KromeBehaviourDesc still = {.press = [](KromeWidget&, f32, f32, u32) {}};
    KV_CHECK(c, krome_behaviour(e, "t-drags", drags) && krome_behaviour(e, "t-still", still));
    Name scn = open_kim(c, e, "t/ho.kim",
        "screen main { box dir=stack {\n"
        "  hit x=0 y=0 w=20 h=20 -> a\n"
        "  hit x=20 y=0 w=20 h=20 hold -> a\n"
        "  hit x=40 y=0 w=20 h=20 behave=t-drags\n"
        "  hit x=60 y=0 w=20 h=20 behave=t-still\n"
        "  hit x=80 y=0 w=20 h=20 behave=t-drags nohold\n"
        "  edit x=100 y=0 w=60 h=20 id=ed\n"
        "  box x=0 y=40 w=60 h=40 scroll { box w=60 h=300 }\n"
        "  hit x=160 y=0 w=20 h=20 disabled hold -> a\n"
        "} }\n", "main");
    frames(e, 3);
    KV_CHECK(c, krome_ready(e, scn));
    auto holds = [&](f32 x, f32 y) {
        krome_pointer(s, x, y, false, 0.0f, false);
        krome_pointer(s, x, y, true, 0.0f, false);
        bool h = s.holds;
        krome_pointer(s, x, y, false, 0.0f, false);
        return h;
    };
    KV_CHECK(c, !holds(10, 10));
    KV_CHECK(c, holds(30, 10));
    KV_CHECK(c, holds(50, 10));
    KV_CHECK(c, !holds(70, 10));
    KV_CHECK(c, !holds(90, 10));
    KV_CHECK(c, holds(120, 10));
    KV_CHECK(c, !holds(170, 10)); // disabled: nothing is pressed
    KV_CHECK(c, !holds(250, 150));
    KV_CHECK(c, holds(57, 45) && !holds(20, 60)); // the scroll's bar, and its content
    engine_shutdown(e);
}

// A look inside a mask (KR33): the box's mask words, with a renderer to hold the mask.
void test_mask_looks(TestCtx& c) {
    c.begin("krome placed: looks in masks");
    const ModuleDesc* const list[] = {&platform_module, &platform_hid_module, &asset_module, &renderer_cpu_module, &krome_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    RendererDesc rd;
    rd.backend = RendererBackend::Cpu;
    rd.width = 64;
    rd.height = 32;
    Renderer* r = renderer_create(e, rd);
    KV_CHECK(c, r != nullptr);
    KromeModule& s = *krome_state(e);
    const u8 map[8] = {255, 0, 0, 255, 0, 255, 0, 255};
    provide_png(e, "t/m2.png", map, 2, 1);
    krome_provide(e, "t/pal.png", k_png_pal4, sizeof k_png_pal4);
    KromeNode n;
    n.mask_match = KromeMaskMatch::Color;
    n.mask_key = 0x00FF00u;
    UiBox b;
    b.gain[0] = b.gain[1] = b.gain[2] = 1.2f;
    rect2 mr{10, 20, 40, 20};
    // A colour: the texture made once, the key whole, the rect the mask's.
    krome_confine(s, r, name_intern("t/m2.png"), mr, n, b);
    KV_CHECK(c, b.mask != 0 && b.mask_key == 0x00FF00u && !b.mask_red && b.mask_rect.x == 10.0f && b.mask_rect.w == 40.0f && b.gain[0] == 1.2f);
    u32 slot = b.mask;
    UiBox b2;
    b2.hue = 30.0f;
    krome_confine(s, r, name_intern("t/m2.png"), mr, n, b2);
    KV_CHECK(c, b2.mask == slot);
    // An index: the palette's indexes as a texture of their own, the red channel matched.
    n.mask_match = KromeMaskMatch::Index;
    n.mask_key = 5;
    UiBox b3;
    b3.gain[0] = 2.0f;
    krome_confine(s, r, name_intern("t/pal.png"), mr, n, b3);
    KV_CHECK(c, b3.mask != 0 && b3.mask != slot && b3.mask_red && b3.mask_key == 5);
    // No computed look: nothing to confine. A mask not in (or no renderer): no look at all.
    UiBox plain;
    krome_confine(s, r, name_intern("t/m2.png"), mr, n, plain);
    KV_CHECK(c, plain.mask == 0);
    UiBox early;
    early.gain[1] = 1.5f;
    krome_confine(s, nullptr, name_intern("t/m2.png"), mr, n, early);
    KV_CHECK(c, early.mask == 0 && early.gain[1] == 1.0f);
    // A node that is no share of a mask is left as it was.
    KromeNode free_node;
    UiBox own;
    own.gain[0] = 1.2f;
    krome_confine(s, r, name_intern("t/m2.png"), mr, free_node, own);
    KV_CHECK(c, own.mask == 0 && own.gain[0] == 1.2f);
    if (r) renderer_destroy(r);
    engine_shutdown(e);
}

// A program's pixels (engine slice 16, KR50): an image node naming /pixels/vis draws what the
// program gives, measures at its size, is laid out again when the size changes and repainted
// when only the pixels do; its own-alpha mask is taken from the kept pixels, again on a change.
void test_given_pixels(TestCtx& c) {
    c.begin("krome placed: a program's pixels");
    const ModuleDesc* const list[] = {&platform_module, &platform_hid_module, &asset_module, &renderer_cpu_module, &asset_render_module, &krome_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    RendererDesc rd;
    rd.backend = RendererBackend::Cpu;
    rd.width = 64;
    rd.height = 32;
    Renderer* r = renderer_create(e, rd);
    KV_CHECK(c, r != nullptr);
    KromeModule& s = *krome_state(e);
    krome_viewport(e, 200, 100, 1.0f);
    Name scn = open_kim(c, e, "t/px.kim", "screen main { box dir=row { image \"/pixels/vis\" id=vis mask-alpha } }\n", "main");
    frames(e, 4);
    KV_CHECK(c, krome_ready(e, scn));
    // Given: 10 x 4, the left half clear. Kept, for the mask.
    u8 px[20 * 6 * 4];
    auto paint = [&](u32 w, u32 h, u8 shade) {
        for (u32 y = 0; y < h; ++y)
            for (u32 x = 0; x < w; ++x) {
                u8* p = px + (y * w + x) * 4;
                p[0] = p[1] = p[2] = shade; p[3] = x < w / 2 ? 0 : 255;
            }
    };
    paint(10, 4, 100);
    AssetPixels a;
    a.width = 10; a.height = 4; a.rgba = px; a.keep = true;
    KV_CHECK(c, !asset_texture_set(e, "/pixels/vis", a).is_null());
    frames(e, 3);
    KV_CHECK(c, rect_is(rect_of(e, scn, "vis"), 0, 0, 10, 4));
    const KromeModule::Mask* m = krome_mask(s, name_intern("/pixels/vis"), true);
    KV_CHECK(c, m && m->w == 10 && m->px[0] == 0 && m->px[9] == 255);
    // The same size, new pixels: repainted, not laid out again.
    u64 paints = s.paints, layouts = s.layouts;
    paint(10, 4, 200);
    asset_texture_set(e, "/pixels/vis", a);
    frames(e, 2);
    KV_CHECK(c, s.paints > paints && s.layouts == layouts);
    // A new size: laid out again at it; the mask taken again from the new pixels.
    paint(20, 6, 50);
    a.width = 20; a.height = 6;
    asset_texture_set(e, "/pixels/vis", a);
    frames(e, 2);
    KV_CHECK(c, s.layouts > layouts && rect_is(rect_of(e, scn, "vis"), 0, 0, 20, 6));
    m = krome_mask(s, name_intern("/pixels/vis"), true);
    KV_CHECK(c, m && m->w == 20 && m->h == 6 && m->px[9] == 0 && m->px[10] == 255);
    // Dropped: drawn as nothing, repainted; the mask goes until it is given again.
    paints = s.paints;
    KV_CHECK(c, asset_texture_drop(e, "/pixels/vis"));
    frames(e, 2);
    KV_CHECK(c, s.paints > paints && !krome_mask(s, name_intern("/pixels/vis"), true));
    if (r) renderer_destroy(r);
    engine_shutdown(e);
}

template <u32 N> struct Nums { f32 v[N]; };

// The fills of the boxes a screen paints, in order: words[2] of each box record.
void fills_of(KromeModule& s, KromeScreen& sc, Array<u32>& out) {
    UiList l;
    l.init(mem_general());
    krome_paint_screen(s, sc, l);
    out.clear();
    for (u32 i = 0; i < l.count(); ++i) {
        const u32* w = l.words.data + l.offsets[i];
        if ((w[0] & 3u) == 0u && w[2]) out.push(w[2]);
    }
    l.free();
}

// Engine slice 16's three for Krome: a toggle's four looks (KR52), a strip at a pitch (KR55),
// and a behaviour's state reaching its parts, std's slider by its parts (KR56).
void test_slice16_looks(TestCtx& c) {
    c.begin("krome placed: four looks, a pitch, parts' states");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    KromeModule& s = *krome_state(e);
    krome_viewport(e, 400, 200, 1.0f);
    const char* text =
        "use \"krome/std\"\n"
        "screen main { box dir=col {\n"
        "  box id=tog selected w=20 h=20 bg=#111111 -> flip {\n"
        "    pressed { bg=#220000 }\n"
        "    selected { bg=#000033 }\n"
        "    selected pressed { bg=#004400 }\n"
        "    selected-hover { bg=#005500 }\n"
        "  }\n"
        "  box id=plain w=20 h=20 bg=#111111 -> flop {\n"
        "    pressed { bg=#220000 }\n"
        "    selected pressed { bg=#004400 }\n"
        "  }\n"
        "  image \"vol.png\" id=vol region=0,0,68,13 frames=28,15\n"
        "  image \"bal.png\" id=bal frames=4,9\n"
        "  box id=sl behave=slider @v 0..100 w=200 h=20 {\n"
        "    box dir=row w=fill middle part=run {\n"
        "      box part=lead w=0 h=1\n"
        "      box part=knob w=30 h=10 bg=#ff0000 { pressed { bg=#00ff00 } }\n"
        "    }\n"
        "  }\n"
        "} }\n";
    Name scn = open_kim(c, e, "t/s16.kim", text, "main");
    for (u32 i = 0; i < 400 && !krome_ready(e, scn); ++i) { frames(e, 1); time_sleep(0.001); }
    frames(e, 2);
    KV_CHECK(c, krome_ready(e, scn));
    if (!krome_ready(e, scn)) { engine_shutdown(e); return; }
    KromeScreen& sc = *krome_screen(s, scn);
    auto bg = [&](const char* id, KromeState st) {
        u32 n = krome_find(sc.tree, name_intern(id));
        color k = n == KROME_NONE ? color{} : sc.tree.resolve_look(n, st, nullptr).bg;
        return (u32)(k.r * 255 + 0.5f) << 16 | (u32)(k.g * 255 + 0.5f) << 8 | (u32)(k.b * 255 + 0.5f);
    };
    // KR52: selected and pressed at once, chosen over each alone; selected and hovered; selected alone.
    KV_CHECK(c, bg("tog", KromeState::Pressed) == 0x004400u && bg("tog", KromeState::Hover) == 0x005500u && bg("tog", KromeState::Base) == 0x000033u);
    // Not selected: the pair's look is not taken.
    KV_CHECK(c, bg("plain", KromeState::Pressed) == 0x220000u && bg("plain", KromeState::Base) == 0x111111u);

    // KR55: 28 frames 15 apart, each the region's 68 x 13; without a region, a frame is a pitch.
    u32 vol = krome_find(sc.tree, name_intern("vol"));
    KV_CHECK(c, rect_is(rect_of(e, scn, "vol"), 0, 40, 68, 13));
    KromeLook vl = sc.tree.resolve_look(vol, KromeState::Base, nullptr);
    rect2 src;
    KV_CHECK(c, krome_image_source(vl, 68, 420, false, 3, &src) && rect_is(src, 0, 45, 68, 13));
    KV_CHECK(c, krome_image_source(vl, 68, 420, false, 27, &src) && rect_is(src, 0, 405, 68, 13));
    KV_CHECK(c, !krome_image_source(vl, 68, 410, false, 0, &src)); // the last frame past the file's end
    KV_CHECK(c, rect_of(e, scn, "bal").h == 9.0f);
    KromeTree t;
    t.init(mem_general());
    u32 im = t.add(KromeType::Image);
    KV_CHECK(c, t.set(im, "region", KromeValue::nums(Nums<4>{{0, 0, 10, 20}}.v, 4)) == nullptr);
    KV_CHECK(c, t.set(im, "frames", KromeValue::nums(Nums<2>{{4, 15}}.v, 2)) == nullptr);
    KV_CHECK(c, !krome_image_source(t.resolve_look(im, KromeState::Base, nullptr), 10, 200, false, 0, &src)); // a pitch under the frame's 20: overlapping
    KV_CHECK(c, t.set(im, "frames", KromeValue::nums(Nums<2>{{4, 0}}.v, 2)) != nullptr && t.set(im, "frames", KromeValue::nums(Nums<4>{{4, 1, 2, 3}}.v, 4)) != nullptr);
    t.free();

    // KR56: the knob is a part; pressed while the slider is, its own pressed look drawn.
    u32 sl = krome_find(sc.tree, name_intern("sl"));
    KV_CHECK(c, sl != KROME_NONE);
    if (sl == KROME_NONE) { engine_shutdown(e); return; }
    u32 errors = krome_errors(e) ? krome_errors(e)->count : 0;
    Array<u32> before{}, during{}, after{};
    fills_of(s, sc, before);
    rect2 r = sc.tree.nodes[sl].rect;
    krome_pointer(s, r.x + 5, r.y + r.h / 2, false, 0.0f, false);
    krome_pointer(s, r.x + 5, r.y + r.h / 2, true, 0.0f, false);
    fills_of(s, sc, during); // painted while held: a frame here, with no window, would move the pointer away
    krome_pointer(s, r.x + 5, r.y + r.h / 2, false, 0.0f, false);
    frames(e, 1);
    fills_of(s, sc, after);
    bool changed = false, back = before.len == after.len;
    for (u32 i = 0; i < before.len && i < during.len; ++i) changed = changed || before[i] != during[i];
    for (u32 i = 0; back && i < before.len; ++i) back = before[i] == after[i];
    KV_CHECK(c, changed && back);
    // The knob's width from its part: 30. Pressed at its half-width from the left: the least;
    // at the right end: the most, the lead the run less the knob.
    KV_CHECK(c, atof(krome_model_text(e, scn, "v")) == 0.0);
    krome_pointer(s, r.x + r.w - 1, r.y + r.h / 2, false, 0.0f, false);
    krome_pointer(s, r.x + r.w - 1, r.y + r.h / 2, true, 0.0f, false);
    krome_pointer(s, r.x + r.w - 1, r.y + r.h / 2, false, 0.0f, false);
    frames(e, 2);
    KV_CHECK(c, atof(krome_model_text(e, scn, "v")) == 100.0);
    u32 run = krome_find_part(sc.tree, sl, name_intern("run")), lead = krome_find_part(sc.tree, sl, name_intern("lead"));
    KV_CHECK(c, run != KROME_NONE && lead != KROME_NONE && sc.tree.nodes[lead].rect.w > sc.tree.nodes[run].rect.w - 31 && sc.tree.nodes[lead].rect.w < sc.tree.nodes[run].rect.w - 29);
    // No track and no fill: no error for the parts it lacks.
    KV_CHECK(c, (krome_errors(e) ? krome_errors(e)->count : 0) == errors);
    before.free(); during.free(); after.free();
    engine_shutdown(e);
}

// std's dial (KR36): a strip whose frame follows the value, the pointer's angle setting it,
// the slider's keys.
void test_dial(TestCtx& c) {
    c.begin("krome placed: std's dial");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    KromeModule& s = *krome_state(e);
    krome_viewport(e, 300, 200, 1.0f);
    const char* text =
        "use \"krome/std\"\n"
        "screen main { box dir=col pad=10 {\n"
        "  dial @vol 0..100 id=d {\n"
        "    image \"knob32.png\" part=face frames=32 w=40 h=40\n"
        "  }\n"
        "} }\n";
    Name scn = open_kim(c, e, "t/dial.kim", text, "main");
    for (u32 i = 0; i < 400 && !krome_ready(e, scn); ++i) { frames(e, 1); time_sleep(0.001); }
    frames(e, 2);
    KV_CHECK(c, krome_ready(e, scn));
    KromeScreen& sc = *krome_screen(s, scn);
    u32 d = krome_find(sc.tree, name_intern("d"));
    KV_CHECK(c, d != KROME_NONE);
    if (d == KROME_NONE) { engine_shutdown(e); return; }
    u32 face = krome_find_part(sc.tree, d, name_intern("face"));
    KV_CHECK(c, face != KROME_NONE);
    const rect2 r = sc.tree.nodes[d].rect;
    f32 cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
    auto frame = [&] { return krome_still_frame(sc.tree.resolve_look(face, KromeState::Base, nullptr)); };
    auto press = [&](f32 x, f32 y) {
        krome_pointer(s, x, y, false, 0.0f, false);
        krome_pointer(s, x, y, true, 0.0f, false);
        krome_pointer(s, x, y, false, 0.0f, false);
        frames(e, 1);
        return atof(krome_model_text(e, scn, "vol"));
    };
    // Straight up is the middle; bottom left the least; bottom right the most; frames follow.
    KV_CHECK(c, press(cx, r.y + 1) == 50.0 && (frame() == 15 || frame() == 16));
    KV_CHECK(c, press(r.x + 1, r.y + r.h - 1) == 0.0 && frame() == 0);
    KV_CHECK(c, press(r.x + r.w - 1, r.y + r.h - 1) == 100.0 && frame() == 31);
    // A quarter turn right of up: 45 + 90 of 270.
    f64 right = press(r.x + r.w - 1, cy);
    KV_CHECK(c, right > 82.0 && right < 85.0);
    // The keys: Home, End, an arrow.
    krome_focus_take(s, sc, 0, d, true);
    KV_CHECK(c, krome_focus_key(s, Key::Home, 0) && atof(krome_model_text(e, scn, "vol")) == 0.0);
    KV_CHECK(c, krome_focus_key(s, Key::Right, 0) && atof(krome_model_text(e, scn, "vol")) == 1.0);
    // Bound: the model turns it.
    krome_set(e, scn, "vol", 75.0);
    frames(e, 2);
    KV_CHECK(c, frame() == 23);
    engine_shutdown(e);
}

// kromedemo's path slider (KR36), from the example's own files: a behaviour in Lua whose
// thumb follows a three-point curve, placed by fractions (KR30's edges), and std's keys.
void test_pathslider(TestCtx& c) {
    c.begin("krome placed: kromedemo's path slider");
    Engine e;
    KV_CHECK(c, engine_init(e, k_list));
    KromeModule& s = *krome_state(e);
    krome_viewport(e, 400, 300, 1.0f);
    char path[700];
    IoBytes kim{}, lua{};
    test_source_path(path, sizeof path, "examples/kromedemo/assets/skinkit.kim"); // module.lua's test_files
    KV_CHECK(c, io_read_file(path, &kim));
    test_source_path(path, sizeof path, "examples/kromedemo/assets/skinkit.lua");
    KV_CHECK(c, io_read_file(path, &lua));
    Array<u8> k{};
    KimErrors errs;
    KV_CHECK(c, kim.data && kim_compile((const char*)kim.data, kim.size, "kromedemo/skinkit.kim", k, errs) && errs.count == 0);
    krome_provide(e, "kromedemo/skinkit.kimb", k.data, k.len);
    if (lua.data) krome_provide(e, "kromedemo/skinkit.lua", lua.data, lua.size);
    k.free();
    kim.free();
    lua.free();
    krome_clear_errors(e);
    const char* text =
        "use \"krome/std\"\n"
        "use \"kromedemo/skinkit\"\n"
        "screen main { box dir=col pad=20 {\n"
        "  pathslider id=along @along 0..100 step=1\n"
        "} }\n";
    Name scn = open_kim(c, e, "t/ps.kim", text, "main");
    for (u32 i = 0; i < 400 && !krome_ready(e, scn); ++i) { frames(e, 1); time_sleep(0.001); }
    krome_set(e, scn, "along", 30.0);
    frames(e, 3);
    KV_CHECK(c, krome_ready(e, scn));
    KromeScreen& sc = *krome_screen(s, scn);
    u32 ps = krome_find(sc.tree, name_intern("along"));
    KV_CHECK(c, ps != KROME_NONE);
    if (ps == KROME_NONE) { engine_shutdown(e); return; }
    u32 thumb = krome_find_part(sc.tree, ps, name_intern("thumb"));
    const rect2 r = sc.tree.nodes[ps].rect;
    // The curve, as skinkit.lua has it: from (0.06, 0.85) bowed through (0.5, -0.55) to (0.94, 0.85).
    auto at = [&](f32 t, f32* x, f32* y) {
        f32 a = (1 - t) * (1 - t), b = 2 * (1 - t) * t, cc = t * t;
        *x = r.x + (a * 0.06f + b * 0.5f + cc * 0.94f) * r.w;
        *y = r.y + (a * 0.85f + b * -0.55f + cc * 0.85f) * r.h;
    };
    auto on_curve = [&](f32 t) {
        f32 x, y;
        at(t, &x, &y);
        const rect2& tr = sc.tree.nodes[thumb].rect;
        f32 cx = tr.x + tr.w * 0.5f, cy = tr.y + tr.h * 0.5f;
        bool ok = cx - x < 0.05f && x - cx < 0.05f && cy - y < 0.05f && y - cy < 0.05f;
        if (!ok) KV_ERROR("test", "thumb at (%g, %g), the curve at %g is (%g, %g)", cx, cy, t, x, y);
        return ok;
    };
    // Placed by fractions, so right whenever its update ran (at build, before layout, too).
    KV_CHECK(c, thumb != KROME_NONE && on_curve(0.3f));
    auto press = [&](f32 x, f32 y) {
        krome_pointer(s, x, y, false, 0.0f, false);
        krome_pointer(s, x, y, true, 0.0f, false);
        krome_pointer(s, x, y, false, 0.0f, false);
        frames(e, 1);
        return atof(krome_model_text(e, scn, "along"));
    };
    // A press at its middle: the curve's middle, the top of its bow. At its far right: the end.
    KV_CHECK(c, press(r.x + r.w * 0.5f, r.y + r.h * 0.5f) == 50.0 && on_curve(0.5f));
    KV_CHECK(c, press(r.x + r.w - 1, r.y + r.h - 1) == 100.0 && on_curve(1.0f));
    // A drag along it.
    {
        f32 x, y;
        at(0.25f, &x, &y);
        krome_pointer(s, r.x + r.w - 1, r.y + r.h - 1, true, 0.0f, false);
        krome_pointer(s, x, y, true, 0.0f, false);
        krome_pointer(s, x, y, false, 0.0f, false);
        frames(e, 1);
        f64 v = atof(krome_model_text(e, scn, "along"));
        KV_CHECK(c, v >= 24.0 && v <= 26.0);
    }
    // std's keys: Home, an arrow.
    krome_focus_take(s, sc, 0, ps, true);
    KV_CHECK(c, krome_focus_key(s, Key::End, 0) && atof(krome_model_text(e, scn, "along")) == 100.0);
    KV_CHECK(c, krome_focus_key(s, Key::Left, 0) && atof(krome_model_text(e, scn, "along")) == 99.0);
    frames(e, 1);
    KV_CHECK(c, on_curve(0.99f));

    // Krome slice 9: its points from its use (KR36a), and a dial with no face turning its own
    // frames (KR36c). The thumb's size is read from the part (KR36b): placed by it, it sits on
    // the use's curve.
    const char* given =
        "use \"krome/std\"\n"
        "use \"kromedemo/skinkit\"\n"
        "screen main { box dir=col pad=20 {\n"
        "  pathslider id=bent @bent 0..100 step=1 p0=\"0,1\" p1=\"0.5,0\" p2=\"1,1\"\n"
        "  image \"/assets/kromedemo/dial.png\" id=self behave=dial @turn 0..100 frames=32 w=48 h=48\n"
        "} }\n";
    Name g = open_kim(c, e, "t/ps2.kim", given, "main");
    for (u32 i = 0; i < 400 && !krome_ready(e, g); ++i) { frames(e, 1); time_sleep(0.001); }
    krome_set(e, g, "bent", 30.0);
    krome_set(e, g, "turn", 50.0);
    frames(e, 3);
    KV_CHECK(c, krome_ready(e, g));
    KromeScreen& gs = *krome_screen(s, g);
    u32 bent = krome_find(gs.tree, name_intern("bent"));
    u32 self = krome_find(gs.tree, name_intern("self"));
    KV_CHECK(c, bent != KROME_NONE && self != KROME_NONE);
    if (bent != KROME_NONE) {
        u32 bt = krome_find_part(gs.tree, bent, name_intern("thumb"));
        const rect2 br = gs.tree.nodes[bent].rect;
        f32 t = 0.3f, a = (1 - t) * (1 - t), b2 = 2 * (1 - t) * t, cc = t * t;
        f32 x = br.x + (a * 0.0f + b2 * 0.5f + cc * 1.0f) * br.w, y = br.y + (a * 1.0f + b2 * 0.0f + cc * 1.0f) * br.h;
        const rect2& tr = gs.tree.nodes[bt].rect;
        f32 cx = tr.x + tr.w * 0.5f, cy = tr.y + tr.h * 0.5f;
        KV_CHECK(c, bt != KROME_NONE && cx - x < 0.05f && x - cx < 0.05f && cy - y < 0.05f && y - cy < 0.05f);
        if (!(cx - x < 0.05f && x - cx < 0.05f && cy - y < 0.05f && y - cy < 0.05f)) KV_ERROR("test", "the given curve: thumb at (%g, %g), want (%g, %g)", cx, cy, x, y);
    }
    if (self != KROME_NONE) {
        const KromeLook lk = gs.tree.resolve_look(self, KromeState::Base, nullptr);
        KV_CHECK(c, lk.frame_at && lk.frame > 0.49f && lk.frame < 0.51f);
    }
    const KimErrors* er = krome_errors(e);
    KV_CHECK(c, !er || er->count == 0);
    if (er && er->count) { char line[300]; for (u32 i = 0; i < er->count; ++i) { er->format_one(i, line, sizeof line); KV_ERROR("test", "  %s", line); } }
    engine_shutdown(e);
}

} // namespace

void test_placed(TestCtx& c) {
    test_edges_kim(c);
    test_easing(c);
    test_timers(c);
    test_behaviour_timers(c);
    test_marquee_offsets(c);
    test_marquee(c);
    test_marquee_kim(c);
    test_masks(c);
    test_masks_kim(c);
    test_passthrough(c);
    test_holds(c);
    test_mask_looks(c);
    test_given_pixels(c);
    test_slice16_looks(c);
    test_dial(c);
    test_pathslider(c);
}
