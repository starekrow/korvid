// Colliders in an engine: a sensor hears a body arrive and leave, the tick it does; layers
// and masks decide who meets; a box turns with its transform and a capsule does not; an
// end for a destroyed entity is dropped; a fresh sim forgets the pairs; rays find the
// nearest, all of them in order, and honour layers, the reach and `ignore`; a cast stops
// short of what is in the way; an overlap query lists what a shape touches.
#include "korvid/collision3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"
#include "korvid/debug3/module.h"
#include "korvid/scene/module.h"
#include "korvid/scene3/module.h"
#include "korvid/sprite/module.h"

namespace {

using namespace kv;

constinit const KTableDesc k_ktables[] = {
    {.name = ".actor", .components = "Transform3, Collider3", .capacity = 64},
    {.name = ".wall",  .components = "Transform3, Collider3", .capacity = 64},
    {.name = ".zone",  .components = "Transform3, Collider3", .capacity = 16},
};

constexpr u32 L_ACTOR = 0x1, L_WALL = 0x2, L_ZONE = 0x4;

struct Seen {
    u32    begins, ends;
    Handle begin_a, begin_b;
    Hit3   ray, ray_walls, ray_short, ray_skip, cast, cast_free;
    u32    ray_all;
    Handle all[4];
    f32    all_t[4];
    u32    overlapped;
    Handle over[4];
};
constinit Seen g = {};
constinit Handle g_ignore = {};

void on_begin(TickContext&, Span<const Overlap3Begin> b) {
    g.begins += b.len;
    if (b.len) { g.begin_a = b[0].a; g.begin_b = b[0].b; }
}
void on_end(TickContext&, Span<const Overlap3End> e) { g.ends += e.len; }

// PostSim: the queries see this tick's positions.
void sys_query(TickContext& ctx) {
    MemScope scope;
    ray3 along{point3{-10, 1, 0}, vec3{2, 0, 0}}; // t is in units of 2 m
    g.ray = collision3_ray(ctx, along, 100.0f, L_ACTOR | L_WALL | L_ZONE);
    g.ray_walls = collision3_ray(ctx, along, 100.0f, L_WALL);
    g.ray_short = collision3_ray(ctx, along, 1.0f, L_ACTOR | L_WALL | L_ZONE);
    g.ray_skip = collision3_ray(ctx, along, 100.0f, L_ACTOR | L_WALL | L_ZONE, g_ignore);
    Array<Hit3> all = array_in<Hit3>(mem_scratch());
    g.ray_all = collision3_ray_all(ctx, along, 100.0f, L_ACTOR | L_WALL | L_ZONE, all);
    for (u32 i = 0; i < all.len && i < 4; ++i) { g.all[i] = all[i].entity; g.all_t[i] = all[i].t; }
    convex3 ball = convex3_of(sphere3{point3{-10, 1, 0}, 0.5f});
    g.cast = collision3_cast(ctx, ball, vec3{20, 0, 0}, L_WALL);
    g.cast_free = collision3_cast(ctx, ball, vec3{0, 20, 0}, L_WALL);
    Array<Handle> over = array_in<Handle>(mem_scratch());
    g.overlapped = collision3_overlap(ctx, convex3_of(aabb3{point3{-6, 0, -1}, point3{5.5f, 2, 1}}), L_ACTOR | L_WALL, over);
    for (u32 i = 0; i < over.len && i < 4; ++i) g.over[i] = over[i];
}

constinit const SystemDesc k_systems[] = {
    {.name = ".query", .phase = Phase::PostSim, .fn = sys_query, .reads = "*[Collider3].Transform3, *[Collider3].Collider3"},
};
constinit const HandlerDesc k_handlers[] = {
    {.name = ".on_begin", KV_ON(Overlap3Begin, on_begin), .phase = Phase::PostSim},
    {.name = ".on_end", KV_ON(Overlap3End, on_end), .phase = Phase::PostSim},
};
KV_MODULE_DEFINE(k_b) = {.name = "b", .ktables = k_ktables, .systems = k_systems, .handlers = k_handlers};

} // namespace

void test_bodies3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("bodies3");
    const ModuleDesc* const list[] = {&sprite_module, &scene_module, &scene3_module, &debug3_module, &collision3_module, &k_b};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KTable* actors = engine_ktable(e, "b.actor");
    KTable* walls = engine_ktable(e, "b.wall");
    KTable* zones = engine_ktable(e, "b.zone");
    u64 tick = 0;
    auto run = [&]() { e.phases.run_tick(e, e.events, 1.0 / 60.0, tick++); };
    auto at = [&](KTable* t, Handle h) -> point3& { return t->get<Transform3>(h)->position; };

    // ---- a sensor hears a body arrive and leave, the tick it does ----------------------------
    Handle man = actors->spawn(transform3_at(point3{0, 1, 0}), collider3_body(collider3_capsule(0.4f, 1.8f, L_ACTOR, L_WALL | L_ZONE), Body3::Solid));
    Handle zone = zones->spawn(transform3_at(point3{5, 1, 0}), collider3_box(vec3{1, 1, 1}, L_ZONE, L_ACTOR));
    g = Seen{};
    run();
    KV_CHECK(c, g.begins == 0 && collision3_pair_count(e) == 0);
    at(actors, man).x = 3.7f; // the capsule's side at 4.1, past the zone's face at 4
    run();
    KV_CHECK(c, g.begins == 1 && g.ends == 0 && collision3_pair_count(e) == 1);
    KV_CHECK(c, (g.begin_a == man && g.begin_b == zone) || (g.begin_a == zone && g.begin_b == man));
    KV_CHECK(c, g.begin_a.bits < g.begin_b.bits); // canonical
    run();
    KV_CHECK(c, g.begins == 1); // still in: nothing new
    at(actors, man).x = 3.5f; // its side at 3.9
    run();
    KV_CHECK(c, g.ends == 1 && collision3_pair_count(e) == 0);

    // ---- layers and masks ---------------------------------------------------------------------
    // A second zone that accepts walls only: the actor walks through it unheard.
    Handle wall_zone = zones->spawn(transform3_at(point3{0, 1, 5}), collider3_box(vec3{1, 1, 1}, L_ZONE, L_WALL));
    g = Seen{};
    at(actors, man) = point3{0, 1, 5};
    run();
    KV_CHECK(c, g.begins == 0);
    zones->get<Collider3>(wall_zone)->mask = L_ACTOR;
    run();
    KV_CHECK(c, g.begins == 1);
    zones->destroy(wall_zone);
    engine_apply_commands(e);
    g = Seen{};
    run();
    KV_CHECK(c, g.ends == 0 && collision3_pair_count(e) == 0); // the end of a pair with a dead entity is dropped

    // ---- a box turns with its transform; a capsule keeps its axis --------------------------------
    // A plank 4 long on x beside a ball at z = 1.5: apart until it is turned a quarter about y.
    at(actors, man) = point3{0, 1, 0};
    Handle plank = walls->spawn(transform3_at(point3{20, 0, 0}), collider3_body(collider3_box(vec3{2, 0.1f, 0.1f}, L_WALL, L_ZONE), Body3::Solid));
    Handle ball = zones->spawn(transform3_at(point3{20, 0, 1.5f}), collider3_sphere(0.2f, L_ZONE, L_WALL));
    g = Seen{};
    run();
    KV_CHECK(c, g.begins == 0);
    walls->get<Transform3>(plank)->rotation = quat_axis_angle(vec3_y(), KV_PI * 0.5f);
    run();
    KV_CHECK(c, g.begins == 1);
    // A box's offset turns with it; scale does nothing.
    convex3 off = collider3_shape(collider3_body(collider3_box(vec3{1, 1, 1}, 1, 1), Body3::Solid, vec3{2, 0, 0}),
                                 transform3_at(point3{0, 0, 0}, quat_axis_angle(vec3_y(), KV_PI * 0.5f), vec3{5, 5, 5}));
    KV_CHECK(c, nearly(off.p[0], point3{0, 0, -2}) && off.half == (vec3{1, 1, 1}));
    // A capsule turned on its side by its transform is still upright; `axis` lays it down.
    Collider3 cap = collider3_capsule(0.5f, 3.0f, 1, 1);
    convex3 up = collider3_shape(cap, transform3_at(point3{0, 0, 0}, quat_axis_angle(vec3_z(), KV_PI * 0.5f)));
    KV_CHECK(c, nearly(up.p[0], point3{0, -1, 0}) && nearly(up.p[1], point3{0, 1, 0}) && up.radius == 0.5f);
    cap.axis = 0;
    KV_CHECK(c, nearly(collider3_shape(cap, transform3_at(point3{0, 0, 0})).p[1], point3{1, 0, 0}));
    walls->destroy(plank);
    zones->destroy(ball);
    engine_apply_commands(e);

    // ---- rays, casts, overlaps -------------------------------------------------------------------
    // Along +x at y = 1 from x = -10: the zone's face at x = -5, the man's side at -0.4, a wall's
    // face at 3, a second wall at 6.
    at(zones, zone) = point3{-4, 1, 0}; // [-5, -3]
    Handle wall = walls->spawn(transform3_at(point3{3.5f, 1, 0}), collider3_body(collider3_box(vec3{0.5f, 2, 2}, L_WALL, L_ACTOR), Body3::Solid));
    Handle far_wall = walls->spawn(transform3_at(point3{6.5f, 1, 0}), collider3_body(collider3_box(vec3{0.5f, 2, 2}, L_WALL, L_ACTOR), Body3::Solid));
    g = Seen{};
    g_ignore = zone;
    run();
    KV_CHECK(c, g.ray.hit && g.ray.entity == zone && nearly(g.ray.t, 2.5f) && nearly(g.ray.point, point3{-5, 1, 0}) && nearly(g.ray.normal, vec3{-1, 0, 0}));
    KV_CHECK(c, g.ray_walls.entity == wall && nearly(g.ray_walls.t, 6.5f));               // by layer
    KV_CHECK(c, !g.ray_short.hit && g.ray_short.entity.is_null() && g.ray_short.t == 1.0f); // out of reach
    KV_CHECK(c, g.ray_skip.entity == man && nearly(g.ray_skip.t, 4.8f));                    // not the ignored one
    KV_CHECK(c, g.ray_all == 4 && g.all[0] == zone && g.all[1] == man && g.all[2] == wall && g.all[3] == far_wall);
    KV_CHECK(c, g.all_t[0] < g.all_t[1] && g.all_t[1] < g.all_t[2] && g.all_t[2] < g.all_t[3]);
    // The ball's front starts at -9.5 and meets the wall at 3: 12.5 of 20, less the tolerance.
    KV_CHECK(c, g.cast.hit && g.cast.entity == wall && nearly(g.cast.normal, vec3{-1, 0, 0}));
    KV_CHECK(c, g.cast.t * 20.0f <= 12.5f && g.cast.t * 20.0f >= 12.5f - 2.0f * k_cast3_tolerance);
    KV_CHECK(c, !g.cast_free.hit && g.cast_free.t == 1.0f);
    KV_CHECK(c, g.overlapped == 2 && g.over[0] == man && g.over[1] == wall); // ktable and slot order; not the zone's layer, not the far wall

    // ---- a fresh sim forgets the pairs --------------------------------------------------------------
    at(actors, man) = point3{-4, 1, 0}; // in the zone
    g = Seen{};
    run();
    KV_CHECK(c, g.begins == 1);
    KV_CHECK(c, collision3_stats(e)->colliders == 4 && collision3_stats(e)->groups == 3);

    engine_shutdown(e);
}
