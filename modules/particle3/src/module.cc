// The particle3 module (korvid/particle3/module.h): effects by handle, a simulation a placed
// emitter and a one-shot, stepped in the Frame cycle and handed to the renderer.
#include "korvid/particle3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/map.h"
#include "korvid/core/pool.h"
#include "korvid/core/profile.h"
#include "korvid/math/fields.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene3/module.h"

namespace kv {

namespace {

constexpr u32 kEffects = 256;

struct Placed {
    Handle       entity;
    Handle       effect;
    ParticleSim3 sim;
    affine3      at;
    bool         seen = false;   // this frame
    bool         orphan = false; // its row or its Effect3 is gone: no more spawns, then gone
};

struct OneShot {
    ParticleSim3 sim;
    affine3      at;
};

struct ModuleState {
    Pool<ParticleEffect3> effects;
    Array<Placed>         placed;  // in the order rows were first seen
    Map<u64, u32>         placed_of;
    Array<OneShot>        shots;
    Array<ParticleRun3>   runs;
    Array<Particle3>      particles;
    ParticleSort3         sort = ParticleSort3::Auto;
    bool                  enabled = true;
    Allocator*            alloc = nullptr;
};

constinit const FieldDesc     k_effect3_fields[] = {KV_FIELDS(Effect3, effect, playing, seed)};
constinit const ComponentDesc k_components[]     = {KV_COMPONENT(Effect3, k_effect3_fields, CompCosmetic)};

ModuleState* state_of(Engine& e) { return engine_module_state_as<ModuleState>(e, "particle3"); }

void reindex(ModuleState& s) {
    s.placed_of.clear();
    for (u32 i = 0; i < s.placed.len; ++i) s.placed_of.set(s.placed[i].entity.bits, i);
}

void clear_all(ModuleState& s) {
    for (Placed& p : s.placed) particle3_sim_free(p.sim);
    for (OneShot& o : s.shots) particle3_sim_free(o.sim);
    s.placed.clear();
    s.placed_of.clear();
    s.shots.clear();
}

// Phase Frame: every placed emitter and one-shot stepped by the frame's time, the frame's
// particles to the renderer.
void particle3_step(TickContext& ctx) {
    KV_ZONE("particle3.step");
    ModuleState& s = ctx.state_as<ModuleState>();
    Engine& e = *ctx.engine;
    Renderer* r = renderer_get(e);
    s.runs.clear();
    s.particles.clear();
    if (!s.enabled) {
        if (r) renderer3_particles(r, s.runs.span(), s.particles.span());
        return;
    }
    f32 dt = (f32)ctx.dt;
    f32 alpha = e.clock.alpha();
    for (Placed& p : s.placed) p.seen = false;
    bool grew = false;
    for (KTable& table : e.ktables) {
        if (!table.has(ComponentType<Transform3>::id) || !table.has(ComponentType<Effect3>::id)) continue;
        Span<Transform3> cur = table.rows_of<Transform3>();
        Span<const Transform3> prev = table.prev_rows_of<Transform3>();
        Span<Effect3> fx = table.rows_of<Effect3>();
        for (u32 i = 0; i < table.rows(); ++i) {
            if (!table.is_alive(i)) continue;
            const ParticleEffect3* effect = s.effects.get(fx[i].effect);
            if (!effect) continue;
            Handle h = table.handle_at(i);
            u32* at = s.placed_of.find(h.bits);
            if (at && s.placed[*at].effect != fx[i].effect) { // another effect: the old one let go
                s.placed[*at].orphan = true;
                s.placed[*at].entity = Handle{};
                s.placed_of.remove(h.bits);
                at = nullptr;
            }
            if (!at) {
                Placed np;
                np.entity = h;
                np.effect = fx[i].effect;
                particle3_sim_init(np.sim, effect, fx[i].seed, s.alloc);
                s.placed.push(np);
                s.placed_of.set(h.bits, s.placed.len - 1);
                at = s.placed_of.find(h.bits);
                grew = true;
            }
            Placed& p = s.placed[*at];
            Placement3 place = prev.len > i ? lerp(prev[i], cur[i], alpha) : cur[i];
            p.at = affine3_trs(place);
            p.seen = true;
            particle3_sim_step(p.sim, dt, p.at, fx[i].playing);
        }
    }
    // Rows gone: no more spawns where they were; then, once nothing is alive, let go.
    bool removed = false;
    u32 kept = 0;
    for (u32 i = 0; i < s.placed.len; ++i) {
        Placed& p = s.placed[i];
        if (!p.seen) {
            p.orphan = true;
            if (s.effects.get(p.effect)) particle3_sim_step(p.sim, dt, p.at, false);
            if (!s.effects.get(p.effect) || !particle3_sim_alive(p.sim)) { particle3_sim_free(p.sim); removed = true; continue; }
        }
        s.placed[kept++] = p;
    }
    s.placed.len = kept;
    if (removed || grew) reindex(s);
    // One-shots.
    u32 shots = 0;
    for (u32 i = 0; i < s.shots.len; ++i) {
        OneShot& o = s.shots[i];
        particle3_sim_step(o.sim, dt, o.at, true);
        if (particle3_sim_done(o.sim)) { particle3_sim_free(o.sim); continue; }
        s.shots[shots++] = o;
    }
    s.shots.len = shots;
    // The frame's particles.
    for (const Placed& p : s.placed) particle3_sim_output(p.sim, p.at, s.sort, s.runs, s.particles);
    for (const OneShot& o : s.shots) particle3_sim_output(o.sim, o.at, s.sort, s.runs, s.particles);
    KV_MARK_V("particle3 particles", s.particles.len);
    if (r) renderer3_particles(r, s.runs.span(), s.particles.span());
}

bool particle3_startup(Engine&, ModuleInstance& self) {
    ModuleState* s = arena_push<ModuleState>(self.arena);
    if (!s) return false;
    s->alloc = &self.general;
    s->placed.alloc = s->shots.alloc = s->runs.alloc = s->particles.alloc = &self.general;
    s->placed_of.init(&self.general);
    if (!s->effects.init(kEffects, self.general.tag)) return false;
    self.set_state(s);
    return true;
}

void particle3_shutdown(Engine& e, ModuleInstance& self) {
    ModuleState* s = self.state_as<ModuleState>();
    if (!s) return;
    clear_all(*s);
    Renderer* r = renderer_get(e);
    for (u32 i = 0; i < s->effects.len; ++i)
        if (s->effects.is_alive(i)) particle3_effect_free(s->effects.items[i], r);
    s->effects.free();
    s->placed.free();
    s->placed_of.free();
    s->shots.free();
    s->runs.free();
    s->particles.free();
}

constinit const SystemDesc k_systems[] = {
    {.name = ".step", .phase = Phase::Frame, .fn = particle3_step, .reads = "*[Effect3].Transform3, *[Effect3].Effect3", .main_thread = true},
};

} // namespace

KV_MODULE_DEFINE(particle3_module) = {
    .name       = "particle3",
    .components = k_components,
    .systems    = k_systems,
    .startup    = particle3_startup,
    .shutdown   = particle3_shutdown,
    .memory     = {.reserve = 64 * 1024},
};

Handle particle3_effect_create(Engine& e, const Effect3Desc& desc) {
    ModuleState* s = state_of(e);
    if (!s) return Handle{};
    ParticleEffect3 fx;
    particle3_effect_make(fx, renderer_get(e), desc, s->alloc);
    Handle h = s->effects.create(fx);
    if (h.is_null()) {
        KV_ERROR("particle3", "effect '%s': no room (%u effects)", desc.name ? desc.name : "", kEffects);
        particle3_effect_free(fx, renderer_get(e));
    }
    return h;
}

void particle3_effect_destroy(Engine& e, Handle effect) {
    ModuleState* s = state_of(e);
    ParticleEffect3* fx = s ? s->effects.get(effect) : nullptr;
    if (!fx) return;
    // What plays it stops at once.
    u32 kept = 0;
    for (u32 i = 0; i < s->placed.len; ++i) {
        if (s->placed[i].effect == effect) { particle3_sim_free(s->placed[i].sim); continue; }
        s->placed[kept++] = s->placed[i];
    }
    s->placed.len = kept;
    reindex(*s);
    kept = 0;
    for (u32 i = 0; i < s->shots.len; ++i) {
        if (s->shots[i].sim.effect == fx) { particle3_sim_free(s->shots[i].sim); continue; }
        s->shots[kept++] = s->shots[i];
    }
    s->shots.len = kept;
    particle3_effect_free(*fx, renderer_get(e));
    s->effects.destroy(effect);
}

const ParticleEffect3* particle3_effect(Engine& e, Handle effect) {
    ModuleState* s = state_of(e);
    return s ? s->effects.get(effect) : nullptr;
}

void particle3_play(Engine& e, Handle effect, const Placement3& at, u32 seed) {
    ModuleState* s = state_of(e);
    const ParticleEffect3* fx = s ? s->effects.get(effect) : nullptr;
    if (!fx || !s->enabled) return;
    OneShot o;
    particle3_sim_init(o.sim, fx, seed, s->alloc);
    o.at = affine3_trs(at);
    s->shots.push(o);
}

void particle3_sort_override(Engine& e, ParticleSort3 sort) {
    if (ModuleState* s = state_of(e)) s->sort = sort;
}

ParticleSort3 particle3_sort_override_of(Engine& e) {
    ModuleState* s = state_of(e);
    return s ? s->sort : ParticleSort3::Auto;
}

void particle3_enable(Engine& e, bool on) {
    ModuleState* s = state_of(e);
    if (!s || s->enabled == on) return;
    s->enabled = on;
    if (!on) clear_all(*s);
}

u32 particle3_alive(Engine& e) {
    ModuleState* s = state_of(e);
    return s ? s->particles.len : 0;
}

} // namespace kv
