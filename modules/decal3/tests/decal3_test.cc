// The module: a row's decal and a blob shadow each frame; spawned decals under the cap, the oldest
// out, those with a life gone after it; off draws and spawns nothing. A blob shadow's box: under
// the row, a little above it, round, a multiply that fades with height.
#include <math.h>
#include "korvid/decal3/module.h"
#include "korvid/scene3/module.h"
#include "korvid/scene/module.h"
#include "korvid/sprite/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"

namespace {

using namespace kv;

constinit const KTableDesc k_ktables[] = {{.name = ".marks", .components = "Transform3, Decal3", .capacity = 8},
                                          {.name = ".bodies", .components = "Transform3, BlobShadow3", .capacity = 8}};
KV_MODULE_DEFINE(k_t) = {.name = "t", .ktables = k_ktables};

} // namespace

void test_decal3_module(kv::TestCtx& c) {
    using namespace kv;
    c.begin("decal3 module");
    const ModuleDesc* const list[] = {&sprite_module, &scene_module, &scene3_module, &decal3_module, &k_t};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KTable* marks = engine_ktable(e, "t.marks");
    KTable* bodies = engine_ktable(e, "t.bodies");
    if (!marks || !bodies) return;
    auto frame = [&]() { engine_frame_cycle(e, 1.0 / 60.0); };
    Decal3 d;
    d.blend = DecalBlend3::Multiply;
    Handle m = marks->spawn(transform3_at(point3{1, 0, 0}), d);
    Handle b = bodies->spawn(transform3_at(point3{0, 1, 0}), BlobShadow3{});
    frame();
    KV_CHECK(c, decal3_drawn(e) == 2);
    // Spawned: the cap holds; a life ends.
    decal3_set_cap(e, 3);
    for (u32 k = 0; k < 5; ++k) decal3_spawn(e, d, placement3_at(point3{(f32)k, 0, 0}));
    KV_CHECK(c, decal3_spawned(e) == 3);
    decal3_spawn(e, d, placement3_at(point3{9, 0, 0}), 0.5f); // pushes one more out
    KV_CHECK(c, decal3_spawned(e) == 3);
    frame();
    KV_CHECK(c, decal3_drawn(e) == 5);
    for (u32 k = 0; k < 40; ++k) frame();
    KV_CHECK(c, decal3_spawned(e) == 2 && decal3_drawn(e) == 4);
    decal3_set_cap(e, 1);
    KV_CHECK(c, decal3_spawned(e) == 1);
    // Off: nothing drawn, nothing spawned.
    decal3_enable(e, false);
    decal3_spawn(e, d, placement3_at(point3{0, 0, 0}));
    frame();
    KV_CHECK(c, decal3_drawn(e) == 0 && decal3_spawned(e) == 0);
    decal3_enable(e, true);
    frame();
    KV_CHECK(c, decal3_drawn(e) == 2);
    marks->destroy(m);
    bodies->destroy(b);
    frame();
    KV_CHECK(c, decal3_drawn(e) == 0);
    engine_shutdown(e);
}

void test_decal3_blob(kv::TestCtx& c) {
    using namespace kv;
    c.begin("decal3 blob shadow");
    BlobShadow3 b;
    b.radius = 0.4f;
    b.strength = 0.5f;
    b.height = 1.9f;
    RenderDecal3 d = decal3_blob(b, point3{2, 3, 4});
    f32 top = d.placement.position.y + d.placement.scale.y * 0.5f, bottom = d.placement.position.y - d.placement.scale.y * 0.5f;
    KV_CHECK(c, fabsf(top - 3.1f) < 1e-5f && fabsf(bottom - 1.1f) < 1e-5f);
    KV_CHECK(c, fabsf(d.placement.scale.x - 0.8f) < 1e-6f && fabsf(d.placement.scale.z - 0.8f) < 1e-6f);
    KV_CHECK(c, d.blend == DecalBlend3::Multiply && d.round && d.height_fade && !d.lit && d.color.a == 0.5f && d.color.r == 0.0f);
}
