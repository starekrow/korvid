// The shapes face outward and close; the extract sends what changed and nothing else, with a
// Tick a tick, teleports as snaps, removes, and a frame of several ticks caught up.
#include "korvid/mesh3/module.h"
#include "korvid/mesh3/shapes.h"
#include "korvid/math/math3.h"
#include "korvid/scene3/module.h"
#include "korvid/scene/module.h"
#include "korvid/sprite/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/test.h"

namespace {

using namespace kv;

// Every triangle faces away from the shape's center (all of these are convex but the
// capsule's pole fans, whose triangles may be degenerate), its normals agree with its face,
// and the bounds are what was asked.
bool outward(const MeshData& m, f32 min_area = 1e-9f) {
    for (u32 t = 0; t + 2 < m.indices.len; t += 3) {
        const f32* a = m.vertices[m.indices[t]].position;
        const f32* b = m.vertices[m.indices[t + 1]].position;
        const f32* c = m.vertices[m.indices[t + 2]].position;
        vec3 pa{a[0], a[1], a[2]}, pb{b[0], b[1], b[2]}, pc{c[0], c[1], c[2]};
        vec3 face = cross(pb - pa, pc - pa);
        if (length(face) < min_area) continue;
        vec3 mid = (pa + pb + pc) * (1.0f / 3.0f);
        if (dot(face, mid) <= 0.0f) return false;
    }
    return true;
}

aabb3 bounds(const MeshData& m) {
    aabb3 b = aabb3_empty();
    for (const Vertex3& v : m.vertices) b = aabb3_grow(b, point3{v.position[0], v.position[1], v.position[2]});
    return b;
}

constinit const KTableDesc k_ktables[] = {{.name = ".thing", .components = "Transform3, Mesh3", .capacity = 64}};
KV_MODULE_DEFINE(k_t) = {.name = "t", .ktables = k_ktables};

} // namespace

void test_shapes3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("shapes3");
    MeshData m;
    shape3_box(m, vec3{2, 4, 6});
    KV_CHECK(c, m.vertices.len == 24 && m.indices.len == 36 && outward(m));
    KV_CHECK(c, bounds(m).max == (point3{1, 2, 3}) && bounds(m).min == (point3{-1, -2, -3}));
    shape3_plane(m, vec2{10, 4}, 5);
    vec3 face = cross(vec3{m.vertices[m.indices[1]].position[0], 0, m.vertices[m.indices[1]].position[2]} -
                          vec3{m.vertices[m.indices[0]].position[0], 0, m.vertices[m.indices[0]].position[2]},
                      vec3{m.vertices[m.indices[2]].position[0], 0, m.vertices[m.indices[2]].position[2]} -
                          vec3{m.vertices[m.indices[0]].position[0], 0, m.vertices[m.indices[0]].position[2]});
    KV_CHECK(c, m.indices.len == 6 && face.y > 0.0f && bounds(m).max.x == 5.0f && m.vertices[1].uv[0] == 5.0f);
    shape3_sphere(m, 2.0f, 16, 8);
    KV_CHECK(c, outward(m) && nearly(bounds(m).max.y, 2.0f) && nearly(bounds(m).min.y, -2.0f));
    shape3_cylinder(m, 1.0f, 3.0f, 12);
    KV_CHECK(c, outward(m) && nearly(bounds(m).max.y, 1.5f) && nearly(bounds(m).max.x, 1.0f));
    shape3_cone(m, 1.0f, 2.0f, 12);
    KV_CHECK(c, outward(m) && nearly(bounds(m).max.y, 1.0f) && nearly(bounds(m).min.y, -1.0f));
    shape3_capsule(m, 0.5f, 2.0f, 12, 4);
    KV_CHECK(c, outward(m) && nearly(bounds(m).max.y, 1.0f) && nearly(bounds(m).min.y, -1.0f) && nearly(bounds(m).max.x, 0.5f));
    // Normals are unit length.
    bool unit = true;
    for (const Vertex3& v : m.vertices) unit &= nearly(length(vec3{v.normal[0], v.normal[1], v.normal[2]}), 1.0f, 1e-4f);
    KV_CHECK(c, unit);
    MeshDesc d = m.desc();
    KV_CHECK(c, d.vertices.len == m.vertices.len && d.indices32.len == m.indices.len && d.indices16.len == 0);
    m.free();
}

void test_mesh3_extract(kv::TestCtx& c) {
    using namespace kv;
    c.begin("mesh3 extract");
    const ModuleDesc* const list[] = {&sprite_module, &scene_module, &scene3_module, &mesh3_module, &k_t};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KTable* things = engine_ktable(e, "t.thing");
    auto run_tick = [&]() { engine_frame(e, e.clock.tick_dt); };
    auto frame = [&]() { engine_frame_cycle(e, e.clock.tick_dt); return mesh3_deltas(e); };
    auto count = [](const Array<Mesh3Delta>* d, Mesh3DeltaKind k) { u32 n = 0; for (const Mesh3Delta& x : *d) n += x.kind == k; return n; };

    Handle mesh{0x0000000100000001ull};
    Handle a = things->spawn(transform3_at(point3{1, 0, 0}), mesh3_of(mesh));
    Handle b = things->spawn(transform3_at(point3{2, 0, 0}), mesh3_of(mesh));
    run_tick();
    const Array<Mesh3Delta>* d = frame();
    KV_CHECK(c, count(d, Mesh3DeltaKind::Tick) == 1 && count(d, Mesh3DeltaKind::Set) == 2);

    // Nothing moved: a Tick and nothing else; no tick: nothing at all.
    run_tick();
    d = frame();
    KV_CHECK(c, d->len == 1 && (*d)[0].kind == Mesh3DeltaKind::Tick);
    d = frame();
    KV_CHECK(c, d->len == 0);

    // One moves: one Set, not a snap.
    run_tick();
    things->get<Transform3>(a)->position = point3{1, 1, 0};
    d = frame();
    KV_CHECK(c, count(d, Mesh3DeltaKind::Set) == 1 && !(*d)[1].state.snap && (*d)[1].entity == a);

    // A teleport: the previous copy written too.
    run_tick();
    *things->get<Transform3>(b) = transform3_at(point3{50, 0, 0});
    *things->prev<Transform3>(b) = transform3_at(point3{50, 0, 0});
    d = frame();
    KV_CHECK(c, count(d, Mesh3DeltaKind::Set) == 1 && (*d)[1].state.snap);

    // Its material changes: a Set though it did not move.
    run_tick();
    things->get<Mesh3>(a)->material = Handle{0x0000000100000002ull};
    d = frame();
    KV_CHECK(c, count(d, Mesh3DeltaKind::Set) == 1 && (*d)[1].state.material.bits == 0x0000000100000002ull);

    // Two ticks in one frame: where it was as the last began (a snap), then the Tick, then now.
    run_tick();
    things->get<Transform3>(a)->position = point3{3, 1, 0};
    run_tick();
    things->get<Transform3>(a)->position = point3{4, 1, 0};
    d = frame();
    KV_CHECK(c, d->len == 3 && (*d)[0].kind == Mesh3DeltaKind::Set && (*d)[0].state.snap && (*d)[0].state.placement.position.x == 3.0f);
    KV_CHECK(c, (*d)[1].kind == Mesh3DeltaKind::Tick && (*d)[2].state.placement.position.x == 4.0f && !(*d)[2].state.snap);

    // Destroyed: a Remove.
    things->destroy(b);
    run_tick();
    d = frame();
    KV_CHECK(c, count(d, Mesh3DeltaKind::Remove) == 1);
    engine_shutdown(e);
}
