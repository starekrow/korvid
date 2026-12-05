// The extract sends a billboard's quad as an instance: its size in its scale, its sprite's uv
// and tint, its facing and pivot; no Tick of its own (mesh3's is before it); nothing when
// nothing changed; a Set when its sprite's uv changes (an anim clip's frame); a Remove when gone.
#include "korvid/billboard3/module.h"
#include "korvid/mesh3/module.h"
#include "korvid/scene3/module.h"
#include "korvid/scene/module.h"
#include "korvid/sprite/module.h"
#include "korvid/sprite/sprite.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"

namespace {

using namespace kv;

constinit const KTableDesc k_ktables[] = {{.name = ".tree", .components = "Transform3, Sprite, Billboard3", .capacity = 64}};
KV_MODULE_DEFINE(k_t) = {.name = "t", .ktables = k_ktables};

} // namespace

void test_billboard3_extract(kv::TestCtx& c) {
    using namespace kv;
    c.begin("billboard3 extract");
    const ModuleDesc* const list[] = {&sprite_module, &scene_module, &scene3_module, &mesh3_module, &billboard3_module, &k_t};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KTable* trees = engine_ktable(e, "t.tree");
    auto run_tick = [&]() { engine_frame(e, e.clock.tick_dt); };
    auto frame = [&]() { engine_frame_cycle(e, e.clock.tick_dt); return billboard3_deltas(e); };
    auto count = [](const Array<Mesh3Delta>* d, Mesh3DeltaKind k) { u32 n = 0; for (const Mesh3Delta& x : *d) n += x.kind == k; return n; };

    Sprite sp;
    sp.size = vec2{2.0f, 4.0f};
    sp.uv = rect2{0.25f, 0.5f, 0.25f, 0.5f};
    sp.tint = color{1.0f, 0.5f, 0.25f, 1.0f};
    Billboard3 tree;
    tree.facing = Billboard3Facing::Axis;
    tree.pivot = vec2{0.5f, 0.0f};
    Handle a = trees->spawn(transform3_at(point3{1, 0, 0}, quat{}, vec3{2, 1, 1}), sp, tree);
    run_tick();
    const Array<Mesh3Delta>* d = frame();
    KV_CHECK(c, count(d, Mesh3DeltaKind::Tick) == 0 && count(d, Mesh3DeltaKind::Set) == 1);
    const RenderMesh3State& st = (*d)[0].state;
    KV_CHECK(c, (*d)[0].entity == a && st.facing == Billboard3Facing::Axis && st.placement.scale.x == 4.0f && st.placement.scale.y == 4.0f);
    KV_CHECK(c, st.uv[0] == 0.25f && st.uv[3] == 0.5f && st.tint.g == 0.5f && st.pivot[1] == 0.0f);

    // Nothing changed: nothing sent.
    run_tick();
    d = frame();
    KV_CHECK(c, d->len == 0);

    // Its sprite's uv moves, as an anim clip's frame does: a Set though it did not move.
    run_tick();
    trees->get<Sprite>(a)->uv.x = 0.5f;
    d = frame();
    KV_CHECK(c, count(d, Mesh3DeltaKind::Set) == 1 && (*d)[0].state.uv[0] == 0.5f);

    // Gone: a Remove.
    run_tick();
    trees->destroy(a);
    d = frame();
    KV_CHECK(c, count(d, Mesh3DeltaKind::Remove) == 1);
    engine_shutdown(e);
}
