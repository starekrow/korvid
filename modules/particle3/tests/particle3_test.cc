// The simulation: a rate spawns its share of each step, bursts at their times, particles die at
// their lifetimes in spawn order, gravity pulls, the same seed and steps make the same particles
// and another seed others; the output's runs and sorts. The module: a row's effect plays at its
// place, a one-shot plays out and goes, the override forces the sort, and off draws nothing.
#include <math.h>
#include "korvid/particle3/module.h"
#include "korvid/particle3/particle3.h"
#include "korvid/scene3/module.h"
#include "korvid/scene/module.h"
#include "korvid/sprite/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"
#include "korvid/mok/eok.h"
#include <string.h>

namespace {

using namespace kv;

constinit const KTableDesc k_ktables[] = {{.name = ".torch", .components = "Transform3, Effect3", .capacity = 8}};
KV_MODULE_DEFINE(k_t) = {.name = "t", .ktables = k_ktables};

} // namespace

void test_particle3_sim(kv::TestCtx& c) {
    using namespace kv;
    c.begin("particle3 simulation");
    Emitter3Desc em[2];
    em[0].rate = 10.0f;
    em[0].lifetime = ParticleRange3{0.5f, 0.5f};
    em[0].speed = ParticleRange3{1.0f, 2.0f};
    em[0].gravity = vec3{0, -10, 0};
    em[1].rate = 0.0f;
    em[1].loop = false;
    em[1].duration = 1.0f;
    em[1].bursts = 1;
    em[1].burst_count[0] = 7;
    em[1].burst_at[0] = 0.25f;
    em[1].additive = true;
    em[1].lifetime = ParticleRange3{0.3f, 0.3f};
    Effect3Desc d;
    d.name = "test";
    d.emitters = Span<const Emitter3Desc>(em, 2);
    ParticleEffect3 fx;
    KV_CHECK(c, particle3_effect_make(fx, nullptr, d, mem_general()) && fx.emitters.len == 2);
    ParticleSim3 a, b, other;
    particle3_sim_init(a, &fx, 1, mem_general());
    particle3_sim_init(b, &fx, 1, mem_general());
    particle3_sim_init(other, &fx, 2, mem_general());
    affine3 at = affine3_trs(placement3_at(point3{0, 5, 0}));
    for (u32 k = 0; k < 15; ++k) { // a quarter second at 60 fps
        particle3_sim_step(a, 1.0f / 60.0f, at, true);
        particle3_sim_step(b, 1.0f / 60.0f, at, true);
        particle3_sim_step(other, 1.0f / 60.0f, at, true);
    }
    // 10 a second for a quarter, each at its tenth's start: three (at 0, 0.1, 0.2); the burst at 0.25 s: seven.
    KV_CHECK(c, a.emitters[0].particles.len == 3 && a.emitters[1].particles.len == 7);
    KV_CHECK(c, a.emitters[0].particles.len == b.emitters[0].particles.len &&
                memcmp(a.emitters[0].particles.data, b.emitters[0].particles.data, sizeof(Particle3State) * 2) == 0);
    KV_CHECK(c, memcmp(a.emitters[0].particles.data, other.emitters[0].particles.data, sizeof(Particle3State) * 2) != 0);
    // Gravity: the first one is falling.
    KV_CHECK(c, a.emitters[0].particles[0].velocity.y < 2.0f - 10.0f * 0.2f + 0.1f);
    // Output: two runs; Auto takes Each for the alpha one, Group for the additive one; Each forced.
    Array<ParticleRun3> runs;
    Array<Particle3> parts;
    particle3_sim_output(a, at, ParticleSort3::Auto, runs, parts);
    KV_CHECK(c, runs.len == 2 && parts.len == 10 && runs[0].sort == ParticleSort3::Each && runs[1].sort == ParticleSort3::Group && runs[1].first == 3);
    runs.clear();
    parts.clear();
    particle3_sim_output(a, at, ParticleSort3::Each, runs, parts);
    KV_CHECK(c, runs[1].sort == ParticleSort3::Each);
    // The burst's particles die at 0.3 s and it does not loop; the rate's emitter loops on.
    for (u32 k = 0; k < 30; ++k) particle3_sim_step(a, 1.0f / 60.0f, at, true);
    KV_CHECK(c, a.emitters[1].particles.len == 0 && a.emitters[0].particles.len > 0 && !particle3_sim_done(a));
    // Not emitting: what is alive dies out; the second emitter is done; the first loops, so not done.
    for (u32 k = 0; k < 60; ++k) particle3_sim_step(a, 1.0f / 60.0f, at, false);
    KV_CHECK(c, particle3_sim_alive(a) == 0);
    runs.free();
    parts.free();
    particle3_sim_free(a);
    particle3_sim_free(b);
    particle3_sim_free(other);
    particle3_effect_free(fx, nullptr);
}

void test_particle3_module(kv::TestCtx& c) {
    using namespace kv;
    c.begin("particle3 module");
    const ModuleDesc* const list[] = {&sprite_module, &scene_module, &scene3_module, &particle3_module, &k_t};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    if (!engine_ktable(e, "t.torch")) return;
    Emitter3Desc em;
    em.rate = 60.0f;
    em.lifetime = ParticleRange3{1.0f, 1.0f};
    Effect3Desc d;
    d.name = "torch";
    d.emitters = Span<const Emitter3Desc>(&em, 1);
    Handle fx = particle3_effect_create(e, d);
    KV_CHECK(c, !fx.is_null());
    KTable* torches = engine_ktable(e, "t.torch");
    Effect3 t;
    t.effect = fx;
    Handle a = torches->spawn(transform3_at(point3{1, 0, 0}), t);
    auto frame = [&]() { engine_frame_cycle(e, 1.0 / 60.0); };
    for (u32 k = 0; k < 30; ++k) frame();
    u32 alive = particle3_alive(e);
    KV_CHECK(c, alive >= 28 && alive <= 30);
    // A one-shot of the same: more alive; then, with the row gone and the one-shot's emitter
    // looping, the row's particles die out and the one-shot's go on.
    Emitter3Desc burst;
    burst.rate = 0.0f;
    burst.loop = false;
    burst.duration = 0.1f;
    burst.bursts = 1;
    burst.burst_count[0] = 5;
    burst.lifetime = ParticleRange3{0.2f, 0.2f};
    Effect3Desc bd;
    bd.name = "sparks";
    bd.emitters = Span<const Emitter3Desc>(&burst, 1);
    Handle sparks = particle3_effect_create(e, bd);
    particle3_play(e, sparks, placement3_at(point3{0, 1, 0}));
    frame();
    KV_CHECK(c, particle3_alive(e) >= alive + 5);
    torches->destroy(a);
    for (u32 k = 0; k < 90; ++k) frame();
    KV_CHECK(c, particle3_alive(e) == 0);
    // Off: nothing.
    Handle b = torches->spawn(transform3_at(point3{2, 0, 0}), t);
    particle3_enable(e, false);
    for (u32 k = 0; k < 10; ++k) frame();
    KV_CHECK(c, particle3_alive(e) == 0);
    particle3_enable(e, true);
    for (u32 k = 0; k < 10; ++k) frame();
    KV_CHECK(c, particle3_alive(e) > 0);
    torches->destroy(b);
    particle3_effect_destroy(e, fx);
    particle3_effect_destroy(e, sparks);
    engine_shutdown(e);
}

// A circle spawns on its ring in even steps, its way out away from the center; a length curve
// stretches a particle's length apart from its width; an Axis run carries its axis turned by the
// effect, and its pivot.
void test_particle3_shapes(kv::TestCtx& c) {
    using namespace kv;
    c.begin("particle3 circles, lengths, axes");
    Emitter3Desc em;
    em.rate = 0.0f;
    em.loop = false;
    em.bursts = 1;
    em.burst_count[0] = 4;
    em.shape = EmitterShape3::Circle;
    em.circle_steps = 4;
    em.circle_axis = 1; // about y: in the xz plane
    em.radius = 2.0f;
    em.speed = ParticleRange3{3.0f, 3.0f};
    em.lifetime = ParticleRange3{1.0f, 1.0f};
    em.size = ParticleRange3{1.0f, 1.0f};
    em.aspect = 0.5f;
    em.size_over_life.count = 2; // width 1 to 0
    em.size_over_life.t[1] = 1.0f;
    em.size_over_life.v[0][0] = 1.0f;
    em.length_over_life.count = 2; // length 1 to 9
    em.length_over_life.t[1] = 1.0f;
    em.length_over_life.v[0][0] = 1.0f;
    em.length_over_life.v[1][0] = 9.0f;
    em.facing = ParticleFacing3::Axis;
    em.axis = vec3{0.0f, 0.0f, 1.0f};
    em.pivot[1] = 0.5f;
    Effect3Desc d;
    d.name = "shapes";
    d.emitters = Span<const Emitter3Desc>(&em, 1);
    ParticleEffect3 fx;
    KV_CHECK(c, particle3_effect_make(fx, nullptr, d, mem_general()));
    ParticleSim3 s;
    particle3_sim_init(s, &fx, 1, mem_general());
    affine3 at = affine3_trs(placement3_at(point3{0, 0, 0}));
    particle3_sim_step(s, 1.0f / 60.0f, at, true);
    KV_CHECK(c, s.emitters[0].particles.len == 4);
    bool ring = s.emitters[0].particles.len == 4;
    for (u32 i = 0; ring && i < 4; ++i) {
        const Particle3State& p = s.emitters[0].particles[i];
        f32 r = sqrtf(p.position.x * p.position.x + p.position.z * p.position.z);
        f32 out = (p.position.x * p.velocity.x + p.position.z * p.velocity.z) / (r > 0 ? r : 1);
        ring = fabsf(p.position.y) < 1e-4f && fabsf(r - 2.0f) < 1e-4f && fabsf(out - 3.0f) < 1e-3f;
    }
    KV_CHECK(c, ring);
    // Half its life on: width a half, length five, so its aspect 0.5 * 5 / 0.5.
    for (u32 k = 0; k < 30; ++k) particle3_sim_step(s, 1.0f / 60.0f, at, true);
    Array<ParticleRun3> runs;
    Array<Particle3> parts;
    affine3 turned = affine3_trs(placement3_at(point3{0, 0, 0}, quat_axis_angle(vec3{1, 0, 0}, KV_PI * 0.5f)));
    particle3_sim_output(s, turned, ParticleSort3::Auto, runs, parts);
    KV_CHECK(c, runs.len == 1 && parts.len == 4);
    if (parts.len) KV_CHECK(c, fabsf(parts[0].size - 0.5f) < 0.02f && fabsf(parts[0].aspect - 5.0f) < 0.2f);
    if (runs.len) KV_CHECK(c, runs[0].facing == ParticleFacing3::Axis && fabsf(runs[0].axis[1] + 1.0f) < 1e-4f && runs[0].pivot[1] == 0.5f);
    runs.clear();
    parts.clear();
    particle3_sim_free(s);
    particle3_effect_free(fx, nullptr);
    // Fixed: turned a quarter about z, then the effect a quarter about x: its y to -x, its x to +z.
    em.facing = ParticleFacing3::Fixed;
    em.turn_lo = em.turn_hi = vec3{0.0f, 0.0f, KV_PI * 0.5f};
    KV_CHECK(c, particle3_effect_make(fx, nullptr, d, mem_general()));
    particle3_sim_init(s, &fx, 1, mem_general());
    particle3_sim_step(s, 1.0f / 60.0f, at, true);
    particle3_sim_output(s, turned, ParticleSort3::Auto, runs, parts);
    KV_CHECK(c, runs.len == 1 && runs[0].facing == ParticleFacing3::Fixed && parts.len == 4);
    if (parts.len) {
        vec3 up{parts[0].velocity[0], parts[0].velocity[1], parts[0].velocity[2]};
        vec3 across = particle3_fixed_across(up, parts[0].rotation);
        KV_CHECK(c, length(up - vec3{-1, 0, 0}) < 1e-4f && length(across - vec3{0, 0, 1}) < 1e-4f);
    }
    runs.clear();
    parts.clear();
    particle3_sim_free(s);
    particle3_effect_free(fx, nullptr);
    // A ring of four pieces: its outer edge 2 widths out and 0.5 m up, its inner 1 out and flat,
    // its alpha rising over its first quarter. Five points, from +y toward -x and back.
    Emitter3Desc rg;
    rg.rate = 0.0f;
    rg.bursts = 1;
    rg.burst_count[0] = 1;
    rg.size = ParticleRange3{1.0f, 1.0f};
    rg.ring_segments = 4;
    rg.ring_fades[0] = KV_PI * 0.5f;
    rg.ring_shape.count = 1;
    rg.ring_shape.v[0][0] = 2.0f; rg.ring_shape.v[0][1] = 0.5f; rg.ring_shape.v[0][2] = 1.0f; rg.ring_shape.v[0][3] = 0.0f;
    d.emitters = Span<const Emitter3Desc>(&rg, 1);
    KV_CHECK(c, particle3_effect_make(fx, nullptr, d, mem_general()));
    particle3_sim_init(s, &fx, 1, mem_general());
    particle3_sim_step(s, 1.0f / 60.0f, at, true);
    particle3_sim_output(s, at, ParticleSort3::Auto, runs, parts);
    KV_CHECK(c, runs.len == 1 && runs[0].ribbon && runs[0].sort == ParticleSort3::Group && runs[0].count == 5 && parts.len == 5);
    if (parts.len == 5) {
        auto pos = [&](u32 i) { return vec3{parts[i].position[0], parts[i].position[1], parts[i].position[2]}; };
        auto way = [&](u32 i) { return vec3{parts[i].velocity[0], parts[i].velocity[1], parts[i].velocity[2]}; };
        KV_CHECK(c, length(pos(0) - vec3{0, 1.5f, 0.25f}) < 1e-4f && fabsf(parts[0].size - sqrtf(1.25f)) < 1e-4f);
        KV_CHECK(c, length(way(0) - normalize(vec3{0, -1, -0.5f})) < 1e-4f);              // outer (u 0) to inner (u 1)
        KV_CHECK(c, length(pos(1) - vec3{-1.5f, 0, 0.25f}) < 1e-4f && length(pos(4) - pos(0)) < 1e-4f);
        KV_CHECK(c, (parts[0].frame & 2u) && (parts[4].frame & 1u) && parts[2].frame == 0 && parts[4].rotation == 1.0f && parts[2].rotation == 0.5f);
        KV_CHECK(c, parts[0].color[3] == 0.0f && fabsf(parts[1].color[3] - 1.0f) < 1e-4f);
    }
    runs.free();
    parts.free();
    particle3_sim_free(s);
    particle3_effect_free(fx, nullptr);
}

// A child emitter runs once a parent particle, from its birth, where it is, turned as it is; a
// following child moves with it; a ribbon's strips go out one a parent, oldest to newest, marked
// first and last; a parent gone, its children stop spawning (after one last step).
void test_particle3_children(kv::TestCtx& c) {
    using namespace kv;
    c.begin("particle3 children and ribbons");
    Emitter3Desc em[2];
    em[0].rate = 0.0f;
    em[0].loop = false;
    em[0].bursts = 1;
    em[0].burst_count[0] = 2;
    em[0].shape = EmitterShape3::Circle;
    em[0].circle_steps = 2; // at +x and -x
    em[0].radius = 1.0f;
    em[0].speed = ParticleRange3{0.0f, 0.0f};
    em[0].velocity_lo = em[0].velocity_hi = vec3{0, 6, 0}; // rising
    em[0].lifetime = ParticleRange3{0.5f, 0.5f};
    em[0].turn_speed = vec3{0, 3.14159265f, 0}; // half a turn a second about y
    em[0].hidden = true;
    em[1].parent = 0;
    em[1].rate = 60.0f;
    em[1].loop = true;
    em[1].duration = 1.0f;
    em[1].offset = vec3{0.5f, 0, 0};
    em[1].speed = ParticleRange3{0.0f, 0.0f};
    em[1].lifetime = ParticleRange3{2.0f, 2.0f};
    em[1].ribbon = true;
    em[1].ribbon_faces_camera = false;
    em[1].max_particles = 4096;
    Effect3Desc d;
    d.name = "kids";
    d.emitters = Span<const Emitter3Desc>(em, 2);
    ParticleEffect3 fx;
    KV_CHECK(c, particle3_effect_make(fx, nullptr, d, mem_general()));
    ParticleSim3 s;
    particle3_sim_init(s, &fx, 1, mem_general());
    affine3 at = affine3_trs(placement3_at(point3{0, 0, 0}));
    particle3_sim_step(s, 1.0f / 60.0f, at, true);
    KV_CHECK(c, s.emitters[0].particles.len == 2 && s.emitters[1].sources.len == 2);
    for (u32 k = 0; k < 15; ++k) particle3_sim_step(s, 1.0f / 60.0f, at, true);
    // A quarter second on: about 15 points a parent, the newest near its parent, offset along its turned x.
    const EmitterRun3& kids = s.emitters[1];
    KV_CHECK(c, kids.particles.len >= 28 && kids.particles.len <= 34);
    const Particle3State& par = s.emitters[0].particles[0];
    const Particle3State* newest = nullptr;
    for (const Particle3State& p : kids.particles) if (p.source == par.serial) newest = &p;
    KV_CHECK(c, newest && fabsf(newest->position.y - par.position.y) < 0.2f);
    if (newest) {
        vec3 off = newest->position - par.position, x = rotate(par.turn, vec3{0.5f, 0, 0});
        KV_CHECK(c, length(off - x) < 0.1f);
    }
    Array<ParticleRun3> runs;
    Array<Particle3> parts;
    particle3_sim_output(s, at, ParticleSort3::Each, runs, parts);
    KV_CHECK(c, runs.len == 1 && runs[0].ribbon && runs[0].sort == ParticleSort3::Group); // the hidden parent drew nothing; a ribbon is a Group
    u32 firsts = 0, lasts = 0;
    for (const Particle3& p : parts) { firsts += (p.frame & 2u) ? 1u : 0u; lasts += (p.frame & 1u) ? 1u : 0u; }
    KV_CHECK(c, firsts == 2 && lasts == 2 && (parts[0].frame & 2u) && parts[0].rotation == 0.0f);
    KV_CHECK(c, parts.len && fabsf(length(vec3{parts[0].velocity[0], parts[0].velocity[1], parts[0].velocity[2]}) - 1.0f) < 1e-3f); // its width's way
    // The parents die at half a second: their sources go, the points stay their life.
    for (u32 k = 0; k < 30; ++k) particle3_sim_step(s, 1.0f / 60.0f, at, true);
    u32 n = kids.particles.len;
    KV_CHECK(c, s.emitters[0].particles.len == 0 && kids.sources.len == 0 && n > 0 && !particle3_sim_done(s));
    particle3_sim_step(s, 1.0f / 60.0f, at, true);
    KV_CHECK(c, kids.particles.len == n);
    runs.free();
    parts.free();
    particle3_sim_free(s);
    particle3_effect_free(fx, nullptr);
}

// An .eok read into an effect: its emitters' fields as written; its curves; its name.
void test_particle3_eok(kv::TestCtx& c) {
    using namespace kv;
    c.begin("particle3 from an .eok");
    EokBuilder b;
    EokEmitter e{};
    e.name = b.str("flame");
    e.texture = kEokNone;
    e.duration = 1.5f;
    e.rate = 30.0f;
    e.loop = 1;
    e.shape = (u32)EmitterShape3::Cone;
    e.angle = 0.3f;
    e.lifetime[0] = 0.4f; e.lifetime[1] = 0.6f;
    e.additive = 1;
    e.facing = (u32)ParticleFacing3::Velocity;
    e.cols = 4; e.rows = 2; e.frames = 8;
    e.size_over_life.count = 2;
    e.size_over_life.t[1] = 1.0f;
    e.size_over_life.v[0][0] = 1.0f;
    e.size_over_life.v[1][0] = 0.0f;
    e.view_mask = 0xFFFFFFFFu;
    e.length_over_life.count = 2;
    e.length_over_life.t[1] = 1.0f;
    e.axis[2] = 1.0f;
    e.pivot[1] = 0.5f;
    e.circle_steps = 8;
    e.circle_axis = 1;
    e.parent = -1;
    e.flags = kEokRibbon | kEokFollowParent;
    e.turn_speed[1] = 2.0f;
    e.ribbon_taper[2] = 0.5f;
    e.ring_segments = 12;
    e.ring_angles[1] = 3.0f;
    e.ring_shape.count = 1;
    b.emitters.push(e);
    EokEmitter kid = e;
    kid.parent = 0;
    kid.flags = kEokHidden | kEokDieWithParent;
    b.emitters.push(kid);
    Array<u8> file;
    eok_write(b, "torch", file);
    ParticleEffect3 fx;
    const char* why = nullptr;
    KV_CHECK(c, particle3_effect_from_eok(fx, nullptr, file.data, file.len, nullptr, nullptr, mem_general(), &why));
    KV_CHECK(c, fx.emitters.len == 2 && !strcmp(name_str(fx.name), "torch"));
    const Emitter3Desc& d = fx.emitters[0];
    KV_CHECK(c, d.duration == 1.5f && d.rate == 30.0f && d.loop && d.shape == EmitterShape3::Cone && d.lifetime.hi == 0.6f);
    KV_CHECK(c, d.additive && d.facing == ParticleFacing3::Velocity && d.cols == 4 && d.rows == 2 && d.frames == 8 && d.size_over_life.count == 2);
    KV_CHECK(c, fx.emitters.len == 2 && d.parent == -1 && d.ribbon && d.follow_parent && !d.hidden && d.turn_speed.y == 2.0f && d.ribbon_taper[2] == 0.5f && d.ribbon_taper[0] == 1.0f);
    KV_CHECK(c, fx.emitters.len == 2 && fx.emitters[1].parent == 0 && fx.emitters[1].hidden && fx.emitters[1].die_with_parent && !fx.emitters[1].ribbon);
    KV_CHECK(c, d.ring_segments == 12 && d.ring_angles[1] == 3.0f && d.ring_shape.count == 1);
    KV_CHECK(c, d.length_over_life.count == 2 && d.axis.z == 1.0f && d.axis.y == 0.0f && d.pivot[1] == 0.5f && d.circle_steps == 8 && d.circle_axis == 1);
    file[0] ^= 1;
    KV_CHECK(c, !particle3_effect_from_eok(fx, nullptr, file.data, file.len, nullptr, nullptr, mem_general(), &why) && why);
    particle3_effect_free(fx, nullptr);
    file.free();
    b.emitters.free();
    b.strings.free();
}

