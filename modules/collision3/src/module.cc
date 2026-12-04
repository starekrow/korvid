#include "korvid/collision3/module.h"
#include "collision3_internal.h"
#include "korvid/core/arena.h"
#include "korvid/core/cli.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/lok/static3.h"
#include "korvid/core/profile.h"
#include "korvid/math/fields3.h"
#include "korvid/scene3/module.h"

namespace kv {

namespace {

constinit const FieldDesc k_collider_fields[] = {KV_FIELDS(Collider3, half, radius, half_height, offset, layer, mask, pace, shape, body, axis, flags)};
constinit const FieldDesc k_move_fields[]     = {KV_FIELDS(Move3, delta)};
constinit const FieldDesc k_result_fields[]   = {KV_FIELDS(MoveResult3, asked, moved, normal, blocker, pushed, pushed_by, surface, hit, world, displaced, pad)};
constinit const FieldDesc k_character_fields[] = {KV_FIELDS(Character3, step_height, slope_limit, snap, ground_normal, ground, ground_surface, grounded, ground_world, pad)};
constinit const ComponentDesc k_components[]  = {
    KV_COMPONENT(Collider3, k_collider_fields), KV_COMPONENT(Move3, k_move_fields), KV_COMPONENT(MoveResult3, k_result_fields),
    KV_COMPONENT(Character3, k_character_fields),
};

constinit const FieldDesc k_begin_fields[] = {KV_FIELDS(Overlap3Begin, a, b)};
constinit const FieldDesc k_end_fields[]   = {KV_FIELDS(Overlap3End, a, b)};
constinit const EventTypeDesc k_events[] = {
    KV_EVENT_EX(Overlap3Begin, k_begin_fields, EvStaleOk), // found in Sim, so it can name a body a command of the same phase destroys
    KV_EVENT_EX(Overlap3End, k_end_fields, EvStaleOk),     // an end whose entity died is dropped as a matter of course
};

typedef Coll3Pair Pair;

int compare_pairs(const Pair& a, const Pair& b) {
    if (a.a != b.a) return a.a < b.a ? -1 : 1;
    return a.b < b.b ? -1 : a.b > b.b ? 1 : 0;
}

// Phase Sim: every collider, grouped by its layer and mask, the pairs that overlap found
// group against group (pairs.cc), sorted, diffed against last tick's.
void broadphase(TickContext& ctx) {
    KV_ZONE("collision3.broadphase");
    Collision3State& st = ctx.state_as<Collision3State>();
    MemScope scope;
    Array<Coll3Item> items = array_in<Coll3Item>(mem_scratch());
    for (KTableRows k : ctx.view<const Transform3, const Collider3>()) {
        Span<const Transform3> t = k.col<const Transform3>();
        Span<const Collider3>  c = k.col<const Collider3>();
        for (u32 i = 0; i < k.rows(); ++i) {
            if (!k.alive(i)) continue;
            items.push(collision3_item(k.handle_at(i), collider3_shape(c[i], t[i]), c[i].layer, c[i].mask));
        }
    }
    Coll3PairStats ps;
    collision3_find_pairs(Span<const Coll3Item>(items.data, items.len), st.now, &ps);
    st.stats.colliders = items.len;
    st.stats.tested = ps.tested;
    st.stats.groups = ps.groups;

    // Diff two sorted lists: new pairs begin, missing pairs end. An End whose entity is
    // gone is dropped at delivery, by the bus's stale-handle rule.
    u32 i = 0, j = 0;
    while (i < st.prev.len || j < st.now.len) {
        int c = i == st.prev.len ? 1 : j == st.now.len ? -1 : compare_pairs(st.prev[i], st.now[j]);
        if (c == 0) { ++i; ++j; }
        else if (c < 0) { ctx.emit(Overlap3End{Handle{st.prev[i].a}, Handle{st.prev[i].b}}); ++i; }
        else { ctx.emit(Overlap3Begin{Handle{st.now[j].a}, Handle{st.now[j].b}}); ++j; }
    }
    Array<Pair> t = st.prev; st.prev = st.now; st.now = t;
}

bool collision3_startup(Engine&, ModuleInstance& self) {
    Collision3State* s = arena_push<Collision3State>(self.arena);
    if (!s) return false;
    s->prev.alloc = s->now.alloc = s->statics.alloc = s->contacts.alloc = &self.general;
    self.set_state(s);
    return true;
}

void collision3_shutdown(Engine&, ModuleInstance& self) {
    Collision3State* s = self.state_as<Collision3State>();
    if (s) { s->prev.free(); s->now.free(); s->statics.free(); s->contacts.free(); }
}

constinit const SystemDesc k_systems[] = {
    // Every body as it stands and every intent; the bodies that may move, their results, and
    // what a character is told of its ground.
    {.name = ".resolve", .phase = Phase::Sim, .fn = collision3_resolve,
     .reads = "*[Collider3].Transform3, *[Collider3].Collider3, *[Move3].Move3",
     .writes = "*[Move3].Transform3, *[Move3].Local3, *[MoveResult3].MoveResult3, *[Character3].Character3"},
    {.name = ".broadphase", .phase = Phase::Sim, .fn = broadphase, .reads = "*[Collider3].Transform3, *[Collider3].Collider3", .emits = "Overlap3Begin, Overlap3End", .after = ".resolve"},
    {.name = ".clear", .phase = Phase::PostSim, .fn = collision3_clear, .writes = "*[Move3].Move3", .state = StateUse::None},
#if KV_DEV
    {.name = ".draw", .phase = Phase::PostSim, .fn = collision3_draw, .reads = "*[Collider3].Transform3, *[Collider3].Collider3", .appends = "debug3.shapes"},
#endif
};

#if KV_DEV
constinit const CliCommandDesc k_commands[] = {
    {.name = "collision3 draw", .help = "[bodies|static|contacts|off]: draw the colliders by body, the static world near the bodies that move, or this tick's contacts", .fn = collision3_draw_command},
};
#endif

// A fresh sim: last tick's pairs name handles the new run will be issued again, so a pair
// of the new run would pass for an old one and never begin.
void on_sim_reset(TickContext& ctx, Span<const SimReset>) {
    Collision3State& st = ctx.state_as<Collision3State>();
    st.prev.clear();
    st.now.clear();
}

constinit const HandlerDesc k_handlers[] = {
    {.name = ".on_sim_reset", KV_ON(SimReset, on_sim_reset), .phase = Phase::Sim, .before = ".broadphase"},
};

} // namespace

KV_MODULE_DEFINE(collision3_module) = {
    .name       = "collision3",
    .events     = k_events,
    .components = k_components,
    .systems    = k_systems,
    .handlers   = k_handlers,
#if KV_DEV
    .commands   = k_commands,
#endif
    .startup    = collision3_startup,
    .shutdown   = collision3_shutdown,
    .memory     = {.reserve = 64 * 1024},
};

convex3 collider3_shape(const Collider3& c, const Transform3& t) {
    switch ((Collider3Shape)c.shape) {
    case Collider3Shape::Capsule: {
        point3 mid = t.position + c.offset;
        vec3 up = (c.axis == 0 ? vec3_x() : c.axis == 2 ? vec3_z() : vec3_y()) * c.half_height;
        return convex3_of(capsule3{mid - up, mid + up, c.radius});
    }
    case Collider3Shape::Box: return convex3_of(obb3{t.position + rotate(t.rotation, c.offset), t.rotation, c.half});
    case Collider3Shape::Sphere: break;
    }
    return convex3_of(sphere3{t.position + c.offset, c.radius});
}

u32 collision3_pair_count(Engine& e) {
    Collision3State* s = engine_module_state_as<Collision3State>(e, "collision3");
    return s ? s->prev.len : 0;
}

const Collision3Stats* collision3_stats(Engine& e) {
    Collision3State* s = engine_module_state_as<Collision3State>(e, "collision3");
    return s ? &s->stats : nullptr;
}

// ---- the static world --------------------------------------------------------------------------

bool collision3_owner_alive(Engine& e, Handle owner) {
    if (owner.is_null()) return true;
    KTable* t = engine_ktable_of(e, owner);
    return t && t->valid(owner);
}

namespace {

// Installations whose owner died: gone from the list. On the main thread, outside the tick.
void drop_orphans(Engine& e, Collision3State& s) {
    u32 kept = 0;
    for (u32 i = 0; i < s.statics.len; ++i)
        if (collision3_owner_alive(e, s.statics[i].owner)) s.statics[kept++] = s.statics[i];
    s.statics.len = kept;
}

} // namespace

u32 collision3_static_add(Engine& e, const u8* bytes, usize size, const Placement3& at, Handle owner) {
    Collision3State* s = engine_module_state_as<Collision3State>(e, "collision3");
    if (!s) return 0;
    drop_orphans(e, *s);
    Static3World w;
    const char* why = "";
    if (!static3_read(bytes, size, &w.view, &why)) {
        KV_ERROR("collision3", "static world refused: %s", why);
        return 0;
    }
    if (at.scale != vec3_one()) KV_WARN("collision3", "a static world's scale is not applied: (%g, %g, %g)", (f64)at.scale.x, (f64)at.scale.y, (f64)at.scale.z);
    w.id = s->next_static++;
    w.position = at.position;
    w.rotation = at.rotation;
    w.placed = at.position != point3{} || at.rotation != quat{};
    w.owner = owner;
    s->statics.push(w);
    return w.id;
}

void collision3_static_remove(Engine& e, u32 id) {
    Collision3State* s = engine_module_state_as<Collision3State>(e, "collision3");
    if (!s) return;
    drop_orphans(e, *s);
    u32 kept = 0;
    for (u32 i = 0; i < s->statics.len; ++i)
        if (s->statics[i].id != id) s->statics[kept++] = s->statics[i];
    s->statics.len = kept;
}

u32 collision3_static_count(Engine& e) {
    Collision3State* s = engine_module_state_as<Collision3State>(e, "collision3");
    u32 n = 0;
    for (u32 i = 0; s && i < s->statics.len; ++i) n += collision3_owner_alive(e, s->statics[i].owner);
    return n;
}

// ---- queries ----------------------------------------------------------------------------------

namespace {

// fn(world) for every installed block that is answering, in the order added.
template <class F>
void each_static(TickContext& ctx, F fn) {
    Collision3State* s = engine_module_state_as<Collision3State>(*ctx.engine, "collision3");
    for (u32 i = 0; s && i < s->statics.len; ++i)
        if (collision3_owner_alive(*ctx.engine, s->statics[i].owner)) fn(s->statics[i]);
}

} // namespace

convex3 collision3_into(const Static3World& w, const convex3& s) {
    if (!w.placed) return s;
    quat back = conjugate(w.rotation);
    return convex3_placed(s, as_point(rotate(back, point3{} - w.position)), back);
}
vec3 collision3_into(const Static3World& w, vec3 v) { return w.placed ? rotate(conjugate(w.rotation), v) : v; }
Hit3 collision3_out_of(const Static3World& w, const Static3Hit& h) {
    Hit3 hit;
    hit.t = h.t; hit.surface = h.surface; hit.hit = true; hit.world = true;
    hit.point = w.placed ? w.position + rotate(w.rotation, as_vec(h.point)) : h.point;
    hit.normal = w.placed ? rotate(w.rotation, h.normal) : h.normal;
    return hit;
}

namespace {

bool static_ray(const Static3World& w, const ray3& ray, f32 max_t, u32 layers, Hit3* out) {
    ray3 local = ray;
    if (w.placed) {
        local.origin = as_point(rotate(conjugate(w.rotation), ray.origin - w.position));
        local.dir = collision3_into(w, ray.dir);
    }
    Static3Hit h;
    if (!static3_ray(w.view, local, max_t, layers, &h)) return false;
    *out = collision3_out_of(w, h);
    return true;
}

// fn(handle, shape) for every live collider on any of `layers`, in ktable and slot order.
template <class F>
void each_collider(TickContext& ctx, u32 layers, F fn) {
    for (KTableRows k : ctx.view<const Transform3, const Collider3>()) {
        Span<const Transform3> xf = k.col<const Transform3>();
        Span<const Collider3> co = k.col<const Collider3>();
        for (u32 i = 0; i < k.rows(); ++i) {
            if (!k.alive(i) || !(co[i].layer & layers)) continue;
            fn(k.handle_at(i), collider3_shape(co[i], xf[i]));
        }
    }
}

Hit3 ray_hit(Handle h, const ray3& ray, f32 t, vec3 normal) {
    Hit3 hit;
    hit.entity = h; hit.t = t; hit.point = ray3_at(ray, t); hit.normal = normal; hit.hit = true;
    return hit;
}

} // namespace

Hit3 collision3_ray(TickContext& ctx, const ray3& ray, f32 max_t, u32 layers, Handle ignore) {
    Hit3 best;
    best.t = max_t;
    each_static(ctx, [&](const Static3World& w) {
        Hit3 hit;
        if (static_ray(w, ray, best.t, layers, &hit) && !(best.hit && hit.t >= best.t)) best = hit;
    });
    each_collider(ctx, layers, [&](Handle h, const convex3& s) {
        if (h == ignore) return;
        f32 t = 0.0f;
        vec3 n;
        // Up to the best so far: an equal t does not replace it, so ties stay in walk order.
        if (!ray3_convex(ray, best.t, s, &t, &n) || (best.hit && t >= best.t)) return;
        best = ray_hit(h, ray, t, n);
    });
    return best;
}

u32 collision3_ray_all(TickContext& ctx, const ray3& ray, f32 max_t, u32 layers, Array<Hit3>& out) {
    u32 first = out.len;
    // Nearest first, kept stable: an equal t goes after those already in.
    auto add = [&](const Hit3& hit) {
        out.push(hit);
        u32 j = out.len - 1;
        for (; j > first && out[j - 1].t > hit.t; --j) out[j] = out[j - 1];
        out[j] = hit;
    };
    each_static(ctx, [&](const Static3World& w) {
        Hit3 hit;
        if (static_ray(w, ray, max_t, layers, &hit)) add(hit);
    });
    each_collider(ctx, layers, [&](Handle h, const convex3& s) {
        f32 t = 0.0f;
        vec3 n;
        if (ray3_convex(ray, max_t, s, &t, &n)) add(ray_hit(h, ray, t, n));
    });
    return out.len - first;
}

Hit3 collision3_cast(TickContext& ctx, const convex3& shape, vec3 delta, u32 layers, Handle ignore) {
    Hit3 best;
    best.t = 1.0f;
    aabb3 from = convex3_bounds(shape);
    // Everywhere the mover goes, and the tolerance a cast calls a hit beyond it.
    vec3 slack{k_cast3_tolerance, k_cast3_tolerance, k_cast3_tolerance};
    aabb3 swept{pmin(from.min, from.min + delta) - slack, pmax(from.max, from.max + delta) + slack};
    each_static(ctx, [&](const Static3World& w) {
        Static3Hit h;
        if (static3_cast(w.view, collision3_into(w, shape), collision3_into(w, delta), layers, &h) && !(best.hit && h.t >= best.t)) best = collision3_out_of(w, h);
    });
    each_collider(ctx, layers, [&](Handle h, const convex3& s) {
        if (h == ignore || !aabb3_overlaps(swept, convex3_bounds(s))) return;
        Cast3 c;
        if (!convex3_cast(shape, delta, s, &c) || (best.hit && c.t >= best.t)) return;
        best = Hit3{};
        best.entity = h; best.t = c.t; best.point = c.point; best.normal = c.normal; best.hit = true;
    });
    return best;
}

u32 collision3_overlap(TickContext& ctx, const convex3& shape, u32 layers, Array<Handle>& out) {
    u32 n = 0;
    aabb3 box = convex3_bounds(shape);
    each_collider(ctx, layers, [&](Handle h, const convex3& s) {
        if (!aabb3_overlaps(box, convex3_bounds(s)) || !convex3_overlaps(shape, s)) return;
        out.push(h);
        ++n;
    });
    return n;
}

bool collision3_static_overlaps(TickContext& ctx, const convex3& shape, u32 layers) {
    bool any = false;
    each_static(ctx, [&](const Static3World& w) { any = any || static3_overlaps(w.view, collision3_into(w, shape), layers); });
    return any;
}

} // namespace kv
