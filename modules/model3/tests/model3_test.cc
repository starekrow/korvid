// A model built from a .mok with no renderer: its nodes in their parents' frames whatever the
// order, its extras kept, its box; its instances placed; its rows spawned under one root and
// composed by scene3 to the same placements.
#include "korvid/model3/model3.h"
#include "korvid/mesh3/module.h"
#include "korvid/mok/mok.h"
#include "korvid/scene/module.h"
#include "korvid/scene/parent.h"
#include "korvid/scene3/module.h"
#include "korvid/scene3/transform3.h"
#include "korvid/sprite/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/ktable.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"
#include <string.h>

namespace {

using namespace kv;

constinit const KTableDesc k_ktables[] = {
    {.name = ".parts", .components = "Transform3, Local3, Parent, Mesh3", .capacity = 64},
};
KV_MODULE_DEFINE(k_m) = {.name = "m", .ktables = k_ktables};

// Two nodes, the child first: "arm" (a mesh of one primitive, its box the unit cube) 2 up and
// twice the size of "body", which is 1 along +x. The child carries extras.
void two_nodes(Array<u8>& out) {
    MokWriter w;
    w.init(mem_general());
    for (u32 i = 0; i < 3; ++i) {
        MokVertex v{};
        v.pos[0] = (u16)(i == 1 ? 65535 : 0);
        v.pos[1] = (u16)(i == 2 ? 65535 : 0);
        w.vertices.push(v);
    }
    const u16 idx[3] = {0, 1, 2};
    memcpy(w.indices.push_n(6), idx, 6);
    MokPrimitive p{};
    p.material = kMokNone; p.vertex_count = 3; p.index_count = 3; p.index_width = 2;
    p.box_max[0] = p.box_max[1] = p.box_max[2] = 1.0f;
    w.primitives.push(p);
    MokMesh m{};
    m.name = w.add_string("arm");
    m.first_primitive = 0; m.primitive_count = 1;
    w.meshes.push(m);
    MokNode arm{};
    arm.name = w.add_string("arm");
    arm.parent = 1; arm.mesh = 0;
    arm.extras = w.add_string("{\"socket\":\"hand\"}");
    arm.translation[1] = 2.0f;
    arm.rotation[3] = 1.0f;
    arm.scale[0] = arm.scale[1] = arm.scale[2] = 2.0f;
    MokNode body{};
    body.name = w.add_string("body");
    body.parent = kMokNone; body.mesh = kMokNone; body.extras = kMokNone;
    body.translation[0] = 1.0f;
    body.rotation[3] = 1.0f;
    body.scale[0] = body.scale[1] = body.scale[2] = 1.0f;
    w.nodes.push(arm);
    w.nodes.push(body);
    w.roots.push(1);
    // Colliders: a cube's hull on the arm, a capsule on the body, a triangle of no node.
    point3 corners[8];
    for (u32 i = 0; i < 8; ++i) corners[i] = point3{i & 1 ? 0.5f : -0.5f, i & 2 ? 0.5f : -0.5f, i & 4 ? 0.5f : -0.5f};
    Hull3Storage cube;
    hull3_build(corners, 8, &cube);
    MokCollider hull{};
    hull.node = 0; hull.name = w.add_string("arm_col"); hull.shape = (u32)MokColliderShape::Hull; hull.layer = 4; hull.surface = 9; hull.rotation[3] = 1;
    hull.point_count = cube.point_count; hull.plane_count = cube.plane_count; hull.edge_count = cube.edge_count;
    for (u32 i = 0; i < cube.point_count; ++i) w.collider_points.push(cube.points[i]);
    for (u32 i = 0; i < cube.plane_count; ++i) w.collider_planes.push(cube.planes[i]);
    for (u32 i = 0; i < cube.edge_count * 2; ++i) w.collider_edges.push(cube.edges[i]);
    w.colliders.push(hull);
    MokCollider cap{};
    cap.node = 1; cap.name = kMokNone; cap.shape = (u32)MokColliderShape::Capsule; cap.layer = 1; cap.rotation[3] = 1;
    cap.a[1] = -1.0f; cap.b[1] = 1.0f; cap.radius = 0.25f;
    w.colliders.push(cap);
    MokCollider tri{};
    tri.node = kMokNone; tri.name = kMokNone; tri.shape = (u32)MokColliderShape::Mesh; tri.layer = 1; tri.rotation[3] = 1;
    tri.first_point = w.collider_points.len; tri.point_count = 3;
    w.collider_points.push(point3{0, 0, 0}); w.collider_points.push(point3{1, 0, 0}); w.collider_points.push(point3{0, 0, 1});
    tri.index_count = 3;
    w.collider_indices.push(0); w.collider_indices.push(2); w.collider_indices.push(1);
    w.colliders.push(tri);
    w.write(out);
    w.free();
}

bool near(point3 a, point3 b) { return length(a - b) < 1e-5f; }

} // namespace

void test_model3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("model3");
    Array<u8> file;
    file.alloc = mem_general();
    two_nodes(file);
    u8* bytes = (u8*)alloc_in(mem_general(), file.len, 16);
    KV_TEST_HAVE(bytes);
    memcpy(bytes, file.data, file.len);

    Model3 m;
    const char* why = nullptr;
    KV_CHECK(c, model3_build(nullptr, bytes, file.len, nullptr, nullptr, m, &why));
    KV_CHECK(c, m.ok && m.nodes.len == 2 && m.primitives.len == 1 && m.roots.len == 1 && m.roots[0] == 1);
    KV_CHECK(c, m.nodes[0].name == name_intern("arm") && m.nodes[0].parent == 1 && m.nodes[0].primitive_count == 1);
    KV_CHECK(c, !strcmp(m.nodes[0].extras, "{\"socket\":\"hand\"}") && !strcmp(m.nodes[1].extras, ""));
    // The box: the unit cube twice the size, at (1, 2, 0).
    KV_CHECK(c, near(m.box.min, point3{1, 2, 0}) && near(m.box.max, point3{3, 4, 2}));

    // Placed at (10, 0, 0): the arm's primitive at (11, 2, 0), scale 2.
    Array<Model3Instance> parts;
    parts.alloc = mem_general();
    model3_instances(m, placement3_at(point3{10, 0, 0}), parts);
    KV_CHECK(c, parts.len == 1 && near(parts[0].placement.position, point3{11, 2, 0}) && parts[0].placement.scale.x == 2.0f);

    // Its colliders, as records: nothing made of them. Placed with the model at (10, 0, 0),
    // the arm's hull is around the arm (11, 2, 0), unscaled, and the body's capsule at the body.
    KV_CHECK(c, m.colliders.len == 3 && m.colliders[0].name == name_intern("arm_col") && m.colliders[0].node == 0 && m.colliders[0].layer == 4 && m.colliders[0].surface == 9);
    KV_CHECK(c, m.colliders[0].shape == Model3ColliderShape::Hull && m.colliders[0].hull.point_count == 8 && m.colliders[0].hull.plane_count == 6);
    KV_CHECK(c, m.colliders[2].shape == Model3ColliderShape::Mesh && m.colliders[2].points.len == 3 && m.colliders[2].indices.len == 3 && m.colliders[2].indices[1] == 2);
    Array<Placement3> world;
    world.alloc = mem_general();
    model3_node_placements(m, placement3_at(point3{10, 0, 0}), world);
    convex3 shape;
    KV_CHECK(c, world.len == 2 && model3_collider_convex(m.colliders[0], world[0], &shape) && shape.kind == Convex3Kind::Hull);
    aabb3 around = convex3_bounds(shape);
    KV_CHECK(c, near(around.min, point3{10.5f, 1.5f, -0.5f}) && near(around.max, point3{11.5f, 2.5f, 0.5f}));
    KV_CHECK(c, model3_collider_convex(m.colliders[1], world[1], &shape) && shape.kind == Convex3Kind::Segment && shape.radius == 0.25f);
    KV_CHECK(c, !model3_collider_convex(m.colliders[2], Placement3{}, &shape)); // triangles are no one convex shape
    world.free();

    // A .mok cut short is refused, and says why.
    Model3 bad;
    why = nullptr;
    KV_CHECK(c, !model3_build(nullptr, bytes, file.len / 2, nullptr, nullptr, bad, &why) && why && !bad.ok);

    // Spawned: a root, two nodes, one primitive; composed, the primitive's row is where the
    // instance is, and moving the root moves it.
    const ModuleDesc* const list[] = {&sprite_module, &scene_module, &scene3_module, &mesh3_module, &k_m};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    KTable* t = engine_ktable(e, "m.parts");
    KV_CHECK(c, t != nullptr);
    if (t) {
        Handle rows[2];
        Handle root = model3_spawn(*t, m, placement3_at(point3{10, 0, 0}), rows);
        KV_CHECK(c, !root.is_null() && t->live() == 4);
        // A node's row by name: the arm's is under the body's, the body's under the root.
        Handle arm = model3_node(m, rows, name_intern("arm")), body = model3_node(m, rows, name_intern("body"));
        const Parent* ap = arm.is_null() ? nullptr : t->get<Parent>(arm);
        const Parent* bp = body.is_null() ? nullptr : t->get<Parent>(body);
        KV_CHECK(c, ap && bp && ap->parent == body && bp->parent == root);
        KV_CHECK(c, model3_node(m, rows, name_intern("leg")).is_null() && model3_node(m, nullptr, name_intern("arm")).is_null());
        // Rows at a world position, after a tick's compose.
        auto at = [&](point3 p) {
            u32 n = 0;
            for (u32 i = 0; i < t->rows(); ++i) {
                const Transform3* x = t->is_alive(i) ? t->get<Transform3>(t->handle_at(i)) : nullptr;
                n += x && near(x->position, p);
            }
            return n;
        };
        e.phases.run_tick(e, e.events, 1.0 / 60.0, 0, false);
        KV_CHECK(c, at(point3{11, 2, 0}) == 2); // the arm and its primitive
        KV_CHECK(c, at(point3{11, 0, 0}) == 1); // the body
        Transform3* rt = t->get<Transform3>(root);
        if (rt) rt->position = point3{0, 0, 5};
        e.phases.run_tick(e, e.events, 1.0 / 60.0, 1, false);
        bool moved = at(point3{1, 2, 5}) == 2;
        KV_CHECK(c, moved);
    }
    engine_shutdown(e);
    parts.free();
    model3_free(nullptr, m);
    free_in(mem_general(), bytes, file.len);
    file.free();
}
