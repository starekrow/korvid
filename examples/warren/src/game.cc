// warren: 3D slice 3's example (docs/PRDs/3D-Slice-3-PRD.md).
//
// A level laid out in Tiled (assets/maps/hall.tmj) from a kit made in Blender
// (assets/kit), cooked by goldberg into a .lok and a .nok and loaded by `level` through
// level3: its pieces are rows, its colliders collision3's static world, its torches lights,
// its navmesh nav3's, and its entities the game's: the spawn point where the player starts,
// and crates (class "prop") it makes solid.
//
// The player is a capsule with a Character3. The arrows (or W A S D, or a stick) walk it;
// a click on the ground walks it there, round the walls, by a path on the navmesh; a click
// on a crate picks the crate. The click is a ray in the world (camera3's pointer) cast
// against the colliders in the sim, so the sim never sees a pixel, and a recording carries
// the ray. The game adds gravity while the player is off the ground, and collision3 does
// the rest: walls, the stairs a step at a time, the ramp, the edge of the dais.
//
// A save of the map, with `goldberg watch` running, is the level again a moment later: the
// build's entry is then "reload" and the player stays where it stood.
//
// --demo walks a round of the hall by itself, by paths: up the stairs, along the dais, down
// the ramp. --bench N adds N more capsules, each walking from place to place by paths.
#include "korvid/warren/module.h"
#include "korvid/asset/sound.h"
#include "korvid/audio3/audio3.h"
#include "korvid/camera3/camera3.h"
#include "korvid/collision3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/random.h"
#include "korvid/debug3/debug3.h"
#include "korvid/frameloop/frameloop.h"
#include "korvid/level/level.h"
#include "korvid/level3/level3.h"
#include "korvid/math/fields3.h"
#include "korvid/math/math3.h"
#include "korvid/mesh3/mesh3.h"
#include "korvid/mesh3/shapes.h"
#include "korvid/nav3/nav3.h"
#include "korvid/platform_hid/actions.h"
#include "korvid/platform_hid/values.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene/parent.h"
#include "korvid/scene3/transform3.h"
#include <stdlib.h>
#include <string.h>

namespace kv {

// What a walker keeps from tick to tick: sim state, beside its body.
struct Walker {
    vec3 velocity;       // meters a second; y is its fall
    f32  heading = 0.0f; // radians about +y: the way it faces
};

namespace {

constexpr f32 kSpeed   = 3.5f;  // meters a second
constexpr f32 kGravity = 18.0f; // heavier than the world's: a game's fall, not a stone's
constexpr u32 L_WORLD = 1, L_BODY = 2, L_PROP = 4, L_PLAYER = 8;
constexpr u32 kBenchMax = 2048, kCorners = 24, kProps = 32, kTorches = 16;
constexpr color kDark{0.02f, 0.02f, 0.03f, 1.0f};

// A way to walk: corners from the navmesh, and which is next.
struct Route {
    point3 corners[kCorners];
    u32    count = 0, next = 0;
};

// One of --bench's walkers: its row, where it is going, and its own run of places.
struct Mob {
    Handle h;
    Route  route;
    Rng    rng;
    u32    rest = 0; // ticks before it asks for a way again
};

struct Game {
    bool   demo = false;
    u32    bench = 0;
    Handle capsule, sphere, box;       // meshes
    Handle cloth, skin, wood, mob;     // materials
    Handle player;
    Handle nav;                        // the level's navmesh
    Route  route;                      // where a click sent the player
    u32    demo_stop = 0;              // the demo's next place
    f32    demo_ray[7] = {0, 9, 0, 0, -1, 0, 0}; // the demo's pointer: where it last clicked
    Handle props[kProps];
    char   prop_names[kProps][24] = {};
    u32    prop_count = 0;
    i32    picked = -1;                // the crate last clicked
    Array<Mob> mobs;
    Handle crackle;                    // the torches' sound, the level's
    Handle torches[kTorches];          // each torch's, playing
    u32    torch_count = 0;
};

constinit const InputActionDesc k_actions[] = {
    {"move", ActionKind::Axis2, "keys Up Down Left Right, keys W S A D, stick left, dpad"},
    {"click", ActionKind::Button, "mouse left"},
};

// The demo's round of the hall (assets/maps/hall.tmj): places it asks the navmesh the way
// to in turn. The dais is north-east, the stairs at cell (7, 3), the ramp at (8, 3).
constinit const point3 k_round[] = {
    point3{15, 1, 4}, point3{17, 1, 2.5f}, point3{17, 0, 10}, point3{5, 0, 12}, point3{3, 0, 3}, point3{11, 0, 9},
};

// The route from `from` to `to`, by the navmesh; none if there is no way.
void route_to(TickContext& ctx, const Game& g, point3 from, point3 to, Route* r) {
    MemScope scope;
    Array<point3> corners = array_in<point3>(mem_scratch());
    u32 n = nav3_path(ctx, g.nav, from, to, corners);
    r->count = n < kCorners ? n : kCorners;
    r->next = 0;
    for (u32 i = 0; i < r->count; ++i) r->corners[i] = corners[i];
}

// A walker's tick: `want` is where it would go (meters a second, level); it eases toward
// that, falls while it is off the ground, and turns to face its way.
void walk(KTable& table, Handle h, vec3 want, f32 dt) {
    Transform3* at = table.get<Transform3>(h);
    Walker& w = *table.get<Walker>(h);
    const Character3& ch = *table.get<Character3>(h);
    f32 ease = clampf(12.0f * dt, 0.0f, 1.0f);
    w.velocity.x += (want.x - w.velocity.x) * ease;
    w.velocity.z += (want.z - w.velocity.z) * ease;
    w.velocity.y = ch.grounded ? 0.0f : w.velocity.y - kGravity * dt;
    table.get<Move3>(h)->delta = w.velocity * dt;
    if (length_sq(want) > 0.01f) {
        f32 to = atan2(-want.x, -want.z), turn = to - w.heading;
        while (turn > KV_PI) turn -= 2.0f * KV_PI;
        while (turn < -KV_PI) turn += 2.0f * KV_PI;
        w.heading += turn * clampf(10.0f * dt, 0.0f, 1.0f);
        at->rotation = quat_axis_angle(vec3_y(), w.heading);
    }
}

// Phase Input, before the sample: the demo plays as a player would, through the input. It
// holds the stick still and clicks: at the next place of its round when the last way is
// walked, and now and then at a crate. A click is the `click` action and a pointer ray
// straight down at the place, both overrides, so the walk system cannot tell it from a
// mouse, a recording of a demo is a recording of clicks, and in a replay it stands down.
void warren_demo(TickContext& ctx) {
    Game& g = ctx.state_as<Game>();
    Engine& e = *ctx.engine;
    if (!g.demo || frameloop_replaying(e)) return;
    input_action_override(e, "move", true, vec2{});
    bool click = false;
    const KTable* players = ctx.read_ktable("warren.player");
    if (players->valid(g.player) && g.route.next >= g.route.count && ctx.tick % 30 == 0) {
        u32 stop = g.demo_stop++;
        point3 at = k_round[(stop - stop / 4) % KV_COUNTOF(k_round)];
        if (stop % 4 == 3 && g.prop_count) { // every fourth click is at a crate, and picks it
            const Transform3* crate = ctx.read_ktable("warren.prop")->get<Transform3>(g.props[(stop / 4) % g.prop_count]);
            if (crate) at = crate->position;
        }
        f32 ray[7] = {at.x, 9.0f, at.z, 0.0f, -1.0f, 0.0f, 1.0f};
        memcpy(g.demo_ray, ray, sizeof ray);
        click = true;
    }
    input_action_override(e, "click", click);
    input_value_override(e, "camera3.pointer", g.demo_ray, 7); // every tick: the mouse has no say
}

// Phase Sim, before collision3.resolve (it writes the intents the resolve reads): the
// player's walk, by the arrows or along the way a click chose; the click; and the bench.
void warren_walk(TickContext& ctx) {
    Game& g = ctx.state_as<Game>();
    KTable& players = *ctx.write_ktable("warren.player");
    Transform3* at = players.get<Transform3>(g.player);
    if (!at) return;
    f32 dt = (f32)ctx.dt;
    const LokView* level = level3_view(*ctx.engine);
    f32 half = level ? level->agent.height * 0.5f : 0.9f;
    point3 feet = at->position - vec3{0, half, 0};
    const InputActions* actions = ctx.resource<const InputActions>("input.actions");

    // The click: a ray in the world, cast here against the colliders. A crate is picked;
    // the ground is somewhere to walk to.
    const Pointer3* pointer = ctx.resource<const Pointer3>("camera3.pointer");
    if (actions && pointer && pointer->over > 0.0f && action_pressed(*actions, actions->find("click"))) {
        Hit3 hit = collision3_ray(ctx, pointer->ray, 200.0f, L_WORLD | L_PROP, g.player);
        if (hit.hit && !hit.world) {
            for (u32 i = 0; i < g.prop_count; ++i)
                if (g.props[i] == hit.entity) { g.picked = (i32)i; KV_INFO("warren", "picked %s", g.prop_names[i]); }
        } else if (hit.hit) {
            route_to(ctx, g, feet, hit.point, &g.route);
            if (!g.route.count) KV_INFO("warren", "no way there");
        }
    }

    // The arrows have it, and drop the way a click chose; else the way's next corner.
    vec3 want{};
    vec2 axis = actions ? action_axis(*actions, actions->find("move")) : vec2{};
    if (axis.x != 0.0f || axis.y != 0.0f) {
        want = vec3{axis.x, 0.0f, -axis.y} * kSpeed; // up on the stick is north, which is -z
        g.route.count = 0;
    } else if (g.route.next < g.route.count) {
        want = nav3_follow(Span<const point3>(g.route.corners, g.route.count), &g.route.next, feet, kSpeed, dt) / dt;
    }
    walk(players, g.player, want, dt);

    // The bench: each walks its way; a few of those that have none ask for one, to a place
    // of its own choosing, each tick.
    KTable& mobs = *ctx.write_ktable("warren.mob");
    u32 asked = 0;
    for (Mob& m : g.mobs) {
        Transform3* mt = mobs.get<Transform3>(m.h);
        if (!mt) continue;
        point3 mf = mt->position - vec3{0, half, 0};
        vec3 go{};
        if (m.route.next < m.route.count) go = nav3_follow(Span<const point3>(m.route.corners, m.route.count), &m.route.next, mf, kSpeed * 0.8f, dt) / dt;
        else if (m.rest) --m.rest;
        else if (asked < 8 && level) {
            const aabb3& box = level->statics.box;
            point3 to{m.rng.range(box.min.x, box.max.x), m.rng.range(0.0f, 1.2f), m.rng.range(box.min.z, box.max.z)};
            route_to(ctx, g, mf, to, &m.route);
            m.rest = 20 + m.rng.below(60);
            ++asked;
        }
        walk(mobs, m.h, go, dt);
    }

#if KV_DEV
    if (g.picked >= 0)
        if (KTable* props = ctx.engine ? engine_ktable(*ctx.engine, "warren.prop") : nullptr)
            if (const Transform3* pt = props->get<Transform3>(g.props[g.picked]))
                debug3_convex(ctx, collider3_shape(*props->get<Collider3>(g.props[g.picked]), *pt), debug3_style(color_rgba(1.0f, 0.9f, 0.2f), 3.0f, Depth3::OnTop));
#endif
}

// The level's files are being read: its navmesh with them, into the level's scope.
void on_loading(TickContext& ctx, Span<const LevelLoading> loads) {
    Game& g = ctx.state_as<Game>();
    for (const LevelLoading& l : loads) {
        g.nav = nav3_load(*ctx.engine, "warren/maps/hall.nok", l.scope);
        g.crackle = asset_load_sound(*ctx.engine, "warren/sounds/torch.wav", l.scope);
    }
}

// The level is in: its pieces, static world and lights by level3; its crates made solid;
// and the player at its spawn point, or where it stood if this is the level again after a
// save.
void on_build(TickContext& ctx, Span<const LevelBuild> builds) {
    Game& g = ctx.state_as<Game>();
    Engine& e = *ctx.engine;
    for (const LevelBuild& b : builds) {
        if (level3_spawn(ctx, b).is_null()) continue;
        const LokView* v = level3_view(e);
        LokAgent agent = v ? v->agent : LokAgent{};
        g.route.count = 0;

        // The props: each a solid box where the map has it, and a box to see.
        KTable& props = *ctx.write_ktable("warren.prop");
        props.destroy_all();
        g.prop_count = 0;
        g.picked = -1;
        for (const LokEntity& ent : level3_entities(e)) {
            if (strcmp(level3_entity_class(e, ent), "prop") || g.prop_count == kProps) continue;
            vec3 size{ent.size[0], ent.size[1], ent.size[2]};
            Placement3 at = level3_entity_placement(ent);
            at.scale = size; // the box mesh is a meter each way; a collider takes no scale
            g.props[g.prop_count] = props.spawn(Transform3{at}, collider3_body(collider3_box(size * 0.5f, L_PROP, L_BODY | L_PLAYER), Body3::Solid), mesh3_of(g.box, g.wood));
            format(g.prop_names[g.prop_count], sizeof g.prop_names[0], "%s", level3_entity_name(e, ent));
            ++g.prop_count;
        }

        // The torches crackle from where they hang: a sound at each of the level's lights,
        // heard by distance and side. The level again is its torches again.
        for (u32 i = 0; i < g.torch_count; ++i) audio3_stop(ctx, g.torches[i]);
        g.torch_count = 0;
        KTable& lights = *ctx.write_ktable("level3.light");
        for (u32 i = 0; i < lights.rows() && g.torch_count < kTorches; ++i) {
            if (!lights.is_alive(i)) continue;
            Sound3Play crackle;
            crackle.sound = g.crackle; crackle.at = lights.get<Transform3>(lights.handle_at(i))->position;
            crackle.volume = 0.7f; crackle.min = 1.5f; crackle.max = 14.0f; crackle.loop = true;
            crackle.pitch = 0.92f + 0.04f * (f32)(g.torch_count % 5); // no two quite alike
            g.torches[g.torch_count++] = audio3_play(ctx, crackle);
        }

        KTable& players = *ctx.write_ktable("warren.player");
        bool again = !strcmp(b.entry, "reload") && players.valid(g.player);
        if (again) { KV_INFO("warren", "the level again: the player stays where it stood"); continue; }
        if (players.valid(g.player)) ctx.destroy(g.player);
        point3 feet{2, 0, 2};
        if (const LokEntity* start = level3_entity_find(e, "start")) feet = level3_entity_placement(*start).position;
        else KV_WARN("warren", "the level has no entity named 'start': the player starts at (2, 0, 2)");
        // Its position is its middle; a little above the floor, and the first ticks land it.
        Collider3 body = collider3_body(collider3_capsule(agent.radius, agent.height, L_PLAYER, L_WORLD | L_BODY | L_PROP), Body3::Kinematic);
        Character3 legs = character3_of(agent.step_height, agent.slope_limit, 0.25f);
        g.player = players.spawn(transform3_at(feet + vec3{0, agent.height * 0.5f + 0.02f, 0}), body, Move3{}, MoveResult3{}, legs, Walker{});
        KTable& parts = *ctx.write_ktable("warren.part");
        Parent on;
        on.parent = g.player;
        // The capsule mesh is 1.2 tall and 0.7 across: scaled to the agent's.
        vec3 fit{agent.radius / 0.35f, agent.height / 1.2f * 0.82f, agent.radius / 0.35f};
        parts.spawn(Transform3{}, local3_at(point3{}, quat{}, fit), on, mesh3_of(g.capsule, g.cloth));
        parts.spawn(Transform3{}, local3_at(point3{0, agent.height * 0.5f - 0.12f, -0.08f}, quat{}, vec3{0.34f, 0.34f, 0.34f}), on, mesh3_of(g.sphere, g.skin));

        // The bench: N more, on a lattice over the level's floor, each with its own run of places.
        KTable& mobs = *ctx.write_ktable("warren.mob");
        mobs.destroy_all();
        g.mobs.clear();
        Rng seed = Rng::seeded(0x3a77e2, 7);
        aabb3 box = v ? v->statics.box : aabb3{};
        body.layer = L_BODY;
        body.mask = L_WORLD | L_PLAYER | L_PROP; // the world, the player and the crates, not each other
        for (u32 i = 0; i < g.bench; ++i) {
            u32 side = 1;
            while (side * side < g.bench) ++side;
            point3 at{box.min.x + 1.5f + (box.max.x - box.min.x - 3.0f) * ((f32)(i % side) + 0.5f) / (f32)side, 1.2f + agent.height * 0.5f,
                      box.min.z + 1.5f + (box.max.z - box.min.z - 3.0f) * ((f32)(i / side) + 0.5f) / (f32)side};
            Mob m;
            Transform3 t = transform3_at(at, quat{}, fit);
            m.h = mobs.spawn(t, body, Move3{}, legs, Walker{}, mesh3_of(g.capsule, g.mob));
            m.rng = Rng::seeded(seed.next(), i);
            m.rest = i % 40;
            g.mobs.push(m);
        }

        if (Camera3* cam = ctx.resource<Camera3>("camera3.camera")) {
            cam->follow = g.player;
            cam->offset = camera3_orbit(point3{0, 0.4f, 0}, 0.0f, 0.95f, 13.0f);
            // Heard from where the player stands, turned as the camera looks.
            if (Listener3* ear = ctx.resource<Listener3>("audio3.listener")) { ear->follow = g.player; ear->rotation = cam->offset.rotation; }
            cam->offset_in_world = true;
            cam->fov_y = 0.8f;
            cam->clear = true;
            cam->clear_color = kDark;
            // Underground: a little light from nowhere, the torches the level's own, and the
            // dark beyond them.
            Environment3& env = cam->env;
            env.hemisphere = true;
            env.ambient = color_rgba(0.10f, 0.10f, 0.13f);
            env.ambient_ground = color_rgba(0.04f, 0.035f, 0.03f);
            env.sun_count = 0;
            env.fog = Fog3::Exp2;
            env.fog_color = kDark;
            env.fog_density = 0.02f;
        }
        KV_INFO("warren", "%s. %u crates to pick.%s", g.demo ? "Demo: the player walks a round by itself" : "Arrows or W A S D walk; a click walks there, or picks a crate",
                g.prop_count, g.bench ? " The bench's walkers wander by paths." : "");
    }
}

// Asked to leave (the window closed, Escape, --run-ticks): it leaves. A handler, so that a
// level still loading does not hold it.
void on_exit(TickContext& ctx, Span<const ExitRequested>) { engine_request_quit(*ctx.engine); }

bool warren_startup(Engine& engine, ModuleInstance& self) {
    Game* g = arena_push<Game>(self.arena);
    if (!g) return false;
    self.set_state(g);
    g->mobs.alloc = &self.general;
    g->demo = frameloop_flag(engine, "--demo");
    if (const char* n = frameloop_option(engine, "--bench")) {
        long v = strtol(n, nullptr, 10);
        g->bench = v < 0 ? 0 : v > (long)kBenchMax ? kBenchMax : (u32)v;
    }
    Renderer* r = renderer_get(engine);
    if (!r || !renderer3_supported(r)) { KV_ERROR("warren", "the renderer bound to this build has no 3D half yet"); return false; }
    MeshData m;
    g->capsule = renderer3_mesh_create(r, shape3_capsule(m, 0.35f, 1.2f, 20, 6).desc());
    g->sphere = renderer3_mesh_create(r, shape3_sphere(m, 0.5f, 20, 10).desc());
    g->box = renderer3_mesh_create(r, shape3_box(m, vec3{1, 1, 1}).desc());
    m.free();
    auto material = [&](const char* name, color c, f32 roughness) {
        Material3Desc d;
        d.name = name;
        d.base_color = c;
        d.roughness = roughness;
        return renderer3_material_create(r, d);
    };
    g->cloth = material("warren.cloth", color_rgba(0.16f, 0.32f, 0.7f), 0.8f);
    g->skin = material("warren.skin", color_rgba(0.9f, 0.74f, 0.6f), 0.7f);
    g->wood = material("warren.crate", color_rgba(0.5f, 0.33f, 0.16f), 0.75f);
    g->mob = material("warren.mob", color_rgba(0.6f, 0.2f, 0.18f), 0.8f);
    if (!input_actions(engine, k_actions)) return false;
    static constinit const LevelDesc k_levels[] = {{"hall", "warren/maps/hall.lok", 0}};
    LevelConfig levels;
    levels.levels = k_levels;
    levels.load = level3_load;
    return level_catalog(engine, levels) && level_request(engine, "hall");
}

void warren_shutdown(Engine&, ModuleInstance& self) {
    if (Game* g = self.state_as<Game>()) g->mobs.free();
}

constinit const FieldDesc k_walker_fields[] = {KV_FIELDS(Walker, velocity, heading)};
constinit const ComponentDesc k_components[] = {KV_COMPONENT(Walker, k_walker_fields)};

constinit const KTableDesc k_ktables[] = {
    {.name = ".player", .components = "Transform3, Collider3, Move3, MoveResult3, Character3, Walker", .capacity = 4},
    // What the player is drawn as: rows under it, which no tick reads.
    {.name = ".part", .components = "Transform3, Local3, Parent, Mesh3", .capacity = 16, .cosmetic = true},
    {.name = ".prop", .components = "Transform3, Collider3, Mesh3", .capacity = kProps},
    {.name = ".mob", .components = "Transform3, Collider3, Move3, Character3, Walker, Mesh3", .capacity = kBenchMax},
};

constinit const SystemDesc k_systems[] = {
    {.name = ".demo", .phase = Phase::Input, .fn = warren_demo, .reads = ".player, .prop", .before = "input.sample", .main_thread = true},
    {.name = ".walk", .phase = Phase::Sim, .fn = warren_walk,
     .reads = "input.actions, camera3.pointer, *[Collider3].Collider3, .prop.Transform3",
     .writes = ".player, .mob, nav3.query",
     .appends = "debug3.shapes"},
};
constinit const HandlerDesc k_handlers[] = {
    {.name = ".exit", KV_ON(ExitRequested, on_exit), .phase = Phase::PreSim},
    {.name = ".loading", KV_ON(LevelLoading, on_loading), .phase = Phase::Sim},
    {.name = ".build", KV_ON(LevelBuild, on_build), .phase = Phase::Sim,
     .writes = ".player, .part, .prop, .mob, level3.root, level3.piece, level3.light, camera3.camera, audio3.listener",
     .appends = "audio3.sounds"},
};

} // namespace

KV_MODULE_DEFINE(warren_module) = {
    .name       = "warren",
    .components = k_components,
    .ktables    = k_ktables,
    .systems    = k_systems,
    .handlers   = k_handlers,
    .startup    = warren_startup,
    .shutdown   = warren_shutdown,
    .memory     = {.reserve = 256 * 1024},
};

} // namespace kv
