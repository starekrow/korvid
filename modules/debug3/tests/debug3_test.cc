// A sim shape shows on every frame until the next tick's are in; a Frame shape on its frame
// alone; the shapes become the lines they should.
#include "korvid/debug3/debug3.h"
#include "korvid/debug3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"

namespace {

using namespace kv;

bool g_sim = true, g_frame = false;

void sim_draw(TickContext& ctx) {
    if (!g_sim) return;
    debug3_box(ctx, aabb3{point3{0, 0, 0}, point3{1, 1, 1}}, debug3_style(color_red(), 3.0f, Depth3::OnTop));
    debug3_axes(ctx, placement3_at(point3{0, 2, 0}), 0.5f);
}

void frame_draw(TickContext& ctx) {
    if (!g_frame) return;
    debug3_line(ctx, point3{}, point3{0, 5, 0});
    debug3_grid(ctx, point3{}, 1.0f, 4);
}

constinit const SystemDesc k_systems[] = {
    {.name = ".sim", .phase = Phase::Sim, .fn = sim_draw, .appends = "debug3.shapes"},
    {.name = ".frame", .phase = Phase::Frame, .fn = frame_draw, .appends = "debug3.shapes"},
};
[[maybe_unused]] KV_MODULE_DEFINE(k_t) = {.name = "t", .systems = k_systems}; // its test is a dev build's

} // namespace

void test_debug3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("debug3");
#if KV_DEV
    const ModuleDesc* const list[] = {&debug3_module, &k_t};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    engine_frame(e, e.clock.tick_dt);
    engine_frame_cycle(e, e.clock.tick_dt);
    const Array<DebugLine3>* l = debug3_lines(e);
    KV_CHECK(c, l->len == 15); // a box's twelve edges and three axes
    KV_CHECK(c, (*l)[0].width == 3.0f && (*l)[0].on_top == 1.0f && (*l)[0].color[0] == 1.0f);
    KV_CHECK(c, (*l)[12].color[0] > 0.9f && (*l)[13].color[1] > 0.9f && (*l)[14].color[2] > 0.9f); // x red, y green, z blue
    // A frame with no tick: the tick's shapes again.
    engine_frame_cycle(e, e.clock.tick_dt);
    KV_CHECK(c, l->len == 15);
    // The next tick draws nothing: they are gone once it is in.
    g_sim = false;
    engine_frame(e, e.clock.tick_dt);
    engine_frame_cycle(e, e.clock.tick_dt);
    KV_CHECK(c, l->len == 0);
    // From a Frame system: on that frame alone. A line and a grid of 4 (5 + 5 lines).
    g_frame = true;
    engine_frame_cycle(e, e.clock.tick_dt);
    KV_CHECK(c, l->len == 11 && (*l)[0].b[1] == 5.0f && (*l)[0].on_top == 0.0f);
    g_frame = false;
    engine_frame_cycle(e, e.clock.tick_dt);
    KV_CHECK(c, l->len == 0);
    // A collision shape by its core: a cube's hull is its twelve edges, a triangle its three.
    Array<DebugLine3> out;
    out.alloc = mem_general();
    point3 corners[8];
    for (u32 i = 0; i < 8; ++i) corners[i] = point3{i & 1 ? 1.0f : -1.0f, i & 2 ? 1.0f : -1.0f, i & 4 ? 1.0f : -1.0f};
    Hull3Storage cube;
    KV_CHECK(c, hull3_build(corners, 8, &cube));
    hull3 view = hull3_of(cube);
    debug3_convex(out, convex3_of(&view, point3{0, 2, 0}));
    KV_CHECK(c, out.len == 12 && out[0].a[1] >= 1.0f);
    debug3_convex(out, convex3_of(triangle3{point3{0, 0, 0}, point3{1, 0, 0}, point3{0, 1, 0}}));
    KV_CHECK(c, out.len == 15);
    out.free();
    engine_shutdown(e);
#endif
}
