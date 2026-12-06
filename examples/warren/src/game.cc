// warren: 3D slice 3's example (docs/PRDs/3D-Slice-3-PRD.md).
//
// Three levels, and doors between them. Two are laid out in Tiled (assets/maps/hall.tmj and
// deep.tmj) from a kit made in Blender (assets/kit); the third (assets/maps/crypt.glb) is a
// scene saved whole from Blender. goldberg cooks each into a .lok and a .nok, and `level`
// loads them through level3: their pieces are rows, their colliders collision3's static
// world, their torches lights, their navmeshes nav3's, and their entities the game's: spawn
// points, crates and urns (class "prop") it makes solid, triggers (class "trigger") it
// makes sensors, which are doors to another level, and a lift (class "lift").
//
// The player is a capsule with a Character3. The arrows (or W A S D, or a stick) walk it;
// a click on the ground walks it there, round the walls, by a path on the navmesh; a click
// on a prop picks it, and the HUD names it. The click is a ray in the world (camera3's
// pointer) cast against the colliders in the sim, so the sim never sees a pixel, and a
// recording carries the ray. The game adds gravity while the player is off the ground, and
// collision3 does the rest: walls, the stairs a step at a time, the ramp, the edge of the
// dais, and the lift, a solid the game moves that carries what stands on it.
//
// A save of a map, with `goldberg watch` running, is the level again a moment later: the
// build's entry is then "reload" and the player stays where it stood.
//
// --demo plays by itself, through the input: a round of each level by clicks, a crate now
// and then, a ride on the lift, and through the doors from level to level. --bench N adds
// N more walkers, each walking from place to place by paths.
//
// The player is drawn as Mixamo's character (3D slice 4: assets/hero), skinned: an Animator3
// beside its body plays idle, walk or run by its speed, crossfading at each change, and a
// swing on Space or the right button; a Pose3 keeps its right hand, and a sword hangs there
// by a Socket3. The bench's walkers are the same character, each with its own clip times.
// The capsule still walks: the skin is only drawn.
//
// 3D slice 5 (its milestone 6): everyone stands on a blob shadow (decal3) their meshes do not
// take; --no-fx turns decals off. --two is split screen: a second hero on the right half, on a
// pad or I J K L and U, each half a camera of its own, a click the hero's whose half it is in.
// Tab shows the minimap, a third camera from straight above in the top right corner, on which
// each hero is an icon (billboard3) on a view mask bit only the minimap sees.
// The torches burn, and Q (or a pad's West) throws a firebolt: a sim row flying straight, cast
// against the world each tick; where it lands, sparks and a scorch, which the sim never reads.
// The effects are Effekseer's samples standing in (assets/fx/SAMPLES.md), played fitted.
// Glass lanterns hang round the deep's torches and a glass case with a candle stands on the
// crypt's altar (assets/props, from Blender); ferns, roots and grass tufts grow in the deep.
#include "korvid/warren/module.h"
#include "korvid/anim3/anim3.h"
#include "korvid/asset/scope.h"
#include "korvid/asset/font.h"
#include "korvid/asset/sound.h"
#include "korvid/audio3/audio3.h"
#include "korvid/billboard3/billboard3.h"
#include "korvid/camera3/camera3.h"
#include "korvid/collision3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/random.h"
#include "korvid/debug3/debug3.h"
#include "korvid/decal3/module.h"
#include "korvid/dejavu/dejavu.h"
#include "korvid/frameloop/frameloop.h"
#include "korvid/level/level.h"
#include "korvid/level3/level3.h"
#include "korvid/math/fields3.h"
#include "korvid/math/math3.h"
#include "korvid/mesh3/mesh3.h"
#include "korvid/mesh3/shapes.h"
#include "korvid/model3/model3.h"
#include "korvid/nav3/nav3.h"
#include "korvid/particle3/module.h"
#include "korvid/platform_hid/actions.h"
#include "korvid/platform_hid/values.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene/parent.h"
#include "korvid/scene3/transform3.h"
#include "korvid/render/material.h"
#include "korvid/sprite/sprite.h"
#include "korvid/sprite/transform2.h"
#include "korvid/sprite_text/sprite_text.h"
#include <stdlib.h>
#include <string.h>

namespace kv {

// What a walker keeps from tick to tick: sim state, beside its body.
struct Walker {
    vec3 velocity;       // meters a second; y is its fall
    f32  heading = 0.0f; // radians about +y: the way it faces
};

// A firebolt in flight (3D slice 5): sim state, hashed. It flies straight until it meets the
// level, a body or a prop, or its time runs out.
struct Bolt {
    vec3 velocity;       // meters a second
    f32  life = 0.0f;    // seconds left
    u32  hero = 0;       // who threw it: it flies through them
};

namespace {

constexpr f32 kSpeed   = 3.5f;  // meters a second
constexpr f32 kMobSpeed = 1.7f; // the bench's: the walk clip's own pace
// The clips' own paces (the hips' travel a cycle before the import took it out): the rate a
// clip plays at is the walker's speed over its pace, so the feet keep to the ground.
constexpr f32 kWalkPace = 1.70f, kRunPace = 4.51f;
constexpr f32 kGravity = 18.0f; // heavier than the world's: a game's fall, not a stone's
constexpr u32 L_WORLD = 1, L_BODY = 2, L_PROP = 4, L_PLAYER = 8, L_TRIGGER = 16, L_LIFT = 32;
constexpr u32 kBenchMax = 2048, kCorners = 24, kProps = 32, kTorches = 16, kTriggers = 8;
constexpr u32 kHeroes = 2; // --two: a second hero, on the right half of the window
// View masks (3D slice 5): the minimap's own bit, which the halves leave out (the heroes'
// icons are on it alone).
constexpr u32 kMaskMap = 1u << 8;
constexpr color kDark{0.02f, 0.02f, 0.03f, 1.0f};
constexpr u32 kBolts = 16;
// The glass and foliage (3D slice 5): props.glb's nodes, placed by name.
enum Prop : u32 { PropLantern, PropCase, PropCandle, PropFlame, PropFern, PropRoots, PropKinds };
constexpr const char* k_prop_nodes[PropKinds] = {"lantern", "case", "candle", "flame", "fern", "roots"};
constexpr u32 kPropParts = 4, kScenery = 64, kGrass = 96;
constexpr f32 kBoltSpeed = 12.0f, kBoltLife = 1.5f, kBoltRadius = 0.15f, kThrowWait = 0.45f; // m/s, s, m, s

// The levels: a name to ask for, and the cooked level; its navmesh is beside it (.nok).
constinit const LevelDesc k_levels[] = {
    {"hall", "warren/maps/hall.lok", 0},
    {"deep", "warren/maps/deep.lok", 0},
    {"crypt", "warren/maps/crypt.lok", 0},
};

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

// Where the lift is in its round: resting down, rising, resting up, falling.
enum class LiftState : u8 { Down, Rising, Up, Falling };

// One click of the demo's round of a level: at an entity by name (a prop, the lift, a
// trigger, a spawn point), or else at a place. `ride`: stay on the lift until it has gone
// to its other end.
struct DemoStep {
    const char* name;
    point3      at;
    bool        ride = false;
};

// The rounds, by level, as the levels are laid out (make_maps.py, make_crypt.py). A cell of
// a Tiled map is 2 m: cell (x, z) is the place (2x + 1, 2z + 1).
constinit const DemoStep k_hall_round[] = { // the dais is north-east, the stairs at cell (7, 3), the ramp at (8, 3)
    {nullptr, point3{15, 1, 4}}, {nullptr, point3{17, 1, 2.5f}}, {nullptr, point3{17, 0, 10}}, {"crate_a", point3{}},
    {nullptr, point3{5, 0, 12}}, {nullptr, point3{3, 0, 3}}, {nullptr, point3{11, 0, 9}}, {"crate_b", point3{}},
    {"to_deep", point3{}},
};
constinit const DemoStep k_deep_round[] = { // the gallery along the north wall, 2 m up; the lift at cell (4, 3)
    {"lift", point3{}, true}, {nullptr, point3{3, 2, 3}}, {"crate_c", point3{}}, {nullptr, point3{13, 0, 9}},
    {"crate_d", point3{}}, {"crate_e", point3{}}, {"to_crypt", point3{}},
};
constinit const DemoStep k_deep_back[] = { // the way back to the hall, by the crates
    {nullptr, point3{13, 0, 5}}, {"crate_f", point3{}}, {"to_hall", point3{}},
};
constinit const DemoStep k_crypt_round[] = { // the platform at the west end, up a step; the door east
    {nullptr, point3{2, 0, -3.8f}}, {"urn_a", point3{}}, {nullptr, point3{-4.5f, 0.5f, -1.8f}}, {"urn_b", point3{}},
    {nullptr, point3{0, 0, 2}}, {"to_deep", point3{}},
};

struct Game {
    bool   demo = false;
    u32    bench = 0;
    bool   unskinned = false;              // --unskinned: the bench's meshes drawn as cooked, for the numbers
    Handle capsule, sphere, box;       // meshes
    Handle cloth, skin, wood, mob, iron; // materials
    // The hero (3D slice 4): its model and sword, held by each level's scope so a level is
    // not built before them; what of them is drawn; its clips; the sword's grip in the hand.
    Handle hero_model, sword_model;
    // The glass and foliage (3D slice 5): their model, held by each level's scope as the
    // hero's is, and each prop's primitives once it is in; the grass's sprite material.
    Handle props_model;
    Handle prop_mesh[PropKinds][kPropParts], prop_material[PropKinds][kPropParts];
    u32    prop_parts[PropKinds] = {};
    bool   props_in = false;
    Handle grass_material;
    Handle hero_mesh, hero_material;
    u32    hero_node = kAnim3None;
    u32    clip_idle = kAnim3None, clip_walk = kAnim3None, clip_run = kAnim3None, clip_swing = kAnim3None;
    Handle sword_mesh[2], sword_material[2];
    u32    sword_parts = 0;
    Placement3 grip;            // the sword in the hand joint's space
    Name   hand;
    Handle font;                       // the HUD's
    Handle hud;                        // its label
    // The heroes: the player, and with --two a second one, each with its way to walk (where
    // a click sent it), its actions' names and its color on the minimap.
    Handle player[kHeroes];
    Route  route[kHeroes];
    u32    heroes = 1;
    bool   two = false;                // --two: split screen, a second hero
    bool   no_fx = false;              // --no-fx: no decals (blob shadows, scorches) and no particles
    bool   map_on = false;             // the minimap (Tab), on from the start with --two
    Handle icon_material;              // the heroes' icons on the minimap: a sprite material
    u32    throw_wait[kHeroes] = {};   // ticks before a hero can throw again
    // The effects (3D slice 5): loaded from the .efkefc files' cooks, and played as copies made
    // to fit once those are in (fitted): the torch and the bolt looping, the impact once.
    Handle fx_torch_src, fx_bolt_src, fx_impact_src;
    Handle fx_torch, fx_bolt, fx_impact;
    Handle scorch;                     // the scorch mark's texture
    // Where bolts landed since the last frame, for the frame to put sparks and a scorch there.
    // Written by the sim, drained by warren.fx: nothing of it is read back.
    struct Landed { point3 at; vec3 normal; };
    Array<Landed> landed;
    u32    landings = 0;               // every landing's serial: its sparks' seed, its scorch's turn
    Handle nav;                        // the level's navmesh
    Span<const DemoStep> round;        // the demo's round of this level
    u32    demo_stop = 0;              // the demo's next click
    i32    demo_riding = -1;           // riding the lift: the state it was in when boarded (-1: not riding)
    f32    demo_ray[7] = {0, 9, 0, 0, -1, 0, 0}; // the demo's pointer: where it last clicked
    Handle props[kProps];
    char   prop_names[kProps][24] = {};
    u32    prop_count = 0;
    i32    picked = -1;                // the prop last clicked
    Handle triggers[kTriggers];        // the level's doors, as sensors
    const LokEntity* trigger_of[kTriggers] = {}; // and the entity each is, for its `to` and `entry`
    u32    trigger_count = 0;
    bool   leaving = false;            // a door asked for another level
    Handle lift;                       // the level's lift, if it has one
    point3 lift_top;                   // its middle when it is up
    f32    lift_height = 0.0f;         // how far it goes
    u32    lift_rest = 0, lift_travel = 0, lift_tick = 0; // ticks at each end, ticks between; its clock
    LiftState lift_state = LiftState::Down;
    Handle hum, lift_hum;              // its sound, the level's; playing
    Array<Mob> mobs;
    Handle crackle;                    // the torches' sound, the level's
    Handle torches[kTorches];          // each torch's, playing
    u32    torch_count = 0;
};

// The actions: the first hero's, the second's (--two), and the minimap's. Alone, the player
// has the keyboard, the mouse and a pad; with --two the pad (or I J K L, U) is the second
// hero's. The minimap's Tab is cosmetic and not recorded.
constinit const InputActionDesc k_actions[] = {
    {"move", ActionKind::Axis2, "keys Up Down Left Right, keys W S A D, stick left, dpad"},
    {"click", ActionKind::Button, "mouse left"},
    {"swing", ActionKind::Button, "key Space, mouse right"},
    {"move2", ActionKind::Axis2, "keys I K J L"},
    {"swing2", ActionKind::Button, "key U"},
    {"map", ActionKind::Button, "key Tab"},
    {"throw", ActionKind::Button, "key Q, pad West"},
    {"throw2", ActionKind::Button, "key O"},
};
constinit const InputActionDesc k_actions_two[] = {
    {"move", ActionKind::Axis2, "keys Up Down Left Right, keys W S A D"},
    {"click", ActionKind::Button, "mouse left"},
    {"swing", ActionKind::Button, "key Space, mouse right"},
    {"move2", ActionKind::Axis2, "keys I K J L, stick left, dpad"},
    {"swing2", ActionKind::Button, "key U, pad South"},
    {"map", ActionKind::Button, "key Tab"},
    {"throw", ActionKind::Button, "key Q"},
    {"throw2", ActionKind::Button, "key O, pad West"},
};
constexpr const char* k_move[kHeroes] = {"move", "move2"};
constexpr const char* k_swing[kHeroes] = {"swing", "swing2"};
constexpr const char* k_throw[kHeroes] = {"throw", "throw2"};
constexpr color k_hero_color[kHeroes] = {{1.0f, 0.8f, 0.25f, 1.0f}, {0.35f, 0.7f, 1.0f, 1.0f}};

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

// A walker's clips, after its walk (3D slice 4): a swing asked for plays once, through; else
// idle, walk or run by its speed, with a little room at each change so it does not flicker
// between two, crossfading at each; walk and run at the rate that keeps the feet on the
// ground.
void animate(KTable& table, Handle h, const Game& g, bool swing) {
    Animator3* a = table.get<Animator3>(h);
    const Walker* w = table.get<Walker>(h);
    if (!a || !w || g.clip_idle == kAnim3None) return;
    if (swing && g.clip_swing != kAnim3None && a->clip != g.clip_swing) { anim3_play(*a, g.clip_swing, 0.1f, false); return; }
    if (a->clip == g.clip_swing && !a->finished) return;
    f32 speed = sqrt(w->velocity.x * w->velocity.x + w->velocity.z * w->velocity.z);
    u32 want = a->clip;
    if (a->clip == g.clip_run) want = speed < 2.2f ? g.clip_walk : g.clip_run;
    else if (a->clip == g.clip_walk) want = speed > 2.6f ? g.clip_run : speed < 0.25f ? g.clip_idle : g.clip_walk;
    else want = speed > 2.6f ? g.clip_run : speed > 0.5f ? g.clip_walk : g.clip_idle;
    if (want != a->clip) anim3_play(*a, want, 0.25f);
    if (want == g.clip_walk) a->rate = clampf(speed / kWalkPace, 0.6f, 1.6f);
    else if (want == g.clip_run) a->rate = clampf(speed / kRunPace, 0.75f, 1.4f);
    else a->rate = 1.0f;
}

// A hero throws a firebolt (3D slice 5): from its hand, toward what is under the pointer when
// the pointer is over its view (the ray cast against the world), else the way it faces; it
// turns to face its throw. False when the bolts' table is full.
bool throw_bolt(TickContext& ctx, Game& g, u32 h, const Pointer3* pointer) {
    KTable& players = *ctx.write_ktable("warren.player");
    Transform3* at = players.get<Transform3>(g.player[h]);
    Walker* w = players.get<Walker>(g.player[h]);
    if (!at || !w) return false;
    vec3 ahead{-sin(w->heading), 0.0f, -cos(w->heading)};
    point3 hand = at->position + vec3{0.0f, 0.35f, 0.0f} + ahead * 0.45f;
    vec3 way = ahead;
    if (pointer && pointer->over > 0.0f) {
        Hit3 aim = collision3_ray(ctx, pointer->ray, 200.0f, L_WORLD | L_PROP | L_LIFT | L_BODY | L_PLAYER, g.player[h]);
        vec3 to = aim.hit ? aim.point - hand : vec3{};
        if (to.x * to.x + to.z * to.z > 0.5f * 0.5f) way = normalize(to);
    }
    KTable& bolts = *ctx.write_ktable("warren.bolt");
    Bolt b;
    b.velocity = way * kBoltSpeed;
    b.life = kBoltLife;
    b.hero = h;
    if (bolts.spawn(transform3_at(hand), b).is_null()) return false;
    if (way.x != 0.0f || way.z != 0.0f) {
        w->heading = atan2(-way.x, -way.z);
        at->rotation = quat_axis_angle(vec3_y(), w->heading);
    }
    g.throw_wait[h] = (u32)(kThrowWait / (f32)ctx.dt + 0.5f);
    return true;
}

// The bolts fly: each a sphere cast along its tick's way against the level, the bodies, the
// props and the lift (not its thrower). Where it meets something it lands: gone, and the place
// kept for the frame's sparks and scorch. Out of time, it is gone.
void fly_bolts(TickContext& ctx, Game& g) {
    KTable& bolts = *ctx.write_ktable("warren.bolt");
    f32 dt = (f32)ctx.dt;
    for (u32 i = 0; i < bolts.rows(); ++i) {
        if (!bolts.is_alive(i)) continue;
        Handle h = bolts.handle_at(i);
        Transform3* t = bolts.get<Transform3>(h);
        Bolt* b = bolts.get<Bolt>(h);
        vec3 delta = b->velocity * dt;
        Hit3 hit = collision3_cast(ctx, convex3_of(sphere3{t->position, kBoltRadius}), delta, L_WORLD | L_PROP | L_LIFT | L_BODY | L_PLAYER,
                                   b->hero < kHeroes ? g.player[b->hero] : Handle{});
        if (hit.hit) {
            vec3 n = length_sq(hit.normal) > 0.5f ? hit.normal : -normalize(b->velocity);
            g.landed.push(Game::Landed{hit.point, n});
            ctx.destroy(h);
            continue;
        }
        t->position = t->position + delta;
        b->life -= dt;
        if (b->life <= 0.0f) ctx.destroy(h);
    }
}

// Where the demo clicks for a step: a prop or the lift where it is now, an entity where the
// level has it, or the step's place.
point3 demo_target(TickContext& ctx, const Game& g, const DemoStep& step) {
    if (!step.name) return step.at;
    for (u32 i = 0; i < g.prop_count; ++i)
        if (!strcmp(g.prop_names[i], step.name))
            if (const Transform3* t = ctx.read_ktable("warren.prop")->get<Transform3>(g.props[i])) return t->position;
    if (!strcmp(step.name, "lift"))
        if (const Transform3* t = ctx.read_ktable("warren.lift")->get<Transform3>(g.lift)) return t->position;
    if (const LokEntity* ent = level3_entity_find(*ctx.engine, step.name)) return level3_entity_placement(*ent).position;
    return step.at;
}

// Phase Input, before the sample: the demo plays as a player would, through the input. It
// holds the stick still and clicks: at the next step of its round of the level when the
// last way is walked (and, on the lift, once the lift has carried it to its other end). A
// click is the `click` action and a pointer ray straight down at the place, both overrides,
// so the walk system cannot tell it from a mouse, a recording of a demo is a recording of
// clicks, and in a replay it stands down.
void warren_demo(TickContext& ctx) {
    Game& g = ctx.state_as<Game>();
    Engine& e = *ctx.engine;
    if (!g.demo || frameloop_replaying(e)) return;
    input_action_override(e, "move", true, vec2{});
    bool click = false;
    const KTable* players = ctx.read_ktable("warren.player");
    bool walked = players->valid(g.player[0]) && g.route[0].next >= g.route[0].count && !g.leaving && g.round.len;
    if (walked && g.demo_riding >= 0) { // riding: on until the lift rests at its other end
        const Character3* legs = players->get<Character3>(g.player[0]);
        bool on = legs && legs->ground == g.lift;
        bool rests = g.lift_state == LiftState::Down || g.lift_state == LiftState::Up;
        if (on && g.demo_riding == 4) g.demo_riding = (i32)g.lift_state; // just boarded
        walked = g.lift.is_null() || (on && rests && g.demo_riding != 4 && g.demo_riding != (i32)g.lift_state);
        if (walked && !g.lift.is_null()) KV_INFO("warren", "the demo rode the lift %s", g.lift_state == LiftState::Up ? "up" : "down");
        if (walked) g.demo_riding = -1;
    }
    if (walked && ctx.tick % 30 == 0) {
        const DemoStep& step = g.round[g.demo_stop++ % g.round.len];
        point3 at = demo_target(ctx, g, step);
        if (step.ride) g.demo_riding = 4; // not yet aboard
        f32 ray[7] = {at.x, 9.0f, at.z, 0.0f, -1.0f, 0.0f, 1.0f};
        memcpy(g.demo_ray, ray, sizeof ray);
        click = true;
    }
    input_action_override(e, "click", click);
    // At a crate or an urn it swings as it clicks: the recording has the swing too.
    bool swing = false;
    if (click) {
        const DemoStep& step = g.round[(g.demo_stop - 1) % g.round.len];
        for (u32 i = 0; i < g.prop_count && step.name; ++i) swing |= !strcmp(g.prop_names[i], step.name);
    }
    input_action_override(e, "swing", swing);
    input_action_override(e, "throw", swing); // and throws a bolt at it (3D slice 5)
    input_value_override(e, "camera3.pointer", g.demo_ray, 7); // every tick: the mouse has no say
}

// Phase Sim: the lift goes round, resting at each end, and moves by its Transform3, before
// collision3.resolve, which carries what stands on it by how far it went. It hums louder
// and higher while it moves.
void warren_lift(TickContext& ctx) {
    Game& g = ctx.state_as<Game>();
    Transform3* t = ctx.write_ktable("warren.lift")->get<Transform3>(g.lift);
    if (!t) return;
    u32 rest = g.lift_rest, travel = g.lift_travel ? g.lift_travel : 1;
    u32 c = g.lift_tick++ % (2 * (rest + travel));
    f32 up = 0.0f;
    LiftState s;
    if (c < rest) s = LiftState::Down, up = 0.0f;
    else if (c < rest + travel) s = LiftState::Rising, up = (f32)(c - rest) / (f32)travel;
    else if (c < 2 * rest + travel) s = LiftState::Up, up = 1.0f;
    else s = LiftState::Falling, up = 1.0f - (f32)(c - 2 * rest - travel) / (f32)travel;
    up = up * up * (3.0f - 2.0f * up); // eased at each end
    t->position = g.lift_top - vec3{0.0f, (1.0f - up) * g.lift_height, 0.0f};
    bool moving = s == LiftState::Rising || s == LiftState::Falling;
    bool was = g.lift_state == LiftState::Rising || g.lift_state == LiftState::Falling;
    if (moving != was && !g.lift_hum.is_null()) audio3_set(ctx, g.lift_hum, moving ? 0.9f : 0.3f, moving ? 1.0f : 0.85f);
    g.lift_state = s;
}

// Phase Sim, before collision3.resolve (it writes the intents the resolve reads): the
// player's walk, by the arrows or along the way a click chose; the click; and the bench.
void warren_walk(TickContext& ctx) {
    Game& g = ctx.state_as<Game>();
    KTable& players = *ctx.write_ktable("warren.player");
    if (!players.get<Transform3>(g.player[0])) return;
    f32 dt = (f32)ctx.dt;
    const LokView* level = level3_view(*ctx.engine);
    f32 half = level ? level->agent.height * 0.5f : 0.9f;
    const InputActions* actions = ctx.resource<const InputActions>("input.actions");
    const Pointer3* pointer = ctx.resource<const Pointer3>("camera3.pointer");
    // A click is the hero's whose half it is in: with --two the right half's (the second
    // camera's view) is the second hero's; alone, every view's, the minimap's too, is the player's.
    u32 clicked = g.two && pointer && pointer->view == 1.0f ? 1u : 0u;

    for (u32 h = 0; h < g.heroes; ++h) {
        Transform3* at = players.get<Transform3>(g.player[h]);
        if (!at) continue;
        Route& route = g.route[h];
        point3 feet = at->position - vec3{0, half, 0};

        // The click: a ray in the world, cast here against the colliders. A prop is picked;
        // the lift is somewhere to walk onto (the navmesh has a hole where it is: the way goes
        // to the edge, then straight on, or from on it straight across); the ground is
        // somewhere to walk to.
        if (h == clicked && actions && pointer && pointer->over > 0.0f && action_pressed(*actions, actions->find("click"))) {
            Hit3 hit = collision3_ray(ctx, pointer->ray, 200.0f, L_WORLD | L_PROP | L_LIFT, g.player[h]);
            if (hit.hit && !hit.world && hit.entity == g.lift) {
                // Already on it: straight across. The navmesh has no lift, so a way from here
                // would start at its edge, off the lift, and come back on.
                const Character3* legs = players.get<Character3>(g.player[h]);
                if (legs && legs->ground == g.lift) route.count = 0, route.next = 0;
                else route_to(ctx, g, feet, hit.point, &route);
                if (route.count < kCorners) route.corners[route.count++] = hit.point;
            } else if (hit.hit && !hit.world) {
                for (u32 i = 0; i < g.prop_count; ++i)
                    if (g.props[i] == hit.entity) { g.picked = (i32)i; KV_INFO("warren", "picked %s", g.prop_names[i]); }
            } else if (hit.hit) {
                route_to(ctx, g, feet, hit.point, &route);
                if (!route.count) KV_INFO("warren", "no way there");
            }
        }

        // The arrows have it, and drop the way a click chose; else the way's next corner.
        vec3 want{};
        vec2 axis = actions ? action_axis(*actions, actions->find(k_move[h])) : vec2{};
        if (axis.x != 0.0f || axis.y != 0.0f) {
            want = vec3{axis.x, 0.0f, -axis.y} * kSpeed; // up on the stick is north, which is -z
            route.count = 0;
        } else if (route.next < route.count) {
            want = nav3_follow(Span<const point3>(route.corners, route.count), &route.next, feet, kSpeed, dt) / dt;
        }
        walk(players, g.player[h], want, dt);
        bool threw = actions && g.throw_wait[h] == 0 && action_pressed(*actions, actions->find(k_throw[h])) && throw_bolt(ctx, g, h, h == clicked ? pointer : nullptr);
        if (g.throw_wait[h]) --g.throw_wait[h];
        animate(players, g.player[h], g, threw || (actions && action_pressed(*actions, actions->find(k_swing[h]))));
    }
    fly_bolts(ctx, g);

    // The bench: each walks its way; a few of those that have none ask for one, to a place
    // of its own choosing, each tick.
    KTable& mobs = *ctx.write_ktable("warren.mob");
    u32 asked = 0;
    for (Mob& m : g.mobs) {
        Transform3* mt = mobs.get<Transform3>(m.h);
        if (!mt) continue;
        point3 mf = mt->position - vec3{0, half, 0};
        vec3 go{};
        if (m.route.next < m.route.count) go = nav3_follow(Span<const point3>(m.route.corners, m.route.count), &m.route.next, mf, kMobSpeed, dt) / dt;
        else if (m.rest) --m.rest;
        else if (asked < 8 && level) {
            const aabb3& box = level->statics.box;
            point3 to{m.rng.range(box.min.x, box.max.x), m.rng.range(0.0f, 2.0f), m.rng.range(box.min.z, box.max.z)};
            route_to(ctx, g, mf, to, &m.route);
            m.rest = 20 + m.rng.below(60);
            ++asked;
        }
        walk(mobs, m.h, go, dt);
        animate(mobs, m.h, g, false);
    }

#if KV_DEV
    if (g.picked >= 0)
        if (KTable* props = ctx.engine ? engine_ktable(*ctx.engine, "warren.prop") : nullptr)
            if (const Transform3* pt = props->get<Transform3>(g.props[g.picked]))
                debug3_convex(ctx, collider3_shape(*props->get<Collider3>(g.props[g.picked]), *pt), debug3_style(color_rgba(1.0f, 0.9f, 0.2f), 3.0f, Depth3::OnTop));
#endif
}

// Phase PostSim: the HUD says where the player is and names the prop last picked. Cosmetic:
// the label is made the first time and rewritten when the words change.
void warren_hud(TickContext& ctx) {
    Game& g = ctx.state_as<Game>();
    KTable& hud = *ctx.write_ktable("warren.hud");
    if (!hud.valid(g.hud)) {
        Text t;
        t.font = g.font;
        t.space = SpriteSpace::Screen;
        t.anchor = ScreenAnchor::BottomLeft;
        t.tint = color_rgba(1.0f, 0.86f, 0.62f);
        t.shadow = color_rgba(0.0f, 0.0f, 0.0f, 0.8f);
        t.layer = 100;
        g.hud = hud.spawn(transform2_at(point2{20.0f, 24.0f}), t);
    }
    Text* t = hud.get<Text>(g.hud);
    if (!t) return;
    char words[KV_SPTEXT_MAX];
    u32 lv = level_current(*ctx.engine);
    const char* where = lv < KV_LEVELS ? level_name(*ctx.engine, lv) : "";
    if (g.picked >= 0) format(words, sizeof words, "%s \xc2\xb7 picked %s", where, g.prop_names[g.picked]);
    else format(words, sizeof words, "%s", where);
    if (strcmp(words, t->str)) sptext_set(*t, "%s", words);
}

// Phase Sim, on collision3's overlaps: the player walked into a door. It asks for the level
// the door names, to come in at the spawn point it names; one door at a time.
void on_door(TickContext& ctx, Span<const Overlap3Begin> overlaps) {
    Game& g = ctx.state_as<Game>();
    Engine& e = *ctx.engine;
    for (const Overlap3Begin& o : overlaps) {
        Handle other;
        for (u32 h = 0; h < g.heroes; ++h) other = o.a == g.player[h] ? o.b : o.b == g.player[h] ? o.a : other;
        if (other.is_null() || g.leaving || level_state(e) != LevelState::Active) continue;
        for (u32 i = 0; i < g.trigger_count; ++i) {
            if (g.triggers[i] != other) continue;
            const LokView* v = level3_view(e);
            const char* to = v ? lok_string(*v, level3_property(e, *g.trigger_of[i], "to")) : "";
            LevelTransition t;
            t.fade_out = 0.3f; t.fade_in = 0.3f;
            t.entry = v ? lok_string(*v, level3_property(e, *g.trigger_of[i], "entry")) : "";
            if (level_request(e, to, t)) { g.leaving = true; KV_INFO("warren", "through the door to the %s", to); }
            else KV_WARN("warren", "a door to '%s', which is not a level", to);
        }
    }
}

// The level's files are being read: its navmesh with them, into the level's scope (the
// .nok beside its .lok), and its sounds.
void on_loading(TickContext& ctx, Span<const LevelLoading> loads) {
    Game& g = ctx.state_as<Game>();
    for (const LevelLoading& l : loads) {
        char nok[96] = "";
        if (l.level < KV_COUNTOF(k_levels)) {
            format(nok, sizeof nok, "%s", k_levels[l.level].map);
            if (char* dot = strrchr(nok, '.')) memcpy(dot, ".nok", 5);
        }
        g.nav = nav3_load(*ctx.engine, nok, l.scope);
        g.crackle = asset_load_sound(*ctx.engine, "warren/sounds/torch.wav", l.scope);
        g.hum = asset_load_sound(*ctx.engine, "warren/sounds/hum.wav", l.scope);
        // The hero and its sword, loaded once, held by every level's scope: the level waits
        // for them, so the sim never starts a level without its clips.
        asset_scope_add(*ctx.engine, l.scope, g.hero_model);
        asset_scope_add(*ctx.engine, l.scope, g.sword_model);
        asset_scope_add(*ctx.engine, l.scope, g.props_model);
    }
}

// The glass and foliage's model, once built (each level's scope held it): each prop's primitives
// by its node's name.
void props_ready(Engine& e, Game& g) {
    if (g.props_in) return;
    const Model3Asset* pa = model3_asset(e, g.props_model);
    if (!pa || pa->state != Model3State::Ready) { KV_ERROR("warren", "the props are not in with the level: no glass or foliage"); return; }
    const Model3& m = pa->model;
    for (u32 k = 0; k < PropKinds; ++k) {
        u32 n = model3_node_find(m, name_intern(k_prop_nodes[k]));
        if (n == kAnim3None) { KV_WARN("warren", "the props have no node '%s'", k_prop_nodes[k]); continue; }
        for (u32 i = 0; i < m.nodes[n].primitive_count && g.prop_parts[k] < kPropParts; ++i, ++g.prop_parts[k]) {
            g.prop_mesh[k][g.prop_parts[k]] = m.primitives[m.nodes[n].first_primitive + i].mesh;
            g.prop_material[k][g.prop_parts[k]] = m.primitives[m.nodes[n].first_primitive + i].material;
        }
    }
    g.props_in = true;
}

// A prop placed: a row of warren.scenery for each of its primitives, with a sort bias (meters
// toward the camera) for what is blended.
void place_prop(KTable& scenery, const Game& g, Prop k, const Placement3& at, f32 bias = 0.0f) {
    for (u32 i = 0; i < g.prop_parts[k]; ++i) {
        SortBias3 sb;
        sb.meters = bias;
        scenery.spawn(Transform3{at}, mesh3_of(g.prop_mesh[k][i], g.prop_material[k][i]), sb);
    }
}

// The deep's ferns, where its walls meet the floor (x, z; the floor is at 0), and its roots,
// hanging from the gallery's edge (2 m up, its edge at z 6).
constinit const float k_deep_ferns[][2] = {{2.7f, 17.3f}, {13.2f, 17.2f}, {13.3f, 9.7f}, {10.6f, 17.4f}, {2.6f, 12.4f}, {5.2f, 17.5f}};
constinit const float k_deep_roots[][2] = {{2.6f, 6.08f}, {3.5f, 6.08f}, {6.9f, 6.08f}};

// The level's scenery (3D slice 5): lanterns of glass round the deep's torches, ferns and
// roots in it and grass tufts about the ferns and along its south wall (cylindrical billboards
// of an opaque sprite material: cut out, no sort); in the crypt a glass case on the altar with
// a candle in it, its flame biased toward the camera so it draws after the case. Cosmetic.
void place_scenery(TickContext& ctx, Game& g, const char* level) {
    KTable& scenery = *ctx.write_ktable("warren.scenery");
    KTable& grass = *ctx.write_ktable("warren.grass");
    scenery.destroy_all();
    grass.destroy_all();
    if (!g.props_in) return;
    if (!strcmp(level, "deep")) {
        KTable& lights = *ctx.write_ktable("level3.light");
        for (u32 i = 0; i < lights.rows(); ++i)
            if (lights.is_alive(i)) place_prop(scenery, g, PropLantern, placement3_at(lights.get<Transform3>(lights.handle_at(i))->position));
        Rng rng = Rng::seeded(0x9a55, 5);
        Sprite tuft;
        tuft.material = g.grass_material;
        Billboard3 board;
        board.facing = Billboard3Facing::Axis;
        board.lit = true;
        board.pivot = vec2{0.5f, 0.0f};
        board.view_mask = ~kMaskMap;
        auto put_tuft = [&](f32 x, f32 z) {
            f32 s = rng.range(0.75f, 1.25f);
            tuft.size = vec2{0.5f * s, 0.36f * s};
            f32 v = rng.range(0.8f, 1.0f);
            tuft.tint = color_rgba(v, v, v * 0.9f);
            grass.spawn(transform3_at(point3{x, 0.0f, z}), tuft, board);
        };
        for (const auto& f : k_deep_ferns) {
            place_prop(scenery, g, PropFern, placement3_at(point3{f[0], 0.0f, f[1]}, quat_axis_angle(vec3_y(), rng.range(0.0f, 6.28f)), vec3_one() * rng.range(0.85f, 1.2f)));
            for (u32 t = 0; t < 5; ++t) {
                f32 a = rng.range(0.0f, 6.28f), r = rng.range(0.45f, 0.95f);
                put_tuft(f[0] + cos(a) * r, f[1] + sin(a) * r);
            }
        }
        for (f32 x = 3.2f; x < 13.0f; x += rng.range(0.6f, 1.3f)) put_tuft(x, 17.6f + rng.range(-0.15f, 0.15f));
        for (const auto& r : k_deep_roots)
            place_prop(scenery, g, PropRoots, placement3_at(point3{r[0], 2.0f, r[1]}, quat_axis_angle(vec3_y(), rng.range(0.0f, 6.28f))));
    } else if (!strcmp(level, "crypt")) {
        // The altar's top (make_crypt.py): 1.4 m up, its middle at (-4.9, 0).
        Placement3 on_altar = placement3_at(point3{-4.9f, 1.4f, 0.0f});
        place_prop(scenery, g, PropCase, on_altar);
        place_prop(scenery, g, PropCandle, on_altar);
        // The case's middle is nearer the camera than the flame's for most views, so unbiased the
        // case would draw last and its back panes over the flame: the documented failure.
        place_prop(scenery, g, PropFlame, on_altar, 0.6f);
    }
}

// The hero and its sword, once built (the level's scope held them, so they are by its build):
// the skinned primitive and its node, the clips by name, the sword's parts, and where the
// sword sits in the hand. The grip is found from the bind pose, not typed in: the grip's
// middle a little short of the middle finger's root, toward the palm, and the blade forward
// (+z) with its edges up and down when the arms are out; that, in the hand joint's space.
void hero_ready(Engine& e, Game& g) {
    if (g.hero_node != kAnim3None) return;
    const Model3Asset* ha = model3_asset(e, g.hero_model);
    const Model3Asset* sa = model3_asset(e, g.sword_model);
    if (!ha || ha->state != Model3State::Ready || !sa || sa->state != Model3State::Ready) {
        KV_ERROR("warren", "the hero is not in with the level: drawn as a capsule");
        return;
    }
    const Model3& m = ha->model;
    for (u32 n = 0; n < m.nodes.len && g.hero_node == kAnim3None; ++n)
        if (m.nodes[n].skin != kAnim3None && m.nodes[n].primitive_count) {
            const Model3Primitive& pr = m.primitives[m.nodes[n].first_primitive];
            g.hero_mesh = pr.mesh;
            g.hero_material = pr.material;
            g.hero_node = n;
        }
    g.clip_idle = model3_clip_find(m, name_intern("idle"));
    g.clip_walk = model3_clip_find(m, name_intern("walk"));
    g.clip_run = model3_clip_find(m, name_intern("run"));
    g.clip_swing = model3_clip_find(m, name_intern("swing"));
    if (g.clip_idle == kAnim3None || g.clip_walk == kAnim3None || g.clip_run == kAnim3None) KV_WARN("warren", "the hero lacks a clip of idle, walk, run");
    const Model3& sw = sa->model;
    g.sword_parts = 0;
    for (u32 i = 0; i < sw.primitives.len && g.sword_parts < 2; ++i, ++g.sword_parts) {
        g.sword_mesh[g.sword_parts] = sw.primitives[i].mesh;
        g.sword_material[g.sword_parts] = sw.primitives[i].material;
    }
    u32 hand = model3_node_find(m, g.hand), finger = model3_node_find(m, name_intern("mixamorig:RightHandMiddle1"));
    if (hand == kAnim3None || finger == kAnim3None) { KV_WARN("warren", "the hero has no right hand: no sword"); g.sword_parts = 0; return; }
    MemScope scope;
    Placement3* rest = arena_push_n<Placement3>(*scope.arena, m.nodes.len);
    if (!rest) { KV_WARN("warren", "no memory to find the hero's hand: no sword"); g.sword_parts = 0; return; }
    anim3_rest(m, rest);
    Placement3 j = anim3_model_space(m, rest, hand);
    point3 knuckle = anim3_model_space(m, rest, finger).position;
    point3 at = j.position + (knuckle - j.position) * 0.85f - vec3{0.0f, 0.025f, 0.0f};
    quat back = conjugate(j.rotation);
    f32 s = j.scale.x > 0.0f ? j.scale.x : 1.0f;
    g.grip = placement3_at(as_point(rotate(back, at - j.position) / s), back, vec3_one() / s);
    KV_INFO("warren", "the hero: %u joints, clips idle %u walk %u run %u swing %u; the hand at (%.2f %.2f %.2f)", m.skin_joints.len,
            g.clip_idle, g.clip_walk, g.clip_run, g.clip_swing, (f64)j.position.x, (f64)j.position.y, (f64)j.position.z);
}

// The minimap (3D slice 5): the level from straight above, orthographic, in the window's top
// right corner, over both halves. It sees what the halves see and the heroes' icons (its own
// bit), without fog and with a little more ambient light; north is up.
Camera3 minimap(const Camera3& from, const aabb3& level, bool on) {
    Camera3 map;
    vec3 size = level.max - level.min;
    point3 mid = level.min + size * 0.5f;
    f32 w = size.x + 2.0f, d = size.z + 2.0f;
    map.enabled = on;
    map.placement = placement3_at(point3{mid.x, level.max.y + 10.0f, mid.z}, quat_axis_angle(vec3_x(), -KV_PI * 0.5f));
    map.projection = Projection3::Orthographic;
    map.height = d;
    map.near_z = 0.1f;
    map.far_z = level.max.y - level.min.y + 20.0f;
    // A third of the window high; as wide as the level is for that, on a 16:9 window.
    f32 high = 0.34f, wide = high * (9.0f / 16.0f) * w / d;
    if (wide > 0.45f) high *= 0.45f / wide, wide = 0.45f;
    map.rect[0] = 1.0f - wide - 0.015f;
    map.rect[1] = 0.02f;
    map.rect[2] = wide;
    map.rect[3] = high;
    map.clear = true;
    map.clear_color = color{0.03f, 0.04f, 0.03f, 1.0f};
    map.view_mask = 0xFFFFFFFFu;
    map.env = from.env;
    map.env.fog = Fog3::None;
    map.env.ambient = color_rgba(0.16f, 0.16f, 0.19f);
    return map;
}

// The level is in: its pieces, static world and lights by level3; its props made solid,
// its doors sensors and its lift a carrier; and the player at the spawn point the way in
// names (or `start`), or where it stood if this is the level again after a save.
void on_build(TickContext& ctx, Span<const LevelBuild> builds) {
    Game& g = ctx.state_as<Game>();
    Engine& e = *ctx.engine;
    for (const LevelBuild& b : builds) {
        if (level3_spawn(ctx, b).is_null()) continue;
        const LokView* v = level3_view(e);
        LokAgent agent = v ? v->agent : LokAgent{};
        for (Route& r : g.route) r.count = 0;
        g.leaving = false;

        // The props: each a solid box where the map has it, and a box to see.
        KTable& props = *ctx.write_ktable("warren.prop");
        props.destroy_all();
        g.prop_count = 0;
        g.picked = -1;
        // The doors: each a sensor the player walks into.
        KTable& triggers = *ctx.write_ktable("warren.trigger");
        triggers.destroy_all();
        g.trigger_count = 0;
        // The lift: a solid the lift system moves, which carries what stands on it.
        KTable& lifts = *ctx.write_ktable("warren.lift");
        lifts.destroy_all();
        g.lift = Handle{};
        g.lift_tick = 0;
        g.lift_state = LiftState::Down;
        for (const LokEntity& ent : level3_entities(e)) {
            const char* cls = level3_entity_class(e, ent);
            vec3 size{ent.size[0], ent.size[1], ent.size[2]};
            Placement3 at = level3_entity_placement(ent);
            if (!strcmp(cls, "prop") && g.prop_count < kProps) {
                at.scale = size; // the box mesh is a meter each way; a collider takes no scale
                g.props[g.prop_count] = props.spawn(Transform3{at}, collider3_body(collider3_box(size * 0.5f, L_PROP, L_BODY | L_PLAYER), Body3::Solid), mesh3_of(g.box, g.wood));
                format(g.prop_names[g.prop_count], sizeof g.prop_names[0], "%s", level3_entity_name(e, ent));
                ++g.prop_count;
            } else if (!strcmp(cls, "trigger") && g.trigger_count < kTriggers) {
                g.trigger_of[g.trigger_count] = &ent;
                g.triggers[g.trigger_count++] = triggers.spawn(Transform3{at}, collider3_box(size * 0.5f, L_TRIGGER, L_PLAYER));
            } else if (!strcmp(cls, "lift") && g.lift.is_null()) {
                // Its box is the lift when it is up; it goes down by its height, its top then
                // where its bottom was. It just misses its shaft's sides.
                g.lift_top = at.position;
                g.lift_height = size.y;
                g.lift_rest = (u32)(lok_float(level3_property(e, ent, "rest"), 3.0f) / (f32)ctx.dt + 0.5f);
                g.lift_travel = (u32)(lok_float(level3_property(e, ent, "travel"), 2.0f) / (f32)ctx.dt + 0.5f);
                at.position = at.position - vec3{0.0f, size.y, 0.0f};
                at.scale = size;
                vec3 half{size.x * 0.5f - 0.02f, size.y * 0.5f, size.z * 0.5f - 0.02f};
                g.lift = lifts.spawn(Transform3{at}, collider3_body(collider3_box(half, L_LIFT, L_BODY | L_PLAYER), Body3::Solid, vec3{}, Collider3Carrier), mesh3_of(g.box, g.iron));
            }
        }

        // The torches crackle from where they hang: a sound at each of the level's lights,
        // heard by distance and side; the lift hums from its top, quietly while it rests.
        // The level again is its sounds again.
        // Each burns (3D slice 5): an effect at each light, the torch's, filled in by warren.fx
        // once it is in.
        for (u32 i = 0; i < g.torch_count; ++i) audio3_stop(ctx, g.torches[i]);
        g.torch_count = 0;
        KTable& lights = *ctx.write_ktable("level3.light");
        KTable& fires = *ctx.write_ktable("warren.fire");
        fires.destroy_all();
        ctx.write_ktable("warren.bolt")->destroy_all();
        g.landed.clear();
        for (u32 i = 0; i < lights.rows() && g.torch_count < kTorches; ++i) {
            if (!lights.is_alive(i)) continue;
            Effect3 flame;
            flame.effect = g.fx_torch;
            flame.seed = g.torch_count + 1;
            fires.spawn(transform3_at(lights.get<Transform3>(lights.handle_at(i))->position), flame);
            Sound3Play crackle;
            crackle.sound = g.crackle; crackle.at = lights.get<Transform3>(lights.handle_at(i))->position;
            crackle.volume = 0.7f; crackle.min = 1.5f; crackle.max = 14.0f; crackle.loop = true;
            crackle.pitch = 0.92f + 0.04f * (f32)(g.torch_count % 5); // no two quite alike
            g.torches[g.torch_count++] = audio3_play(ctx, crackle);
        }
        if (!g.lift_hum.is_null()) audio3_stop(ctx, g.lift_hum);
        g.lift_hum = Handle{};
        if (!g.lift.is_null()) {
            Sound3Play hum;
            hum.sound = g.hum; hum.entity = g.lift; hum.at = point3{0.0f, g.lift_height * 0.5f, 0.0f};
            hum.volume = 0.3f; hum.pitch = 0.85f; hum.min = 2.0f; hum.max = 18.0f; hum.loop = true;
            g.lift_hum = audio3_play(ctx, hum);
        }

        // The demo's round of this level, from the way it came in.
        const char* name = level_name(e, b.level);
        g.demo_stop = 0;
        g.demo_riding = -1;
        if (!strcmp(name, "hall")) g.round = Span<const DemoStep>(k_hall_round, KV_COUNTOF(k_hall_round));
        else if (!strcmp(name, "deep") && !strcmp(b.entry, "from_crypt")) g.round = Span<const DemoStep>(k_deep_back, KV_COUNTOF(k_deep_back));
        else if (!strcmp(name, "deep")) g.round = Span<const DemoStep>(k_deep_round, KV_COUNTOF(k_deep_round));
        else if (!strcmp(name, "crypt")) g.round = Span<const DemoStep>(k_crypt_round, KV_COUNTOF(k_crypt_round));
        else g.round = Span<const DemoStep>();

        hero_ready(e, g);
        props_ready(e, g);
        place_scenery(ctx, g, name);
        KTable& players = *ctx.write_ktable("warren.player");
        bool again = !strcmp(b.entry, "reload") && players.valid(g.player[0]);
        if (again) { KV_INFO("warren", "the level again: the player stays where it stood"); continue; }
        point3 feet{2, 0, 2};
        const LokEntity* start = b.entry[0] ? level3_entity_find(e, b.entry) : nullptr;
        if (!start) start = level3_entity_find(e, "start");
        if (start) feet = level3_entity_placement(*start).position;
        else KV_WARN("warren", "the level has no entity named '%s' or 'start': the player starts at (2, 0, 2)", b.entry);
        // Its position is its middle; a little above the floor, and the first ticks land it.
        Collider3 body = collider3_body(collider3_capsule(agent.radius, agent.height, L_PLAYER, L_WORLD | L_BODY | L_PROP | L_TRIGGER | L_LIFT), Body3::Kinematic);
        Character3 legs = character3_of(agent.step_height, agent.slope_limit, 0.25f);
        KTable& parts = *ctx.write_ktable("warren.part");
        KTable& shadows = *ctx.write_ktable("warren.shadow");
        KTable& icons = *ctx.write_ktable("warren.icon");
        for (u32 h = 0; h < g.heroes; ++h) {
            if (players.valid(g.player[h])) ctx.destroy(g.player[h]);
            // The second hero (--two) comes in beside the first, on the navmesh.
            point3 at = feet;
            if (h) {
                point3 on_mesh;
                at = feet + vec3{1.2f, 0.0f, 0.6f};
                if (nav3_nearest(ctx, g.nav, at, 2.0f, &on_mesh)) at = on_mesh;
            }
            Animator3 hero = animator3_of(g.hero_model);
            anim3_play(hero, g.clip_idle, 0.0f);
            Pose3 hand;
            if (const Model3Asset* ha = model3_asset(e, g.hero_model)) hand = pose3_of(ha->model, Span<const Name>(&g.hand, 1));
            g.player[h] = players.spawn(transform3_at(at + vec3{0, agent.height * 0.5f + 0.02f, 0}), body, Move3{}, MoveResult3{}, legs, Walker{}, hero, hand);
            Parent on;
            on.parent = g.player[h];
            if (g.hero_node != kAnim3None) {
                // The character, its feet at the capsule's foot, turned to face the way the body
                // does (it faces +z; a heading of 0 is -z); the sword under it, at the hand.
                // Neither takes decals: the hero stands in its own blob shadow.
                Handle skin = parts.spawn(Transform3{}, local3_at(point3{0, -agent.height * 0.5f, 0}, quat_axis_angle(vec3_y(), KV_PI)), on,
                                          mesh3_of(g.hero_mesh, g.hero_material), NoDecals3{});
                if (Skin3* sk = parts.get<Skin3>(skin)) { sk->owner = g.player[h]; sk->node = g.hero_node; }
                Parent in;
                in.parent = skin;
                for (u32 i = 0; i < g.sword_parts; ++i)
                    parts.spawn(Transform3{}, Local3{}, in, mesh3_of(g.sword_mesh[i], g.sword_material[i]), socket3_of(g.player[h], 0, g.grip), NoDecals3{});
            } else {
                // No hero: the capsule as before, 1.2 tall and 0.7 across, scaled to the agent's.
                vec3 fit{agent.radius / 0.35f, agent.height / 1.2f * 0.82f, agent.radius / 0.35f};
                parts.spawn(Transform3{}, local3_at(point3{}, quat{}, fit), on, mesh3_of(g.capsule, g.cloth), NoDecals3{});
            }
            // A blob shadow at its feet (3D slice 5), and its icon on the minimap, high over it.
            BlobShadow3 shadow;
            shadow.radius = 0.45f;
            shadow.strength = 0.65f;
            shadows.spawn(Transform3{}, local3_at(point3{0, -agent.height * 0.5f, 0}), on, shadow);
            Sprite icon;
            icon.material = g.icon_material;
            icon.size = vec2{1.6f, 1.6f};
            icon.tint = k_hero_color[h];
            Billboard3 board;
            board.view_mask = kMaskMap;
            icons.spawn(Transform3{}, local3_at(point3{0, 3.0f, 0}), on, icon, board);
        }

        // The bench: N more, each on the navmesh nearest a point of a lattice over the
        // level's floor, each with its own run of places.
        KTable& mobs = *ctx.write_ktable("warren.mob");
        KTable& mob_parts = *ctx.write_ktable("warren.mobpart");
        mobs.destroy_all();
        mob_parts.destroy_all();
        g.mobs.clear();
        Rng seed = Rng::seeded(0x3a77e2, 7);
        aabb3 box = v ? v->statics.box : aabb3{};
        body.layer = L_BODY;
        body.mask = L_WORLD | L_PLAYER | L_PROP | L_LIFT; // the world, the player, the crates and the lift, not each other
        for (u32 i = 0; i < g.bench; ++i) {
            u32 side = 1;
            while (side * side < g.bench) ++side;
            point3 at{box.min.x + 1.5f + (box.max.x - box.min.x - 3.0f) * ((f32)(i % side) + 0.5f) / (f32)side, 1.0f,
                      box.min.z + 1.5f + (box.max.z - box.min.z - 3.0f) * ((f32)(i / side) + 0.5f) / (f32)side};
            point3 on_mesh;
            if (nav3_nearest(ctx, g.nav, at, 2.0f, &on_mesh)) at = on_mesh;
            at.y += agent.height * 0.5f + 0.02f;
            Mob m;
            m.rng = Rng::seeded(seed.next(), i);
            // The hero again, each a walk into its idle of its own: their feet out of step.
            Animator3 a = animator3_of(g.hero_model);
            anim3_play(a, g.clip_idle, 0.0f);
            a.time = m.rng.range(0.0f, 3.0f);
            m.h = mobs.spawn(transform3_at(at), body, Move3{}, legs, Walker{}, a);
            if (g.hero_node != kAnim3None) {
                Parent under;
                under.parent = m.h;
                // On a blob shadow of its own, which its mesh does not take (3D slice 5).
                BlobShadow3 shadow;
                shadow.radius = 0.45f;
                shadow.strength = 0.65f;
                Handle skin = mob_parts.spawn(Transform3{}, local3_at(point3{0, -agent.height * 0.5f, 0}, quat_axis_angle(vec3_y(), KV_PI)), under,
                                              mesh3_of(g.hero_mesh, g.hero_material), NoDecals3{}, shadow);
                if (Skin3* sk = g.unskinned ? nullptr : mob_parts.get<Skin3>(skin)) { sk->owner = m.h; sk->node = g.hero_node; }
            }
            m.rest = i % 40;
            g.mobs.push(m);
        }

        if (Camera3* cam = ctx.resource<Camera3>("camera3.camera")) {
            cam->follow = g.player[0];
            cam->offset = camera3_orbit(point3{0, 0.4f, 0}, 0.0f, 0.95f, 13.0f);
            // Heard from where the player stands, turned as the camera looks.
            if (Listener3* ear = ctx.resource<Listener3>("audio3.listener")) { ear->follow = g.player[0]; ear->rotation = cam->offset.rotation; }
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
            // The halves leave the minimap's icons out (3D slice 5). With --two the player has
            // the left half and the second hero the right, each followed by a camera of its
            // own; the minimap is the third camera, over both.
            cam->view_mask = ~kMaskMap;
            cam->rect[2] = g.two ? 0.5f : 1.0f;
            if (Cameras3* more = ctx.resource<Cameras3>("camera3.cameras")) {
                Camera3& right = more->at[0];
                right = *cam;
                right.enabled = g.two;
                right.follow = g.player[1];
                right.rect[0] = 0.5f;
                more->at[1] = minimap(*cam, box, g.map_on);
            }
        }
        KV_INFO("warren", "the %s. %s. %u props to pick.%s%s", name, g.demo ? "Demo: the player plays by itself" : "Arrows or W A S D walk; a click walks there, or picks a prop",
                g.prop_count, g.lift.is_null() ? "" : " A lift.", g.bench ? " The bench's walkers wander by paths." : "");
    }
}

// An effect loaded from a sample, made to fit (the samples stand in: assets/fx/SAMPLES.md):
// `scale` times its sizes, speeds, pulls and shapes, since a row's scale scales no particle,
// and with `loop` its emitters looping, so a torch burns and a bolt glows for as long as they
// are; the minimap leaves it out. Null until the sample is in. It shares the sample's textures.
Handle fitted(Engine& e, Handle loaded, f32 scale, bool loop) {
    const ParticleEffect3* fx = particle3_effect_ready(e, loaded) ? particle3_effect(e, loaded) : nullptr;
    if (!fx || !fx->emitters.len) return Handle{};
    MemScope scope;
    Emitter3Desc* em = arena_push_n<Emitter3Desc>(*scope.arena, fx->emitters.len);
    if (!em) return Handle{}; // no memory for the copy: as if the sample were not in
    for (u32 i = 0; i < fx->emitters.len; ++i) {
        Emitter3Desc& d = em[i];
        d = fx->emitters[i];
        d.name = "";
        d.loop = d.loop || loop;
        d.size.lo *= scale, d.size.hi *= scale;
        d.speed.lo *= scale, d.speed.hi *= scale;
        d.velocity_lo = d.velocity_lo * scale, d.velocity_hi = d.velocity_hi * scale;
        d.gravity = d.gravity * scale;
        d.radius *= scale, d.box = d.box * scale, d.offset = d.offset * scale;
        d.view_mask = ~kMaskMap; // the minimap shows no effects
    }
    Effect3Desc d;
    d.name = "warren.fitted";
    d.emitters = Span<const Emitter3Desc>(em, fx->emitters.len);
    return particle3_effect_create(e, d);
}

// Phase Frame (3D slice 5): the effects. The fitted torch, bolt and impact once the samples are in;
// each torch's fire and each bolt's glow given their effect; and where bolts landed since the
// last frame, sparks (a one-shot) and a scorch mark (a spawned decal across the surface, gone
// after half a minute). Cosmetic throughout: the sim never reads what this writes.
void warren_fx(TickContext& ctx) {
    Game& g = ctx.state_as<Game>();
    Engine& e = *ctx.engine;
    if (g.fx_torch.is_null()) g.fx_torch = fitted(e, g.fx_torch_src, 0.3f, true);
    if (g.fx_bolt.is_null()) g.fx_bolt = fitted(e, g.fx_bolt_src, 0.25f, true);
    if (g.fx_impact.is_null()) g.fx_impact = fitted(e, g.fx_impact_src, 0.35f, false);
    KTable& fires = *ctx.write_ktable("warren.fire");
    for (u32 i = 0; i < fires.rows(); ++i)
        if (fires.is_alive(i)) fires.get<Effect3>(fires.handle_at(i))->effect = g.fx_torch;
    // A bolt's glow: a row under it, made the first frame it is seen.
    const KTable& bolts = *ctx.read_ktable("warren.bolt");
    KTable& glows = *ctx.write_ktable("warren.boltfx");
    for (u32 i = 0; i < bolts.rows(); ++i) {
        if (!bolts.is_alive(i)) continue;
        Handle b = bolts.handle_at(i);
        bool has = false;
        for (u32 j = 0; j < glows.rows() && !has; ++j) has = glows.is_alive(j) && glows.get<Parent>(glows.handle_at(j))->parent == b;
        if (has) continue;
        Parent on;
        on.parent = b;
        Effect3 glow;
        glow.effect = g.fx_bolt;
        glow.seed = i + 1;
        glows.spawn(Transform3{*bolts.get<Transform3>(b)}, Local3{}, on, glow);
    }
    for (u32 j = 0; j < glows.rows(); ++j)
        if (glows.is_alive(j)) glows.get<Effect3>(glows.handle_at(j))->effect = g.fx_bolt;
    for (const Game::Landed& l : g.landed) {
        ++g.landings;
        // +y along the surface's normal, turned about it by the landing's serial.
        vec3 side = fabs(l.normal.y) < 0.9f ? vec3_y() : vec3_x();
        vec3 across = normalize(cross(side, l.normal));
        quat up = quat_look_rotation(across, l.normal);
        quat turn = quat_axis_angle(l.normal, 2.4f * (f32)g.landings) * up;
        particle3_play(e, g.fx_impact, placement3_at(l.at + l.normal * 0.05f, turn), g.landings);
        Decal3 scorch;
        scorch.texture = g.scorch;
        scorch.color = color{1.0f, 1.0f, 1.0f, 0.9f};
        decal3_spawn(e, scorch, placement3_at(l.at, turn, vec3{1.3f, 0.6f, 1.3f}), 30.0f);
    }
    g.landed.clear();
}

// Phase PostSim: Tab shows or hides the minimap. Cosmetic: the camera is no part of the state,
// and the action is not recorded.
void warren_map(TickContext& ctx) {
    Game& g = ctx.state_as<Game>();
    const InputActions* actions = ctx.resource<const InputActions>("input.actions");
    if (!actions || !action_pressed(*actions, actions->find("map"))) return;
    g.map_on = !g.map_on;
    if (Cameras3* more = ctx.resource<Cameras3>("camera3.cameras")) more->at[1].enabled = g.map_on;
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
    g->unskinned = frameloop_flag(engine, "--unskinned");
    g->two = frameloop_flag(engine, "--two");
    g->heroes = g->two ? 2 : 1;
    g->map_on = g->two;
    g->no_fx = frameloop_flag(engine, "--no-fx");
    decal3_enable(engine, !g->no_fx);
    particle3_enable(engine, !g->no_fx);
    g->landed.alloc = &self.general;
    // Every emitter sorted one way (each, group) for the notes' numbers; auto is each its own.
    if (const char* n = frameloop_option(engine, "--particle-sort"))
        particle3_sort_override(engine, !strcmp(n, "each") ? ParticleSort3::Each : !strcmp(n, "group") ? ParticleSort3::Group : ParticleSort3::Auto);
    // The effects (3D slice 5): Effekseer's samples stand in for now (assets/fx/SAMPLES.md).
    g->fx_torch_src = particle3_effect_load(engine, "warren/fx/torch.eok");
    g->fx_bolt_src = particle3_effect_load(engine, "warren/fx/bolt.eok");
    g->fx_impact_src = particle3_effect_load(engine, "warren/fx/impact.eok");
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
    g->iron = material("warren.lift", color_rgba(0.22f, 0.24f, 0.27f), 0.45f);
    // The heroes' icons on the minimap: a disc with a dark rim, tinted by hero, drawn blended.
    constexpr u32 kIcon = 32;
    u8 dot[kIcon * kIcon * 4];
    for (u32 y = 0; y < kIcon; ++y)
        for (u32 x = 0; x < kIcon; ++x) {
            f32 dx = ((f32)x + 0.5f) / (f32)kIcon * 2.0f - 1.0f, dy = ((f32)y + 0.5f) / (f32)kIcon * 2.0f - 1.0f;
            f32 rr = sqrt(dx * dx + dy * dy);
            u8* px = dot + (y * kIcon + x) * 4;
            u8 shade = rr < 0.72f ? 255 : 40;
            px[0] = px[1] = px[2] = shade;
            px[3] = (u8)(clampf((1.0f - rr) * 12.0f, 0.0f, 1.0f) * 255.0f);
        }
    TextureDesc icon_texture;
    icon_texture.name = "warren.icon";
    Handle tex = renderer_texture_create(r, icon_texture);
    renderer_texture_upload(r, tex, kIcon, kIcon, dot, sizeof dot);
    MaterialDesc icon;
    icon.name = "warren.icon";
    icon.texture = tex;
    icon.blend = BlendMode::Alpha;
    icon.filter = TextureFilter::Linear;
    g->icon_material = renderer_material_create(r, icon);
    // The scorch a bolt leaves: a soft round char, darkest in the middle, ragged at its edge.
    constexpr u32 kScorch = 64;
    static u8 char_px[kScorch * kScorch * 4];
    for (u32 y = 0; y < kScorch; ++y)
        for (u32 x = 0; x < kScorch; ++x) {
            f32 dx = ((f32)x + 0.5f) / (f32)kScorch * 2.0f - 1.0f, dy = ((f32)y + 0.5f) / (f32)kScorch * 2.0f - 1.0f;
            f32 rr = sqrt(dx * dx + dy * dy) * (1.0f + 0.12f * sin(atan2(dy, dx) * 7.0f));
            f32 a = clampf(1.0f - rr, 0.0f, 1.0f);
            u8* px = char_px + (y * kScorch + x) * 4;
            px[0] = 18; px[1] = 14; px[2] = 12;
            px[3] = (u8)(clampf(a * 1.8f, 0.0f, 1.0f) * 235.0f);
        }
    TextureDesc scorch;
    scorch.name = "warren.scorch";
    g->scorch = renderer_texture_create(r, scorch);
    renderer_texture_upload(r, g->scorch, kScorch, kScorch, char_px, sizeof char_px);
    // A grass tuft (3D slice 5): blades from the bottom, leaning, tapering to points, cut out at
    // half their alpha: an Opaque sprite material, which a billboard draws as a cutout.
    constexpr u32 kTuft = 64;
    static u8 tuft_px[kTuft * kTuft * 4];
    Rng blades = Rng::seeded(0x67a55, 3);
    f32 base[12], lean[12], tall[12];
    for (u32 i = 0; i < 12; ++i) base[i] = blades.range(0.2f, 0.8f), lean[i] = blades.range(-0.35f, 0.35f), tall[i] = blades.range(0.5f, 0.97f);
    for (u32 y = 0; y < kTuft; ++y)
        for (u32 x = 0; x < kTuft; ++x) {
            f32 u = ((f32)x + 0.5f) / (f32)kTuft, v = 1.0f - ((f32)y + 0.5f) / (f32)kTuft; // v up from the bottom row
            u8* px = tuft_px + (y * kTuft + x) * 4;
            px[0] = 40; px[1] = 92; px[2] = 26; px[3] = 0;
            for (u32 i = 0; i < 12; ++i) {
                if (v > tall[i]) continue;
                f32 t = v / tall[i];
                f32 at = base[i] + lean[i] * t * t, half = 0.035f * (1.0f - t) + 0.004f;
                if (fabs(u - at) < half) {
                    f32 shade = 0.55f + 0.45f * t;
                    px[0] = (u8)(48.0f * shade); px[1] = (u8)(120.0f * shade); px[2] = (u8)(30.0f * shade); px[3] = 255;
                }
            }
        }
    TextureDesc grass_tex;
    grass_tex.name = "warren.grass";
    Handle gt = renderer_texture_create(r, grass_tex);
    renderer_texture_upload(r, gt, kTuft, kTuft, tuft_px, sizeof tuft_px);
    MaterialDesc grass;
    grass.name = "warren.grass";
    grass.texture = gt;
    grass.blend = BlendMode::Opaque;
    grass.filter = TextureFilter::Linear;
    g->grass_material = renderer_material_create(r, grass);
    g->font = asset_load_font(engine, KV_DEJAVU_SANS, 22.0f);
    g->hero_model = model3_load(engine, "warren/hero/hero.mok");
    g->sword_model = model3_load(engine, "warren/hero/sword.mok");
    g->props_model = model3_load(engine, "warren/props/props.mok");
    g->hand = name_intern("mixamorig:RightHand");
    if (g->font.is_null() || !input_actions(engine, g->two ? Span<const InputActionDesc>(k_actions_two) : Span<const InputActionDesc>(k_actions))) return false;
    LevelConfig levels;
    levels.levels = k_levels;
    levels.load = level3_load;
    return level_catalog(engine, levels) && level_request(engine, "hall");
}

void warren_shutdown(Engine&, ModuleInstance& self) {
    if (Game* g = self.state_as<Game>()) g->mobs.free(), g->landed.free();
}

constinit const FieldDesc k_walker_fields[] = {KV_FIELDS(Walker, velocity, heading)};
constinit const FieldDesc k_bolt_fields[] = {KV_FIELDS(Bolt, velocity, life, hero)};
constinit const ComponentDesc k_components[] = {KV_COMPONENT(Walker, k_walker_fields), KV_COMPONENT(Bolt, k_bolt_fields)};

constinit const KTableDesc k_ktables[] = {
    {.name = ".player", .components = "Transform3, Collider3, Move3, MoveResult3, Character3, Walker, Animator3, Pose3", .capacity = 4},
    // What the player is drawn as: rows under it, which no tick reads: the skinned character,
    // and the sword at its hand (anim3.socket writes its Local3 from the player's Pose3).
    {.name = ".part", .components = "Transform3, Local3, Parent, Mesh3, Skin3, Socket3, NoDecals3", .capacity = 16, .cosmetic = true},
    // Under each hero (3D slice 5): a blob shadow at its feet, and its icon on the minimap.
    {.name = ".shadow", .components = "Transform3, Local3, Parent, BlobShadow3", .capacity = 4, .cosmetic = true},
    {.name = ".icon", .components = "Transform3, Local3, Parent, Sprite, Billboard3", .capacity = 4, .cosmetic = true},
    // The firebolts in flight (3D slice 5), and what is drawn of them and of the torches.
    {.name = ".bolt", .components = "Transform3, Bolt", .capacity = kBolts},
    {.name = ".boltfx", .components = "Transform3, Local3, Parent, Effect3", .capacity = kBolts, .cosmetic = true},
    {.name = ".fire", .components = "Transform3, Effect3", .capacity = kTorches, .cosmetic = true},
    // The glass and foliage (3D slice 5): props.glb's pieces, and the grass's billboards.
    {.name = ".scenery", .components = "Transform3, Mesh3, SortBias3", .capacity = kScenery, .cosmetic = true},
    {.name = ".grass", .components = "Transform3, Sprite, Billboard3", .capacity = kGrass, .cosmetic = true},
    {.name = ".prop", .components = "Transform3, Collider3, Mesh3", .capacity = kProps},
    {.name = ".trigger", .components = "Transform3, Collider3", .capacity = kTriggers},
    {.name = ".lift", .components = "Transform3, Collider3, Mesh3", .capacity = 2},
    {.name = ".mob", .components = "Transform3, Collider3, Move3, Character3, Walker, Animator3", .capacity = kBenchMax},
    // What each of the bench is drawn as: the character, skinned by its walker's Animator3.
    {.name = ".mobpart", .components = "Transform3, Local3, Parent, Mesh3, Skin3, NoDecals3, BlobShadow3", .capacity = kBenchMax, .cosmetic = true},
    // The HUD's label: words on the screen, which no tick reads.
    {.name = ".hud", .components = "Transform2, Text", .capacity = 2, .cosmetic = true},
};

constinit const SystemDesc k_systems[] = {
    {.name = ".demo", .phase = Phase::Input, .fn = warren_demo, .reads = ".player, .prop, .lift", .before = "input.sample", .main_thread = true},
    {.name = ".lift", .phase = Phase::Sim, .fn = warren_lift, .writes = ".lift", .appends = "audio3.sounds"},
    {.name = ".walk", .phase = Phase::Sim, .fn = warren_walk,
     .reads = "input.actions, camera3.pointer, *[Collider3].Collider3, .prop.Transform3, .lift.Transform3, .trigger.Transform3",
     .writes = ".player, .mob, .bolt, nav3.query",
     .appends = "debug3.shapes",
     .before = "anim3.advance"}, // the clips it chose, then the tick's time
    {.name = ".hud", .phase = Phase::PostSim, .fn = warren_hud, .writes = ".hud", .before = "scene.compose"}, // it may spawn the label, which compose then places
    {.name = ".fx", .phase = Phase::Frame, .fn = warren_fx, .reads = ".bolt", .writes = ".fire, .boltfx", .before = "particle3.step", .main_thread = true},
    {.name = ".map", .phase = Phase::PostSim, .fn = warren_map, .reads = "input.actions", .writes = "camera3.cameras"},
};
constinit const HandlerDesc k_handlers[] = {
    {.name = ".exit", KV_ON(ExitRequested, on_exit), .phase = Phase::PreSim},
    {.name = ".door", KV_ON(Overlap3Begin, on_door), .phase = Phase::Sim},
    {.name = ".loading", KV_ON(LevelLoading, on_loading), .phase = Phase::Sim},
    {.name = ".build", KV_ON(LevelBuild, on_build), .phase = Phase::Sim,
     .writes = ".player, .part, .shadow, .icon, .bolt, .fire, .scenery, .grass, .prop, .trigger, .lift, .mob, .mobpart, level3.root, level3.piece, level3.light, camera3.camera, camera3.cameras, audio3.listener, nav3.query",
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
