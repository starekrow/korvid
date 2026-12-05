// The simulation: a rate spawns its share of each step, bursts at their times, particles die at
// their lifetimes in spawn order, gravity pulls, the same seed and steps make the same particles
// and another seed others; the output's runs and sorts. The module: a row's effect plays at its
// place, a one-shot plays out and goes, the override forces the sort, and off draws nothing.
#include "korvid/particle3/module.h"
#include "korvid/particle3/particle3.h"
#include "korvid/scene3/module.h"
#include "korvid/scene/module.h"
#include "korvid/sprite/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"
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
    // 10 a second for a quarter: two (the third is owed); the burst at 0.25 s: seven.
    KV_CHECK(c, a.emitters[0].particles.len == 2 && a.emitters[1].particles.len == 7);
    KV_CHECK(c, a.emitters[0].particles.len == b.emitters[0].particles.len &&
                memcmp(a.emitters[0].particles.data, b.emitters[0].particles.data, sizeof(Particle3State) * 2) == 0);
    KV_CHECK(c, memcmp(a.emitters[0].particles.data, other.emitters[0].particles.data, sizeof(Particle3State) * 2) != 0);
    // Gravity: the first one is falling.
    KV_CHECK(c, a.emitters[0].particles[0].velocity.y < 2.0f - 10.0f * 0.2f + 0.1f);
    // Output: two runs; Auto takes Each for the alpha one, Group for the additive one; Each forced.
    Array<ParticleRun3> runs;
    Array<Particle3> parts;
    particle3_sim_output(a, at, ParticleSort3::Auto, runs, parts);
    KV_CHECK(c, runs.len == 2 && parts.len == 9 && runs[0].sort == ParticleSort3::Each && runs[1].sort == ParticleSort3::Group && runs[1].first == 2);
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
