// The particle3 module (korvid/particle3/module.h): effects by handle, made from descriptions or
// loaded from .eok files with their textures (built on the main thread once all are in, again when
// any changes); a simulation a placed emitter and a one-shot, stepped in the Frame cycle and
// handed to the renderer.
#include "korvid/particle3/module.h"
#include "korvid/asset/blob.h"
#include "korvid/asset/scope.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/map.h"
#include "korvid/core/memory.h"
#include "korvid/core/pool.h"
#include "korvid/core/profile.h"
#include "korvid/math/fields.h"
#include "korvid/mok/eok.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene3/module.h"
#include <string.h>

namespace kv {

namespace {

constexpr u32 kEffects = 256;

// An effect: made from a description (ready at once), or loaded from an .eok and its textures.
struct EffectRec {
    ParticleEffect3 fx;
    bool            ready = false, failed = false, told = false;
    u32             generation = 0;  // times built again: what plays it starts over
    char*           path = nullptr;  // a loaded one's (the module's allocator), else null
    usize           path_size = 0;
    Handle          blob;            // its .eok, held
    Array<Handle>   texture_blobs;   // its .ktex blobs, held
    u32             seen = 0;        // the generations it was built from, summed
};

struct Placed {
    Handle       entity;
    Handle       effect;
    u32          generation = 0;     // its effect's when its simulation began
    ParticleSim3 sim;
    affine3      at;
    bool         seen = false;       // this frame
};

struct OneShot {
    Handle       effect;
    u32          generation = 0;
    u32          seed = 0;
    bool         begun = false;      // its effect was in, and its simulation made
    ParticleSim3 sim;
    affine3      at;
};

struct ModuleState {
    Pool<EffectRec>     effects;
    Array<Placed>       placed;      // in the order rows were first seen
    Map<u64, u32>       placed_of;
    Array<OneShot>      shots;
    Array<ParticleRun3> runs;
    Array<Particle3>    particles;
    ParticleSort3       sort = ParticleSort3::Auto;
    bool                enabled = true;
    Allocator*          alloc = nullptr;
};

constinit const FieldDesc     k_effect3_fields[] = {KV_FIELDS(Effect3, effect, playing, seed)};
constinit const ComponentDesc k_components[]     = {KV_COMPONENT(Effect3, k_effect3_fields, CompCosmetic)};

ModuleState* state_of(Engine& e) { return engine_module_state_as<ModuleState>(e, "particle3"); }

// The built effect, or null while it is not in (or for a stale handle).
const ParticleEffect3* ready_effect(ModuleState& s, Handle h) {
    EffectRec* r = s.effects.get(h);
    return r && r->ready ? &r->fx : nullptr;
}

u32 generation_of(ModuleState& s, Handle h) {
    EffectRec* r = s.effects.get(h);
    return r ? r->generation : 0;
}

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

// ---- loading ---------------------------------------------------------------------------------

struct ReadCtx { Engine* e; };
bool read_texture(void* user, const char* path, const u8** data, usize* size) {
    Engine& e = *((ReadCtx*)user)->e;
    const BlobAsset* b = asset_blob(e, asset_load_blob(e, path, Handle{}));
    if (!b || b->state != AssetState::Ready) return false;
    *data = b->data;
    *size = b->size;
    return true;
}

void fail(EffectRec& r, const char* why) {
    if (!r.ready) r.failed = true;
    if (r.told) return;
    r.told = true;
    KV_WARN("particle3", "effect '%s': %s", r.path ? r.path : "?", why);
}

// A loaded effect's files: its .eok in, its textures asked for; all in, built (again, when one's
// generation moved).
void advance(Engine& e, ModuleState& s, EffectRec& r) {
    if (!r.path) return;
    const BlobAsset* b = asset_blob(e, r.blob);
    if (!b || b->state == AssetState::Pending) return;
    if (b->state == AssetState::Failed) { fail(r, "its file would not read"); return; }
    u32 seen = b->generation + 1;
    for (Handle t : r.texture_blobs) {
        const BlobAsset* tb = asset_blob(e, t);
        if (!tb || tb->state == AssetState::Pending) return;
        seen += tb->generation;
    }
    if ((r.ready || r.failed) && seen == r.seen) return;
    // Its textures, asked for first.
    u8* bytes = (u8*)alloc_in(s.alloc, b->size ? b->size : 16, 16);
    if (!bytes) {
        r.seen = seen;
        fail(r, "no memory for a copy of its bytes");
        return;
    }
    memcpy(bytes, b->data, b->size);
    EokView v;
    const char* why = nullptr;
    if (!eok_read(bytes, b->size, &v, &why)) {
        free_in(s.alloc, bytes, b->size ? b->size : 16);
        r.seen = seen;
        fail(r, why);
        return;
    }
    bool asked = false;
    for (u32 i = 0; i < v.header->emitters; ++i) {
        if (v.emitters[i].texture == kEokNone) continue;
        Handle tb = asset_load_blob(e, v.str(v.emitters[i].texture), Handle{});
        bool have = false;
        for (Handle x : r.texture_blobs) have |= x == tb;
        if (tb.is_null() || have) continue;
        asset_ref(e, tb);
        r.texture_blobs.push(tb);
        asked = true;
    }
    free_in(s.alloc, bytes, b->size ? b->size : 16);
    if (asked) return; // built once they are in
    ReadCtx rc{&e};
    ParticleEffect3 built;
    Renderer* rr = renderer_get(e);
    bool ok = particle3_effect_from_eok(built, rr, b->data, b->size, read_texture, &rc, s.alloc, &why);
    r.seen = seen;
    if (!ok) { fail(r, why); return; }
    bool again = r.ready;
    if (again) particle3_effect_free(r.fx, rr);
    r.fx = built;
    r.ready = true;
    r.failed = r.told = false;
    if (again) {
        ++r.generation;
        KV_INFO("particle3", "effect '%s' built again (generation %u)", r.path, r.generation);
    } else {
        KV_INFO("particle3", "effect '%s' ready: %u emitters", r.path, r.fx.emitters.len);
    }
}

// ---- the frame -------------------------------------------------------------------------------

// Phase Frame: the loaded effects built; every placed emitter and one-shot stepped by the frame's
// time; the frame's particles to the renderer.
void particle3_step(TickContext& ctx) {
    KV_ZONE("particle3.step");
    ModuleState& s = ctx.state_as<ModuleState>();
    Engine& e = *ctx.engine;
    Renderer* r = renderer_get(e);
    for (u32 i = 0; i < s.effects.len; ++i)
        if (s.effects.is_alive(i)) advance(e, s, s.effects.items[i]);
    s.runs.clear();
    s.particles.clear();
    if (!s.enabled) {
        if (r) renderer3_particles(r, s.runs.span(), s.particles.span());
        return;
    }
    f32 dt = (f32)ctx.dt;
    f32 alpha = e.clock.alpha();
    for (Placed& p : s.placed) p.seen = false;
    bool changed = false;
    for (KTable& table : e.ktables) {
        if (!table.has(ComponentType<Transform3>::id) || !table.has(ComponentType<Effect3>::id)) continue;
        Span<Transform3> cur = table.rows_of<Transform3>();
        Span<const Transform3> prev = table.prev_rows_of<Transform3>();
        Span<Effect3> fx = table.rows_of<Effect3>();
        for (u32 i = 0; i < table.rows(); ++i) {
            if (!table.is_alive(i)) continue;
            const ParticleEffect3* effect = ready_effect(s, fx[i].effect);
            if (!effect) continue; // none, stale, or not in yet
            Handle h = table.handle_at(i);
            u32* at = s.placed_of.find(h.bits);
            u32 gen = generation_of(s, fx[i].effect);
            if (at && (s.placed[*at].effect != fx[i].effect || s.placed[*at].generation != gen)) {
                // Another effect, or its effect built again: the old simulation let go at once.
                particle3_sim_free(s.placed[*at].sim);
                s.placed[*at] = s.placed[s.placed.len - 1];
                s.placed.pop();
                reindex(s);
                at = nullptr;
            }
            if (!at) {
                Placed np;
                np.entity = h;
                np.effect = fx[i].effect;
                np.generation = gen;
                particle3_sim_init(np.sim, effect, fx[i].seed, s.alloc);
                s.placed.push(np);
                s.placed_of.set(h.bits, s.placed.len - 1);
                at = s.placed_of.find(h.bits);
                changed = true;
            }
            Placed& p = s.placed[*at];
            Placement3 place = prev.len > i ? lerp(prev[i], cur[i], alpha) : cur[i];
            p.at = affine3_trs(place);
            p.seen = true;
            particle3_sim_step(p.sim, dt, p.at, fx[i].playing);
        }
    }
    // Rows gone: no more spawns where they were; once nothing is alive, let go. An effect gone
    // or built again: let go at once.
    u32 kept = 0;
    for (u32 i = 0; i < s.placed.len; ++i) {
        Placed& p = s.placed[i];
        if (!p.seen) {
            bool live = ready_effect(s, p.effect) && generation_of(s, p.effect) == p.generation;
            if (live) particle3_sim_step(p.sim, dt, p.at, false);
            if (!live || !particle3_sim_alive(p.sim)) { particle3_sim_free(p.sim); changed = true; continue; }
        }
        s.placed[kept++] = p;
    }
    s.placed.len = kept;
    if (changed) reindex(s);
    // One-shots: begun when their effect is in; let go when done, or when their effect is gone
    // or built again.
    u32 shots = 0;
    for (u32 i = 0; i < s.shots.len; ++i) {
        OneShot& o = s.shots[i];
        EffectRec* rec = s.effects.get(o.effect);
        if (!rec || rec->failed) { if (o.begun) particle3_sim_free(o.sim); continue; }
        if (!rec->ready) { s.shots[shots++] = o; continue; } // waits for it
        if (!o.begun) {
            particle3_sim_init(o.sim, &rec->fx, o.seed, s.alloc);
            o.generation = rec->generation;
            o.begun = true;
        } else if (o.generation != rec->generation) {
            particle3_sim_free(o.sim);
            continue;
        }
        particle3_sim_step(o.sim, dt, o.at, true);
        if (particle3_sim_done(o.sim)) { particle3_sim_free(o.sim); continue; }
        s.shots[shots++] = o;
    }
    s.shots.len = shots;
    // The frame's particles.
    for (const Placed& p : s.placed) particle3_sim_output(p.sim, p.at, s.sort, s.runs, s.particles);
    for (const OneShot& o : s.shots)
        if (o.begun) particle3_sim_output(o.sim, o.at, s.sort, s.runs, s.particles);
    KV_MARK_V("particle3 particles", s.particles.len);
    if (r) renderer3_particles(r, s.runs.span(), s.particles.span());
}

void release(Engine& e, ModuleState& s, EffectRec& r) {
    Renderer* rr = renderer_get(e);
    if (r.ready) particle3_effect_free(r.fx, rr);
    if (!r.blob.is_null()) asset_unref(e, r.blob);
    for (Handle t : r.texture_blobs) asset_unref(e, t);
    r.texture_blobs.free();
    if (r.path) free_in(s.alloc, r.path, r.path_size);
    r.path = nullptr;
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
    for (u32 i = 0; i < s->effects.len; ++i)
        if (s->effects.is_alive(i)) release(e, *s, s->effects.items[i]);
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
    EffectRec rec;
    particle3_effect_make(rec.fx, renderer_get(e), desc, s->alloc);
    rec.ready = true;
    Handle h = s->effects.create(rec);
    if (h.is_null()) {
        KV_ERROR("particle3", "effect '%s': no room (%u effects)", desc.name ? desc.name : "", kEffects);
        particle3_effect_free(rec.fx, renderer_get(e));
    }
    return h;
}

Handle particle3_effect_load(Engine& e, const char* path) {
    ModuleState* s = state_of(e);
    if (!s || !path) { KV_ERROR("particle3", "cannot load effect '%s': particle3 is not up", path ? path : "?"); return Handle{}; }
    for (u32 i = 0; i < s->effects.len; ++i) // the same path, the same handle
        if (s->effects.is_alive(i) && s->effects.items[i].path && !strcmp(s->effects.items[i].path, path)) return s->effects.handle_at(i);
    EffectRec rec;
    rec.path_size = strlen(path) + 1;
    rec.path = (char*)alloc_in(s->alloc, rec.path_size, 1);
    if (!rec.path) { KV_ERROR("particle3", "effect '%s': no memory for its path", path); return Handle{}; }
    memcpy(rec.path, path, rec.path_size);
    rec.texture_blobs.alloc = s->alloc;
    Handle h = s->effects.create(rec);
    if (h.is_null()) {
        KV_ERROR("particle3", "effect '%s': no room (%u effects)", path, kEffects);
        free_in(s->alloc, rec.path, rec.path_size);
        return h;
    }
    EffectRec* r = s->effects.get(h);
    r->blob = asset_load_blob(e, path, Handle{});
    asset_ref(e, r->blob);
    return h;
}

bool particle3_effect_ready(Engine& e, Handle effect) {
    ModuleState* s = state_of(e);
    EffectRec* r = s ? s->effects.get(effect) : nullptr;
    return r && r->ready;
}

bool particle3_effect_failed(Engine& e, Handle effect) {
    ModuleState* s = state_of(e);
    EffectRec* r = s ? s->effects.get(effect) : nullptr;
    return r && r->failed;
}

void particle3_effect_destroy(Engine& e, Handle effect) {
    ModuleState* s = state_of(e);
    EffectRec* r = s ? s->effects.get(effect) : nullptr;
    if (!r) return;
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
        if (s->shots[i].effect == effect) { if (s->shots[i].begun) particle3_sim_free(s->shots[i].sim); continue; }
        s->shots[kept++] = s->shots[i];
    }
    s->shots.len = kept;
    release(e, *s, *r);
    s->effects.destroy(effect);
}

const ParticleEffect3* particle3_effect(Engine& e, Handle effect) {
    ModuleState* s = state_of(e);
    return s ? ready_effect(*s, effect) : nullptr;
}

void particle3_play(Engine& e, Handle effect, const Placement3& at, u32 seed) {
    ModuleState* s = state_of(e);
    if (!s || !s->enabled || !s->effects.get(effect)) return;
    OneShot o;
    o.effect = effect;
    o.seed = seed;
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
