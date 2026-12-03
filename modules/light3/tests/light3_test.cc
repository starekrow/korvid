// The extract sends what changed and nothing else, with a Tick a tick: a new light, a move, a
// turn (nothing), a change of settings, a teleport as a snap, a frame of several ticks caught
// up, a remove.
#include "korvid/light3/module.h"
#include "korvid/math/math3.h"
#include "korvid/scene3/module.h"
#include "korvid/scene/module.h"
#include "korvid/sprite/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"

namespace {

using namespace kv;

constinit const KTableDesc k_ktables[] = {{.name = ".lamp", .components = "Transform3, Light3", .capacity = 64}};
KV_MODULE_DEFINE(k_t) = {.name = "t", .ktables = k_ktables};

} // namespace

void test_light3_extract(kv::TestCtx& c) {
    using namespace kv;
    c.begin("light3 extract");
    const ModuleDesc* const list[] = {&sprite_module, &scene_module, &scene3_module, &light3_module, &k_t};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KTable* lamps = engine_ktable(e, "t.lamp");
    auto run_tick = [&]() { engine_frame(e, e.clock.tick_dt); };
    auto frame = [&]() { engine_frame_cycle(e, e.clock.tick_dt); return light3_deltas(e); };
    auto count = [](const Array<Light3Delta>* d, Light3DeltaKind k) { u32 n = 0; for (const Light3Delta& x : *d) n += x.kind == k; return n; };

    Handle a = lamps->spawn(transform3_at(point3{1, 2, 0}), light3_of(color_rgba(1, 0.5f, 0.2f), 8.0f, 5.0f));
    Handle b = lamps->spawn(transform3_at(point3{-1, 2, 0}), light3_of(color_white(), 3.0f));
    run_tick();
    const Array<Light3Delta>* d = frame();
    KV_CHECK(c, count(d, Light3DeltaKind::Tick) == 1 && count(d, Light3DeltaKind::Set) == 2);
    KV_CHECK(c, (*d)[1].state.candela == 8.0f && (*d)[1].state.range == 5.0f && (*d)[1].state.position == (point3{1, 2, 0}));

    // Nothing moved: a Tick alone; no tick: nothing. A turn is no change.
    run_tick();
    lamps->get<Transform3>(a)->rotation = quat_axis_angle(vec3_y(), 1.0f);
    d = frame();
    KV_CHECK(c, d->len == 1 && (*d)[0].kind == Light3DeltaKind::Tick);
    d = frame();
    KV_CHECK(c, d->len == 0);

    // A move: one Set, not a snap. A change of intensity: a Set though it did not move.
    run_tick();
    lamps->get<Transform3>(a)->position = point3{1, 3, 0};
    lamps->get<Light3>(b)->candela = 4.0f;
    d = frame();
    KV_CHECK(c, count(d, Light3DeltaKind::Set) == 2 && !(*d)[1].state.snap && !(*d)[2].state.snap);

    // A teleport: the previous copy written too.
    run_tick();
    *lamps->get<Transform3>(b) = transform3_at(point3{40, 2, 0});
    *lamps->prev<Transform3>(b) = transform3_at(point3{40, 2, 0});
    d = frame();
    KV_CHECK(c, count(d, Light3DeltaKind::Set) == 1 && (*d)[1].state.snap);

    // Two ticks in one frame: where it was as the last began (a snap), the Tick, then now.
    run_tick();
    lamps->get<Transform3>(a)->position = point3{2, 3, 0};
    run_tick();
    lamps->get<Transform3>(a)->position = point3{3, 3, 0};
    d = frame();
    KV_CHECK(c, d->len == 3 && (*d)[0].state.snap && (*d)[0].state.position.x == 2.0f && (*d)[1].kind == Light3DeltaKind::Tick &&
                    (*d)[2].state.position.x == 3.0f);

    // Destroyed: a Remove.
    lamps->destroy(b);
    run_tick();
    d = frame();
    KV_CHECK(c, count(d, Light3DeltaKind::Remove) == 1);
    engine_shutdown(e);
}
