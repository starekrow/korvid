// The orbit looks at its target from where it says; following lands on the followed
// entity's placement interpolated at alpha, plus the offset in the world's axes or its own.
#include "korvid/camera3/module.h"
#include "korvid/math/math3.h"
#include "korvid/scene3/module.h"
#include "korvid/scene/module.h"
#include "korvid/sprite/module.h"
#include "korvid/core/engine.h"
#include "korvid/platform/module.h"
#include "korvid/platform_hid/module.h"
#include "korvid/core/test.h"

namespace {
using namespace kv;
constinit const KTableDesc k_ktables[] = {{.name = ".thing", .components = "Transform3", .capacity = 8}};
KV_MODULE_DEFINE(k_t) = {.name = "t", .ktables = k_ktables};
} // namespace

void test_camera3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("camera3");
    // Orbit: 10 from the target, raised 45 degrees, looking at it.
    Placement3 o = camera3_orbit(point3{1, 0, 2}, 0.0f, KV_PI * 0.25f, 10.0f);
    KV_CHECK(c, nearly(distance(o.position, point3{1, 0, 2}), 10.0f, 1e-4f));
    KV_CHECK(c, nearly(o.position.y, 10.0f * sqrt(0.5f), 1e-4f) && o.position.z > 2.0f);
    vec3 fwd = rotate(o.rotation, vec3{0, 0, -1});
    KV_CHECK(c, nearly(fwd, normalize(point3{1, 0, 2} - o.position), 1e-5f));
    Placement3 side = camera3_orbit(point3{}, KV_PI * 0.5f, 0.0f, 5.0f); // a quarter turn: from +x
    KV_CHECK(c, nearly(side.position, point3{5, 0, 0}, 1e-4f));

    const ModuleDesc* const list[] = {&platform_module, &platform_hid_module, &sprite_module, &scene_module, &scene3_module, &camera3_module, &k_t};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KTable* things = engine_ktable(e, "t.thing");
    Handle h = things->spawn(transform3_at(point3{0, 0, 0}, quat_axis_angle(vec3_y(), KV_PI * 0.5f)));
    engine_frame(e, e.clock.tick_dt);
    things->get<Transform3>(h)->position = point3{4, 0, 0};
    Camera3 cam;
    cam.follow = h;
    cam.offset = camera3_orbit(point3{}, 0.0f, 0.6f, 8.0f);
    View3 v = camera3_resolve(e, cam, 0.25f); // a quarter of the way from 0 to 4
    KV_CHECK(c, nearly(v.position, point3{1, 0, 0} + as_vec(cam.offset.position), 1e-4f) && nearly(v.rotation, cam.offset.rotation));
    cam.offset_in_world = false; // turned with the entity, a quarter turn about +y
    v = camera3_resolve(e, cam, 1.0f);
    KV_CHECK(c, nearly(v.position, point3{4, 0, 0} + rotate(quat_axis_angle(vec3_y(), KV_PI * 0.5f), as_vec(cam.offset.position)), 1e-4f));
    cam.follow = Handle{};
    cam.placement = placement3_at(point3{7, 7, 7});
    KV_CHECK(c, camera3_resolve(e, cam, 0.5f).position == (point3{7, 7, 7}));
    KV_CHECK(c, camera3_camera(e) && !camera3_free(e));
    engine_shutdown(e);
}
