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
        Handle root = model3_spawn(*t, m, placement3_at(point3{10, 0, 0}));
        KV_CHECK(c, !root.is_null() && t->live() == 4);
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
