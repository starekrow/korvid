// Navigation: a level made here (two rooms and a wall between them with a doorway, a
// platform up a ramp, a slab nobody can reach, a patch marked "no walk"), baked to a .nok
// and loaded as an asset. The nearest point of the mesh; a path from one room to the other,
// which goes through the doorway and whose long legs are each a straight walk on the mesh; a path
// up the ramp; a path toward the slab that ends as near as it gets; nothing on the patch;
// a ray stopped by the wall; a path followed to its end. The baked bytes and the paths hash
// to what Linux made, in every build.
#include "korvid/nav3/module.h"
#include "korvid/nav3/nav3.h"
#include "korvid/asset/module.h"
#include "korvid/asset/scope.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/path.h"
#include "korvid/core/log.h"
#include "korvid/core/test.h"
#include "korvid/core/time.h"
#include "korvid/debug3/module.h"
#include "korvid/navbake/bake.h"
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"

namespace {

using namespace kv;

void add_box(Static3Writer& w, point3 lo, point3 hi, u32 surface = 0) {
    u32 v[8];
    for (u32 i = 0; i < 8; ++i) v[i] = w.add_vertex(point3{i & 1 ? hi.x : lo.x, i & 2 ? hi.y : lo.y, i & 4 ? hi.z : lo.z});
    const u8 quads[6][4] = {{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}}; // counter-clockwise from outside
    for (const u8* q : quads) {
        w.add_triangle(v[q[0]], v[q[1]], v[q[2]], 1, surface);
        w.add_triangle(v[q[0]], v[q[2]], v[q[3]], 1, surface);
    }
}

constexpr u32 kNoWalk = 9;

// A floor 20 m by 12 (x 0 to 20, z 0 to 12); a wall across x = 10 with a doorway at z 5 to 7;
// in the east room a platform 1 m up (x 15 to 19, z 1 to 4) with a ramp up to it from the
// west; in the west room a slab 2.5 m up that nothing leads to, as a hull; and a block
// half a meter high (x 1 to 4, z 8 to 11) marked "no walk": low enough to stand on, and barred.
void make_level(Static3Writer& w) {
    add_box(w, point3{0, -0.2f, 0}, point3{20, 0, 12});
    add_box(w, point3{9.8f, 0, 0}, point3{10.2f, 3, 5});
    add_box(w, point3{9.8f, 0, 7}, point3{10.2f, 3, 12});
    add_box(w, point3{15, 0, 1}, point3{19, 1, 4});
    u32 a = w.add_vertex(point3{12, 0, 1}), b = w.add_vertex(point3{12, 0, 4}), c = w.add_vertex(point3{15, 1, 4}), d = w.add_vertex(point3{15, 1, 1});
    w.add_triangle(a, b, c, 1, 0);
    w.add_triangle(a, c, d, 1, 0);
    point3 corners[8];
    for (u32 i = 0; i < 8; ++i) corners[i] = point3{i & 1 ? 1.5f : -1.5f, i & 2 ? 0.1f : -0.1f, i & 4 ? 1.5f : -1.5f};
    Hull3Storage hs;
    hull3_build(corners, 8, &hs);
    hull3 slab = hull3_of(hs);
    w.add_hull(slab, placement3_at(point3{5, 2.5f, 3}), 1, 0);
    add_box(w, point3{1, 0, 8}, point3{4, 0.5f, 11}, kNoWalk);
}

struct Asked {
    bool   ran = false;
    bool   near_ok = false, far_off = false;
    point3 nearest;
    u32    across = 0, up = 0, to_slab = 0, on_patch = 0, off_mesh = 0;
    bool   across_reached = false, slab_reached = true, legs_clear = true, through_door = false;
    point3 across_end, up_end, slab_end;
    f32    across_length = 0.0f;
    f32    ray_wall = 0.0f, ray_free = 0.0f;
    point3 ray_stop;
    u64    hash = 0xcbf29ce484222325ull;
};
constinit Asked g = {};
constinit Handle g_nav = {};

void mix(f32 v) {
    u32 b = __builtin_bit_cast(u32, v);
    for (i32 i = 0; i < 4; i++) { g.hash ^= (b >> (8 * i)) & 0xff; g.hash *= 0x100000001b3ull; }
}

void sys_ask(TickContext& ctx) {
    const Nav3Asset* a = nav3_asset(*ctx.engine, g_nav);
    if (!a || a->state != AssetState::Ready || g.ran) return;
    g.ran = true;
    MemScope scope;
    g.near_ok = nav3_nearest(ctx, g_nav, point3{3, 1.2f, 3}, 1.0f, &g.nearest);
    point3 none;
    g.far_off = !nav3_nearest(ctx, g_nav, point3{3, 30, 3}, 1.0f, &none);
    // West room to east room: round the wall, through the doorway.
    Array<point3> path = array_in<point3>(mem_scratch());
    point3 from{3, 0, 10}, to{17, 0, 10.5f}; // the wall is between them; the doorway is 4 m down it
    g.across = nav3_path(ctx, g_nav, from, to, path, &g.across_reached);
    point3 at = from;
    for (u32 i = 0; i < path.len; ++i) {
        g.across_length += distance(at, path[i]);
        // A long leg is a straight walk on the mesh, checked between a little past its one end
        // and a little short of its other. A short one between a doorway's two corners runs
        // along the mesh's own edge, where a walk is on the line between in and out.
        if (distance(at, path[i]) > 1.0f) g.legs_clear = g.legs_clear && nav3_ray(ctx, g_nav, lerp(at, path[i], 0.05f), lerp(at, path[i], 0.95f)) >= 0.999f;
        g.through_door = g.through_door || (fabs(path[i].x - 10.0f) < 1.0f && path[i].z > 5.0f && path[i].z < 7.0f);
        mix(path[i].x); mix(path[i].y); mix(path[i].z);
        at = path[i];
    }
    if (path.len) g.across_end = path[path.len - 1];
    // Onto the platform, by the ramp.
    path.clear();
    g.up = nav3_path(ctx, g_nav, point3{12, 0, 9}, point3{17, 1, 2.5f}, path);
    if (path.len) g.up_end = path[path.len - 1];
    for (const point3& p : path) { mix(p.x); mix(p.y); mix(p.z); }
    // Toward the slab nothing leads to: as near as the floor gets.
    path.clear();
    g.to_slab = nav3_path(ctx, g_nav, point3{3, 0, 6}, point3{5, 2.7f, 3}, path, &g.slab_reached);
    if (path.len) g.slab_end = path[path.len - 1];
    // Onto the patch marked "no walk": its nearest point is not on it.
    path.clear();
    g.on_patch = nav3_path(ctx, g_nav, point3{6, 0, 6}, point3{2.5f, 0, 9.5f}, path);
    // 2 if it ended on the patch, 1 if beside it, 0 if there was no path at all.
    if (path.len) {
        point3 end = path[path.len - 1];
        mix(end.x); mix(end.z);
        g.on_patch = end.x > 0.8f && end.x < 4.2f && end.z > 7.8f && end.z < 11.2f ? 2 : 1;
    }
    path.clear();
    g.off_mesh = nav3_path(ctx, g_nav, point3{3, 0, 2}, point3{300, 0, 2}, path);
    // Straight at the wall, and straight through the doorway.
    point3 stop;
    g.ray_wall = nav3_ray(ctx, g_nav, point3{4, 0, 2}, point3{16, 0, 2}, &stop);
    mix(g.ray_wall); mix(stop.x);
    g.ray_free = nav3_ray(ctx, g_nav, point3{4, 0, 6}, point3{16, 0, 6}, &g.ray_stop);
}

constinit const SystemDesc k_systems[] = {
    {.name = ".ask", .phase = Phase::Sim, .fn = sys_ask, .writes = "nav3.query"},
};
KV_MODULE_DEFINE(k_nt) = {.name = "nt", .systems = k_systems};

} // namespace

void test_nav3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("nav3");
    // ---- the bake -----------------------------------------------------------------------------
    Static3Writer w;
    w.init(mem_general());
    make_level(w);
    LokAgent agent;
    Array<u8> nok, again;
    nok.alloc = again.alloc = mem_general();
    char why[200] = "";
    u32 nowalk = kNoWalk;
    f64 bake_t0 = time_now();
    KV_CHECK(c, nav_bake(w, agent, &nowalk, nok, why, sizeof why));
    KV_INFO("test", "nav3: the bake took %.2f ms, %u bytes", (time_now() - bake_t0) * 1000.0, (u32)nok.len);
    KV_CHECK(c, nav_bake(w, agent, &nowalk, again, why, sizeof why) && nok.len == again.len && !memcmp(nok.data, again.data, nok.len)); // twice, the same bytes
    again.free();
    NokView v;
    const char* bad = "";
    KV_CHECK(c, nok_read(nok.data, nok.len, &v, &bad) && v.header.polygons > 4 && v.header.agent.radius == agent.radius && v.header.cell_size == 0.15f);
    u32 polygons = v.header.polygons;
    u64 bytes_hash = 0xcbf29ce484222325ull;
    for (u32 i = 0; i < nok.len; ++i) { bytes_hash ^= nok[i]; bytes_hash *= 0x100000001b3ull; }
    // Nothing to walk on: no navmesh, and why.
    Static3Writer none;
    none.init(mem_general());
    Array<u8> empty;
    empty.alloc = mem_general();
    KV_CHECK(c, !nav_bake(none, agent, nullptr, empty, why, sizeof why) && why[0] && empty.len == 0);
    none.free();
    w.free();
    // The reader refuses what is not one.
    KV_CHECK(c, !nok_read(nok.data, nok.len - 16, &v, &bad) && !nok_read(nok.data + 16, nok.len - 16, &v, &bad));

    // ---- at runtime ---------------------------------------------------------------------------
    const ModuleDesc* const list[] = {&platform_module, &asset_module, &debug3_module, &nav3_module, &k_nt};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    LocalPath scratch;
    KV_CHECK(c, io_make_temp_dir("korvid-nav3-test", scratch) && platform_io(e)->mount_dir(scratch.c_str()));
    char dir[512], file[700];
    format(dir, sizeof dir, "%s/nav3_test", scratch.c_str());
    io_make_dirs(dir);
    format(file, sizeof file, "%s/rooms.nok", dir);
    KV_CHECK(c, io_write_file(file, nok.data, nok.len));
    g = Asked{};
    g_nav = nav3_load(e, "nav3_test/rooms.nok", Handle{});
    KV_CHECK(c, !g_nav.is_null() && nav3_load(e, "nav3_test/rooms.nok", Handle{}) == g_nav);
    asset_ref(e, g_nav); // no scope holds it: the test does
    for (u32 i = 0; i < 600 && !g.ran; ++i) { platform_pump(e); engine_frame(e, 1.0 / 60.0); engine_frame_cycle(e, 1.0 / 60.0); }
    KV_CHECK(c, g.ran && nav3_asset(e, g_nav)->state == AssetState::Ready && nav3_asset(e, g_nav)->header.polygons == polygons);

    // The nearest point: under the asker, on the floor (the mesh is a cell's height off it at most).
    KV_CHECK(c, g.near_ok && nearly(g.nearest.x, 3.0f, 0.01f) && nearly(g.nearest.z, 3.0f, 0.01f) && fabs(g.nearest.y) < 0.25f && g.far_off);
    // Across: through the doorway, every leg a straight walk, longer than the crow's way and
    // not much longer than the way round by the door's middle.
    f32 crow = distance(point3{3, 0, 10}, point3{17, 0, 10.5f});
    f32 by_door = distance(point3{3, 0, 10}, point3{10, 0, 6}) + distance(point3{10, 0, 6}, point3{17, 0, 10.5f});
    KV_CHECK(c, g.across >= 2 && g.across_reached && g.legs_clear && g.through_door);
    KV_CHECK(c, g.across_length > crow && g.across_length < by_door * 1.1f);
    KV_CHECK(c, nearly(g.across_end.x, 17.0f, 0.01f) && nearly(g.across_end.z, 10.5f, 0.01f));
    // Up: it ends on the platform, a meter up.
    KV_CHECK(c, g.up >= 2 && nearly(g.up_end.x, 17.0f, 0.01f) && nearly(g.up_end.y, 1.0f, 0.25f));
    // The slab is nobody's to reach: the path ends on the floor under it, and says it fell short.
    KV_CHECK(c, g.to_slab >= 1 && !g.slab_reached && fabs(g.slab_end.y) < 0.25f);
    // The patch is not walked: a path toward it ends beside it.
    KV_CHECK(c, g.on_patch == 1);
    KV_CHECK(c, g.off_mesh == 0); // an end nowhere near the mesh: no path
    // A straight walk at the wall stops at it; through the doorway it gets there.
    KV_CHECK(c, g.ray_wall > 0.4f && g.ray_wall < 0.5f && g.ray_free == 1.0f && nearly(g.ray_stop.x, 16.0f, 0.01f));

    // ---- following ------------------------------------------------------------------------------
    const point3 corners[3] = {point3{2, 0, 0}, point3{2, 0, 3}, point3{5, 0, 3}};
    point3 at{0, 0, 0};
    u32 next = 0, ticks = 0;
    f32 walked = 0.0f;
    for (; ticks < 1000 && next < 3; ++ticks) {
        vec3 step = nav3_follow(Span<const point3>(corners, 3), &next, at, 3.0f, 1.0f / 60.0f);
        KV_CHECK(c, step.y == 0.0f && length(step) <= 3.0f / 60.0f + 1e-5f);
        at += step;
        walked += length(step);
    }
    KV_CHECK(c, next == 3 && distance(at, corners[2]) <= 0.15f + 1e-4f && walked > 7.5f && walked < 8.1f);
    KV_CHECK(c, nav3_follow(Span<const point3>(corners, 3), &next, at, 3.0f, 1.0f / 60.0f) == vec3{}); // done: it stands

    // ---- the same everywhere ----------------------------------------------------------------------
    const u64 want_bytes = 0xa370968fb614ee64ull, want_paths = 0xc9721f448980ddecull;
    if (bytes_hash != want_bytes || g.hash != want_paths)
        print_err("nav3: the baked navmesh hashes to 0x%016llxull and the paths to 0x%016llxull, not 0x%016llxull and 0x%016llxull\n", (unsigned long long)bytes_hash,
                  (unsigned long long)g.hash, (unsigned long long)want_bytes, (unsigned long long)want_paths);
    KV_CHECK(c, bytes_hash == want_bytes && g.hash == want_paths);

    nok.free();
    empty.free();
    engine_shutdown(e);
    io_remove_tree(scratch.c_str());
}
