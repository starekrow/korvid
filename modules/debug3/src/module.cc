// Debug drawing in 3D (korvid/debug3/debug3.h, module.h). A call appends one shape record to
// "debug3.shapes"; at the phase's boundary the engine hands it to apply(), which turns it into
// line segments. A tick's segments are kept until the next tick begins and handed to the
// renderer every frame between; a Frame system's go to the renderer at once, for that frame.
// In a ship build only the resource is here.
#include "korvid/debug3/module.h"
#include "korvid/debug3/debug3.h"
#include "korvid/core/engine.h"
#include "korvid/core/profile.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"

namespace kv {

namespace {

#if KV_DEV

enum class Kind3 : u8 { Line, Box, OrientedBox, Sphere, Capsule, Axes, Arrow, Grid, Frustum };

// One call, as plain data. `d` is the shape's numbers, by kind.
struct ShapeRecord {
    Kind3 kind;
    u8    frame;  // from a Frame system: this frame only
    u8    on_top;
    u8    pad;
    f32   width;
    f32   color[4];
    f32   d[20];
};

struct Debug3State {
    Array<DebugLine3> tick_lines;  // the tick's, kept until the next tick begins
    Array<DebugLine3> handed;      // what the last frame handed over (tests)
    Allocator*        alloc = nullptr;
};

Debug3State* state_of(Engine& e) { return engine_module_state_as<Debug3State>(e, "debug3"); }

bool in_frame(TickContext& ctx) {
    if (!ctx.system) return false;
    if (ctx.system->desc) return ctx.system->desc->phase == Phase::Frame;
    return ctx.system->handler && ctx.system->handler->phase == Phase::Frame;
}

ShapeRecord record_of(TickContext& ctx, Kind3 kind, const Debug3Style& s) {
    ShapeRecord r{};
    r.kind = kind;
    r.frame = in_frame(ctx) ? 1 : 0;
    r.on_top = s.depth == Depth3::OnTop ? 1 : 0;
    r.width = s.width;
    r.color[0] = s.c.r; r.color[1] = s.c.g; r.color[2] = s.c.b; r.color[3] = s.c.a;
    return r;
}

void put(f32* d, point3 p) { d[0] = p.x; d[1] = p.y; d[2] = p.z; }
void put(f32* d, vec3 v) { d[0] = v.x; d[1] = v.y; d[2] = v.z; }
point3 pt(const f32* d) { return point3{d[0], d[1], d[2]}; }
vec3 vc(const f32* d) { return vec3{d[0], d[1], d[2]}; }

void append(TickContext& ctx, const ShapeRecord& r) { ctx.append("debug3.shapes", r); }
void expand(const ShapeRecord& r, Array<DebugLine3>& lines);
void append(Array<DebugLine3>& out, const ShapeRecord& r) { expand(r, out); }
// Into an array: drawn by whoever hands the array over, whatever phase this is.
ShapeRecord record_of(Array<DebugLine3>&, Kind3 kind, const Debug3Style& s) {
    ShapeRecord r{};
    r.kind = kind;
    r.on_top = s.depth == Depth3::OnTop ? 1 : 0;
    r.width = s.width;
    r.color[0] = s.c.r; r.color[1] = s.c.g; r.color[2] = s.c.b; r.color[3] = s.c.a;
    return r;
}

// ---- shapes into lines ---------------------------------------------------------------------

struct Out {
    Array<DebugLine3>& lines;
    const ShapeRecord& r;
    void line(point3 a, point3 b, const f32* color = nullptr) {
        DebugLine3 l;
        l.a[0] = a.x; l.a[1] = a.y; l.a[2] = a.z;
        l.b[0] = b.x; l.b[1] = b.y; l.b[2] = b.z;
        l.width = r.width;
        l.on_top = r.on_top ? 1.0f : 0.0f;
        const f32* c = color ? color : r.color;
        for (u32 i = 0; i < 4; ++i) l.color[i] = c[i];
        lines.push(l);
    }
    // A circle about `axis` through `u`, `segments` straight pieces.
    void circle(point3 c, vec3 u, vec3 v, f32 radius, u32 segments = 24) {
        point3 last = c + u * radius;
        for (u32 i = 1; i <= segments; ++i) {
            f32 a = 2.0f * KV_PI * (f32)i / (f32)segments;
            point3 p = c + (u * cos(a) + v * sin(a)) * radius;
            line(last, p);
            last = p;
        }
    }
    void arc(point3 c, vec3 u, vec3 v, f32 radius, f32 from, f32 to, u32 segments = 12) {
        point3 last = c + (u * cos(from) + v * sin(from)) * radius;
        for (u32 i = 1; i <= segments; ++i) {
            f32 a = from + (to - from) * (f32)i / (f32)segments;
            point3 p = c + (u * cos(a) + v * sin(a)) * radius;
            line(last, p);
            last = p;
        }
    }
    void box(const point3 k[8]) { // corners by bits: x 1, y 2, z 4
        const u8 edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
        for (const auto& e : edges) line(k[e[0]], k[e[1]]);
    }
};

// Two unit vectors perpendicular to `n` and each other.
void basis(vec3 n, vec3* u, vec3* v) {
    vec3 a = fabs(n.y) < 0.9f ? vec3_y() : vec3_x();
    *u = normalize(cross(a, n));
    *v = cross(n, *u);
}

void expand(const ShapeRecord& r, Array<DebugLine3>& lines) {
    Out o{lines, r};
    const f32* d = r.d;
    switch (r.kind) {
    case Kind3::Line: o.line(pt(d), pt(d + 3)); break;
    case Kind3::Box: {
        point3 mn = pt(d), mx = pt(d + 3), k[8];
        for (u32 i = 0; i < 8; ++i) k[i] = point3{i & 1 ? mx.x : mn.x, i & 2 ? mx.y : mn.y, i & 4 ? mx.z : mn.z};
        o.box(k);
        break;
    }
    case Kind3::OrientedBox: {
        Placement3 p = placement3_at(pt(d), quat{d[3], d[4], d[5], d[6]}, vc(d + 7));
        affine3 m = affine3_trs(p);
        vec3 h = vc(d + 10);
        point3 k[8];
        for (u32 i = 0; i < 8; ++i) k[i] = m * point3{i & 1 ? h.x : -h.x, i & 2 ? h.y : -h.y, i & 4 ? h.z : -h.z};
        o.box(k);
        break;
    }
    case Kind3::Sphere: {
        point3 c = pt(d);
        f32 rad = d[3];
        o.circle(c, vec3_x(), vec3_y(), rad);
        o.circle(c, vec3_y(), vec3_z(), rad);
        o.circle(c, vec3_z(), vec3_x(), rad);
        break;
    }
    case Kind3::Capsule: {
        point3 a = pt(d), b = pt(d + 3);
        f32 rad = d[6];
        vec3 n = b - a;
        if (length_sq(n) < 1e-12f) n = vec3_y();
        n = normalize(n);
        vec3 u, v;
        basis(n, &u, &v);
        o.circle(a, u, v, rad);
        o.circle(b, u, v, rad);
        const vec3 sides[4] = {u, v, -u, -v};
        for (vec3 s : sides) o.line(a + s * rad, b + s * rad);
        // The end caps: half circles over each end, in two planes.
        o.arc(b, u, n, rad, 0.0f, KV_PI);
        o.arc(b, v, n, rad, 0.0f, KV_PI);
        o.arc(a, u, -n, rad, 0.0f, KV_PI);
        o.arc(a, v, -n, rad, 0.0f, KV_PI);
        break;
    }
    case Kind3::Axes: {
        Placement3 p = placement3_at(pt(d), quat{d[3], d[4], d[5], d[6]});
        f32 len = d[7];
        const f32 colors[3][4] = {{1, 0.15f, 0.1f, 1}, {0.2f, 1, 0.2f, 1}, {0.2f, 0.4f, 1, 1}};
        const vec3 axes[3] = {vec3_x(), vec3_y(), vec3_z()};
        for (u32 i = 0; i < 3; ++i) o.line(p.position, p.position + rotate(p.rotation, axes[i]) * len, colors[i]);
        break;
    }
    case Kind3::Arrow: {
        point3 a = pt(d), b = pt(d + 3);
        vec3 n = b - a;
        f32 len = length(n);
        o.line(a, b);
        if (len <= 0.0f) break;
        n = n / len;
        vec3 u, v;
        basis(n, &u, &v);
        f32 head = len * 0.15f;
        const vec3 sides[4] = {u, -u, v, -v};
        for (vec3 s : sides) o.line(b, b - n * head + s * (head * 0.5f));
        break;
    }
    case Kind3::Grid: {
        point3 c = pt(d);
        f32 cell = d[3];
        u32 n = (u32)d[4];
        f32 half = cell * (f32)n * 0.5f;
        for (u32 i = 0; i <= n; ++i) {
            f32 t = -half + cell * (f32)i;
            o.line(c + vec3{t, 0, -half}, c + vec3{t, 0, half});
            o.line(c + vec3{-half, 0, t}, c + vec3{half, 0, t});
        }
        break;
    }
    case Kind3::Frustum: {
        mat4 vp{vec4{d[0], d[1], d[2], d[3]}, vec4{d[4], d[5], d[6], d[7]}, vec4{d[8], d[9], d[10], d[11]}, vec4{d[12], d[13], d[14], d[15]}};
        mat4 inv = inverse(vp);
        f32 far_depth = d[16];
        point3 k[8];
        for (u32 i = 0; i < 8; ++i) {
            vec4 c{i & 1 ? 1.0f : -1.0f, i & 2 ? 1.0f : -1.0f, i & 4 ? far_depth : 1.0f, 1.0f};
            vec4 w = inv * c;
            k[i] = point3{w.x / w.w, w.y / w.w, w.z / w.w};
        }
        o.box(k);
        break;
    }
    }
}

// At the phase's boundary: a tick's shape is kept for the frames until the next tick; a
// frame's goes to the renderer for this frame.
void apply_shape(Engine& e, const void* record, u32 size) {
    Debug3State* s = state_of(e);
    if (!s || size != sizeof(ShapeRecord)) return;
    const ShapeRecord& r = *(const ShapeRecord*)record;
    if (!r.frame) { expand(r, s->tick_lines); return; }
    u32 first = s->handed.len;
    expand(r, s->handed);
    if (Renderer* rr = renderer_get(e)) renderer3_debug_lines(rr, Span<const DebugLine3>(s->handed.data + first, s->handed.len - first));
}

// PreSim, every tick: the tick's shapes start empty.
void debug3_tick(TickContext& ctx) { ctx.state_as<Debug3State>().tick_lines.clear(); }

// Frame: the last whole tick's shapes, for this frame.
void debug3_frame(TickContext& ctx) {
    KV_ZONE("debug3.frame");
    Debug3State& s = ctx.state_as<Debug3State>();
    s.handed.clear();
    for (const DebugLine3& l : s.tick_lines) s.handed.push(l);
    if (Renderer* r = renderer_get(*ctx.engine)) renderer3_debug_lines(r, s.tick_lines.span());
}

bool debug3_startup(Engine&, ModuleInstance& self) {
    Debug3State* s = arena_push<Debug3State>(self.arena);
    if (!s) return false;
    s->tick_lines.alloc = s->handed.alloc = &self.general;
    self.set_state(s);
    return true;
}

void debug3_shutdown(Engine&, ModuleInstance& self) {
    Debug3State* s = self.state_as<Debug3State>();
    if (!s) return;
    s->tick_lines.free();
    s->handed.free();
}

constinit const ResourceDesc k_resources[] = {{".shapes", apply_shape}};
constinit const SystemDesc   k_systems[]   = {
    {.name = ".tick", .phase = Phase::PreSim, .fn = debug3_tick, .runs = RunWhen::Always},
    {.name = ".frame", .phase = Phase::Frame, .fn = debug3_frame, .main_thread = true},
};

#else // ship: the resource alone, so a game's `appends` resolves; nothing is ever appended

void apply_nothing(Engine&, const void*, u32) {}
constinit const ResourceDesc k_resources[] = {{".shapes", apply_nothing}};

#endif

} // namespace

#if KV_DEV
KV_MODULE_DEFINE(debug3_module) = {
    .name      = "debug3",
    .resources = k_resources,
    .systems   = k_systems,
    .startup   = debug3_startup,
    .shutdown  = debug3_shutdown,
    .memory    = {.reserve = 16 * 1024},
};

const Array<DebugLine3>* debug3_lines(Engine& e) {
    Debug3State* s = state_of(e);
    return s ? &s->handed : nullptr;
}

namespace {

template <class T> void debug3_line_t(T& ctx, point3 a, point3 b, const Debug3Style& s) {
    ShapeRecord r = record_of(ctx, Kind3::Line, s);
    put(r.d, a); put(r.d + 3, b);
    append(ctx, r);
}

template <class T> void debug3_box_t(T& ctx, const aabb3& box, const Debug3Style& s) {
    ShapeRecord r = record_of(ctx, Kind3::Box, s);
    put(r.d, box.min); put(r.d + 3, box.max);
    append(ctx, r);
}

template <class T> void debug3_box_t(T& ctx, const Placement3& p, vec3 half, const Debug3Style& s) {
    ShapeRecord r = record_of(ctx, Kind3::OrientedBox, s);
    put(r.d, p.position);
    r.d[3] = p.rotation.x; r.d[4] = p.rotation.y; r.d[5] = p.rotation.z; r.d[6] = p.rotation.w;
    put(r.d + 7, p.scale); put(r.d + 10, half);
    append(ctx, r);
}

template <class T> void debug3_sphere_t(T& ctx, point3 center, f32 radius, const Debug3Style& s) {
    ShapeRecord r = record_of(ctx, Kind3::Sphere, s);
    put(r.d, center); r.d[3] = radius;
    append(ctx, r);
}

template <class T> void debug3_capsule_t(T& ctx, point3 a, point3 b, f32 radius, const Debug3Style& s) {
    ShapeRecord r = record_of(ctx, Kind3::Capsule, s);
    put(r.d, a); put(r.d + 3, b); r.d[6] = radius;
    append(ctx, r);
}

template <class T> void debug3_axes_t(T& ctx, const Placement3& p, f32 length, f32 width, Depth3 depth) {
    ShapeRecord r = record_of(ctx, Kind3::Axes, debug3_style(color_white(), width, depth));
    put(r.d, p.position);
    r.d[3] = p.rotation.x; r.d[4] = p.rotation.y; r.d[5] = p.rotation.z; r.d[6] = p.rotation.w;
    r.d[7] = length;
    append(ctx, r);
}

template <class T> void debug3_arrow_t(T& ctx, point3 from, point3 to, const Debug3Style& s) {
    ShapeRecord r = record_of(ctx, Kind3::Arrow, s);
    put(r.d, from); put(r.d + 3, to);
    append(ctx, r);
}

template <class T> void debug3_grid_t(T& ctx, point3 center, f32 cell, u32 cells, const Debug3Style& s) {
    ShapeRecord r = record_of(ctx, Kind3::Grid, s);
    put(r.d, center); r.d[3] = cell; r.d[4] = (f32)cells;
    append(ctx, r);
}

template <class T> void debug3_frustum_t(T& ctx, const mat4& view_proj, const Debug3Style& s, f32 far_depth) {
    ShapeRecord r = record_of(ctx, Kind3::Frustum, s);
    const vec4* cols[4] = {&view_proj.x, &view_proj.y, &view_proj.z, &view_proj.w};
    for (u32 i = 0; i < 4; ++i) { r.d[i * 4] = cols[i]->x; r.d[i * 4 + 1] = cols[i]->y; r.d[i * 4 + 2] = cols[i]->z; r.d[i * 4 + 3] = cols[i]->w; }
    r.d[16] = far_depth;
    append(ctx, r);
}

} // namespace

template <class T> void debug3_convex_t(T& ctx, const convex3& c, const Debug3Style& s) {
    switch (c.kind) {
    case Convex3Kind::Point: debug3_sphere_t(ctx, c.p[0], c.radius, s); break;
    case Convex3Kind::Segment: debug3_capsule_t(ctx, c.p[0], c.p[1], c.radius, s); break;
    case Convex3Kind::Triangle:
        for (u32 i = 0; i < 3; ++i) debug3_line_t(ctx, c.p[i], c.p[(i + 1) % 3], s);
        break;
    case Convex3Kind::Box: debug3_box_t(ctx, placement3_at(c.p[0], quat_from_mat3(c.rot)), c.half, s); break;
    case Convex3Kind::Hull:
        for (u32 i = 0; c.hull && i < c.hull->edge_count; ++i)
            debug3_line_t(ctx, c.p[0] + c.rot * as_vec(c.hull->points[c.hull->edges[i * 2]]), c.p[0] + c.rot * as_vec(c.hull->points[c.hull->edges[i * 2 + 1]]), s);
        break;
    }
}

void debug3_line(TickContext& ctx, point3 a, point3 b, const Debug3Style& s) { debug3_line_t(ctx, a, b, s); }
void debug3_line(Array<DebugLine3>& ctx, point3 a, point3 b, const Debug3Style& s) { debug3_line_t(ctx, a, b, s); }
void debug3_box(TickContext& ctx, const aabb3& box, const Debug3Style& s) { debug3_box_t(ctx, box, s); }
void debug3_box(Array<DebugLine3>& ctx, const aabb3& box, const Debug3Style& s) { debug3_box_t(ctx, box, s); }
void debug3_box(TickContext& ctx, const Placement3& p, vec3 half, const Debug3Style& s) { debug3_box_t(ctx, p, half, s); }
void debug3_box(Array<DebugLine3>& ctx, const Placement3& p, vec3 half, const Debug3Style& s) { debug3_box_t(ctx, p, half, s); }
void debug3_sphere(TickContext& ctx, point3 center, f32 radius, const Debug3Style& s) { debug3_sphere_t(ctx, center, radius, s); }
void debug3_sphere(Array<DebugLine3>& ctx, point3 center, f32 radius, const Debug3Style& s) { debug3_sphere_t(ctx, center, radius, s); }
void debug3_capsule(TickContext& ctx, point3 a, point3 b, f32 radius, const Debug3Style& s) { debug3_capsule_t(ctx, a, b, radius, s); }
void debug3_capsule(Array<DebugLine3>& ctx, point3 a, point3 b, f32 radius, const Debug3Style& s) { debug3_capsule_t(ctx, a, b, radius, s); }
void debug3_axes(TickContext& ctx, const Placement3& p, f32 length, f32 width, Depth3 depth) { debug3_axes_t(ctx, p, length, width, depth); }
void debug3_axes(Array<DebugLine3>& ctx, const Placement3& p, f32 length, f32 width, Depth3 depth) { debug3_axes_t(ctx, p, length, width, depth); }
void debug3_arrow(TickContext& ctx, point3 from, point3 to, const Debug3Style& s) { debug3_arrow_t(ctx, from, to, s); }
void debug3_arrow(Array<DebugLine3>& ctx, point3 from, point3 to, const Debug3Style& s) { debug3_arrow_t(ctx, from, to, s); }
void debug3_grid(TickContext& ctx, point3 center, f32 cell, u32 cells, const Debug3Style& s) { debug3_grid_t(ctx, center, cell, cells, s); }
void debug3_grid(Array<DebugLine3>& ctx, point3 center, f32 cell, u32 cells, const Debug3Style& s) { debug3_grid_t(ctx, center, cell, cells, s); }
void debug3_frustum(TickContext& ctx, const mat4& view_proj, const Debug3Style& s, f32 far_depth) { debug3_frustum_t(ctx, view_proj, s, far_depth); }
void debug3_frustum(Array<DebugLine3>& ctx, const mat4& view_proj, const Debug3Style& s, f32 far_depth) { debug3_frustum_t(ctx, view_proj, s, far_depth); }
void debug3_convex(TickContext& ctx, const convex3& shape, const Debug3Style& s) { debug3_convex_t(ctx, shape, s); }
void debug3_convex(Array<DebugLine3>& ctx, const convex3& shape, const Debug3Style& s) { debug3_convex_t(ctx, shape, s); }
#else
KV_MODULE_DEFINE(debug3_module) = {
    .name      = "debug3",
    .resources = k_resources,
};
#endif

} // namespace kv
