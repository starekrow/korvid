// collision3, heavy: the numbers 3D slice 3 asks for, in a level made here. A floor 60 m
// square in 2 m pieces, walls every 10 m with doorways, pillars that are hulls, a few
// ramps; N characters (capsules with Character3) walking it, each turning to a new heading
// every second from its own seeded sequence. It reports a tick's cost for 1, 100 and 1,000
// of them (the resolve, the overlap pairs and the intents' clear: everything collision3
// runs in a tick), the casts and slides a tick, and how many rays and capsule casts a
// millisecond the static world answers. It fails on a character that leaves the level or
// on a run that is not the same twice, never on a time.
//
//   kormake test --heavy collision3 dev
//   build/<target>/bin/collision3_heavy
#include "korvid/collision3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include <stdio.h>
#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/random.h"
#include "korvid/core/time.h"
#include "korvid/debug3/module.h"
#include "korvid/lok/static3.h"
#include "korvid/scene/module.h"
#include "korvid/scene3/module.h"
#include "korvid/sprite/module.h"

namespace {

using namespace kv;

constinit const KTableDesc k_ktables[] = {
    {.name = ".man", .components = "Transform3, Collider3, Move3, MoveResult3, Character3", .capacity = 1024},
};
KV_MODULE_DEFINE(k_h) = {.name = "h", .ktables = k_ktables};

constexpr u32 L_WORLD = 1, L_BODY = 2;
constexpr f32 kHalf = 30.0f;

void add_box(Static3Writer& w, point3 lo, point3 hi) {
    u32 v[8];
    for (u32 i = 0; i < 8; ++i) v[i] = w.add_vertex(point3{i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z});
    const u8 quads[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
    for (const u8* q : quads) {
        w.add_triangle(v[q[0]], v[q[1]], v[q[2]], L_WORLD, 0);
        w.add_triangle(v[q[0]], v[q[2]], v[q[3]], L_WORLD, 0);
    }
}

void make_level(Array<u8>& bytes) {
    Static3Writer w;
    w.init(mem_general());
    for (i32 z = -15; z < 15; ++z)
        for (i32 x = -15; x < 15; ++x) {
            point3 lo{(f32)x * 2.0f, 0, (f32)z * 2.0f};
            u32 a = w.add_vertex(lo + vec3{0, 0, 2}), b = w.add_vertex(lo + vec3{2, 0, 2}), c = w.add_vertex(lo + vec3{2, 0, 0}), d = w.add_vertex(lo);
            w.add_triangle(a, b, c, L_WORLD, 1);
            w.add_triangle(a, c, d, L_WORLD, 1);
        }
    // The outer wall, and inner walls every 10 m, each run of 10 m with a 2 m doorway in it.
    add_box(w, point3{-kHalf - 0.5f, 0, -kHalf - 0.5f}, point3{kHalf + 0.5f, 3, -kHalf});
    add_box(w, point3{-kHalf - 0.5f, 0, kHalf}, point3{kHalf + 0.5f, 3, kHalf + 0.5f});
    add_box(w, point3{-kHalf - 0.5f, 0, -kHalf}, point3{-kHalf, 3, kHalf});
    add_box(w, point3{kHalf, 0, -kHalf}, point3{kHalf + 0.5f, 3, kHalf});
    for (i32 line = -2; line <= 2; ++line)
        for (i32 run = -3; run < 3; ++run) {
            f32 at = (f32)line * 10.0f, from = (f32)run * 10.0f;
            add_box(w, point3{at - 0.15f, 0, from}, point3{at + 0.15f, 3, from + 4.0f});
            add_box(w, point3{at - 0.15f, 0, from + 6.0f}, point3{at + 0.15f, 3, from + 10.0f});
            add_box(w, point3{from, 0, at - 0.15f}, point3{from + 4.0f, 3, at + 0.15f});
            add_box(w, point3{from + 6.0f, 0, at - 0.15f}, point3{from + 10.0f, 3, at + 0.15f});
        }
    // A pillar in every room: an eight-sided hull. And a ramp up to a ledge in every other.
    point3 ring[16];
    for (u32 i = 0; i < 8; ++i) {
        f32 a = (f32)i * KV_PI * 0.25f;
        ring[i] = point3{cos(a) * 0.5f, 0, sin(a) * 0.5f};
        ring[i + 8] = point3{cos(a) * 0.5f, 3, sin(a) * 0.5f};
    }
    Hull3Storage hs;
    hull3_build(ring, 16, &hs);
    hull3 pillar = hull3_of(hs);
    for (i32 rz = -3; rz < 3; ++rz)
        for (i32 rx = -3; rx < 3; ++rx) {
            point3 mid{(f32)rx * 10.0f + 5.0f, 0, (f32)rz * 10.0f + 5.0f};
            w.add_hull(pillar, placement3_at(mid + vec3{2, 0, 2}), L_WORLD, 2);
            if ((rx + rz) & 1) continue;
            u32 a = w.add_vertex(mid + vec3{-3, 0, -1}), b = w.add_vertex(mid + vec3{-3, 0, -3}), c = w.add_vertex(mid + vec3{-1, 1, -3}), d = w.add_vertex(mid + vec3{-1, 1, -1});
            w.add_triangle(a, c, b, L_WORLD, 3);
            w.add_triangle(a, d, c, L_WORLD, 3);
            add_box(w, mid + vec3{-1, 0, -3}, mid + vec3{1, 1, -1});
        }
    w.write(bytes);
    w.free();
}

struct Run { f64 ms_tick; f64 casts, slides; u64 hash; bool inside; };

Run run(const Array<u8>& level, u32 count, u32 ticks) {
    Run out{};
    const ModuleDesc* const list[] = {&sprite_module, &scene_module, &scene3_module, &debug3_module, &collision3_module, &k_h};
    Engine e;
    if (!engine_init(e, list)) return out;
    collision3_static_add(e, level.data, level.len);
    KTable* men = engine_ktable(e, "h.man");
    Rng place = Rng::seeded(7, 1);
    Array<Handle> who;
    Array<Rng> rngs;
    Array<vec3> heading;
    Array<f32> fall;
    for (u32 i = 0; i < count; ++i) {
        // On a lattice 1.8 m apart, off the walls' lines.
        u32 col = i % 32, row = i / 32;
        point3 at{-kHalf + 1.3f + (f32)col * 1.8f, 0.92f, -kHalf + 1.3f + (f32)row * 1.8f};
        who.push(men->spawn(transform3_at(at), collider3_body(collider3_capsule(0.3f, 1.8f, L_BODY, L_BODY | L_WORLD), Body3::Kinematic), Move3{}, MoveResult3{}, character3_of()));
        rngs.push(Rng::seeded(place.next(), i));
        heading.push(vec3{});
        fall.push(0.0f);
    }
    u64 tick = 0;
    f64 total = 0.0;
    u64 casts = 0, slides = 0;
    const f32 dt = 1.0f / 60.0f;
    for (u32 t = 0; t < ticks; ++t) {
        for (u32 i = 0; i < count; ++i) {
            if (t % 60 == (i % 60)) {
                f32 a = rngs[i].range(0.0f, 2.0f * KV_PI);
                heading[i] = vec3{cos(a), 0, sin(a)} * 3.0f;
            }
            const Character3* ch = men->get<Character3>(who[i]);
            if (ch->grounded) fall[i] = 0.0f; else fall[i] -= 9.8f * dt;
            men->get<Move3>(who[i])->delta = vec3{heading[i].x * dt, fall[i] * dt, heading[i].z * dt};
        }
        f64 t0 = time_now();
        e.phases.run_tick(e, e.events, 1.0 / 60.0, tick++);
        total += time_now() - t0;
        casts += collision3_stats(e)->casts;
        slides += collision3_stats(e)->slides;
    }
    out.ms_tick = total * 1000.0 / ticks;
    out.casts = (f64)casts / ticks;
    out.slides = (f64)slides / ticks;
    out.inside = true;
    u64 h = 0xcbf29ce484222325ull;
    for (u32 i = 0; i < count; ++i) {
        point3 p = men->get<Transform3>(who[i])->position;
        out.inside = out.inside && fabs(p.x) < kHalf && fabs(p.z) < kHalf && p.y > 0.85f && p.y < 3.0f;
        const f32 f[3] = {p.x, p.y, p.z};
        for (f32 v : f) {
            u32 b = __builtin_bit_cast(u32, v);
            for (i32 k = 0; k < 4; k++) { h ^= (b >> (8 * k)) & 0xff; h *= 0x100000001b3ull; }
        }
    }
    out.hash = h;
    who.free(); rngs.free(); heading.free(); fall.free();
    engine_shutdown(e);
    return out;
}

} // namespace

int main() {
    Array<u8> level;
    level.alloc = mem_general();
    make_level(level);
    Static3View v;
    const char* why = "";
    if (!static3_read(level.data, level.len, &v, &why)) { print_err("collision3_heavy: the level does not read: %s\n", why); return 1; }
    printf("collision3_heavy: a level of %u triangles and %u hulls, %u BVH nodes, %u KB\n", v.triangles.len, v.hulls.len, v.nodes.len, (u32)(level.len / 1024));

    // The static world alone: rays down and across from all over, and capsule casts.
    Rng r = Rng::seeded(11, 3);
    const u32 n = 200000;
    u32 hits = 0;
    f64 t0 = time_now();
    for (u32 i = 0; i < n; ++i) {
        ray3 ray{point3{r.range(-kHalf, kHalf), r.range(0.2f, 2.8f), r.range(-kHalf, kHalf)}, normalize(vec3{r.range(-1.0f, 1.0f), r.range(-0.6f, 0.2f), r.range(-1.0f, 1.0f)} + vec3{0.01f, 0, 0})};
        Static3Hit h;
        hits += static3_ray(v, ray, 30.0f, 0xFFFFFFFFu, &h);
    }
    f64 ray_ms = (time_now() - t0) * 1000.0;
    printf("collision3_heavy: rays: %.0f a millisecond (%u of %u hit, up to 30 m)\n", n / ray_ms, hits, n);
    hits = 0;
    t0 = time_now();
    for (u32 i = 0; i < n; ++i) {
        point3 at{r.range(-kHalf + 1, kHalf - 1), 0.95f, r.range(-kHalf + 1, kHalf - 1)};
        convex3 man = convex3_of(capsule3{at - vec3{0, 0.6f, 0}, at + vec3{0, 0.6f, 0}, 0.3f});
        Static3Hit h;
        hits += static3_cast(v, man, vec3{r.range(-2.0f, 2.0f), r.range(-0.3f, 0.0f), r.range(-2.0f, 2.0f)}, 0xFFFFFFFFu, &h);
    }
    f64 cast_ms = (time_now() - t0) * 1000.0;
    printf("collision3_heavy: capsule casts: %.0f a millisecond (%u of %u hit, up to 2.8 m)\n", n / cast_ms, hits, n);

    bool ok = true;
    const u32 counts[3] = {1, 100, 1000};
    for (u32 count : counts) {
        Run a = run(level, count, 600), b = run(level, count, 600);
        ok = ok && a.inside && a.hash == b.hash && a.hash != 0;
        printf("collision3_heavy: %4u characters: %.3f ms a tick (%.1f us each), %.0f casts and %.0f slides a tick%s%s\n", count, a.ms_tick < b.ms_tick ? a.ms_tick : b.ms_tick,
                  (a.ms_tick < b.ms_tick ? a.ms_tick : b.ms_tick) * 1000.0 / count, a.casts, a.slides, a.inside ? "" : " (ONE LEFT THE LEVEL)", a.hash == b.hash ? "" : " (TWO RUNS DIFFER)");
    }
    level.free();
    names_shutdown();
    mem_shutdown();
    printf("collision3_heavy: %s\n", ok ? "ok" : "FAILED");
    return ok ? 0 : 1;
}
