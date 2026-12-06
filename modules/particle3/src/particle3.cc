// Effects and their simulation (korvid/particle3/particle3.h): no engine, no renderer but the
// materials an effect is made with.
#include "korvid/particle3/particle3.h"
#include "korvid/math/math3.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/mok/eok.h"
#include "korvid/mok/ktex.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include <math.h>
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

// Whether emitter `ei`'s particles live in the world: its topmost ancestor's world_space.
bool lives_in_world(const ParticleEffect3& fx, u32 ei) {
    while (fx.emitters[ei].parent >= 0) ei = (u32)fx.emitters[ei].parent;
    return fx.emitters[ei].world_space;
}

// A particle spawned from `src`: its place and way in the emitter's space, then turned and moved
// to its parent (a child's), or into the world (a top emitter's that lives there). Each child
// emitter of this one gains a source in it.
void spawn(ParticleSim3& s, u32 ei, EmitterRun3& run, const ParticleSource3& src, const affine3& at) {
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
    case EmitterShape3::Circle: {
        f32 phi = (d.circle_steps ? (f32)(serial % d.circle_steps) / (f32)d.circle_steps : R(0)) * 6.2831853f;
        f32 a = cos(phi), b = sin(phi);
        dir = d.circle_axis == 0 ? vec3{0.0f, a, b} : d.circle_axis == 1 ? vec3{b, 0.0f, a} : vec3{a, b, 0.0f};
        pos = dir * d.radius;
        break;
    }
    }
    Particle3State p;
    pos = pos + d.offset;
    vec3 vel = dir * between(d.speed, R(3));
    vel = vel + vec3{d.velocity_lo.x + (d.velocity_hi.x - d.velocity_lo.x) * R(9), d.velocity_lo.y + (d.velocity_hi.y - d.velocity_lo.y) * R(10),
                     d.velocity_lo.z + (d.velocity_hi.z - d.velocity_lo.z) * R(11)};
    // Its own turn: about z, then x, then y (Effekseer's order), each between its bounds.
    quat own{};
    if (d.turn_lo != d.turn_hi || d.turn_lo != vec3{0, 0, 0}) {
        vec3 e{d.turn_lo.x + (d.turn_hi.x - d.turn_lo.x) * R(12), d.turn_lo.y + (d.turn_hi.y - d.turn_lo.y) * R(13),
               d.turn_lo.z + (d.turn_hi.z - d.turn_lo.z) * R(14)};
        own = quat_axis_angle(vec3{0, 1, 0}, e.y) * quat_axis_angle(vec3{1, 0, 0}, e.x) * quat_axis_angle(vec3{0, 0, 1}, e.z);
    }
    p.turn = own;
    if (d.parent >= 0) { // at its parent, turned as it is
        quat t = d.turn_with_parent ? src.turn : quat{};
        p.position = src.position + rotate(t, pos);
        p.velocity = rotate(t, vel);
        p.turn = t * own;
    } else if (d.world_space) {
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
    p.serial = serial;
    p.source = src.parent;
    run.particles.push(p);
    for (u32 ci = ei + 1; ci < s.emitters.len; ++ci) {
        if (s.effect->emitters[ci].parent != (i32)ei) continue;
        ParticleSource3 child;
        child.parent = serial;
        child.position = p.position;
        child.turn = p.turn;
        s.emitters[ci].sources.push(child);
    }
}

// `src`'s clock `dt` on, and what it spawns in that time: the rate's share, the bursts passed.
void emit(ParticleSim3& s, u32 ei, EmitterRun3& run, ParticleSource3& src, f32 dt, const affine3& at, bool emitting) {
    const Emitter3Desc& d = s.effect->emitters[ei];
    f32 before = src.time - d.delay;
    src.time += dt;
    f32 now = src.time - d.delay;
    if (!emitting || now <= 0.0f || !(d.duration > 0.0f)) return;
    if (!d.loop && before >= d.duration) return;
    f32 active = minf(now, d.loop ? now : d.duration) - maxf(before, 0.0f);
    if (active > 0.0f && d.rate > 0.0f) {
        src.owed += d.rate * active; // each at its interval's start, as Effekseer: ceil(rate * time) by now
        for (; src.owed > 1e-4f; src.owed -= 1.0f) spawn(s, ei, run, src, at);
    }
    u32 cycle = d.loop ? (u32)(now / d.duration) : 0;
    f32 in_cycle = d.loop ? now - (f32)cycle * d.duration : now;
    if (cycle != src.cycle) { // a new run of a loop: its bursts again
        src.cycle = cycle;
        src.next_burst = 0;
    }
    while (src.next_burst < d.bursts && src.next_burst < 4 && in_cycle >= d.burst_at[src.next_burst]) {
        for (u32 k = 0; k < d.burst_count[src.next_burst]; ++k) spawn(s, ei, run, src, at);
        ++src.next_burst;
    }
}

// The particle of serial `serial` in `ps` (in serial order), or null.
const Particle3State* find_particle(const Array<Particle3State>& ps, u32 serial) {
    u32 lo = 0, hi = ps.len;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (ps[mid].serial < serial) lo = mid + 1;
        else hi = mid;
    }
    return lo < ps.len && ps[lo].serial == serial ? &ps[lo] : nullptr;
}
// The source of parent `parent` in `ss` (in the parents' serial order), or null.
const ParticleSource3* find_source(const Array<ParticleSource3>& ss, u32 parent) {
    u32 lo = 0, hi = ss.len;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (ss[mid].parent < parent) lo = mid + 1;
        else hi = mid;
    }
    return lo < ss.len && ss[lo].parent == parent ? &ss[lo] : nullptr;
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
        if (c.parent >= (i32)out.emitters.len) { // a parent must come first
            KV_WARN("particle3", "effect '%s': emitter %u's parent %d is not before it; taken as the effect's own", name_str(out.name), out.emitters.len, c.parent);
            c.parent = -1;
        }
        char name[160];
        out.materials.push(r && !e.hidden ? renderer3_material_create(r, material_of(e, name, sizeof name, name_str(out.name))) : Handle{});
        c.name = "";
        out.emitters.push(c);
    }
    return true;
}

void particle3_effect_free(ParticleEffect3& e, Renderer* r) {
    if (r) {
        for (Handle h : e.materials) if (!h.is_null()) renderer3_material_destroy(r, h);
        for (Handle h : e.textures) if (!h.is_null()) renderer_texture_destroy(r, h);
    }
    e.emitters.free();
    e.materials.free();
    e.textures.free();
}

namespace {

// A .ktex's bytes as a renderer texture, its levels with it; null when it will not read.
Handle texture_of(Renderer* r, const char* path, const u8* data, usize size, Allocator* a) {
    // Read where its bytes are, the level table may not be aligned: copied.
    u8* copy = (u8*)alloc_in(a, size ? size : 16, 16);
    KtexView kv;
    const char* why = "no memory for a copy of its bytes";
    Handle h;
    if (copy) memcpy(copy, data, size);
    if (copy && ktex_read(copy, size, &kv, &why)) {
        TextureDesc d;
        d.name = path;
        d.format = kv.format == KtexFormat::RGBA8_SRGB ? TextureFormat::RGBA8_SRGB : TextureFormat::RGBA8_UNORM;
        h = renderer_texture_create(r, d);
        const void* levels[kKtexMaxLevels];
        for (u32 i = 0; i < kv.levels; ++i) levels[i] = kv.pixels[i];
        if (!h.is_null() && !renderer_texture_upload_levels(r, h, kv.width, kv.height, kv.levels, levels)) { renderer_texture_destroy(r, h); h = Handle{}; }
    } else {
        KV_WARN("particle3", "texture '%s': %s; its emitter draws white squares", path, why);
    }
    if (copy) free_in(a, copy, size ? size : 16);
    return h;
}

void curve_from(const EokCurve& in, ParticleCurve3& out) {
    out.count = in.count < 8 ? in.count : 8;
    for (u32 i = 0; i < 8; ++i) {
        out.t[i] = in.t[i];
        for (u32 c = 0; c < 4; ++c) out.v[i][c] = in.v[i][c];
    }
}

} // namespace

bool particle3_effect_from_eok(ParticleEffect3& out, Renderer* r, const u8* eok, usize size, Particle3ReadFn read, void* user,
                               Allocator* alloc, const char** why) {
    // The bytes 4-aligned for the reader.
    u8* bytes = (u8*)alloc_in(alloc, size ? size : 16, 16);
    if (!bytes) { if (why) *why = "no memory for a copy of its bytes"; return false; }
    memcpy(bytes, eok, size);
    EokView v;
    if (!eok_read(bytes, size, &v, why)) { free_in(alloc, bytes, size ? size : 16); return false; }
    Array<Emitter3Desc> descs;
    descs.alloc = alloc;
    Array<Handle> made;
    made.alloc = alloc;
    Array<u32> made_path;
    made_path.alloc = alloc;
    for (u32 i = 0; i < v.header->emitters; ++i) {
        const EokEmitter& e = v.emitters[i];
        Emitter3Desc d;
        d.name = v.str(e.name);
        d.duration = e.duration; d.delay = e.delay; d.rate = e.rate; d.loop = e.loop != 0;
        d.bursts = e.bursts < 4 ? e.bursts : 4;
        for (u32 k = 0; k < 4; ++k) { d.burst_count[k] = e.burst_count[k]; d.burst_at[k] = e.burst_at[k]; }
        d.max_particles = e.max_particles;
        d.shape = (EmitterShape3)(e.shape <= (u32)EmitterShape3::Circle ? e.shape : 0);
        d.circle_steps = e.circle_steps;
        d.circle_axis = (u8)(e.circle_axis <= 2 ? e.circle_axis : 2);
        d.radius = e.radius; d.angle = e.angle; d.box = vec3{e.box[0], e.box[1], e.box[2]}; d.surface = e.surface != 0;
        d.lifetime = ParticleRange3{e.lifetime[0], e.lifetime[1]};
        d.speed = ParticleRange3{e.speed[0], e.speed[1]};
        d.size = ParticleRange3{e.size[0], e.size[1]};
        d.rotation = ParticleRange3{e.rotation[0], e.rotation[1]};
        d.spin = ParticleRange3{e.spin[0], e.spin[1]};
        d.color_lo = kv::color{e.color_lo[0], e.color_lo[1], e.color_lo[2], e.color_lo[3]};
        d.color_hi = kv::color{e.color_hi[0], e.color_hi[1], e.color_hi[2], e.color_hi[3]};
        d.gravity = vec3{e.gravity[0], e.gravity[1], e.gravity[2]}; d.drag = e.drag; d.world_space = e.world_space != 0;
        d.offset = vec3{e.offset[0], e.offset[1], e.offset[2]};
        d.velocity_lo = vec3{e.velocity_lo[0], e.velocity_lo[1], e.velocity_lo[2]};
        d.velocity_hi = vec3{e.velocity_hi[0], e.velocity_hi[1], e.velocity_hi[2]};
        d.color_absolute = e.color_absolute != 0;
        d.aspect = e.aspect > 0.0f ? e.aspect : 1.0f;
        curve_from(e.size_over_life, d.size_over_life);
        curve_from(e.length_over_life, d.length_over_life);
        curve_from(e.color_over_life, d.color_over_life);
        d.nearest = e.nearest != 0;
        d.cols = (u8)(e.cols ? (e.cols < 255 ? e.cols : 255) : 1);
        d.rows = (u8)(e.rows ? (e.rows < 255 ? e.rows : 255) : 1);
        d.frames = e.frames ? e.frames : 1;
        d.fps = e.fps; d.additive = e.additive != 0;
        d.facing = e.facing <= (u32)ParticleFacing3::Fixed ? (ParticleFacing3)e.facing : ParticleFacing3::Camera;
        d.axis = vec3{e.axis[0], e.axis[1], e.axis[2]};
        if (!(length(d.axis) > 1e-6f)) d.axis = vec3{0.0f, 1.0f, 0.0f};
        d.pivot[0] = e.pivot[0]; d.pivot[1] = e.pivot[1];
        d.stretch = e.stretch; d.lit = e.lit != 0; d.soft = e.soft;
        d.sort = e.sort <= (u32)ParticleSort3::Group ? (ParticleSort3)e.sort : ParticleSort3::Auto;
        d.view_mask = e.view_mask;
        d.parent = e.parent >= 0 && (u32)e.parent < i ? e.parent : -1;
        d.follow_parent = (e.flags & kEokFollowParent) != 0;
        d.turn_with_parent = (e.flags & kEokTurnWithParent) != 0;
        d.die_with_parent = (e.flags & kEokDieWithParent) != 0;
        d.hidden = (e.flags & kEokHidden) != 0;
        d.ribbon = (e.flags & kEokRibbon) != 0;
        d.ribbon_faces_camera = (e.flags & kEokRibbonFacing) != 0;
        d.turn_lo = vec3{e.turn_lo[0], e.turn_lo[1], e.turn_lo[2]};
        d.turn_hi = vec3{e.turn_hi[0], e.turn_hi[1], e.turn_hi[2]};
        d.turn_speed = vec3{e.turn_speed[0], e.turn_speed[1], e.turn_speed[2]};
        for (u32 k = 0; k < 3; ++k) d.ribbon_taper[k] = e.ribbon_taper[k] > 0.0f ? e.ribbon_taper[k] : 1.0f;
        d.ring_segments = e.ring_segments < 4096 ? e.ring_segments : 4096;
        d.ring_angles[0] = e.ring_angles[0]; d.ring_angles[1] = e.ring_angles[1];
        d.ring_fades[0] = e.ring_fades[0]; d.ring_fades[1] = e.ring_fades[1];
        curve_from(e.ring_shape, d.ring_shape);
        // Its texture, made once by path.
        if (e.texture != kEokNone && r && read) {
            u32 k = 0;
            while (k < made_path.len && made_path[k] != e.texture) ++k;
            if (k == made_path.len) {
                const u8* data = nullptr;
                usize n = 0;
                Handle t;
                if (read(user, v.str(e.texture), &data, &n)) t = texture_of(r, v.str(e.texture), data, n, alloc);
                else KV_WARN("particle3", "texture '%s' would not read; its emitter draws white squares", v.str(e.texture));
                made.push(t);
                made_path.push(e.texture);
            }
            d.texture = made[k];
        }
        descs.push(d);
    }
    Effect3Desc desc;
    desc.name = v.str(v.header->name);
    desc.emitters = descs.span();
    particle3_effect_make(out, r, desc, alloc);
    out.textures.alloc = alloc;
    for (Handle t : made) if (!t.is_null()) out.textures.push(t);
    descs.free();
    made.free();
    made_path.free();
    free_in(alloc, bytes, size ? size : 16);
    return true;
}

void particle3_sim_init(ParticleSim3& s, const ParticleEffect3* effect, u32 seed, Allocator* alloc) {
    s.effect = effect;
    s.seed = seed;
    s.emitters.alloc = alloc;
    s.emitters.clear();
    for (u32 i = 0; i < effect->emitters.len; ++i) {
        EmitterRun3 run;
        run.particles.alloc = run.sources.alloc = alloc;
        s.emitters.push(run);
    }
}

void particle3_sim_free(ParticleSim3& s) {
    for (EmitterRun3& e : s.emitters) { e.particles.free(); e.sources.free(); }
    s.emitters.free();
}

void particle3_sim_step(ParticleSim3& s, f32 dt, const affine3& at, bool emitting) {
    if (!s.effect || !(dt > 0.0f)) return;
    // In order, so a parent has moved, died and spawned before its children do.
    for (u32 ei = 0; ei < s.emitters.len; ++ei) {
        const Emitter3Desc& d = s.effect->emitters[ei];
        EmitterRun3& run = s.emitters[ei];
        bool child = d.parent >= 0;
        // A child's sources follow their parents; a parent gone, its source spawns once more.
        if (child) {
            const EmitterRun3& pr = s.emitters[(u32)d.parent];
            for (ParticleSource3& src : run.sources) {
                const Particle3State* p = find_particle(pr.particles, src.parent);
                if (p) {
                    src.moved = p->position - src.position;
                    src.position = p->position;
                    src.turned = normalize(p->turn * conjugate(src.turn));
                    src.turn = p->turn;
                } else {
                    src.moved = vec3{0, 0, 0};
                    src.turned = quat{};
                    src.alive = false;
                }
            }
        }
        // Age, move, and let go of the dead, keeping the order.
        f32 keep = maxf(0.0f, 1.0f - d.drag * dt);
        bool turns = d.turn_speed.x != 0.0f || d.turn_speed.y != 0.0f || d.turn_speed.z != 0.0f;
        quat step_turn = turns ? quat_axis_angle(normalize(d.turn_speed), length(d.turn_speed) * dt) : quat{};
        u32 kept = 0;
        for (u32 i = 0; i < run.particles.len; ++i) {
            Particle3State p = run.particles[i];
            p.age += dt;
            if (p.age >= p.life) continue;
            if (child && (d.follow_parent || d.die_with_parent)) {
                const ParticleSource3* src = find_source(run.sources, p.source);
                bool gone = !src || !src->alive;
                if (gone && d.die_with_parent) continue;
                if (!gone && d.follow_parent) {
                    if (d.turn_with_parent) { // carried round the parent as it turns
                        vec3 from = src->position - src->moved;
                        p.position = src->position + rotate(src->turned, p.position - from);
                        p.velocity = rotate(src->turned, p.velocity);
                        p.turn = normalize(src->turned * p.turn);
                    } else {
                        p.position = p.position + src->moved;
                    }
                }
            }
            p.velocity = (p.velocity + d.gravity * dt) * keep;
            p.position = p.position + p.velocity * dt;
            p.rotation += p.spin * dt;
            if (turns) p.turn = normalize(p.turn * step_turn);
            run.particles[kept++] = p;
        }
        run.particles.len = kept;
        // Spawn: the effect's own, or each source's (a gone one's last time), then let those go.
        if (!child) {
            emit(s, ei, run, run.own, dt, at, emitting);
            continue;
        }
        for (u32 k = 0; k < run.sources.len; ++k) emit(s, ei, run, run.sources[k], dt, at, emitting); // spawn() may push to a later emitter's sources, not these
        u32 live = 0;
        for (u32 k = 0; k < run.sources.len; ++k)
            if (run.sources[k].alive) run.sources[live++] = run.sources[k];
        run.sources.len = live;
    }
}

bool particle3_sim_done(const ParticleSim3& s) {
    if (!s.effect) return true;
    for (u32 ei = 0; ei < s.emitters.len; ++ei) {
        const Emitter3Desc& d = s.effect->emitters[ei];
        const EmitterRun3& run = s.emitters[ei];
        if (run.particles.len || run.sources.len) return false;
        if (d.parent >= 0) continue; // its parents' runs decide
        if (d.loop || run.own.time - d.delay < d.duration) return false;
        if (run.own.next_burst < d.bursts) return false;
    }
    return true;
}

u32 particle3_sim_alive(const ParticleSim3& s) {
    u32 n = 0;
    for (const EmitterRun3& e : s.emitters) n += e.particles.len;
    return n;
}

ParticleSort3 particle3_sort_of(const Emitter3Desc& e, ParticleSort3 override) {
    if (e.ribbon || e.ring_segments) return ParticleSort3::Group; // a strip is drawn whole
    ParticleSort3 sort = override != ParticleSort3::Auto ? override : e.sort;
    if (sort == ParticleSort3::Auto) sort = e.additive ? ParticleSort3::Group : ParticleSort3::Each;
    return sort;
}

namespace {

// `idx` (indexes into `ps`) sorted stably by their particles' sources: a ribbon's strips, each in
// spawn order. A merge sort through `tmp`.
void sort_by_source(const Array<Particle3State>& ps, u32* idx, u32* tmp, u32 n) {
    for (u32 w = 1; w < n; w *= 2) {
        for (u32 lo = 0; lo < n; lo += 2 * w) {
            u32 mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            u32 a = lo, b = mid, o = lo;
            while (a < mid && b < hi) tmp[o++] = ps[idx[b]].source < ps[idx[a]].source ? idx[b++] : idx[a++];
            while (a < mid) tmp[o++] = idx[a++];
            while (b < hi) tmp[o++] = idx[b++];
        }
        memcpy(idx, tmp, (usize)n * sizeof(u32));
    }
}

f32 taper_at(const f32 t3[3], f32 f) { // f 0 at the newest point, 1 at the oldest
    return f < 0.5f ? t3[0] + (t3[1] - t3[0]) * (f * 2.0f) : t3[1] + (t3[2] - t3[1]) * ((f - 0.5f) * 2.0f);
}

} // namespace

void particle3_sim_output(const ParticleSim3& s, const affine3& at, ParticleSort3 sort, Array<ParticleRun3>& runs, Array<Particle3>& particles) {
    if (!s.effect) return;
    Array<u32> order;
    order.alloc = s.emitters.alloc;
    for (u32 ei = 0; ei < s.emitters.len; ++ei) {
        const Emitter3Desc& d = s.effect->emitters[ei];
        const EmitterRun3& run = s.emitters[ei];
        if (!run.particles.len || d.hidden) continue;
        bool world = lives_in_world(*s.effect, ei);
        ParticleRun3 r;
        r.first = particles.len;
        r.count = run.particles.len;
        r.material = s.effect->materials[ei];
        r.facing = d.facing;
        r.sort = particle3_sort_of(d, sort);
        r.cols = d.cols ? d.cols : 1;
        r.rows = d.rows ? d.rows : 1;
        r.stretch = d.stretch;
        {
            vec3 a = at.m * d.axis; // the effect's turn (and scale: the renderer makes it unit)
            r.axis[0] = a.x; r.axis[1] = a.y; r.axis[2] = a.z;
        }
        r.pivot[0] = d.pivot[0]; r.pivot[1] = d.pivot[1];
        r.view_mask = d.view_mask;
        r.soft = d.soft;
        r.ribbon = d.ribbon || d.ring_segments;
        // The order they go out in: spawn order, or a ribbon's strips one after another.
        order.clear();
        u32* idx = order.push_n(run.particles.len * (d.ribbon ? 2u : 1u));
        for (u32 i = 0; i < run.particles.len; ++i) idx[i] = i;
        if (d.ribbon) sort_by_source(run.particles, idx, idx + run.particles.len, run.particles.len);
        aabb3 box = aabb3_empty();
        f32 biggest = 0.0f;
        u32 frames = d.frames ? d.frames : 1;
        if (d.ring_segments) r.pivot[0] = 0.0f; // its points are its strip's middle
        u32 strip_start = 0, strip_end = 0;
        for (u32 k = 0; k < run.particles.len; ++k) {
            const Particle3State& p = run.particles[idx[k]];
            f32 t = p.age / p.life;
            Particle3 o{};
            vec3 pos = world ? p.position : as_vec(transform_point(at, as_point(p.position)));
            vec3 vel = world ? p.velocity : at.m * p.velocity;
            o.position[0] = pos.x; o.position[1] = pos.y; o.position[2] = pos.z;
            f32 wide = curve_at(d.size_over_life, t, 0);
            o.size = p.size * wide;
            o.aspect = d.aspect > 0.0f ? d.aspect : 1.0f;
            if (d.length_over_life.count) { // its length apart from its width
                if (wide > 1e-6f) o.aspect *= curve_at(d.length_over_life, t, 0) / wide;
                else o.size = 0.0f; // no width: not seen
            }
            for (u32 c = 0; c < 4; ++c) o.color[c] = d.color_absolute ? curve_at(d.color_over_life, t, c) : p.color[c] * curve_at(d.color_over_life, t, c);
            o.rotation = p.rotation;
            f32 cell = d.fps > 0.0f ? p.age * d.fps : t * (f32)frames;
            o.frame = (u32)cell % frames;
            if (d.facing == ParticleFacing3::Axis) vel = at.m * rotate(p.turn, d.axis); // its own axis, turned as it is
            if (d.facing == ParticleFacing3::Fixed) { // its local x and y, turned as it is: up the velocity, across the rotation
                vec3 up = normalize(at.m * rotate(p.turn, vec3{0, 1, 0}));
                vec3 across = at.m * rotate(p.turn, vec3{1, 0, 0});
                vel = up;
                o.rotation = particle3_fixed_angle(up, across - up * dot(across, up));
            }
            if (d.ring_segments) { // its own strip: the ring's points around it
                vec3 rx = normalize(at.m * rotate(p.turn, vec3{1, 0, 0}));
                vec3 ry = normalize(at.m * rotate(p.turn, vec3{0, 1, 0}));
                vec3 rz = normalize(at.m * rotate(p.turn, vec3{0, 0, 1}));
                f32 wx = o.size, wy = o.size * o.aspect;
                f32 ro = curve_at(d.ring_shape, t, 0), ho = curve_at(d.ring_shape, t, 1);
                f32 ri = curve_at(d.ring_shape, t, 2), hi = curve_at(d.ring_shape, t, 3);
                u32 n = d.ring_segments;
                f32 span = d.ring_angles[1] - d.ring_angles[0];
                f32 alpha = o.color[3];
                for (u32 j = 0; j <= n; ++j) {
                    f32 f = (f32)j / (f32)n, a = span * f;
                    f32 ang = d.ring_angles[0] + a;
                    f32 cx = -sinf(ang), cy = cosf(ang); // 0 on +y, toward -x
                    vec3 outer = pos + rx * (cx * ro * wx) + ry * (cy * ro * wy) + rz * ho;
                    vec3 inner = pos + rx * (cx * ri * wx) + ry * (cy * ri * wy) + rz * hi;
                    vec3 side = inner - outer;
                    f32 wide_here = length(side);
                    vec3 mid = (outer + inner) * 0.5f;
                    f32 fade = 1.0f;
                    if (d.ring_fades[0] > 0.0f && a < d.ring_fades[0]) fade = a / d.ring_fades[0];
                    else if (d.ring_fades[1] > 0.0f && a > span - d.ring_fades[1]) fade = (span - a) / d.ring_fades[1];
                    Particle3 q = o;
                    q.position[0] = mid.x; q.position[1] = mid.y; q.position[2] = mid.z;
                    q.size = wide_here;
                    vec3 way = wide_here > 1e-6f ? side * (1.0f / wide_here) : vec3{0, 0, 0};
                    q.velocity[0] = way.x; q.velocity[1] = way.y; q.velocity[2] = way.z;
                    q.rotation = f;
                    q.frame = (j == n ? 1u : 0u) | (j == 0 ? 2u : 0u);
                    q.color[3] = alpha * (fade > 0.0f ? fade : 0.0f);
                    particles.push(q);
                    box = aabb3_grow(box, as_point(outer));
                    box = aabb3_grow(box, as_point(inner));
                }
                continue;
            }
            if (d.ribbon) {
                // Its strip: from strip_start to the last point of its source.
                if (k == 0 || run.particles[idx[k - 1]].source != p.source) {
                    strip_start = strip_end = k;
                    while (strip_end + 1 < run.particles.len && run.particles[idx[strip_end + 1]].source == p.source) ++strip_end;
                }
                u32 n = strip_end - strip_start + 1;
                f32 along = n > 1 ? (f32)(k - strip_start) / (f32)(n - 1) : 0.0f; // 0 the oldest, 1 the newest
                o.size *= taper_at(d.ribbon_taper, 1.0f - along);
                o.rotation = along;
                o.frame = (k == strip_end ? 1u : 0u) | (k == strip_start ? 2u : 0u);
                vel = d.ribbon_faces_camera ? vec3{0, 0, 0} : normalize(at.m * rotate(p.turn, vec3{1, 0, 0}));
            }
            o.velocity[0] = vel.x; o.velocity[1] = vel.y; o.velocity[2] = vel.z;
            particles.push(o);
            box = aabb3_grow(box, as_point(pos));
            f32 reach = o.size * 0.7072f * (o.aspect > 1.0f ? o.aspect : 1.0f) + (d.facing == ParticleFacing3::Velocity ? length(vel) * d.stretch * 0.5f : 0.0f) +
                        (fabsf(d.pivot[0]) + fabsf(d.pivot[1]) * o.aspect) * o.size;
            biggest = maxf(biggest, reach);
        }
        r.count = particles.len - r.first;
        point3 c = aabb3_center(box);
        r.center[0] = c.x; r.center[1] = c.y; r.center[2] = c.z;
        r.radius = length(box.max - c) + biggest;
        runs.push(r);
    }
    order.free();
}

} // namespace kv
