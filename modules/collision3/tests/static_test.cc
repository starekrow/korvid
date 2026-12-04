// The static world in an engine: a baked block installed answers rays and casts beside the
// colliders, the nearer of the two winning and the world first at a tie; a block placed
// (turned and moved) answers where it was put, its normals turned with it; layers pick its
// shapes; a block stops answering when its owner dies and when it is removed; a block the
// reader refuses is not installed.
#include "korvid/collision3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"
#include "korvid/debug3/module.h"
#include "korvid/lok/static3.h"
#include "korvid/scene/module.h"
#include "korvid/scene3/module.h"
#include "korvid/sprite/module.h"

namespace {

using namespace kv;

constinit const KTableDesc k_ktables[] = {
    {.name = ".prop", .components = "Transform3, Collider3", .capacity = 16},
};

constexpr u32 L_GROUND = 0x1, L_PROP = 0x2, L_WALL = 0x4;

struct Asked {
    Hit3 down, down_props, side, cast, cast_wall, far_down;
    bool in_floor, above_floor;
    u32  all;
    bool all_world_first;
};
constinit Asked g = {};
constinit f32 g_x = 0.0f; // where the queries look, so a placed block can be asked where it went
constinit f32 g_side_y = 1.0f;
constinit vec3 g_side_dir = {1.0f, 0.0f, 0.0f};

void sys_ask(TickContext& ctx) {
    MemScope scope;
    g.down = collision3_ray(ctx, ray3{point3{g_x, 5, 0}, vec3{0, -1, 0}}, 20.0f, L_GROUND | L_PROP | L_WALL);
    g.down_props = collision3_ray(ctx, ray3{point3{g_x, 5, 0}, vec3{0, -1, 0}}, 20.0f, L_PROP);
    g.side = collision3_ray(ctx, ray3{point3{g_x, g_side_y, 0}, g_side_dir}, 20.0f, L_WALL);
    g.far_down = collision3_ray(ctx, ray3{point3{g_x + 50, 5, 0}, vec3{0, -1, 0}}, 20.0f, L_GROUND);
    convex3 man = convex3_of(capsule3{point3{g_x, 2.4f, 0}, point3{g_x, 3.4f, 0}, 0.4f}); // its feet at y = 2
    g.cast = collision3_cast(ctx, man, vec3{0, -5, 0}, L_GROUND);
    g.cast_wall = collision3_cast(ctx, man, vec3{10, 0, 0}, L_WALL);
    g.in_floor = collision3_static_overlaps(ctx, convex3_of(sphere3{point3{g_x, 0.1f, 0}, 0.3f}), L_GROUND);
    g.above_floor = collision3_static_overlaps(ctx, convex3_of(sphere3{point3{g_x, 1.0f, 0}, 0.3f}), L_GROUND);
    Array<Hit3> all = array_in<Hit3>(mem_scratch());
    g.all = collision3_ray_all(ctx, ray3{point3{g_x, 5, 0}, vec3{0, -1, 0}}, 20.0f, L_GROUND | L_PROP, all);
    g.all_world_first = all.len && all[0].world;
}

constinit const SystemDesc k_systems[] = {
    {.name = ".ask", .phase = Phase::PostSim, .fn = sys_ask, .reads = "*[Collider3].Transform3, *[Collider3].Collider3"},
};
KV_MODULE_DEFINE(k_w) = {.name = "w", .ktables = k_ktables, .systems = k_systems};

// A floor 10 m square at y = 0 (surface 7), and a wall across x = 3 facing -x (surface 9).
void make_block(Array<u8>& bytes) {
    Static3Writer w;
    w.init(mem_general());
    u32 a = w.add_vertex(point3{-5, 0, -5}), b = w.add_vertex(point3{5, 0, -5}), c = w.add_vertex(point3{5, 0, 5}), d = w.add_vertex(point3{-5, 0, 5});
    w.add_triangle(a, c, b, L_GROUND, 7);
    w.add_triangle(a, d, c, L_GROUND, 7);
    u32 e = w.add_vertex(point3{3, 0, -5}), f = w.add_vertex(point3{3, 4, -5}), h = w.add_vertex(point3{3, 4, 5}), i = w.add_vertex(point3{3, 0, 5});
    w.add_triangle(e, f, h, L_WALL, 9);
    w.add_triangle(e, h, i, L_WALL, 9);
    w.write(bytes);
    w.free();
}

} // namespace

void test_static3_world(kv::TestCtx& c) {
    using namespace kv;
    c.begin("static world");
    const ModuleDesc* const list[] = {&sprite_module, &scene_module, &scene3_module, &debug3_module, &collision3_module, &k_w};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KTable* props = engine_ktable(e, "w.prop");
    u64 tick = 0;
    auto run = [&]() { e.phases.run_tick(e, e.events, 1.0 / 60.0, tick++); };
    Array<u8> bytes;
    bytes.alloc = mem_general();
    make_block(bytes);

    // ---- nothing installed: nothing there ------------------------------------------------------
    g = Asked{};
    g_x = 0.0f;
    run();
    KV_CHECK(c, !g.down.hit && !g.cast.hit && !g.in_floor && collision3_static_count(e) == 0);

    // ---- installed at the origin ---------------------------------------------------------------
    u32 id = collision3_static_add(e, bytes.data, bytes.len);
    KV_CHECK(c, id != 0 && collision3_static_count(e) == 1);
    run();
    KV_CHECK(c, g.down.hit && g.down.world && g.down.entity.is_null() && nearly(g.down.t, 5.0f) && g.down.surface == 7 && nearly(g.down.normal, vec3{0, 1, 0}));
    KV_CHECK(c, !g.down_props.hit);                                                    // not the floor's layer
    KV_CHECK(c, g.side.hit && g.side.surface == 9 && nearly(g.side.t, 3.0f) && nearly(g.side.normal, vec3{-1, 0, 0}));
    KV_CHECK(c, !g.far_down.hit);                                                      // past the floor's edge
    KV_CHECK(c, g.cast.hit && g.cast.world && g.cast.surface == 7 && nearly(g.cast.normal, vec3{0, 1, 0}));
    KV_CHECK(c, g.cast.t * 5.0f <= 2.0f && g.cast.t * 5.0f >= 2.0f - 2.0f * k_cast3_tolerance);
    KV_CHECK(c, g.cast_wall.hit && nearly(g.cast_wall.t * 10.0f, 2.6f, 1e-3f));       // its side at 0.4, the wall at 3
    KV_CHECK(c, g.in_floor && !g.above_floor);

    // ---- beside colliders: the nearer wins, and the world goes first at a tie -------------------
    Handle crate = props->spawn(transform3_at(point3{0, 0.5f, 0}), collider3_body(collider3_box(vec3{0.5f, 0.5f, 0.5f}, L_PROP, L_PROP), Body3::Solid));
    run();
    KV_CHECK(c, g.down.hit && !g.down.world && g.down.entity == crate && nearly(g.down.t, 4.0f) && g.down.surface == 0);
    KV_CHECK(c, g.all == 2 && !g.all_world_first);
    // A plate lying in the floor's plane: its top is the floor's height, and the floor is first.
    *props->get<Collider3>(crate) = collider3_body(collider3_box(vec3{0.5f, 0.5f, 0.5f}, L_PROP, L_PROP), Body3::Solid, vec3{0, -1.0f, 0});
    run();
    KV_CHECK(c, g.down.hit && g.down.world && g.all == 2 && g.all_world_first);
    props->destroy(crate);
    engine_apply_commands(e);

    // ---- removed -----------------------------------------------------------------------------------
    collision3_static_remove(e, id);
    collision3_static_remove(e, 999); // not one: ignored
    run();
    KV_CHECK(c, !g.down.hit && collision3_static_count(e) == 0);

    // ---- placed: a quarter turn about +y and 100 m along x -----------------------------------------
    // The wall that crossed x = 3 facing -x now crosses z = -3 facing +z, around x = 100.
    Handle owner = props->spawn(transform3_at(point3{100, 0, 0}), collider3_sphere(0.1f, 0, 0));
    u32 placed = collision3_static_add(e, bytes.data, bytes.len, placement3_at(point3{100, 2, 0}, quat_axis_angle(vec3_y(), KV_PI * 0.5f)), owner);
    KV_CHECK(c, placed != 0 && placed != id);
    g_x = 100.0f;
    run();
    KV_CHECK(c, g.down.hit && g.down.world && nearly(g.down.t, 3.0f) && nearly(g.down.point, point3{100, 2, 0}, 1e-4f) && nearly(g.down.normal, vec3{0, 1, 0}, 1e-4f));
    KV_CHECK(c, !g.side.hit); // nothing across +x from here any more
    g_side_y = 3.0f;
    g_side_dir = vec3{0, 0, -1};
    run();
    KV_CHECK(c, g.side.hit && g.side.surface == 9 && nearly(g.side.t, 3.0f, 1e-4f) && nearly(g.side.normal, vec3{0, 0, 1}, 1e-4f));
    // A capsule lowered onto it from above lands on y = 2.
    KV_CHECK(c, g.cast.hit && g.cast.t * 5.0f <= 1e-3f); // its feet are at 2 already: touching, going in
    // ---- its owner dies: it stops answering ------------------------------------------------------
    props->destroy(owner);
    engine_apply_commands(e);
    run();
    KV_CHECK(c, !g.down.hit && collision3_static_count(e) == 0);

    // ---- refused: not installed --------------------------------------------------------------------
    bytes[4] = 9; // another version
    KV_CHECK(c, collision3_static_add(e, bytes.data, bytes.len) == 0 && collision3_static_count(e) == 0);

    bytes.free();
    engine_shutdown(e);
}
