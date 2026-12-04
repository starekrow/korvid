// warren: 3D slice 3's example (docs/PRDs/3D-Slice-3-PRD.md).
//
// A level laid out in Tiled (assets/maps/hall.tmj) from a kit made in Blender
// (assets/kit), cooked by goldberg into a .lok and loaded by `level` through level3: its
// pieces are rows, its colliders collision3's static world, its torches lights, and its
// one spawn point where the player starts. The player is a capsule with a Character3: the
// arrows (or W A S D, or a stick) walk it, the game adds gravity while it is off the
// ground, and collision3 does the rest: walls, the stairs a step at a time, the ramp, the
// edge of the dais. The camera follows from a fixed angle.
//
// A save of the map, with `goldberg watch` running, is the level again a moment later: the
// build's entry is then "reload" and the player stays where it stood.
//
// --demo walks a round of the hall by itself: up the stairs, along the dais, down the ramp.
#include "korvid/warren/module.h"
#include "korvid/camera3/camera3.h"
#include "korvid/collision3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/frameloop/frameloop.h"
#include "korvid/level/level.h"
#include "korvid/level3/level3.h"
#include "korvid/math/fields3.h"
#include "korvid/math/math3.h"
#include "korvid/mesh3/mesh3.h"
#include "korvid/mesh3/shapes.h"
#include "korvid/platform_hid/actions.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene/parent.h"
#include "korvid/scene3/transform3.h"
#include <string.h>

namespace kv {

// What the player's walk keeps from tick to tick: sim state, beside its body.
struct Walker {
    vec3 velocity;      // meters a second; y is its fall
    f32  heading = 0.0f; // radians about +y: the way it faces
};

namespace {

constexpr f32 kSpeed   = 3.5f;  // meters a second
constexpr f32 kGravity = 18.0f; // heavier than the world's: a game's fall, not a stone's
constexpr u32 L_WORLD = 1, L_BODY = 2;
constexpr color kDark{0.02f, 0.02f, 0.03f, 1.0f};

struct Game {
    bool   demo = false;
    Handle capsule, sphere;       // meshes
    Handle cloth, skin;           // materials
    Handle player;
};

constinit const InputActionDesc k_actions[] = {
    {"move", ActionKind::Axis2, "keys Up Down Left Right, keys W S A D, stick left, dpad"},
};

// The demo's round of the hall, as places to walk to in turn (assets/maps/hall.tmj: the
// stairs are at cell (7, 3), the ramp at (8, 3), the dais north of them).
constinit const point3 k_round[] = {
    point3{15, 0, 9}, point3{15, 0, 7.4f}, point3{15, 1, 4}, point3{17, 1, 4}, point3{17, 1, 5.8f}, point3{17, 0, 9}, point3{9, 0, 12}, point3{5, 0, 9},
};

vec3 intent(const Game& g, const InputActions* actions, point3 at, u64 tick) {
    if (g.demo) {
        // Each place for three seconds: long enough to get there, and then it waits.
        const point3& to = k_round[(tick / 180) % KV_COUNTOF(k_round)];
        vec3 d{to.x - at.x, 0.0f, to.z - at.z};
        return length(d) > 0.15f ? normalize(d) : vec3{};
    }
    if (!actions) return vec3{};
    vec2 axis = action_axis(*actions, actions->find("move"));
    return vec3{axis.x, 0.0f, -axis.y}; // up on the stick is north, which is -z
}

// Phase Sim, before collision3.resolve (it writes the intents the resolve reads): the
// player's walk. The game owns the velocity: it falls while it is not on the ground.
void warren_walk(TickContext& ctx) {
    Game& g = ctx.state_as<Game>();
    KTable& players = *ctx.write_ktable("warren.player");
    Transform3* at = players.get<Transform3>(g.player);
    if (!at) return;
    Walker& w = *players.get<Walker>(g.player);
    const Character3& ch = *players.get<Character3>(g.player);
    f32 dt = (f32)ctx.dt;
    vec3 want = intent(g, ctx.resource<const InputActions>("input.actions"), at->position, ctx.tick) * kSpeed;
    f32 ease = clampf(12.0f * dt, 0.0f, 1.0f);
    w.velocity.x += (want.x - w.velocity.x) * ease;
    w.velocity.z += (want.z - w.velocity.z) * ease;
    w.velocity.y = ch.grounded ? 0.0f : w.velocity.y - kGravity * dt;
    players.get<Move3>(g.player)->delta = w.velocity * dt;
    if (length_sq(want) > 0.01f) {
        f32 to = atan2(-want.x, -want.z), turn = to - w.heading;
        while (turn > KV_PI) turn -= 2.0f * KV_PI;
        while (turn < -KV_PI) turn += 2.0f * KV_PI;
        w.heading += turn * clampf(10.0f * dt, 0.0f, 1.0f);
        at->rotation = quat_axis_angle(vec3_y(), w.heading);
    }
}

// The level is in: its pieces, static world and lights by level3, and the player at its
// spawn point, or where it stood if this is the level again after a save.
void on_build(TickContext& ctx, Span<const LevelBuild> builds) {
    Game& g = ctx.state_as<Game>();
    Engine& e = *ctx.engine;
    for (const LevelBuild& b : builds) {
        if (level3_spawn(ctx, b).is_null()) continue;
        const LokView* v = level3_view(e);
        KTable& players = *ctx.write_ktable("warren.player");
        bool again = !strcmp(b.entry, "reload") && players.valid(g.player);
        if (again) { KV_INFO("warren", "the level again: the player stays where it stood"); continue; }
        if (players.valid(g.player)) ctx.destroy(g.player);
        point3 feet{2, 0, 2};
        if (const LokEntity* start = level3_entity_find(e, "start")) feet = level3_entity_placement(*start).position;
        else KV_WARN("warren", "the level has no entity named 'start': the player starts at (2, 0, 2)");
        LokAgent agent = v ? v->agent : LokAgent{};
        // Its position is its middle; a little above the floor, and the first ticks land it.
        g.player = players.spawn(transform3_at(feet + vec3{0, agent.height * 0.5f + 0.02f, 0}),
                                 collider3_body(collider3_capsule(agent.radius, agent.height, L_BODY, L_BODY | L_WORLD), Body3::Kinematic),
                                 Move3{}, MoveResult3{}, character3_of(agent.step_height, agent.slope_limit, 0.25f), Walker{});
        KTable& parts = *ctx.write_ktable("warren.part");
        Parent on;
        on.parent = g.player;
        // The capsule mesh is 1.2 tall and 0.7 across: scaled to the agent's.
        parts.spawn(Transform3{}, local3_at(point3{}, quat{}, vec3{agent.radius / 0.35f, agent.height / 1.2f * 0.82f, agent.radius / 0.35f}), on, mesh3_of(g.capsule, g.cloth));
        parts.spawn(Transform3{}, local3_at(point3{0, agent.height * 0.5f - 0.12f, -0.08f}, quat{}, vec3{0.34f, 0.34f, 0.34f}), on, mesh3_of(g.sphere, g.skin));
        if (Camera3* cam = ctx.resource<Camera3>("camera3.camera")) {
            cam->follow = g.player;
            cam->offset = camera3_orbit(point3{0, 0.4f, 0}, 0.0f, 0.95f, 13.0f);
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
        KV_INFO("warren", "%s. %u entities in the level.", g.demo ? "Demo: the player walks a round by itself" : "Arrows or W A S D walk", level3_entities(e).len);
    }
}

// Asked to leave (the window closed, Escape, --run-ticks): it leaves. A handler, so that a
// level still loading does not hold it.
void on_exit(TickContext& ctx, Span<const ExitRequested>) { engine_request_quit(*ctx.engine); }

bool warren_startup(Engine& engine, ModuleInstance& self) {
    Game* g = arena_push<Game>(self.arena);
    if (!g) return false;
    self.set_state(g);
    g->demo = frameloop_flag(engine, "--demo");
    Renderer* r = renderer_get(engine);
    if (!r || !renderer3_supported(r)) { KV_ERROR("warren", "the renderer bound to this build has no 3D half yet"); return false; }
    MeshData m;
    g->capsule = renderer3_mesh_create(r, shape3_capsule(m, 0.35f, 1.2f, 20, 6).desc());
    g->sphere = renderer3_mesh_create(r, shape3_sphere(m, 0.5f, 20, 10).desc());
    m.free();
    Material3Desc cloth;
    cloth.name = "warren.cloth";
    cloth.base_color = color_rgba(0.16f, 0.32f, 0.7f);
    cloth.roughness = 0.8f;
    g->cloth = renderer3_material_create(r, cloth);
    Material3Desc skin;
    skin.name = "warren.skin";
    skin.base_color = color_rgba(0.9f, 0.74f, 0.6f);
    skin.roughness = 0.7f;
    g->skin = renderer3_material_create(r, skin);
    if (!input_actions(engine, k_actions)) return false;
    static constinit const LevelDesc k_levels[] = {{"hall", "warren/maps/hall.lok", 0}};
    LevelConfig levels;
    levels.levels = k_levels;
    levels.load = level3_load;
    return level_catalog(engine, levels) && level_request(engine, "hall");
}

constinit const FieldDesc k_walker_fields[] = {KV_FIELDS(Walker, velocity, heading)};
constinit const ComponentDesc k_components[] = {KV_COMPONENT(Walker, k_walker_fields)};

constinit const KTableDesc k_ktables[] = {
    {.name = ".player", .components = "Transform3, Collider3, Move3, MoveResult3, Character3, Walker", .capacity = 4},
    // What the player is drawn as: rows under it, which no tick reads.
    {.name = ".part", .components = "Transform3, Local3, Parent, Mesh3", .capacity = 16, .cosmetic = true},
};

constinit const SystemDesc k_systems[] = {
    {.name = ".walk", .phase = Phase::Sim, .fn = warren_walk, .reads = "input.actions", .writes = ".player"},
};
constinit const HandlerDesc k_handlers[] = {
    {.name = ".exit", KV_ON(ExitRequested, on_exit), .phase = Phase::PreSim},
    {.name = ".build", KV_ON(LevelBuild, on_build), .phase = Phase::Sim, .writes = ".player, .part, level3.root, level3.piece, level3.light, camera3.camera"},
};

} // namespace

KV_MODULE_DEFINE(warren_module) = {
    .name       = "warren",
    .components = k_components,
    .ktables    = k_ktables,
    .systems    = k_systems,
    .handlers   = k_handlers,
    .startup    = warren_startup,
    .memory     = {.reserve = 64 * 1024},
};

} // namespace kv
