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
#include "korvid/platform_hid/values.h"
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

    // The ray under a pixel: the middle is the way the camera looks; a corner of a 90 degree
    // view is 45 degrees up and aspect times that across; a point of the world comes back
    // under the pixel it was drawn at; an orthographic view's rays are parallel, from the
    // near plane.
    View3 view;
    view.position = point3{3, 2, 5};
    view.rotation = quat_look_rotation(vec3{-1, -0.5f, -2});
    view.fov_y = KV_PI * 0.5f;
    vec3 ahead = rotate(view.rotation, vec3{0, 0, -1}), up = rotate(view.rotation, vec3{0, 1, 0}), right = rotate(view.rotation, vec3{1, 0, 0});
    ray3 mid = camera3_ray(view, 640, 360, 1280, 720);
    KV_CHECK(c, mid.origin == view.position && nearly(mid.dir, ahead, 1e-4f));
    ray3 corner = camera3_ray(view, 0, 0, 1280, 720); // the top left
    KV_CHECK(c, nearly(corner.dir, normalize(ahead + up - right * (1280.0f / 720.0f)), 1e-4f));
    point3 thing = view.position + ahead * 12.0f + up * 3.0f + right * 5.0f;
    vec4 clip = view3_projection(view, 1280.0f / 720.0f) * view3_view(view) * vec4_of(thing);
    f32 px = (clip.x / clip.w * 0.5f + 0.5f) * 1280.0f, py = (clip.y / clip.w * 0.5f + 0.5f) * 720.0f;
    ray3 at = camera3_ray(view, px, py, 1280, 720);
    KV_CHECK(c, nearly(at.dir, normalize(thing - view.position), 1e-4f) && nearly(length(at.dir), 1.0f, 1e-5f));
    view.projection = Projection3::Orthographic;
    view.height = 10.0f;
    view.near_z = 0.5f;
    view.far_z = 100.0f;
    ray3 o1 = camera3_ray(view, 640, 360, 1280, 720), o2 = camera3_ray(view, 640, 0, 1280, 720);
    KV_CHECK(c, nearly(o1.dir, ahead, 1e-4f) && nearly(o2.dir, ahead, 1e-4f));
    KV_CHECK(c, nearly(o1.origin, view.position + ahead * 0.5f, 1e-3f) && nearly(o2.origin, view.position + ahead * 0.5f + up * 5.0f, 1e-3f));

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
    // The pointer. With no window it is over nothing. It is an input value, so what a replay
    // overrides it with is what the sim reads next tick, in place of the devices'.
    KV_CHECK(c, engine_resource_id(e, "camera3.pointer") != 0);
    const Pointer3* ptr = camera3_pointer(e);
    engine_frame(e, e.clock.tick_dt);
    KV_CHECK(c, ptr->over == 0.0f);
    const f32 recorded[7] = {1, 2, 3, 0, -1, 0, 1};
    input_value_override(e, "camera3.pointer", recorded, 7);
    engine_frame(e, e.clock.tick_dt);
    KV_CHECK(c, ptr->over == 1.0f && ptr->ray.origin == (point3{1, 2, 3}) && ptr->ray.dir == (vec3{0, -1, 0}));
    engine_frame(e, e.clock.tick_dt); // the override was for one tick: the devices' again, the ray the last that was
    KV_CHECK(c, ptr->over == 0.0f && ptr->ray.origin == (point3{1, 2, 3}));
    engine_shutdown(e);
}
