// The baked static collision: random worlds of triangles and hulls written, read back, and
// asked by rays, casts and boxes, each answer held to a pass over every shape; the same
// world written twice is the same bytes; an empty and a tiny world; and the reader against
// a block cut short, a block of another version and bytes flipped one at a time, which it
// must refuse or read without a walk leaving the block.
#include "korvid/lok/static3.h"
#include "korvid/core/random.h"
#include "korvid/core/test.h"
#include <string.h>

namespace {

using namespace kv;

vec3 rand_vec(Rng& r, f32 s) { return vec3{r.range(-s, s), r.range(-s, s), r.range(-s, s)}; }

// A floor of quads with bumps, walls of triangles here and there, and boulders (hulls).
void make_world(Rng& r, Static3Writer& w, u32 quads, u32 loose, u32 boulders) {
    u32 side = 1;
    while (side * side < quads) ++side;
    for (u32 z = 0; z < side; ++z)
        for (u32 x = 0; x < side; ++x) {
            f32 x0 = (f32)x - (f32)side * 0.5f, z0 = (f32)z - (f32)side * 0.5f;
            u32 a = w.add_vertex(point3{x0, r.range(-0.1f, 0.1f), z0});
            u32 b = w.add_vertex(point3{x0 + 1, r.range(-0.1f, 0.1f), z0});
            u32 c = w.add_vertex(point3{x0 + 1, r.range(-0.1f, 0.1f), z0 + 1});
            u32 d = w.add_vertex(point3{x0, r.range(-0.1f, 0.1f), z0 + 1});
            w.add_triangle(a, c, b, 1, 7);
            w.add_triangle(a, d, c, 1, 7);
        }
    for (u32 i = 0; i < loose; ++i) {
        point3 at = as_point(rand_vec(r, (f32)side * 0.5f));
        u32 a = w.add_vertex(at), b = w.add_vertex(at + rand_vec(r, 2.0f)), c = w.add_vertex(at + rand_vec(r, 2.0f));
        w.add_triangle(a, b, c, r.chance(0.5f) ? 2u : 4u, 100 + i);
    }
    for (u32 i = 0; i < boulders; ++i) {
        point3 pts[12];
        for (point3& p : pts) p = as_point(normalize(rand_vec(r, 1.0f) + vec3{0.01f, 0, 0}) * r.range(0.3f, 0.9f));
        Hull3Storage hs;
        if (!hull3_build(pts, 12, &hs)) continue;
        hull3 h = hull3_of(hs);
        w.add_hull(h, placement3_at(as_point(rand_vec(r, (f32)side * 0.5f)), quat_axis_angle(rand_vec(r, 1.0f) + vec3{0.01f, 0, 0}, r.range(-3.0f, 3.0f))), 2, 1000 + i);
    }
}

// Every shape, in no tree: what the walks must agree with.
template <class F>
void every(const Static3View& v, u32 layers, F fn) {
    for (u32 i = 0; i < v.triangles.len; ++i)
        if (v.triangles[i].layer & layers) fn(convex3_of(v.triangle(i)), i);
    for (u32 i = 0; i < v.hulls.len; ++i)
        if (v.hulls[i].layer & layers) { hull3 h = v.hull(i); fn(convex3_of(&h, point3{}), kStatic3Hull | i); }
}

struct Counter { u32 n; u64 sum; };
bool count_item(void* user, const Static3Item& it) {
    Counter* c = (Counter*)user;
    ++c->n;
    c->sum += it.item + 1;
    return true;
}

} // namespace

void test_static3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("static3");
    Rng r = Rng::seeded(0x57a71c, 1);
    bool reads = true, same_bytes = true, rays = true, casts = true, boxes = true, overlaps = true;
    u32 ray_hits = 0, cast_hits = 0;
    for (u32 world = 0; world < 6; ++world) {
        const u32 quads[] = {4, 100, 900, 2500, 30, 400}, loose[] = {3, 40, 200, 100, 0, 300}, boulders[] = {1, 10, 40, 80, 20, 0};
        Array<u8> bytes, again;
        bytes.alloc = again.alloc = mem_general();
        Rng wr = Rng::seeded(world + 1, 2);
        for (u32 pass = 0; pass < 2; ++pass) {
            Rng copy = wr;
            Static3Writer w;
            w.init(mem_general());
            make_world(copy, w, quads[world], loose[world], boulders[world]);
            w.write(pass ? again : bytes);
            w.free();
        }
        same_bytes = same_bytes && bytes.len == again.len && !memcmp(bytes.data, again.data, bytes.len);
        Static3View v;
        const char* why = "";
        if (!static3_read(bytes.data, bytes.len, &v, &why)) { reads = false; bytes.free(); again.free(); continue; }
        const u32 layer_sets[] = {0xFFFFFFFFu, 1, 2, 4 | 2};
        f32 half = 0.5f * (v.box.max.x - v.box.min.x) + 1.0f;
        for (u32 q = 0; q < 300; ++q) {
            u32 layers = layer_sets[q % 4];
            // A ray.
            ray3 ray{as_point(rand_vec(r, half)), rand_vec(r, 1.0f) + vec3{0.01f, 0, 0}};
            if (q % 3 == 0) { ray.origin.y = 3.0f; ray.dir = vec3{r.range(-0.3f, 0.3f), -1.0f, r.range(-0.3f, 0.3f)}; } // down at the floor
            const f32 max_t = 20.0f;
            Static3Hit got;
            static3_ray(v, ray, max_t, layers, &got);
            f32 want_t = max_t;
            bool want = false;
            every(v, layers, [&](const convex3& s, u32) {
                f32 t = 0.0f;
                if (ray3_convex(ray, max_t, s, &t) && (!want || t < want_t)) { want = true; want_t = t; }
            });
            rays = rays && got.hit == want && got.t == want_t;
            if (got.hit) {
                ++ray_hits;
                rays = rays && (got.layer & layers) && nearly(length(got.normal), 1.0f, 1e-3f) && dot(got.normal, ray.dir) <= 1e-4f;
            }
            // A capsule cast.
            point3 from = as_point(rand_vec(r, half));
            from.y = r.range(0.6f, 3.0f);
            convex3 mover = convex3_of(capsule3{from, from + vec3{0, 0.8f, 0}, 0.3f});
            vec3 delta = q % 2 ? vec3{r.range(-4.0f, 4.0f), r.range(-3.0f, 0.5f), r.range(-4.0f, 4.0f)} : vec3{0, -4.0f, 0};
            Static3Hit cgot;
            static3_cast(v, mover, delta, layers, &cgot);
            f32 cwant_t = 1.0f;
            bool cwant = false;
            every(v, layers, [&](const convex3& s, u32) {
                Cast3 cs;
                if (convex3_cast(mover, delta, s, &cs) && (!cwant || cs.t < cwant_t)) { cwant = true; cwant_t = cs.t; }
            });
            casts = casts && cgot.hit == cwant && cgot.t == cwant_t;
            cast_hits += cgot.hit;
            // A box: the same items, counted and summed, and the yes or no of an overlap.
            point3 mid = as_point(rand_vec(r, half));
            mid.y = r.range(-0.5f, 1.5f);
            vec3 ext{r.range(0.1f, 3.0f), r.range(0.1f, 1.0f), r.range(0.1f, 3.0f)};
            aabb3 box{mid - ext, mid + ext};
            Counter have{0, 0}, expect{0, 0};
            static3_each(v, box, layers, count_item, &have);
            bool any = false;
            convex3 probe = convex3_of(sphere3{mid, ext.y});
            every(v, layers, [&](const convex3& s, u32 item) {
                if (aabb3_overlaps(box, convex3_bounds(s))) { ++expect.n; expect.sum += item + 1; }
                any = any || convex3_overlaps(probe, s);
            });
            boxes = boxes && have.n == expect.n && have.sum == expect.sum;
            overlaps = overlaps && static3_overlaps(v, probe, layers) == any;
        }
        bytes.free();
        again.free();
    }
    KV_CHECK(c, reads);
    KV_CHECK(c, same_bytes);
    KV_CHECK(c, rays);
    KV_CHECK(c, casts);
    KV_CHECK(c, boxes);
    KV_CHECK(c, overlaps);
    KV_CHECK(c, ray_hits > 300 && cast_hits > 300);

    // ---- by hand: a floor and a hull on it ---------------------------------------------------
    Static3Writer w;
    w.init(mem_general());
    u32 a = w.add_vertex(point3{-5, 0, -5}), b = w.add_vertex(point3{5, 0, -5}), d = w.add_vertex(point3{5, 0, 5}), e = w.add_vertex(point3{-5, 0, 5});
    KV_CHECK(c, w.add_triangle(a, d, b, 1, 11) && w.add_triangle(a, e, d, 1, 11));
    KV_CHECK(c, !w.add_triangle(a, a, b, 1, 0) && !w.add_triangle(a, b, 99, 1, 0)); // no area; no such vertex
    point3 corners[8];
    for (u32 i = 0; i < 8; ++i) corners[i] = point3{i & 1 ? 0.5f : -0.5f, i & 2 ? 0.5f : -0.5f, i & 4 ? 0.5f : -0.5f};
    Hull3Storage cube;
    hull3_build(corners, 8, &cube);
    hull3 cube_view = hull3_of(cube);
    KV_CHECK(c, w.add_hull(cube_view, placement3_at(point3{2, 0.5f, 0}, quat_axis_angle(vec3_y(), KV_PI * 0.25f)), 2, 22)); // a crate, turned
    Array<u8> bytes;
    bytes.alloc = mem_general();
    bytes.push(0); // the block lands on the next 16
    w.write(bytes);
    w.free();
    Static3View v;
    const char* why = "";
    KV_CHECK(c, static3_read(bytes.data + 16, bytes.len - 16, &v, &why));
    KV_CHECK(c, v.triangles.len == 2 && v.hulls.len == 1 && v.nodes.len == 1 && v.item_count() == 3);
    KV_CHECK(c, nearly(v.box.min, point3{-5, 0, -5}) && nearly(v.box.max.y, 1.0f));
    Static3Hit hit;
    KV_CHECK(c, static3_ray(v, ray3{point3{-2, 3, 0}, vec3{0, -1, 0}}, 10.0f, 0xFFFFFFFFu, &hit) && nearly(hit.t, 3.0f) && hit.surface == 11 && nearly(hit.normal, vec3{0, 1, 0}));
    KV_CHECK(c, static3_ray(v, ray3{point3{2, 3, 0}, vec3{0, -1, 0}}, 10.0f, 0xFFFFFFFFu, &hit) && nearly(hit.t, 2.0f) && hit.surface == 22 && hit.item == kStatic3Hull);
    KV_CHECK(c, static3_ray(v, ray3{point3{2, 3, 0}, vec3{0, -1, 0}}, 10.0f, 1, &hit) && nearly(hit.t, 3.0f)); // the floor's layer: through the crate
    KV_CHECK(c, !static3_ray(v, ray3{point3{-2, 3, 0}, vec3{0, -1, 0}}, 2.0f, 0xFFFFFFFFu, &hit) && hit.t == 2.0f);
    // The crate's corner points down -x after its quarter of a quarter turn: a ball rolled at it stops there.
    convex3 ball = convex3_of(sphere3{point3{-3, 0.5f, 0}, 0.25f});
    KV_CHECK(c, static3_cast(v, ball, vec3{10, 0, 0}, 2, &hit) && hit.surface == 22);
    KV_CHECK(c, nearly(-3.0f + 10.0f * hit.t, 2.0f - sqrt(0.5f) - 0.25f, 1e-3f));
    KV_CHECK(c, !static3_cast(v, ball, vec3{10, 0, 0}, 1, &hit) && hit.t == 1.0f); // along the floor, on the floor's layer: free
    KV_CHECK(c, static3_overlaps(v, convex3_of(sphere3{point3{2, 0.5f, 0}, 0.1f}), 2) && !static3_overlaps(v, convex3_of(sphere3{point3{2, 0.5f, 0}, 0.1f}), 1));

    // ---- the reader refuses what it should ---------------------------------------------------
    const u8* block = bytes.data + 16;
    usize size = bytes.len - 16;
    Static3View bad;
    KV_CHECK(c, !static3_read(block + 4, size - 4, &bad, &why));  // not aligned
    KV_CHECK(c, !static3_read(block, size - 16, &bad, &why));     // cut short
    KV_CHECK(c, !static3_read(block, 8, &bad, &why));
    Array<u8> copy;
    copy.alloc = mem_general();
    copy.push_n((u32)size + 16);
    u8* m = copy.data + (16 - ((usize)copy.data & 15)) % 16;
    memcpy(m, block, size);
    m[4] = 9; // another version
    KV_CHECK(c, !static3_read(m, size, &bad, &why) && strstr(why, "version"));
    // Every byte flipped in turn: refused, or read and walked without leaving the block
    // (the address sanitizer's run is what would say otherwise).
    u32 refused = 0, read = 0;
    for (usize i = 0; i < size; ++i) {
        memcpy(m, block, size);
        m[i] ^= 0xFF;
        if (!static3_read(m, size, &bad, &why)) { ++refused; continue; }
        ++read;
        Static3Hit h2;
        static3_ray(bad, ray3{point3{-2, 3, 0}, vec3{0.1f, -1, 0.1f}}, 10.0f, 0xFFFFFFFFu, &h2);
        static3_cast(bad, ball, vec3{10, -1, 0}, 0xFFFFFFFFu, &h2);
        static3_overlaps(bad, ball, 0xFFFFFFFFu);
    }
    KV_CHECK(c, refused > 100 && read > 100);
    copy.free();
    bytes.free();

    // ---- nothing at all ------------------------------------------------------------------------
    Static3Writer none;
    none.init(mem_general());
    Array<u8> empty;
    empty.alloc = mem_general();
    none.write(empty);
    none.free();
    KV_CHECK(c, static3_read(empty.data, empty.len, &v, &why) && v.nodes.len == 0 && v.item_count() == 0);
    KV_CHECK(c, !static3_ray(v, ray3{point3{0, 3, 0}, vec3{0, -1, 0}}, 10.0f, 0xFFFFFFFFu, &hit) && !static3_overlaps(v, ball, 0xFFFFFFFFu));
    empty.free();
}
