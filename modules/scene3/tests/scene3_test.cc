// The 3D hierarchy: a child follows its parent through position, rotation and scale; a
// grandchild in a ktable declared before its parent's composes after it; the previous
// copy holds last tick's placement; a parent with only a Transform2 is an orphan; orphans
// are destroyed or detached by policy; a cycle is skipped; a paused tick composes too.
#include "korvid/scene3/module.h"
#include "korvid/scene/module.h"
#include "korvid/sprite/module.h"
#include "korvid/sprite/transform2.h"
#include "korvid/sprite/world.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"

namespace {

using namespace kv;

constinit const KTableDesc k_ktables[] = {
    {.name = ".grandchild", .components = "Transform3, Local3, Parent", .capacity = 64},
    {.name = ".child",      .components = "Transform3, Local3, Parent", .capacity = 64},
    {.name = ".root",       .components = "Transform3", .capacity = 64},
};
KV_MODULE_DEFINE(k_s) = {.name = "s", .ktables = k_ktables};

} // namespace

void test_scene3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("scene3");

    const ModuleDesc* const list[] = {&sprite_module, &scene_module, &scene3_module, &k_s};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KTable* roots    = engine_ktable(e, "s.root");
    KTable* children = engine_ktable(e, "s.child");
    KTable* grand    = engine_ktable(e, "s.grandchild");
    u64 tick = 0;
    auto run = [&](bool paused = false) { e.phases.run_tick(e, e.events, 1.0 / 60.0, paused ? tick : tick++, paused); };

    // A child 2 along +x from a root at (10, 0, 0): world (12, 0, 0) after a tick.
    Handle root  = roots->spawn(transform3_at(point3{10, 0, 0}));
    Handle child = children->spawn(Transform3{}, local3_at(point3{2, 0, 0}), Parent{root});
    run();
    const Transform3* ct = children->get<Transform3>(child);
    KV_CHECK(c, nearly(ct->position, point3{12, 0, 0}) && nearly(ct->rotation, quat{}) && nearly(ct->scale, vec3_one()));
    KV_CHECK(c, scene3_stats(e)->composed == 1 && scene3_stats(e)->max_depth == 1);

    // Turn the root a quarter about +y and double it: +x goes to -z, 4 away; the previous
    // copy is where the child was.
    quat q = quat_axis_angle(vec3_y(), KV_PI * 0.5f);
    *roots->get<Transform3>(root) = transform3_at(point3{10, 0, 0}, q, vec3{2, 2, 2});
    run();
    KV_CHECK(c, nearly(ct->position, point3{10, 0, -4}) && nearly(ct->rotation, q) && nearly(ct->scale, vec3{2, 2, 2}));
    KV_CHECK(c, nearly(children->prev<Transform3>(child)->position, point3{12, 0, 0}));

    // A grandchild in the ktable declared first, 1 up and 1 along the child's +x.
    Handle gc = grand->spawn(Transform3{}, local3_at(point3{1, 1, 0}), Parent{child});
    run();
    KV_CHECK(c, nearly(grand->get<Transform3>(gc)->position, point3{10, 2, -6}));
    KV_CHECK(c, scene3_stats(e)->composed == 2 && scene3_stats(e)->max_depth == 2);

    // Attach and detach.
    Handle other = roots->spawn(transform3_at(point3{0, 5, 0}));
    KV_CHECK(c, scene3_attach(*grand, gc, other, local3_at(point3{1, 0, 0})));
    run();
    KV_CHECK(c, nearly(grand->get<Transform3>(gc)->position, point3{1, 5, 0}));
    KV_CHECK(c, scene3_detach(*grand, gc));
    roots->get<Transform3>(other)->position = point3{50, 50, 50};
    run();
    KV_CHECK(c, nearly(grand->get<Transform3>(gc)->position, point3{1, 5, 0}));
    KV_CHECK(c, !scene3_attach(*roots, root, other, Local3{}));

    // A parent with only a Transform2 (a sprite): an orphan, detached by its policy.
    Handle flat = sprite_world(e)->create(transform2_at(point2{0, 0}), Sprite{});
    KV_CHECK(c, scene3_attach(*grand, gc, flat, Local3{}, OrphanPolicy::Detach));
    run();
    KV_CHECK(c, grand->valid(gc) && grand->get<Parent>(gc)->parent.is_null() && scene3_stats(e)->orphaned == 1);

    // A paused tick composes.
    roots->get<Transform3>(root)->position = point3{0, 0, 0};
    run(true);
    KV_CHECK(c, nearly(ct->position, point3{0, 0, -4}));

    // A cycle: two children of each other are skipped.
    Handle a = children->spawn(Transform3{}, local3_at(point3{1, 0, 0}), Parent{});
    Handle b = children->spawn(Transform3{}, local3_at(point3{1, 0, 0}), Parent{a});
    children->get<Parent>(a)->parent = b;
    run();
    KV_CHECK(c, scene3_stats(e)->cycles == 2);
    children->get<Parent>(a)->parent = Handle{};

    // The root dies: the child (policy Destroy) is gone at the tick's end.
    roots->destroy(root);
    run();
    KV_CHECK(c, !children->valid(child));

    engine_shutdown(e);
}
