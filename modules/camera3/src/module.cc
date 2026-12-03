// The 3D camera (korvid/camera3/camera3.h, module.h).
#include "korvid/camera3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/profile.h"
#include "korvid/math/math3.h"
#include "korvid/platform_hid/input.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene3/transform3.h"

namespace kv {

namespace {

// The free camera's own state: a position, a heading and a tilt, a speed. Render rate only.
struct FreeCamera {
    bool   on = false;
    bool   f8_was = false;
    point3 position;
    f32    yaw = 0.0f, pitch = 0.0f;
    f32    speed = 8.0f;           // meters a second, before Shift
    f32    wheel_seen = 0.0f;      // the raw wheel already used this tick
    f32    mouse_x = 0.0f, mouse_y = 0.0f;
    bool   dragging = false;
};

struct Camera3State {
    Camera3    camera;
    FreeCamera free;
    View3      last;  // the view the last frame drew, where the free camera starts
    Debug3View debug = Debug3View::None; // F7's, over the camera's
    bool       f7_was = false;
};

View3 view_of(const Camera3& c, const Placement3& p) {
    View3 v;
    v.position = p.position;
    v.rotation = p.rotation;
    v.projection = c.projection;
    v.fov_y = c.fov_y;
    v.height = c.height;
    v.near_z = c.near_z;
    v.far_z = c.far_z;
    v.layer = c.layer;
    v.clear = c.clear;
    v.clear_color = c.clear_color;
    v.exposure = c.exposure;
    v.tonemap = c.tonemap;
    v.view_mask = c.view_mask;
    v.samples = c.samples;
    v.env = c.env;
    v.debug = c.debug;
    return v;
}

#if KV_DEV
// F8 toggles; right-drag turns; W A S D Q E move along the view; Shift is four times as fast;
// the wheel changes the speed by a fifth a notch. From the raw input: at render rate, and
// never what the sim samples.
void fly(FreeCamera& fc, const Input& in, f32 dt, View3& v) {
    const InputState& s = in.raw;
    bool f8 = s.down(Key::F8);
    bool toggled = f8 && !fc.f8_was;
    fc.f8_was = f8;
    if (toggled) {
        fc.on = !fc.on;
        if (fc.on) { // start where the view is
            fc.position = v.position;
            euler3 e = quat_to_euler(v.rotation);
            fc.yaw = e.yaw;
            fc.pitch = e.pitch;
            fc.wheel_seen = s.mouse.wheel;
        }
        KV_INFO("camera3", "free camera %s", fc.on ? "on (F8 gives the view back)" : "off");
    }
    if (!fc.on) return;
    // The wheel accumulates until a tick samples it: use what is new since the last frame.
    f32 wheel = s.mouse.wheel < fc.wheel_seen ? s.mouse.wheel : s.mouse.wheel - fc.wheel_seen;
    fc.wheel_seen = s.mouse.wheel;
    for (; wheel >= 1.0f; wheel -= 1.0f) fc.speed *= 1.2f;
    for (; wheel <= -1.0f; wheel += 1.0f) fc.speed /= 1.2f;
    fc.speed = clampf(fc.speed, 0.1f, 1000.0f);
    if (s.mouse.down(MouseButton::Right)) {
        if (fc.dragging) {
            fc.yaw   -= (s.mouse.x - fc.mouse_x) * 0.004f;
            fc.pitch -= (s.mouse.y - fc.mouse_y) * 0.004f;
            fc.pitch = clampf(fc.pitch, -1.55f, 1.55f);
        }
        fc.dragging = true;
    } else {
        fc.dragging = false;
    }
    fc.mouse_x = s.mouse.x;
    fc.mouse_y = s.mouse.y;
    quat rot = quat_from_euler(euler3{fc.yaw, fc.pitch, 0.0f});
    vec3 fwd = rotate(rot, vec3{0, 0, -1}), right = rotate(rot, vec3_x());
    vec3 move{};
    if (s.down(Key::W)) move += fwd;
    if (s.down(Key::S)) move -= fwd;
    if (s.down(Key::D)) move += right;
    if (s.down(Key::A)) move -= right;
    if (s.down(Key::E)) move += vec3_y();
    if (s.down(Key::Q)) move -= vec3_y();
    f32 speed = fc.speed * (s.down(Key::LShift) || s.down(Key::RShift) ? 4.0f : 1.0f);
    fc.position += normalize(move) * (speed * dt);
    v.position = fc.position;
    v.rotation = rot;
}

// F7 shows the next debug view, Shift+F7 the one before; back at "shaded" the camera's own.
void debug_key(Camera3State& st, const Input& in) {
    const InputState& s = in.raw;
    bool f7 = s.down(Key::F7);
    bool pressed = f7 && !st.f7_was;
    st.f7_was = f7;
    if (!pressed) return;
    u32 n = (u32)Debug3View::Count, k = (u32)st.debug;
    k = (s.down(Key::LShift) || s.down(Key::RShift)) ? (k + n - 1) % n : (k + 1) % n;
    st.debug = (Debug3View)k;
    KV_INFO("camera3", "debug view: %s (F7 the next, Shift+F7 the one before)", debug3_view_name(st.debug));
}
#endif

// Phase Frame: the camera at the frame's alpha (or the free camera's), to the renderer.
void camera3_view(TickContext& ctx) {
    KV_ZONE("camera3.view");
    Camera3State& s = ctx.state_as<Camera3State>();
    Engine& e = *ctx.engine;
    Renderer* r = renderer_get(e);
    View3 v = camera3_resolve(e, s.camera, e.clock.alpha());
#if KV_DEV
    if (const Input* in = ctx.resource<const Input>("input.state")) {
        fly(s.free, *in, (f32)ctx.dt, v);
        debug_key(s, *in);
    }
    if (s.debug != Debug3View::None) v.debug = s.debug;
#endif
    s.last = v;
    if (!r) return;
    renderer3_view(r, s.camera.enabled || s.free.on ? &v : nullptr);
}

bool camera3_startup(Engine& engine, ModuleInstance& self) {
    Camera3State* s = arena_push<Camera3State>(self.arena);
    if (!s) return false;
    if (!engine_publish(engine, self, ".camera", &s->camera)) return false;
    self.set_state(s);
    return true;
}

constinit const ResourceDesc k_resources[] = {{".camera"}};
constinit const SystemDesc   k_systems[]   = {
    {.name = ".view", .phase = Phase::Frame, .fn = camera3_view, .reads = ".camera, *[Transform3].Transform3, input.state", .main_thread = true},
};

} // namespace

KV_MODULE_DEFINE(camera3_module) = {
    .name      = "camera3",
    .resources = k_resources,
    .systems   = k_systems,
    .startup   = camera3_startup,
    .memory    = {.reserve = 16 * 1024},
};

Placement3 camera3_orbit(point3 target, f32 yaw, f32 pitch, f32 distance) {
    quat rot = quat_from_euler(euler3{yaw, -pitch, 0.0f}); // raised above: looking down
    vec3 fwd = rotate(rot, vec3{0, 0, -1});
    return placement3_at(target - fwd * distance, rot);
}

View3 camera3_resolve(Engine& e, const Camera3& cam, f32 alpha) {
    Placement3 p = cam.placement;
    if (!cam.follow.is_null()) {
        KTable* t = engine_ktable_of(e, cam.follow);
        const Transform3* now = t && t->valid(cam.follow) ? t->get<Transform3>(cam.follow) : nullptr;
        if (now) {
            const Transform3* was = t->prev<Transform3>(cam.follow);
            Placement3 at = was ? lerp(*was, *now, alpha) : *now;
            if (cam.offset_in_world) {
                p.position = at.position + as_vec(cam.offset.position);
                p.rotation = cam.offset.rotation;
            } else {
                p.position = at.position + rotate(at.rotation, as_vec(cam.offset.position));
                p.rotation = normalize(at.rotation * cam.offset.rotation);
            }
        }
    }
    return view_of(cam, p);
}

Camera3* camera3_camera(Engine& e) {
    Camera3State* s = engine_module_state_as<Camera3State>(e, "camera3");
    return s ? &s->camera : nullptr;
}

Debug3View camera3_debug(Engine& e) {
#if KV_DEV
    Camera3State* s = engine_module_state_as<Camera3State>(e, "camera3");
    return s ? s->debug : Debug3View::None;
#else
    KV_UNUSED(e);
    return Debug3View::None;
#endif
}

bool camera3_free(Engine& e) {
    Camera3State* s = engine_module_state_as<Camera3State>(e, "camera3");
    return s && s->free.on;
}

} // namespace kv
