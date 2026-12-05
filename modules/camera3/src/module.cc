// The 3D camera (korvid/camera3/camera3.h, module.h).
#include "korvid/camera3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/profile.h"
#include "korvid/math/math3.h"
#include "korvid/platform_hid/host_window.h"
#include "korvid/platform_hid/input.h"
#include "korvid/platform_hid/module.h"
#include "korvid/platform_hid/values.h"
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
    u32    view = 0;               // the view it has: the one under the mouse when F8 went down
};

struct Camera3State {
    Camera3    camera;
    Cameras3   more;  // the second to fourth
    Pointer3   pointer;
    FreeCamera free;
    u32        pointer_value = KV_INPUT_VALUE_NONE; // the pointer as an input value: a replay's stands in
    u32        pointer_view_value = KV_INPUT_VALUE_NONE; // and which view it is over
    View3      last[kCamera3Count]; // the views the last frame drew, in order, where the free camera starts and the pointer looks
    u8         last_camera[kCamera3Count] = {}; // the camera each was
    u32        last_count = 0;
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
    for (u32 k = 0; k < 4; ++k) v.rect[k] = c.rect[k];
    v.over_previous = c.over_previous;
    return v;
}

const Camera3* camera_at(const Camera3State& s, u32 i) { return i == 0 ? &s.camera : i < kCamera3Count ? &s.more.at[i - 1] : nullptr; }

// The last frame's view under the window pixel (x, y) of a window w by h: the last drawn there
// that is not drawn over another. Its place in `last`, or false.
bool view_under(const Camera3State& s, f32 x, f32 y, f32 w, f32 h, u32* out) {
    for (u32 i = s.last_count; i-- > 0;) {
        const View3& v = s.last[i];
        if (v.over_previous) continue;
        f32 x0 = v.rect[0] * w, y0 = v.rect[1] * h, x1 = (v.rect[0] + v.rect[2]) * w, y1 = (v.rect[1] + v.rect[3]) * h;
        if (x >= x0 && x < x1 && y >= y0 && y < y1) { *out = i; return true; }
    }
    return false;
}

#if KV_DEV
// F8 toggles, taking the view under the mouse (the camera's place among them in `which`);
// right-drag turns; W A S D Q E move along the view; Shift is four times as fast; the wheel
// changes the speed by a fifth a notch. From the raw input: at render rate, and never what the
// sim samples. `v` is the camera's view, which it starts from when it is turned on.
bool fly_toggle(FreeCamera& fc, const Input& in) {
    bool f8 = in.raw.down(Key::F8);
    bool toggled = f8 && !fc.f8_was;
    fc.f8_was = f8;
    return toggled;
}

void fly(FreeCamera& fc, const Input& in, f32 dt, View3& v, bool toggled) {
    const InputState& s = in.raw;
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

// Phase Frame: each enabled camera at the frame's alpha (or the free camera's in its place),
// to the renderer, in order.
void camera3_view(TickContext& ctx) {
    KV_ZONE("camera3.view");
    Camera3State& s = ctx.state_as<Camera3State>();
    Engine& e = *ctx.engine;
    Renderer* r = renderer_get(e);
    f32 alpha = e.clock.alpha();
#if KV_DEV
    const Input* in = ctx.resource<const Input>("input.state");
    bool toggled = in && fly_toggle(s.free, *in);
    if (toggled && !s.free.on) { // which camera it takes: the one under the mouse, else the first
        s.free.view = 0;
        HostWindow* w = platform_window_by_id(e, 0);
        u32 at = 0;
        if (w && w->width() && w->height() && view_under(s, in->raw.mouse.x, in->raw.mouse.y, (f32)w->width(), (f32)w->height(), &at))
            s.free.view = s.last_camera[at];
    }
    if (in) debug_key(s, *in);
#endif
    View3 views[kCamera3Count];
    u8 cams[kCamera3Count];
    u32 n = 0;
    for (u32 i = 0; i < kCamera3Count; ++i) {
        const Camera3& c = *camera_at(s, i);
        bool free_here = false;
#if KV_DEV
        free_here = (s.free.on || toggled) && s.free.view == i;
#endif
        if (!c.enabled && !free_here) continue;
        View3 v = camera3_resolve(e, c, alpha);
#if KV_DEV
        if (free_here && in) fly(s.free, *in, (f32)ctx.dt, v, toggled);
        if (s.debug != Debug3View::None) v.debug = s.debug;
#endif
        if (n == 0) v.over_previous = false;
        cams[n] = (u8)i;
        views[n++] = v;
    }
    for (u32 k = 0; k < n; ++k) { s.last[k] = views[k]; s.last_camera[k] = cams[k]; }
    s.last_count = n;
    if (!r) return;
    renderer3_views(r, Span<const View3>{views, n});
}

// Phase Input, after the sample: the pointer as a ray in the world, from the mouse the sim
// sampled and the view the last frame drew. It goes through platform_hid's input values,
// which makes it input: a recording keeps it, and a replay's value comes back in its place.
void pointer_sample(TickContext& ctx) {
    Camera3State& s = ctx.state_as<Camera3State>();
    const Input* in = ctx.resource<const Input>("input.state");
    HostWindow* w = platform_window_by_id(*ctx.engine, 0);
    Pointer3 p = s.pointer; // away from the views, the ray stays the last one that was
    p.over = 0.0f;
    if (in && w && w->width() && w->height()) {
        const MouseState& m = in->sampled.mouse;
        u32 at = 0;
        if (m.window == 0 && m.x >= 0.0f && m.y >= 0.0f && m.x < (f32)w->width() && m.y < (f32)w->height() &&
            view_under(s, m.x, m.y, (f32)w->width(), (f32)w->height(), &at)) {
            p.ray = camera3_ray(s.last[at], m.x, m.y, (f32)w->width(), (f32)w->height());
            p.over = 1.0f;
            p.view = (f32)s.last_camera[at];
        }
    }
    f32 v[7] = {p.ray.origin.x, p.ray.origin.y, p.ray.origin.z, p.ray.dir.x, p.ray.dir.y, p.ray.dir.z, p.over};
    f32 which = p.view;
    if (InputValues* values = ctx.resource<InputValues>("input.values")) {
        input_value_sample(*values, s.pointer_value, v);
        input_value_sample(*values, s.pointer_view_value, &which);
    }
    s.pointer.ray = ray3{point3{v[0], v[1], v[2]}, vec3{v[3], v[4], v[5]}};
    s.pointer.over = v[6];
    s.pointer.view = which;
}

bool camera3_startup(Engine& engine, ModuleInstance& self) {
    Camera3State* s = arena_push<Camera3State>(self.arena);
    if (!s) return false;
    if (!engine_publish(engine, self, ".camera", &s->camera)) return false;
    for (Camera3& c : s->more.at) c.enabled = false;
    if (!engine_publish(engine, self, ".cameras", &s->more)) return false;
    if (!engine_publish(engine, self, ".pointer", &s->pointer)) return false;
    s->pointer_value = input_value(engine, "camera3.pointer", 7);
    s->pointer_view_value = input_value(engine, "camera3.pointer_view", 1);
    self.set_state(s);
    return true;
}

constinit const ResourceDesc k_resources[] = {{".camera"}, {".cameras"}, {".pointer"}}; // the pointer is input: no field table, so not hashed
constinit const SystemDesc   k_systems[]   = {
    {.name = ".pointer", .phase = Phase::Input, .fn = pointer_sample, .reads = "input.state", .writes = ".pointer, input.values", .after = "input.sample", .main_thread = true},
    {.name = ".view", .phase = Phase::Frame, .fn = camera3_view, .reads = ".camera, .cameras, *[Transform3].Transform3, input.state", .main_thread = true},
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

ray3 camera3_ray(const View3& view, f32 x, f32 y, f32 width, f32 height) {
    // Back through the matrices the frame was drawn with: the pixel on the near plane
    // (depth 1, reversed) and behind it. Clip y is down, as the pixels are.
    f32 x0 = view.rect[0] * width, y0 = view.rect[1] * height, w = view.rect[2] * width, h = view.rect[3] * height;
    if (!(w > 0.0f) || !(h > 0.0f)) { x0 = y0 = 0.0f; w = width; h = height; } // an empty rectangle: the window's
    mat4 back = inverse(view3_projection(view, w / h) * view3_view(view));
    f32 nx = 2.0f * (x - x0) / w - 1.0f, ny = 2.0f * (y - y0) / h - 1.0f;
    auto point = [&](f32 depth) {
        vec4 p = back * vec4{nx, ny, depth, 1.0f};
        return as_point(xyz(p) / p.w);
    };
    point3 near_p = point(1.0f), behind = point(0.5f);
    ray3 r;
    r.origin = view.projection == Projection3::Perspective ? view.position : near_p;
    r.dir = normalize(behind - near_p);
    return r;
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

Camera3* camera3_camera(Engine& e, u32 index) {
    Camera3State* s = engine_module_state_as<Camera3State>(e, "camera3");
    return s ? const_cast<Camera3*>(camera_at(*s, index)) : nullptr;
}

const Pointer3* camera3_pointer(Engine& e) {
    Camera3State* s = engine_module_state_as<Camera3State>(e, "camera3");
    return s ? &s->pointer : nullptr;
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
