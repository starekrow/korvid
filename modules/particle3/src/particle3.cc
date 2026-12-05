// Effects and their simulation (korvid/particle3/particle3.h): no engine, no renderer but the
// materials an effect is made with.
#include "korvid/particle3/particle3.h"
#include "korvid/math/math3.h"
#include "korvid/render3/render3.h"
#include <stdio.h>
#include <string.h>

namespace kv {

namespace {

inline f32 maxf(f32 a, f32 b) { return a > b ? a : b; }
inline f32 minf(f32 a, f32 b) { return a < b ? a : b; }

// A counter-based hash (Wellons's lowbias32): the same inputs, the same bits, on any thread.
u32 mix32(u32 x) {
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

// A number in [0, 1) for particle `serial` of emitter `e` of an effect seeded `seed`, its `k`th.
f32 rnd(u32 seed, u32 e, u32 serial, u32 k) {
    u32 h = mix32(seed ^ mix32(e * 0x9E3779B9u ^ mix32(serial * 0x85EBCA6Bu ^ (k + 1) * 0xC2B2AE35u)));
    return (f32)(h >> 8) * (1.0f / 16777216.0f);
}

f32 between(const ParticleRange3& r, f32 t) { return r.lo + (r.hi - r.lo) * t; }

// A curve's value at `t` in [0, 1], component `c`; 1 with no keys.
f32 curve_at(const ParticleCurve3& cv, f32 t, u32 c) {
    if (!cv.count) return 1.0f;
    u32 n = cv.count < 8 ? cv.count : 8;
    if (t <= cv.t[0]) return cv.v[0][c];
    for (u32 i = 1; i < n; ++i) {
        if (t <= cv.t[i]) {
            f32 span = cv.t[i] - cv.t[i - 1];
            f32 f = span > 0.0f ? (t - cv.t[i - 1]) / span : 1.0f;
            return cv.v[i - 1][c] + (cv.v[i][c] - cv.v[i - 1][c]) * f;
        }
    }
    return cv.v[n - 1][c];
}

// A unit vector from two numbers in [0, 1): uniform over the sphere.
vec3 unit_of(f32 a, f32 b) {
    f32 z = a * 2.0f - 1.0f, r = sqrt(maxf(0.0f, 1.0f - z * z)), phi = b * 6.2831853f;
    return vec3{r * cos(phi), z, r * sin(phi)};
}

// A particle spawned: its place and way in the emitter's space, then the world's if it lives
// there.
void spawn(const ParticleSim3& s, u32 ei, EmitterRun3& run, const affine3& at) {
    const Emitter3Desc& d = s.effect->emitters[ei];
    u32 serial = run.spawned++;
    if (run.particles.len >= d.max_particles) return;
    auto R = [&](u32 k) { return rnd(s.seed, ei, serial, k); };
    vec3 pos{0, 0, 0}, dir{0, 1, 0};
    switch (d.shape) {
    case EmitterShape3::Point: dir = unit_of(R(0), R(1)); break;
    case EmitterShape3::Sphere:
    case EmitterShape3::Hemisphere: {
        dir = unit_of(R(0), R(1));
        if (d.shape == EmitterShape3::Hemisphere && dir.y < 0.0f) dir.y = -dir.y;
        pos = dir * (d.radius * (d.surface ? 1.0f : R(2)));
        break;
    }
    case EmitterShape3::Cone: {
        f32 c = 1.0f - R(0) * (1.0f - cos(d.angle)), sn = sqrt(maxf(0.0f, 1.0f - c * c)), phi = R(1) * 6.2831853f;
        dir = vec3{sn * cos(phi), c, sn * sin(phi)};
        pos = dir * (d.radius * R(2));
        break;
    }
    case EmitterShape3::Box:
        pos = vec3{(R(0) - 0.5f) * d.box.x, (R(1) - 0.5f) * d.box.y, (R(2) - 0.5f) * d.box.z};
        break;
    }
    Particle3State p;
    vec3 vel = dir * between(d.speed, R(3));
    if (d.world_space) {
        p.position = as_vec(transform_point(at, as_point(pos)));
        p.velocity = at.m * vel;
    } else {
        p.position = pos;
        p.velocity = vel;
    }
    p.life = maxf(between(d.lifetime, R(4)), 1e-3f);
    p.size = between(d.size, R(5));
    p.rotation = between(d.rotation, R(6));
    p.spin = between(d.spin, R(7));
    f32 c = R(8);
    p.color[0] = d.color_lo.r + (d.color_hi.r - d.color_lo.r) * c;
    p.color[1] = d.color_lo.g + (d.color_hi.g - d.color_lo.g) * c;
    p.color[2] = d.color_lo.b + (d.color_hi.b - d.color_lo.b) * c;
    p.color[3] = d.color_lo.a + (d.color_hi.a - d.color_lo.a) * c;
    run.particles.push(p);
}

Material3Desc material_of(const Emitter3Desc& e, char* name, usize cap, const char* effect) {
    Material3Desc d;
    snprintf(name, cap, "particle3:%s:%s", effect, e.name ? e.name : "");
    d.name = name;
    d.base_color_map = texture_map3(e.texture, e.nearest ? Filter3::Nearest : Filter3::Linear);
    d.base_color_map.wrap_s = d.base_color_map.wrap_t = Wrap3::Clamp;
    d.alpha_mode = AlphaMode3::Blend;
    d.additive = e.additive;
    d.double_sided = true;
    d.unlit = !e.lit;
    d.metallic = 0.0f;
    d.roughness = 1.0f;
    return d;
}

} // namespace

bool particle3_effect_make(ParticleEffect3& out, Renderer* r, const Effect3Desc& desc, Allocator* alloc) {
    out.name = name_intern(desc.name && *desc.name ? desc.name : "effect3");
    out.emitters.alloc = out.materials.alloc = alloc;
    out.emitters.clear();
    out.materials.clear();
    for (const Emitter3Desc& e : desc.emitters) {
        Emitter3Desc c = e;
        char name[160];
        out.materials.push(r ? renderer3_material_create(r, material_of(e, name, sizeof name, name_str(out.name))) : Handle{});
        c.name = "";
        out.emitters.push(c);
    }
    return true;
}

void particle3_effect_free(ParticleEffect3& e, Renderer* r) {
    if (r)
        for (Handle h : e.materials) if (!h.is_null()) renderer3_material_destroy(r, h);
    e.emitters.free();
    e.materials.free();
}

void particle3_sim_init(ParticleSim3& s, const ParticleEffect3* effect, u32 seed, Allocator* alloc) {
    s.effect = effect;
    s.seed = seed;
    s.emitters.alloc = alloc;
    s.emitters.clear();
    for (u32 i = 0; i < effect->emitters.len; ++i) {
        EmitterRun3 run;
        run.particles.alloc = alloc;
        s.emitters.push(run);
    }
}

void particle3_sim_free(ParticleSim3& s) {
    for (EmitterRun3& e : s.emitters) e.particles.free();
    s.emitters.free();
}

void particle3_sim_step(ParticleSim3& s, f32 dt, const affine3& at, bool emitting) {
    if (!s.effect || !(dt > 0.0f)) return;
    for (u32 ei = 0; ei < s.emitters.len; ++ei) {
        const Emitter3Desc& d = s.effect->emitters[ei];
        EmitterRun3& run = s.emitters[ei];
        // Age, move, and let go of the dead, keeping the order.
        f32 keep = maxf(0.0f, 1.0f - d.drag * dt);
        u32 kept = 0;
        for (u32 i = 0; i < run.particles.len; ++i) {
            Particle3State p = run.particles[i];
            p.age += dt;
            if (p.age >= p.life) continue;
            p.velocity = (p.velocity + d.gravity * dt) * keep;
            p.position = p.position + p.velocity * dt;
            p.rotation += p.spin * dt;
            run.particles[kept++] = p;
        }
        run.particles.len = kept;
        // Spawn: the rate's share of the step, and the bursts whose times it passed.
        f32 before = run.time - d.delay;
        run.time += dt;
        f32 now = run.time - d.delay;
        if (!emitting || now <= 0.0f || !(d.duration > 0.0f)) continue;
        if (!d.loop && before >= d.duration) continue;
        f32 active = minf(now, d.loop ? now : d.duration) - maxf(before, 0.0f);
        if (active > 0.0f && d.rate > 0.0f) {
            run.owed += d.rate * active;
            for (; run.owed >= 1.0f; run.owed -= 1.0f) spawn(s, ei, run, at);
        }
        u32 cycle = d.loop ? (u32)(now / d.duration) : 0;
        f32 in_cycle = d.loop ? now - (f32)cycle * d.duration : now;
        if (cycle != run.cycle) { // a new run: the last one's bursts that are left, then this one's
            for (; run.next_burst < d.bursts && run.next_burst < 4; ++run.next_burst)
                for (u32 k = 0; k < d.burst_count[run.next_burst]; ++k) spawn(s, ei, run, at);
            run.cycle = cycle;
            run.next_burst = 0;
        }
        while (run.next_burst < d.bursts && run.next_burst < 4 && in_cycle >= d.burst_at[run.next_burst]) {
            for (u32 k = 0; k < d.burst_count[run.next_burst]; ++k) spawn(s, ei, run, at);
            ++run.next_burst;
        }
    }
}

bool particle3_sim_done(const ParticleSim3& s) {
    if (!s.effect) return true;
    for (u32 ei = 0; ei < s.emitters.len; ++ei) {
        const Emitter3Desc& d = s.effect->emitters[ei];
        const EmitterRun3& run = s.emitters[ei];
        if (run.particles.len) return false;
        if (d.loop || run.time - d.delay < d.duration) return false;
        if (run.next_burst < d.bursts) return false;
    }
    return true;
}

u32 particle3_sim_alive(const ParticleSim3& s) {
    u32 n = 0;
    for (const EmitterRun3& e : s.emitters) n += e.particles.len;
    return n;
}

ParticleSort3 particle3_sort_of(const Emitter3Desc& e, ParticleSort3 override) {
    ParticleSort3 sort = override != ParticleSort3::Auto ? override : e.sort;
    if (sort == ParticleSort3::Auto) sort = e.additive ? ParticleSort3::Group : ParticleSort3::Each;
    return sort;
}

void particle3_sim_output(const ParticleSim3& s, const affine3& at, ParticleSort3 sort, Array<ParticleRun3>& runs, Array<Particle3>& particles) {
    if (!s.effect) return;
    for (u32 ei = 0; ei < s.emitters.len; ++ei) {
        const Emitter3Desc& d = s.effect->emitters[ei];
        const EmitterRun3& run = s.emitters[ei];
        if (!run.particles.len) continue;
        ParticleRun3 r;
        r.first = particles.len;
        r.count = run.particles.len;
        r.material = s.effect->materials[ei];
        r.facing = d.facing;
        r.sort = particle3_sort_of(d, sort);
        r.cols = d.cols ? d.cols : 1;
        r.rows = d.rows ? d.rows : 1;
        r.stretch = d.stretch;
        r.view_mask = d.view_mask;
        aabb3 box = aabb3_empty();
        f32 biggest = 0.0f;
        u32 frames = d.frames ? d.frames : 1;
        for (const Particle3State& p : run.particles) {
            f32 t = p.age / p.life;
            Particle3 o{};
            vec3 pos = d.world_space ? p.position : as_vec(transform_point(at, as_point(p.position)));
            vec3 vel = d.world_space ? p.velocity : at.m * p.velocity;
            o.position[0] = pos.x; o.position[1] = pos.y; o.position[2] = pos.z;
            o.size = p.size * curve_at(d.size_over_life, t, 0);
            for (u32 c = 0; c < 4; ++c) o.color[c] = p.color[c] * curve_at(d.color_over_life, t, c);
            o.velocity[0] = vel.x; o.velocity[1] = vel.y; o.velocity[2] = vel.z;
            o.rotation = p.rotation;
            f32 cell = d.fps > 0.0f ? p.age * d.fps : t * (f32)frames;
            o.frame = (u32)cell % frames;
            particles.push(o);
            box = aabb3_grow(box, as_point(pos));
            f32 reach = o.size * 0.7072f + (d.facing == ParticleFacing3::Velocity ? length(vel) * d.stretch * 0.5f : 0.0f);
            biggest = maxf(biggest, reach);
        }
        point3 c = aabb3_center(box);
        r.center[0] = c.x; r.center[1] = c.y; r.center[2] = c.z;
        r.radius = length(box.max - c) + biggest;
        runs.push(r);
    }
}

} // namespace kv
