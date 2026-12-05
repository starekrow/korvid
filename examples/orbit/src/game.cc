// orbit: 3D slice 1's scene, made in C++ (docs/PRDs/3D-Slice-1-PRD.md).
//
// A ground, walls and pillars of boxes; a player stacked from a capsule, a sphere and a cone,
// moved by the arrow keys in the sim (or, with --demo, along a scripted path); a camera that
// follows it from a fixed angle above and behind; a moon on a parented chain (a pivot that
// turns, the moon on it, a moonlet on the moon) circling it, composed by scene3; a sprite
// backdrop below the world and a sprite HUD above it. Every frame draws the player and the
// moon interpolated between ticks. Debug drawing (dev builds): the player's bounds and the
// chain's axes from the sim, a grid from a Frame system; F8 flies the free camera.
//
// 3D slice 2 lights it: a night, a moonlit directional light, a dim sky-and-ground ambient,
// fog in the backdrop's color, the moon a point light, and braziers along the walls, a model
// made in Blender (assets/brazier.blend, committed exported as brazier.glb), each with a torch
// light where the model's "Flame" node is. The braziers and their lights are cosmetic rows,
// spawned when the model is in (and again when it changes), which no tick depends on.
//
// --bench N adds N small boxes that bob every tick, for the renderer's numbers; --lights N,
// N point lights that wander the arena; --samples N, the world's MSAA samples a pixel (4);
// --views N (1 to 4, 3D slice 5), the follow camera from N angles a quarter turn apart, tiling
// the window, for what each view costs; --blended, the bench's boxes half transparent, sorted
// far to near every frame, for what the blended list costs (3D slice 5); --particles N, a
// fountain in the arena keeping about N particles alive, and --particle-sort each|group, every
// emitter's sort forced, for what particles cost (3D slice 5).
#include "korvid/orbit/module.h"
#include "korvid/camera3/camera3.h"
#include "korvid/decal3/module.h"
#include "korvid/particle3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/debug3/debug3.h"
#include "korvid/frameloop/frameloop.h"
#include "korvid/light3/light3.h"
#include "korvid/math/math3.h"
#include "korvid/mesh3/mesh3.h"
#include "korvid/mesh3/shapes.h"
#include "korvid/model3/model3.h"
#include "korvid/platform_hid/input.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene3/transform3.h"
#include "korvid/sprite/sprite.h"
#include "korvid/sprite/transform2.h"
#include <stdlib.h>

namespace kv {

namespace {

constexpr f32 kArena = 14.0f;        // the floor is 2 * kArena on a side
constexpr f32 kSpeed = 6.0f;         // the player's top speed, meters a second
constexpr f32 kTurn  = 8.0f;         // how fast it faces where it goes
constexpr u32 kBenchMax = 65536;
constexpr u32 kLightsMax = 256;
constexpr u32 kBraziers = 8;
const color   kNight = color_rgba(0.05f, 0.07f, 0.12f); // the backdrop, and the fog

struct Look {
    Handle box, sphere, capsule, cone, ground;            // meshes
    Handle stone, wall, floor, body, head, hat, moon, moonlet, bench; // materials
    Handle sky, hud, hud_dot;                              // sprite materials
};

struct Game {
    Look   look;
    bool   demo = false;
    u32    bench = 0;
    u32    lights = 0;
    u32    samples = 4;   // --samples
    u32    views = 1;     // --views
    bool   blended = false; // --blended
    u32    particles = 0;   // --particles
    f32    soft = 0.0f;     // --soft: the fountain's soft distance, meters
    u32    decals = 0;      // --decals: layers of decals over the whole floor (3D slice 5's cost by coverage)
    bool   made = false;
    Handle brazier;                     // the model (an asset)
    u32    brazier_generation = ~0u;    // the one spawned
    Handle braziers[kBraziers];         // their roots
    Handle player, pivot, moon, moonlet;
    vec3   velocity;
    f32    heading = 0.0f;
    f32    spin = 0.0f;
};

// ---- the look: meshes and materials, made at startup -------------------------------------

Handle mesh(Renderer* r, MeshData& m) { return renderer3_mesh_create(r, m.desc()); }

// Lit (3D slice 2): a rough dielectric, glowing by `glow` if it is given.
Handle mat3(Renderer* r, const char* name, color c, f32 roughness = 0.8f, color glow = color_rgba(0, 0, 0)) {
    Material3Desc d;
    d.name = name;
    d.base_color = c;
    d.unlit = false;
    d.metallic = 0.0f;
    d.roughness = roughness;
    d.emissive[0] = glow.r;
    d.emissive[1] = glow.g;
    d.emissive[2] = glow.b;
    return renderer3_material_create(r, d);
}

Handle mat2(Renderer* r, const char* name, Handle white, color tint, BlendMode blend) {
    MaterialDesc d;
    d.name = name;
    d.texture = white;
    d.tint = tint;
    d.blend = blend;
    return renderer_material_create(r, d);
}

bool make_look(Renderer* r, Look& l) {
    MeshData m;
    l.box     = mesh(r, shape3_box(m, vec3{1, 1, 1}));
    l.sphere  = mesh(r, shape3_sphere(m, 0.5f, 24, 12));
    l.capsule = mesh(r, shape3_capsule(m, 0.35f, 1.2f, 20, 6));
    l.cone    = mesh(r, shape3_cone(m, 0.5f, 1.0f, 20));
    l.ground  = mesh(r, shape3_plane(m, vec2{2 * kArena, 2 * kArena}, 1));
    m.free();
    l.floor   = mat3(r, "orbit.floor", color_rgba(0.18f, 0.16f, 0.14f));
    l.wall    = mat3(r, "orbit.wall", color_rgba(0.45f, 0.42f, 0.38f));
    l.stone   = mat3(r, "orbit.pillar", color_rgba(0.55f, 0.5f, 0.46f));
    l.body    = mat3(r, "orbit.body", color_rgba(0.15f, 0.3f, 0.75f));
    l.head    = mat3(r, "orbit.head", color_rgba(0.9f, 0.75f, 0.6f));
    l.hat     = mat3(r, "orbit.hat", color_rgba(0.75f, 0.15f, 0.1f));
    l.moon    = mat3(r, "orbit.moon", color_rgba(0.9f, 0.9f, 0.8f), 0.8f, color_rgba(0.9f, 0.9f, 0.75f));
    l.moonlet = mat3(r, "orbit.moonlet", color_rgba(0.95f, 0.6f, 0.2f), 0.4f);
    l.bench   = mat3(r, "orbit.bench", color_rgba(0.3f, 0.7f, 0.4f));
    // A white texel for the sprites, tinted.
    TextureDesc td;
    td.name = "orbit.white";
    Handle white = renderer_texture_create(r, td);
    const u8 px[4] = {255, 255, 255, 255};
    renderer_texture_upload(r, white, 1, 1, px, 4);
    l.sky     = mat2(r, "orbit.sky", white, kNight, BlendMode::Opaque);
    l.hud     = mat2(r, "orbit.hud", white, color_rgba(0.0f, 0.0f, 0.0f, 0.55f), BlendMode::Alpha);
    l.hud_dot = mat2(r, "orbit.hud_dot", white, color_rgba(1.0f, 0.8f, 0.3f, 1.0f), BlendMode::Alpha);
    return !l.box.is_null() && !l.ground.is_null();
}

// ---- the scene, made on the first tick ---------------------------------------------------

void make_scene(TickContext& ctx, Game& g) {
    const Look& l = g.look;
    KTable& scenery  = *ctx.write_ktable("orbit.scenery");
    KTable& players  = *ctx.write_ktable("orbit.player");
    KTable& attached = *ctx.write_ktable("orbit.attached");
    KTable& sprites  = *ctx.write_ktable("sprite.entity");

    scenery.spawn(transform3_at(point3{}), mesh3_of(l.ground, l.floor));
    // The walls: a ring of boxes round the edge, with gaps.
    for (i32 i = -6; i <= 6; ++i) {
        if (i == 0) continue; // a door each side
        f32 t = (f32)i * 2.0f;
        const point3 at[4] = {point3{t, 1, -kArena}, point3{t, 1, kArena}, point3{-kArena, 1, t}, point3{kArena, 1, t}};
        for (const point3& p : at) scenery.spawn(transform3_at(p, quat{}, vec3{2.0f, 2.0f, 0.6f}), mesh3_of(l.box, l.wall));
    }
    // Pillars: stacks of boxes, turned.
    const point3 pillars[6] = {point3{-7, 0, -6}, point3{6, 0, -7}, point3{-5, 0, 6}, point3{8, 0, 5}, point3{0, 0, -9}, point3{-10, 0, 0}};
    for (u32 i = 0; i < 6; ++i)
        for (u32 k = 0; k < 3; ++k)
            scenery.spawn(transform3_at(pillars[i] + vec3{0, 0.5f + (f32)k, 0}, quat_axis_angle(vec3_y(), 0.3f * (f32)(i + k)), vec3{1.2f - 0.15f * (f32)k, 1, 1.2f - 0.15f * (f32)k}),
                          mesh3_of(l.box, l.stone));

    // The player: a capsule, a head, a hat; the head and hat ride on the body.
    g.player = players.spawn(transform3_at(point3{0, 0.6f, 0}), mesh3_of(l.capsule, l.body));
    attached.spawn(Transform3{}, mesh3_of(l.sphere, l.head), local3_at(point3{0, 0.85f, 0}, quat{}, vec3{0.55f, 0.55f, 0.55f}), Parent{g.player});
    attached.spawn(Transform3{}, mesh3_of(l.cone, l.hat), local3_at(point3{0, 1.3f, 0}, quat{}, vec3{0.5f, 0.45f, 0.5f}), Parent{g.player});
    // The moon's chain: a pivot that turns (no mesh), the moon on it, a moonlet on the moon.
    g.pivot = attached.spawn(Transform3{}, mesh3_of(Handle{}), local3_at(point3{0, 0.9f, 0}), Parent{g.player});
    g.moon = attached.spawn(Transform3{}, mesh3_of(l.sphere, l.moon), local3_at(point3{2.2f, 0, 0}, quat{}, vec3{0.45f, 0.45f, 0.45f}), Parent{g.pivot});
    g.moonlet = attached.spawn(Transform3{}, mesh3_of(l.sphere, l.moonlet), local3_at(point3{1.4f, 0, 0}, quat{}, vec3{0.4f, 0.4f, 0.4f}), Parent{g.moon});
    // The moon is a light, a cosmetic child of it.
    ctx.write_ktable("orbit.lights")->spawn(Transform3{}, local3_at(point3{}), Parent{g.moon}, light3_of(color_rgba(0.75f, 0.8f, 1.0f), 5.0f, 7.0f));
    // --lights: lights that wander the arena, each its own color.
    if (g.lights) {
        KTable& wisps = *ctx.write_ktable("orbit.wisps");
        for (u32 i = 0; i < g.lights; ++i) {
            f32 h = (f32)i * 0.618034f;
            h -= (f32)(i32)h;
            color c = color_rgba(0.5f + 0.5f * cos(6.2831853f * h), 0.5f + 0.5f * cos(6.2831853f * (h - 0.3333f)), 0.5f + 0.5f * cos(6.2831853f * (h + 0.3333f)));
            wisps.spawn(transform3_at(point3{}), light3_of(c, 3.0f, 4.5f));
        }
    }

    // The backdrop, below the world (layer -1), and a HUD over it (layer 2), in window pixels.
    Sprite sky;
    sky.material = l.sky;
    sky.size = vec2{8192, 8192};
    sky.layer = -1;
    sky.space = SpriteSpace::Screen;
    sprites.spawn(transform2_at(point2{}), sky);
    Sprite panel;
    panel.material = l.hud;
    panel.size = vec2{220, 56};
    panel.layer = 2;
    panel.space = SpriteSpace::Screen;
    panel.anchor = ScreenAnchor::TopLeft;
    sprites.spawn(transform2_at(point2{126, -44}), panel);
    for (u32 i = 0; i < 3; ++i) {
        Sprite dot;
        dot.material = l.hud_dot;
        dot.size = vec2{28, 28};
        dot.layer = 3;
        dot.space = SpriteSpace::Screen;
        dot.anchor = ScreenAnchor::TopLeft;
        sprites.spawn(transform2_at(point2{46.0f + 40.0f * (f32)i, -44}), dot);
    }

    // The bench: boxes on a grid outside the walls, which bob every tick.
    if (g.bench) {
        KTable& bench = *ctx.write_ktable("orbit.bench");
        u32 side = 1;
        while (side * side < g.bench) ++side;
        for (u32 i = 0; i < g.bench; ++i) {
            f32 x = ((f32)(i % side) - (f32)side * 0.5f) * 1.5f, z = ((f32)(i / side) - (f32)side * 0.5f) * 1.5f;
            bench.spawn(transform3_at(point3{x, 0.4f, z - (kArena + 4.0f + (f32)side * 0.75f)}, quat{}, vec3{0.6f, 0.6f, 0.6f}), mesh3_of(l.box, l.bench));
        }
    }

    // The camera: behind and above the player, a fixed angle, whatever way it faces.
    if (Camera3* cam = ctx.resource<Camera3>("camera3.camera")) {
        cam->follow = g.player;
        cam->offset = camera3_orbit(point3{0, 0.8f, 0}, 0.0f, 0.95f, 15.0f);
        cam->offset_in_world = true;
        cam->fov_y = 0.8f;
        cam->layer = 0;
        cam->samples = g.samples;
        // The night: the moon's light from above, a dim ambient, fog in the backdrop's color.
        Environment3& env = cam->env;
        env.hemisphere = true;
        env.ambient = color_rgba(0.09f, 0.11f, 0.17f);
        env.ambient_ground = color_rgba(0.04f, 0.035f, 0.03f);
        env.sun_count = 1;
        env.suns[0].direction = normalize(vec3{0.35f, -1.0f, 0.5f});
        env.suns[0].color = color_rgba(0.65f, 0.75f, 1.0f);
        env.suns[0].lux = 0.35f;
        env.fog = Fog3::Exp2;
        env.fog_color = kNight;
        env.fog_density = 0.03f;
        // --views: the same camera turned a quarter a view, side by side (two) or in a grid.
        if (g.views > 1) {
            Cameras3* more = ctx.resource<Cameras3>("camera3.cameras");
            for (u32 i = 0; i < g.views; ++i) {
                Camera3& c = i == 0 ? *cam : more->at[i - 1];
                if (i) c = *cam;
                c.enabled = true;
                c.offset = camera3_orbit(point3{0, 0.8f, 0}, KV_PI * 0.5f * (f32)i, 0.95f, 15.0f);
                bool grid = g.views > 2;
                c.rect[0] = grid ? 0.5f * (f32)(i % 2) : 0.5f * (f32)i;
                c.rect[1] = grid ? 0.5f * (f32)(i / 2) : 0.0f;
                c.rect[2] = 0.5f;
                c.rect[3] = grid ? 0.5f : 1.0f;
            }
        }
    }
    // --particles: a fountain a little way north of the player's start, alpha discs (white
    // squares: orbit has no particle art), about N alive: N / 2 a second for two seconds each;
    // soft against the ground by --soft meters.
    if (g.particles) {
        Emitter3Desc f;
        f.name = "fountain";
        f.rate = (f32)g.particles * 0.5f;
        f.max_particles = g.particles + g.particles / 4;
        f.shape = EmitterShape3::Cone;
        f.angle = 0.35f;
        f.lifetime = ParticleRange3{2.0f, 2.0f};
        f.speed = ParticleRange3{5.0f, 7.0f};
        f.size = ParticleRange3{0.15f, 0.25f};
        f.gravity = vec3{0, -6.0f, 0};
        f.color_lo = color_rgba(0.4f, 0.7f, 1.0f, 0.5f);
        f.color_hi = color_rgba(0.8f, 0.9f, 1.0f, 0.5f);
        f.soft = g.soft; // --soft: fading where they near the ground, the world pass split around a read of its depth
        Effect3Desc d;
        d.name = "orbit.fountain";
        d.emitters = Span<const Emitter3Desc>(&f, 1);
        Handle fx = particle3_effect_create(*ctx.engine, d);
        particle3_play(*ctx.engine, fx, placement3_at(point3{0, 0.5f, -6.0f}), 1); // it loops: it plays on
    }
    // --decals: N decals each over the whole floor, alternately alpha and multiply, faint: N
    // layers of the screen's floor for the decal pass (3D slice 5, the cost by coverage).
    if (g.decals) {
        decal3_set_cap(*ctx.engine, g.decals);
        for (u32 i = 0; i < g.decals; ++i) {
            Decal3 d;
            d.blend = i & 1 ? DecalBlend3::Multiply : DecalBlend3::Alpha;
            d.color = i & 1 ? color_rgba(0.9f, 0.95f, 1.0f, 0.1f) : color_rgba(0.5f, 0.6f, 0.9f, 0.05f);
            decal3_spawn(*ctx.engine, d, placement3_at(point3{0, 0, 0}, quat{}, vec3{2 * kArena, 1.0f, 2 * kArena}));
        }
    }
    g.made = true;
    KV_INFO("orbit", "%s. F8 flies the free camera (dev builds).%s%s", g.demo ? "Demo: the player walks itself" : "Arrows walk",
            g.bench ? " Bench boxes bob behind the north wall." : "", g.lights ? " Lights wander the arena." : "");
}

// The model's node `name` placed in the model's own space: its local placements composed up
// to its root. False when there is none.
bool node_placement(const Model3& m, const char* name, Placement3& out) {
    for (u32 i = 0; i < m.nodes.len; ++i) {
        if (m.nodes[i].name != name_lookup(name)) continue;
        out = m.nodes[i].local;
        for (u32 p = m.nodes[i].parent; p < m.nodes.len; p = m.nodes[p].parent) out = placement3_compose(m.nodes[p].local, out);
        return true;
    }
    return false;
}

// The braziers, once the model is in and again each time it is built anew: the old rows go
// (their lights with them, as children), the new spawn, each with its torch at "Flame".
void place_braziers(TickContext& ctx, Game& g) {
    const Model3Asset* a = model3_asset(*ctx.engine, g.brazier);
    if (!a || a->state != Model3State::Ready || a->generation == g.brazier_generation) return;
    KTable& props = *ctx.write_ktable("orbit.props");
    KTable& lights = *ctx.write_ktable("orbit.lights");
    Placement3 flame;
    bool lit = node_placement(a->model, "Flame", flame);
    if (!lit) KV_WARN("orbit", "the brazier has no node \"Flame\": no torch lights");
    for (u32 i = 0; i < kBraziers; ++i) {
        if (!g.braziers[i].is_null()) ctx.destroy(g.braziers[i]);
        // Two along each wall, inside it, either side of the door.
        f32 s = (i & 1) ? 5.0f : -5.0f, in = kArena - 1.2f;
        const point3 at[4] = {point3{s, 0, -in}, point3{s, 0, in}, point3{-in, 0, s}, point3{in, 0, s}};
        g.braziers[i] = model3_spawn(props, a->model, placement3_at(at[i / 2], quat{}, vec3{0.9f, 0.9f, 0.9f}));
        if (lit && !g.braziers[i].is_null())
            lights.spawn(Transform3{}, local3_at(flame.position), Parent{g.braziers[i]}, light3_of(color_rgba(1.0f, 0.55f, 0.2f), 7.0f, 7.5f));
    }
    g.brazier_generation = a->generation;
}

// Where the player wants to go: the arrows, or the demo's figure of eight.
vec3 intent(const Game& g, const Input* in, u64 tick) {
    if (g.demo) {
        f32 t = (f32)tick * 0.012f;
        return normalize(vec3{cos(t), 0.0f, sin(2.0f * t)});
    }
    vec3 v{};
    if (!in) return v;
    if (in->sampled.down(Key::Left))  v.x -= 1.0f;
    if (in->sampled.down(Key::Right)) v.x += 1.0f;
    if (in->sampled.down(Key::Up))    v.z -= 1.0f;
    if (in->sampled.down(Key::Down))  v.z += 1.0f;
    return normalize(v);
}

// ---- the tick ----------------------------------------------------------------------------

void orbit_tick(TickContext& ctx) {
    Game& g = ctx.state_as<Game>();
    if (!g.made) make_scene(ctx, g);
    f32 dt = (f32)ctx.dt;
    KTable& players  = *ctx.write_ktable("orbit.player");
    KTable& attached = *ctx.write_ktable("orbit.attached");

    // The player: speeds up toward its intent, slows without one, turns to face where it goes,
    // and stays inside the walls.
    Transform3* p = players.get<Transform3>(g.player);
    vec3 want = intent(g, ctx.resource<const Input>("input.state"), ctx.tick) * kSpeed;
    g.velocity = lerp(g.velocity, want, clampf(10.0f * dt, 0.0f, 1.0f));
    p->position += g.velocity * dt;
    f32 lim = kArena - 1.0f;
    p->position.x = clampf(p->position.x, -lim, lim);
    p->position.z = clampf(p->position.z, -lim, lim);
    if (length_sq(g.velocity) > 0.04f) {
        f32 aim = atan2(-g.velocity.x, -g.velocity.z); // yaw that turns -z toward the velocity
        f32 d = aim - g.heading;
        while (d > KV_PI) d -= 2.0f * KV_PI;
        while (d < -KV_PI) d += 2.0f * KV_PI;
        g.heading += d * clampf(kTurn * dt, 0.0f, 1.0f);
    }
    p->rotation = quat_axis_angle(vec3_y(), g.heading);

    // The moon's chain turns: the pivot about +y, the moon about its own tilted axis.
    g.spin += dt;
    attached.get<Local3>(g.pivot)->rotation = quat_axis_angle(vec3_y(), g.spin * 1.3f);
    attached.get<Local3>(g.moon)->rotation = quat_axis_angle(vec3{0.3f, 1, 0}, g.spin * 3.0f);

    // The bench bobs.
    if (g.bench) {
        KTable& bench = *ctx.write_ktable("orbit.bench");
        Span<Transform3> rows = bench.rows_of<Transform3>();
        for (u32 i = 0; i < rows.len; ++i) {
            if (!bench.is_alive(i)) continue;
            rows[i].position.y = 0.4f + 0.3f * sin(g.spin * 2.0f + (f32)(i % 97) * 0.37f);
            rows[i].rotation = quat_axis_angle(vec3_y(), g.spin + (f32)(i % 13));
        }
    }

    // The wandering lights: each on its own loop over the arena.
    if (g.lights) {
        KTable& wisps = *ctx.write_ktable("orbit.wisps");
        Span<Transform3> rows = wisps.rows_of<Transform3>();
        for (u32 i = 0; i < rows.len; ++i) {
            if (!wisps.is_alive(i)) continue;
            f32 k = (f32)i, t = g.spin * (0.3f + 0.05f * (f32)(i % 7)) + k * 2.39996f;
            f32 rad = 3.0f + 9.0f * (f32)((i * 37) % 64) / 64.0f;
            rows[i].position = point3{rad * cos(t), 1.0f + 0.6f * sin(t * 1.7f + k), rad * sin(t * 0.9f)};
        }
    }
    place_braziers(ctx, g);

    // Debug drawing: the player's bounds; the chain as axes (where they were composed last
    // tick, which is where the frames between show them).
    debug3_box(ctx, *p, vec3{0.4f, 1.0f, 0.4f}, debug3_style(color_rgba(1, 1, 0, 1), 1.5f));
    if (const Transform3* t = attached.get<Transform3>(g.pivot)) debug3_axes(ctx, *t, 0.8f, 2.0f, Depth3::OnTop);
    if (const Transform3* t = attached.get<Transform3>(g.moon)) debug3_axes(ctx, *t, 0.6f);

    for (const ExitRequested& e : ctx.received<ExitRequested>()) {
        KV_UNUSED(e);
        engine_request_quit(*ctx.engine);
    }
}

// The Frame cycle: a grid on the floor, for this frame.
void orbit_frame(TickContext& ctx) {
    debug3_grid(ctx, point3{0, 0.01f, 0}, 2.0f, 14, debug3_style(color_rgba(0.4f, 0.6f, 0.9f, 0.5f), 1.0f));
}

bool orbit_startup(Engine& engine, ModuleInstance& self) {
    Game* g = arena_push<Game>(self.arena);
    if (!g) return false;
    self.set_state(g);
    Renderer* r = renderer_get(engine);
    if (!r) return false;
    if (!renderer3_supported(r)) KV_WARN("orbit", "this renderer draws no 3D yet: only the sprites show");
    g->demo = frameloop_flag(engine, "--demo");
    if (const char* n = frameloop_option(engine, "--bench")) {
        long v = strtol(n, nullptr, 10);
        g->bench = v < 0 ? 0 : v > (long)kBenchMax ? kBenchMax : (u32)v;
    }
    if (const char* n = frameloop_option(engine, "--lights")) {
        long v = strtol(n, nullptr, 10);
        g->lights = v < 0 ? 0 : v > (long)kLightsMax ? kLightsMax : (u32)v;
    }
    if (const char* n = frameloop_option(engine, "--samples")) {
        long v = strtol(n, nullptr, 10);
        g->samples = v < 1 ? 1 : v > 8 ? 8 : (u32)v;
    }
    if (const char* n = frameloop_option(engine, "--views")) {
        long v = strtol(n, nullptr, 10);
        g->views = v < 1 ? 1 : v > (long)kCamera3Count ? kCamera3Count : (u32)v;
    }
    g->blended = frameloop_flag(engine, "--blended");
    if (const char* n = frameloop_option(engine, "--particles")) {
        long v = strtol(n, nullptr, 10);
        g->particles = v < 0 ? 0 : v > 262144 ? 262144 : (u32)v;
    }
    if (const char* n = frameloop_option(engine, "--soft")) {
        f32 v = strtof(n, nullptr);
        g->soft = v > 0.0f ? v : 0.0f;
    }
    if (const char* n = frameloop_option(engine, "--decals")) {
        long v = strtol(n, nullptr, 10);
        g->decals = v < 0 ? 0 : v > 4096 ? 4096 : (u32)v;
    }
    if (const char* n = frameloop_option(engine, "--particle-sort"))
        particle3_sort_override(engine, !strcmp(n, "each") ? ParticleSort3::Each : !strcmp(n, "group") ? ParticleSort3::Group : ParticleSort3::Auto);
    g->brazier = model3_load(engine, "orbit/brazier.mok");
    if (!make_look(r, g->look)) return false;
    if (g->blended) { // the bench's boxes, half seen through
        Material3Desc d;
        d.name = "orbit.bench.glass";
        d.base_color = color_rgba(0.3f, 0.7f, 0.4f, 0.5f);
        d.unlit = false;
        d.metallic = 0.0f;
        d.roughness = 0.8f;
        d.alpha_mode = AlphaMode3::Blend;
        g->look.bench = renderer3_material_create(r, d);
    }
    return true;
}

constinit const KTableDesc k_ktables[] = {
    {.name = ".scenery", .components = "Transform3, Mesh3", .capacity = 512},
    {.name = ".player", .components = "Transform3, Mesh3", .capacity = 1},
    {.name = ".attached", .components = "Transform3, Mesh3, Local3, Parent", .capacity = 16},
    {.name = ".bench", .components = "Transform3, Mesh3", .capacity = kBenchMax},
    {.name = ".wisps", .components = "Transform3, Light3", .capacity = kLightsMax},
    // Cosmetic: the braziers come from a file, in when it is, which no tick may depend on; and
    // the lights that ride on them and on the moon.
    {.name = ".props", .components = "Transform3, Local3, Parent, Mesh3", .capacity = 512, .cosmetic = true},
    {.name = ".lights", .components = "Transform3, Local3, Parent, Light3", .capacity = 32, .cosmetic = true},
};

constinit const SystemDesc k_systems[] = {
    {.name = ".tick", .phase = Phase::Sim, .fn = orbit_tick,
     .reads = "input.state, ExitRequested",
     .writes = ".scenery, .player, .attached, .bench, .wisps, .props, .lights, sprite.entity, camera3.camera, camera3.cameras",
     .appends = "debug3.shapes"},
    {.name = ".frame", .phase = Phase::Frame, .fn = orbit_frame, .appends = "debug3.shapes"},
};

} // namespace

KV_MODULE_DEFINE(orbit_module) = {
    .name    = "orbit",
    .ktables = k_ktables,
    .systems = k_systems,
    .startup = orbit_startup,
    .memory  = {.reserve = 64 * 1024},
};

} // namespace kv
