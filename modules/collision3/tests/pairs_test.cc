// The grouped broadphase against brute force: random scenes of spheres, capsules and turned
// boxes of mixed sizes (a few far larger than the rest), in clumps and scattered through a
// volume, on layers and masks drawn from a game-like set, must give exactly the pairs a
// test of every pair gives, and look at no pair whose masks cannot meet.
#include "../src/collision3_internal.h"
#include "korvid/core/arena.h"
#include "korvid/core/random.h"
#include "korvid/core/test.h"

namespace {

using namespace kv;

struct Sig { u32 layer, mask; };
// Player, trigger, shot, prop, wall, pickup (twice: the commonest), and a group that meets
// itself, as a crowd's actors do.
constinit const Sig k_sigs[] = {{1, 16 | 4}, {32, 16}, {2, 4 | 8}, {4, 2 | 1}, {8, 2}, {16, 1 | 32}, {16, 1 | 32}, {128, 128}};

} // namespace

void test_pairs3(kv::TestCtx& c) {
    c.begin("pairs3");
    Rng r = Rng::seeded(0x9a135, 1);
    bool all_same = true, never_masked = true;
    u32 total_pairs = 0;
    for (u32 scene = 0; scene < 40; ++scene) {
        MemScope scope;
        Array<Coll3Item> items = array_in<Coll3Item>(mem_scratch());
        u32 n = 50 + r.below(500);
        f32 extent = 4.0f + r.range(0.0f, 30.0f); // dense to sparse, meters
        for (u32 i = 0; i < n; ++i) {
            Handle h{(u64)(i + 1) * 0x100000001ull + scene};
            point3 at;
            // Some clumps (a pile of pickups), the rest scattered; now and then far below zero.
            if (r.chance(0.3f)) at = point3{r.range(-0.5f, 0.5f), r.range(-0.5f, 0.5f), r.range(-0.5f, 0.5f)};
            else at = point3{r.range(-extent, extent), r.range(-extent, extent) - (scene % 3 ? 0.0f : 40.0f), r.range(-extent, extent)};
            const Sig& s = k_sigs[r.below(KV_COUNTOF(k_sigs))];
            f32 size = r.chance(0.01f) ? r.range(4.0f, 10.0f) : r.range(0.1f, 1.0f);
            Transform3 t = transform3_at(at, quat_axis_angle(vec3{r.range(-1.0f, 1.0f), r.range(-1.0f, 1.0f), 1.0f}, r.range(-3.0f, 3.0f)));
            Collider3 col;
            u32 kind = r.below(3);
            if (kind == 0) col = collider3_sphere(size, s.layer, s.mask);
            else if (kind == 1) { col = collider3_capsule(size * 0.4f, size * 2.0f, s.layer, s.mask); col.axis = (u8)r.below(3); }
            else col = collider3_box(vec3{size, size * r.range(0.3f, 1.0f), size * r.range(0.3f, 1.0f)}, s.layer, s.mask);
            col.offset = vec3{r.range(-0.2f, 0.2f), r.range(-0.2f, 0.2f), 0.0f};
            items.push(collision3_item(h, collider3_shape(col, t), s.layer, s.mask));
        }
        Array<Coll3Pair> got = array_in<Coll3Pair>(mem_scratch());
        Coll3PairStats st;
        collision3_find_pairs(Span<const Coll3Item>(items.data, items.len), got, &st);
        // Brute force, and the count of pairs that may meet at all.
        Array<Coll3Pair> want = array_in<Coll3Pair>(mem_scratch());
        u32 meetable = 0;
        for (u32 i = 0; i < items.len; ++i)
            for (u32 j = i + 1; j < items.len; ++j) {
                if (!collision3_meets(items[i].layer, items[i].mask, items[j].layer, items[j].mask)) continue;
                ++meetable;
                if (!convex3_overlaps(items[i].shape, items[j].shape)) continue;
                Coll3Pair p{items[i].h.bits, items[j].h.bits};
                if (p.a > p.b) { u64 t = p.a; p.a = p.b; p.b = t; }
                want.push(p);
            }
        // Sorted the same way, then compared in order.
        for (u32 i = 1; i < want.len; ++i)
            for (u32 j = i; j > 0 && (want[j - 1].a > want[j].a || (want[j - 1].a == want[j].a && want[j - 1].b > want[j].b)); --j) {
                Coll3Pair t = want[j]; want[j] = want[j - 1]; want[j - 1] = t;
            }
        bool same = got.len == want.len;
        for (u32 i = 0; same && i < got.len; ++i) same = got[i].a == want[i].a && got[i].b == want[i].b;
        all_same = all_same && same;
        never_masked = never_masked && st.tested <= meetable;
        total_pairs += want.len;
    }
    KV_CHECK(c, all_same);
    KV_CHECK(c, never_masked);
    KV_CHECK(c, total_pairs > 1000); // the scenes overlap enough to mean something
}
