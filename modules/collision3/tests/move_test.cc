// Bodies that move by intent, each case in a level of its own made here: a ball stops a
// skin short of a wall, slides along it, wedges in a corner without drifting, never
// tunnels, and leaves what it starts inside but goes no deeper; two movers resolve in
// order; a pusher moves a pushable ball at its pace and stops with it at a wall; a child
// moves its Local3; a kinematic box stands as a solid. Then the character: it lands and
// stands still for a thousand ticks; climbs a staircase a step at a time at full speed and
// comes down it without leaving the ground; refuses a step a hair too high; walks up a
// ramp under its limit and not one over it, and slides down that one when dropped on it;
// crosses the seams between floor pieces as if they were not there; stops at a corridor
// narrower than itself and does not creep into it; rides a platform up, down and sideways;
// jumps; walks off a ledge and falls. And the same run twice is the same bits.
#include "korvid/collision3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"
#include "korvid/core/format.h"
#include "korvid/debug3/module.h"
#include "korvid/lok/static3.h"
#include "korvid/scene/module.h"
#include "korvid/scene3/module.h"
#include "korvid/sprite/module.h"

namespace {

using namespace kv;

constinit const KTableDesc k_ktables[] = {
    {.name = ".man",   .components = "Transform3, Collider3, Move3, MoveResult3, Character3", .capacity = 16},
    {.name = ".ball",  .components = "Transform3, Collider3, Move3, MoveResult3", .capacity = 16},
    {.name = ".block", .components = "Transform3, Collider3", .capacity = 16},
    {.name = ".kid",   .components = "Transform3, Local3, Parent, Collider3, Move3", .capacity = 4},
    {.name = ".root",  .components = "Transform3", .capacity = 4},
};
// A solid its game moves: the lift's step this tick, written in Sim as a game's system
// would, so that the previous copy of its Transform3 is where the last tick left it.
constinit Handle g_lift = {};
constinit vec3 g_lift_step = {};
void sys_lift(TickContext& ctx) {
    if (g_lift.is_null() || g_lift_step == vec3{}) return;
    if (Transform3* t = ctx.write_ktable("mv.block")->get<Transform3>(g_lift)) t->position += g_lift_step;
}
constinit const SystemDesc k_systems[] = {
    {.name = ".lift", .phase = Phase::Sim, .fn = sys_lift, .writes = ".block"},
};
KV_MODULE_DEFINE(k_mv) = {.name = "mv", .ktables = k_ktables, .systems = k_systems};

constexpr u32 L_WORLD = 0x1, L_BODY = 0x2;
constexpr f32 kDt = 1.0f / 60.0f;
constexpr f32 kMm = 1e-3f;

// A box of the static world, as twelve triangles.
void add_box(Static3Writer& w, point3 lo, point3 hi, u32 surface = 0) {
    u32 v[8];
    for (u32 i = 0; i < 8; ++i) v[i] = w.add_vertex(point3{i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z});
    const u8 quads[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
    for (const u8* q : quads) {
        w.add_triangle(v[q[0]], v[q[1]], v[q[2]], L_WORLD, surface);
        w.add_triangle(v[q[0]], v[q[2]], v[q[3]], L_WORLD, surface);
    }
}
// A quad, two triangles, wound to face up when a, b, c, d go counter-clockwise from above.
void add_quad(Static3Writer& w, point3 a, point3 b, point3 c, point3 d, u32 surface = 0) {
    u32 va = w.add_vertex(a), vb = w.add_vertex(b), vc = w.add_vertex(c), vd = w.add_vertex(d);
    w.add_triangle(va, vb, vc, L_WORLD, surface);
    w.add_triangle(va, vc, vd, L_WORLD, surface);
}

Collider3 ball(Body3 body, f32 radius, u8 flags = 0) { return collider3_body(collider3_sphere(radius, L_BODY, L_BODY | L_WORLD), body, vec3{}, flags); }
// A man 1.8 m tall, 0.6 across: his position is his middle, his feet 0.9 under it.
Collider3 man() { return collider3_body(collider3_capsule(0.3f, 1.8f, L_BODY, L_BODY | L_WORLD), Body3::Kinematic); }

u64 mix(u64 h, f32 v) {
    u32 b = __builtin_bit_cast(u32, v);
    for (i32 i = 0; i < 4; i++) { h ^= (b >> (8 * i)) & 0xff; h *= 0x100000001b3ull; }
    return h;
}

// The whole test, so that it can be run twice and its positions compared by their bits.
u64 run_all(kv::TestCtx* c) {
#define CHECK(x) do { if (c) KV_CHECK(*c, x); } while (0)
    const ModuleDesc* const list[] = {&sprite_module, &scene_module, &scene3_module, &debug3_module, &collision3_module, &k_mv};
    Engine e;
    bool up = engine_init(e, list);
    CHECK(up);
    if (!up) return 0;
    KTable* men = engine_ktable(e, "mv.man");
    KTable* balls = engine_ktable(e, "mv.ball");
    KTable* blocks = engine_ktable(e, "mv.block");
    u64 tick = 0, hash = 0xcbf29ce484222325ull;
    auto run = [&]() { e.phases.run_tick(e, e.events, 1.0 / 60.0, tick++); };
    auto pos = [&](KTable* t, Handle h) -> point3& { return t->get<Transform3>(h)->position; };
    auto go = [&](KTable* t, Handle h, vec3 d) { t->get<Move3>(h)->delta = d; };
    auto note = [&](point3 p) { hash = mix(mix(mix(hash, p.x), p.y), p.z); };
    auto clear = [&]() { men->destroy_all(); balls->destroy_all(); blocks->destroy_all(); engine_apply_commands(e); };
    Array<u8> bytes;
    bytes.alloc = mem_general();
    u32 level = 0;
    auto build = [&](Static3Writer& w) {
        if (level) collision3_static_remove(e, level);
        bytes.clear();
        w.write(bytes);
        w.free();
        level = collision3_static_add(e, bytes.data, bytes.len);
        CHECK(level != 0);
    };
    // A character walked at a speed for some ticks, the way a game does it: it owns the
    // velocity, falls while it is not grounded and stops falling when it is. `air` counts the
    // ticks it ended off the ground.
    f32 vy = 0.0f;
    auto walk = [&](Handle h, f32 vx, f32 vz, u32 ticks, u32* air = nullptr, f32 jump = 0.0f) {
        for (u32 i = 0; i < ticks; ++i) {
            const Character3* ch = men->get<Character3>(h);
            if (ch->grounded) vy = 0.0f; else vy -= 9.8f * kDt;
            if (jump > 0.0f && i == 0) vy = jump;
            go(men, h, vec3{vx * kDt, vy * kDt, vz * kDt});
            run();
            if (air && !men->get<Character3>(h)->grounded) ++*air;
        }
    };
    auto spawn_man = [&](point3 feet, Character3 ch = character3_of()) {
        vy = 0.0f;
        Handle h = men->spawn(transform3_at(feet + vec3{0, 0.9f + 0.01f, 0}), man(), Move3{}, MoveResult3{}, ch);
        walk(h, 0, 0, 30); // let him land
        return h;
    };

    // ================= plain bodies ===============================================================
    {
        Static3Writer w;
        w.init(mem_general());
        add_box(w, point3{5, -5, -5}, point3{5.2f, 5, 5}, 3);     // a wall across x = 5
        add_box(w, point3{-5, -5, 5}, point3{5.2f, 5, 5.2f});     // and one across z = 5: a corner
        build(w);
    }
    // ---- a skin short of the wall; along it; no drift in the corner ---------------------------------
    Handle b = balls->spawn(transform3_at(point3{0, 0, 0}), ball(Body3::Kinematic, 0.5f), Move3{}, MoveResult3{});
    go(balls, b, vec3{10, 0, 0}); run();
    const MoveResult3* res = balls->get<MoveResult3>(b);
    CHECK(pos(balls, b).x <= 4.5f - 0.5f * kMm && pos(balls, b).x >= 4.5f - 1.5f * kMm); // its side a millimeter from x = 5
    CHECK(res->hit && res->world && res->blocker.is_null() && res->surface == 3 && nearly(res->normal, vec3{-1, 0, 0}, 1e-3f));
    CHECK(res->asked == (vec3{10, 0, 0}) && nearly(res->moved.x, pos(balls, b).x, 1e-5f));
    CHECK(balls->get<Move3>(b)->delta == vec3{}); // the intent lasted a tick
    f32 x_at_wall = pos(balls, b).x;
    go(balls, b, vec3{1, 0, 2}); run(); // into the wall and along it: the along part is kept
    CHECK(nearly(pos(balls, b).x, x_at_wall, 1e-4f) && nearly(pos(balls, b).z, 2.0f, 3.0f * kMm));
    for (u32 i = 0; i < 20; ++i) { go(balls, b, vec3{0.3f, 0, 0.3f}); run(); } // into the corner
    point3 wedged = pos(balls, b);
    CHECK(wedged.x <= 4.5f && wedged.z <= 4.5f && wedged.x > 4.49f && wedged.z > 4.49f);
    for (u32 i = 0; i < 1000; ++i) { go(balls, b, vec3{0.3f, 0, 0.3f}); run(); }
    CHECK(distance(pos(balls, b), wedged) < 0.1f * kMm); // a thousand ticks pushed into it: where it was
    note(pos(balls, b));
    // ---- nothing tunnels; from inside, out and never deeper ------------------------------------------
    pos(balls, b) = point3{0, 0, 0};
    go(balls, b, vec3{1000, 0, 0}); run();
    CHECK(pos(balls, b).x < 4.5f && pos(balls, b).x > 4.49f);
    pos(balls, b) = point3{4.8f, 0, 0}; // its side 0.3 into the wall
    go(balls, b, vec3{0.1f, 0, 0}); run();
    CHECK(pos(balls, b).x == 4.8f && balls->get<MoveResult3>(b)->hit);
    go(balls, b, vec3{-1.0f, 0, 0}); run();
    CHECK(nearly(pos(balls, b).x, 3.8f, 1e-5f));
    // ---- two movers: ktable and slot order; the second sees where the first ended -------------------
    pos(balls, b) = point3{0, 0, 0};
    Handle b2 = balls->spawn(transform3_at(point3{3, 0, 0}), ball(Body3::Kinematic, 0.5f), Move3{}, MoveResult3{});
    go(balls, b, vec3{1.5f, 0, 0}); go(balls, b2, vec3{-1.5f, 0, 0}); run();
    CHECK(nearly(pos(balls, b).x, 1.5f, 1e-5f) && pos(balls, b2).x > 2.5f && pos(balls, b2).x < 2.5f + 2.0f * kMm); // the first took the gap
    CHECK(balls->get<MoveResult3>(b2)->blocker == b && !balls->get<MoveResult3>(b2)->world && !balls->get<MoveResult3>(b)->hit);
    note(pos(balls, b2));
    balls->destroy_all(); engine_apply_commands(e);
    // ---- pushing: at the pace, by what the pusher gains; stopped with it at the wall ---------------
    Handle pusher = balls->spawn(transform3_at(point3{0, 0, 0}), ball(Body3::Kinematic, 0.5f, Collider3Pusher), Move3{}, MoveResult3{});
    Collider3 heavy = ball(Body3::Solid, 0.5f, Collider3Pushable);
    heavy.pace = 0.5f;
    Handle boulder = balls->spawn(transform3_at(point3{1.5f, 0, 0}), heavy, Move3{}, MoveResult3{});
    go(balls, pusher, vec3{1.5f, 0, 0}); run(); // 0.5 to reach it, 1.0 left: the boulder goes 0.5
    CHECK(nearly(pos(balls, boulder).x, 2.0f, 2.0f * kMm) && nearly(pos(balls, pusher).x, 1.0f, 3.0f * kMm));
    const MoveResult3* pr = balls->get<MoveResult3>(pusher);
    const MoveResult3* br = balls->get<MoveResult3>(boulder);
    CHECK(pr->pushed == boulder && br->pushed_by == pusher && br->displaced && nearly(br->moved.x, 0.5f, 2.0f * kMm));
    CHECK(collision3_stats(e)->pushes == 1 && collision3_stats(e)->bodies == 2);
    balls->get<Collider3>(pusher)->flags = 0; // not a pusher: it stops
    f32 boulder_x = pos(balls, boulder).x;
    go(balls, pusher, vec3{1.0f, 0, 0}); run();
    CHECK(pos(balls, boulder).x == boulder_x && balls->get<MoveResult3>(pusher)->blocker == boulder);
    balls->get<Collider3>(pusher)->flags = Collider3Pusher;
    for (u32 i = 0; i < 40; ++i) { go(balls, pusher, vec3{0.5f, 0, 0}); run(); } // to the wall at x = 5 and no further
    CHECK(pos(balls, boulder).x < 4.5f && pos(balls, boulder).x > 4.49f && pos(balls, pusher).x < 3.5f && pos(balls, pusher).x > 3.49f);
    note(pos(balls, pusher));
    balls->destroy_all(); engine_apply_commands(e);
    // ---- a child moves its Local3 by the same delta; a kinematic box stands as a solid -------------
    KTable* kids = engine_ktable(e, "mv.kid");
    Handle root = engine_ktable(e, "mv.root")->spawn(transform3_at(point3{0, 20, 0}));
    Handle kid = kids->spawn(transform3_at(point3{0, 20, 0}), local3_at(point3{0, 0, 0}), Parent{root}, ball(Body3::Kinematic, 0.2f), Move3{});
    kids->get<Move3>(kid)->delta = vec3{0, 0, 2}; run();
    CHECK(kids->get<Local3>(kid)->position.z == 2.0f && kids->get<Transform3>(kid)->position.z == 2.0f);
    kids->destroy(kid);
    Handle crate = balls->spawn(transform3_at(point3{0, 30, 0}), collider3_body(collider3_box(vec3{0.5f, 0.5f, 0.5f}, L_BODY, L_BODY), Body3::Kinematic), Move3{}, MoveResult3{});
    go(balls, crate, vec3{1, 0, 0}); run();
    CHECK(pos(balls, crate).x == 0.0f); // refused, by name, in the log
    clear();

    // ================= the character ==============================================================
    // ---- lands, stands, and does not drift ---------------------------------------------------------
    {
        Static3Writer w;
        w.init(mem_general());
        add_quad(w, point3{-10, 0, 10}, point3{10, 0, 10}, point3{10, 0, -10}, point3{-10, 0, -10}, 5);
        build(w);
    }
    Handle m = spawn_man(point3{0, 0, 0});
    const Character3* ch = men->get<Character3>(m);
    CHECK(ch->grounded && ch->ground_world && ch->ground.is_null() && ch->ground_surface == 5 && nearly(ch->ground_normal, vec3{0, 1, 0}, 1e-4f));
    f32 standing = pos(men, m).y;
    CHECK(standing >= 0.9f && standing <= 0.9f + 2.0f * kMm);
    u32 air = 0;
    walk(m, 0, 0, 1000, &air);
    CHECK(air == 0 && pos(men, m).y == standing && pos(men, m).x == 0.0f);
    // Walking: the full speed, on the ground all the way; and a jump leaves it and comes back.
    walk(m, 3.0f, 0, 60, &air);
    CHECK(air == 0 && nearly(pos(men, m).x, 3.0f, 1e-3f) && nearly(pos(men, m).y, standing, kMm));
    walk(m, 0, 0, 1, &air, 4.0f);
    CHECK(air == 1 && pos(men, m).y > standing + 0.05f);
    walk(m, 0, 0, 80, nullptr);
    CHECK(men->get<Character3>(m)->grounded && nearly(pos(men, m).y, standing, kMm));
    note(pos(men, m));
    clear();

    // ---- a staircase, a step a hair too high, a ledge -------------------------------------------------
    // Eight steps of 0.25 up and 0.5 along from x = 2, a landing to x = 10, a drop of 2 m there;
    // and at z = 20 a single step of 0.31.
    {
        Static3Writer w;
        w.init(mem_general());
        add_quad(w, point3{-4, 0, 30}, point3{14, 0, 30}, point3{14, 0, -4}, point3{-4, 0, -4});
        for (u32 i = 0; i < 8; ++i) add_box(w, point3{2.0f + 0.5f * (f32)i, 0, -2}, point3{10, 0.25f * (f32)(i + 1), 2});
        add_box(w, point3{2, 0, 18}, point3{6, 0.31f, 22});
        build(w);
    }
    m = spawn_man(point3{0, 0, 0});
    air = 0;
    walk(m, 3.0f, 0, 140, &air); // 7 m: up the stairs (4 m of them) and onto the landing
    CHECK(air == 0);                                                // a step at a time, never off the ground
    CHECK(nearly(pos(men, m).x, 7.0f, 0.02f));                      // and at full speed
    CHECK(nearly(pos(men, m).y, 2.0f + 0.9f, 3.0f * kMm));
    note(pos(men, m));
    walk(m, -3.0f, 0, 140, &air);                                   // and down again without leaving it
    CHECK(air == 0 && nearly(pos(men, m).x, 0.0f, 0.02f) && nearly(pos(men, m).y, 0.9f, 3.0f * kMm));
    note(pos(men, m));
    walk(m, 3.0f, 0, 140, &air);
    walk(m, 3.0f, 0, 80, &air);                                     // on along the landing and off its end at x = 10
    CHECK(air > 0 && pos(men, m).x > 10.0f);                        // a 2 m drop is past the snap: he fell
    walk(m, 0, 0, 60);
    CHECK(men->get<Character3>(m)->grounded && nearly(pos(men, m).y, 0.9f, 3.0f * kMm));
    men->destroy(m); engine_apply_commands(e);
    m = spawn_man(point3{0, 0, 20});
    walk(m, 3.0f, 0, 120, &air);
    CHECK(pos(men, m).x < 2.0f - 0.3f + kMm && pos(men, m).x > 1.69f && nearly(pos(men, m).y, 0.9f, 3.0f * kMm)); // stopped at the riser
    const MoveResult3* mr = men->get<MoveResult3>(m);
    CHECK(mr->hit && mr->world && nearly(mr->normal, vec3{-1, 0, 0}, 1e-3f));
    men->get<Character3>(m)->step_height = 0.35f;                   // told he may, he does
    walk(m, 3.0f, 0, 30, &air);
    CHECK(pos(men, m).x > 2.0f && nearly(pos(men, m).y, 0.31f + 0.9f, 3.0f * kMm));
    note(pos(men, m));
    clear();

    // ---- ramps at each side of the limit --------------------------------------------------------------
    // From x = 2: at z = 0 a ramp of 40 degrees, at z = 10 one of 50; the limit is 45.
    {
        Static3Writer w;
        w.init(mem_general());
        add_quad(w, point3{-4, 0, 14}, point3{2, 0, 14}, point3{2, 0, -4}, point3{-4, 0, -4});
        f32 rise40 = 6.0f * tan(40.0f * KV_PI / 180.0f), rise50 = 6.0f * tan(50.0f * KV_PI / 180.0f);
        add_quad(w, point3{2, 0, 2}, point3{8, rise40, 2}, point3{8, rise40, -2}, point3{2, 0, -2});
        add_quad(w, point3{2, 0, 12}, point3{8, rise50, 12}, point3{8, rise50, 8}, point3{2, 0, 8});
        build(w);
    }
    m = spawn_man(point3{0, 0, 0});
    air = 0;
    walk(m, 3.0f, 0, 100, &air); // 5 m along: 3 m of it up the 40 degree ramp
    CHECK(air == 0 && nearly(pos(men, m).x, 5.0f, 0.02f) && pos(men, m).y > 0.9f + 2.0f);
    CHECK(men->get<Character3>(m)->ground_normal.y < 0.8f && men->get<Character3>(m)->ground_normal.y > 0.7f);
    note(pos(men, m));
    walk(m, -3.0f, 0, 100, &air); // and down it without leaving it
    CHECK(air == 0 && nearly(pos(men, m).y, 0.9f, 3.0f * kMm));
    men->destroy(m); engine_apply_commands(e);
    m = spawn_man(point3{0, 0, 10});
    walk(m, 3.0f, 0, 100, &air);
    CHECK(pos(men, m).x < 2.3f && nearly(pos(men, m).y, 0.9f, 5.0f * kMm) && men->get<Character3>(m)->grounded); // not up it, nor pushed up it
    note(pos(men, m));
    men->destroy(m); engine_apply_commands(e);
    // Dropped on the steep one: no ground to stand on, and down it he goes.
    vy = 0.0f;
    m = men->spawn(transform3_at(point3{5, 3.0f * tan(50.0f * KV_PI / 180.0f) + 1.6f, 10}), man(), Move3{}, MoveResult3{}, character3_of());
    walk(m, 0, 0, 20);
    f32 x_then = pos(men, m).x, y_then = pos(men, m).y;
    air = 0;
    walk(m, 0, 0, 20, &air);
    CHECK(air == 20 && pos(men, m).x < x_then - 0.05f && pos(men, m).y < y_then - 0.05f);
    walk(m, 0, 0, 200);
    CHECK(men->get<Character3>(m)->grounded && pos(men, m).x < 2.2f); // and stands at the foot of it
    clear();

    // ---- seams: a floor of pieces, triangles and hulls, walked across at full speed ------------------
    {
        Static3Writer w;
        w.init(mem_general());
        point3 slab[8];
        for (u32 i = 0; i < 8; ++i) slab[i] = point3{i & 1 ? 1.0f : -1.0f, i & 2 ? 0.0f : -0.5f, i & 4 ? 1.0f : -1.0f};
        Hull3Storage hs;
        hull3_build(slab, 8, &hs);
        hull3 hv = hull3_of(hs);
        for (i32 z = -6; z < 6; ++z)
            for (i32 x = -6; x < 6; ++x) {
                point3 lo{(f32)x * 2.0f, 0, (f32)z * 2.0f};
                // A checkerboard of the two: a quad of its own, or a slab that is a hull.
                if ((x + z) & 1) w.add_hull(hv, placement3_at(lo + vec3{1, 0, 1}), L_WORLD, 0);
                else add_quad(w, lo + vec3{0, 0, 2}, lo + vec3{2, 0, 2}, lo + vec3{2, 0, 0}, lo, 0);
            }
        build(w);
    }
    m = spawn_man(point3{-10, 0, -9.3f});
    air = 0;
    u32 snags = 0;
    for (u32 i = 0; i < 400; ++i) { // 20 m along x and 14 along z: across every kind of seam, at a slant
        walk(m, 3.0f, 2.1f, 1, &air);
        const MoveResult3* r2 = men->get<MoveResult3>(m);
        snags += r2->hit && fabs(r2->normal.y) < 0.99f; // anything met that was not the floor under him
    }
    CHECK(air == 0 && snags == 0);
    CHECK(nearly(pos(men, m).x, 10.0f, 0.01f) && nearly(pos(men, m).z, 4.7f, 0.01f) && nearly(pos(men, m).y, 0.9f, 3.0f * kMm));
    note(pos(men, m));
    clear();

    // ---- a corridor narrower than he is ---------------------------------------------------------------
    {
        Static3Writer w;
        w.init(mem_general());
        add_quad(w, point3{-4, 0, 4}, point3{12, 0, 4}, point3{12, 0, -4}, point3{-4, 0, -4});
        add_box(w, point3{3, 0, 0.25f}, point3{9, 3, 4});   // 0.5 m between them, and he is 0.6 across
        add_box(w, point3{3, 0, -4}, point3{9, 3, -0.25f});
        build(w);
    }
    m = spawn_man(point3{0, 0, 0});
    walk(m, 3.0f, 0, 120);
    point3 stuck = pos(men, m);
    CHECK(stuck.x < 3.0f && stuck.x > 2.6f && fabs(stuck.z) < kMm);
    walk(m, 3.0f, 0, 1000);
    CHECK(distance(pos(men, m), stuck) < 0.1f * kMm); // a thousand ticks walking at it: where he was
    walk(m, 3.0f, 1.0f, 300);                          // nor at a slant: he is in the notch between two corners
    CHECK(distance(pos(men, m), stuck) < 0.1f * kMm);
    walk(m, -1.0f, 2.0f, 60);                          // and he comes out of it the way he can
    CHECK(pos(men, m).x < stuck.x && pos(men, m).z > 1.5f);
    note(pos(men, m));
    clear();

    // ---- a platform: up, down and sideways ------------------------------------------------------------
    {
        Static3Writer w;
        w.init(mem_general());
        add_quad(w, point3{-4, 0, 4}, point3{4, 0, 4}, point3{4, 0, -4}, point3{-4, 0, -4});
        build(w);
    }
    // A slab 2 m square and 0.2 thick, its top at y = 1: a solid its game moves, a carrier.
    Handle lift = blocks->spawn(transform3_at(point3{0, 0.9f, 0}),
                                collider3_body(collider3_box(vec3{1, 0.1f, 1}, L_BODY, L_BODY), Body3::Solid, vec3{}, Collider3Carrier));
    g_lift = lift;
    m = spawn_man(point3{0.2f, 1.0f, -0.1f});
    CHECK(men->get<Character3>(m)->grounded && men->get<Character3>(m)->ground == lift && !men->get<Character3>(m)->ground_world);
    vec3 rel = pos(men, m) - pos(blocks, lift);
    air = 0;
    f32 worst = 0.0f;
    auto ride = [&](vec3 per_tick, u32 ticks) {
        for (u32 i = 0; i < ticks; ++i) {
            g_lift_step = per_tick;
            walk(m, 0, 0, 1, &air);
            f32 off = length((pos(men, m) - pos(blocks, lift)) - rel);
            if (off > worst) worst = off;
        }
    };
    ride(vec3{0, 0.03f, 0}, 100);  // up 3 m
    ride(vec3{0.04f, 0, 0.02f}, 100); // across
    ride(vec3{0, -0.03f, 0}, 60);  // down
    ride(vec3{-0.02f, 0.02f, 0}, 60); // and at a slant
    CHECK(air == 0 && worst < 3.0f * kMm);
    CHECK(men->get<Character3>(m)->ground == lift && men->get<MoveResult3>(m)->displaced);
    // He walks about on it while it moves, and steps off its edge to the floor when it is low.
    g_lift_step = vec3{0.02f, 0, 0};
    walk(m, 0, 1.0f, 30, &air);
    g_lift_step = vec3{};
    g_lift = Handle{};
    CHECK(air == 0 && nearly((pos(men, m) - pos(blocks, lift)).z, rel.z + 0.5f, 5.0f * kMm));
    note(pos(men, m));
    clear();

    if (level) collision3_static_remove(e, level);
    bytes.free();
    engine_shutdown(e);
    return hash;
#undef CHECK
}

} // namespace

void test_move3(kv::TestCtx& c) {
    c.begin("move3");
    u64 first = run_all(&c);
    // The same run again: the same positions, to the bit.
    u64 again = run_all(nullptr);
    KV_CHECK(c, first != 0 && first == again);
    // And the bits every build and platform must get (the constant was taken on Linux).
    const u64 want = 0xa9d265b57db7853cull;
    if (first != want) print_err("collision3: the moves hash to 0x%016llxull, not 0x%016llxull\n", (unsigned long long)first, (unsigned long long)want);
    KV_CHECK(c, first == want);
}
