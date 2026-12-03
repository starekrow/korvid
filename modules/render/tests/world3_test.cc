// The 3D render world without a GPU: meshes packed and validated, instances by delta with
// their stamps, groups counted and drawn in pipeline order, geometry reused only after the
// frames in flight, materials falling back to the default.
#include "korvid/render/world3.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"

namespace {

using namespace kv;

Mesh3Delta set_of(u64 entity, Handle mesh, Handle material, point3 at, bool snap = false) {
    Mesh3Delta d{};
    d.kind = Mesh3DeltaKind::Set;
    d.entity = Handle{entity};
    d.state.mesh = mesh;
    d.state.material = material;
    d.state.placement = placement3_at(at);
    d.state.snap = snap;
    return d;
}

Mesh3Delta tick_delta() { Mesh3Delta d{}; d.kind = Mesh3DeltaKind::Tick; return d; }

} // namespace

void test_world3(kv::TestCtx& c) {
    using namespace kv;
    c.begin("world3");
    RenderWorld3 w;
    KV_CHECK(c, rw3_init(w, mem_general()));
    KV_CHECK(c, w.materials.live == 1); // the default

    // A triangle, indexed 16-bit; its bounds; a bad one refused.
    Vertex3 tri[3] = {{{0, 0, 0}, {0, 0, 1}, {0, 0}, {1, 1, 1, 1}},
                      {{2, 0, 0}, {0, 0, 1}, {1, 0}, {1, 1, 1, 1}},
                      {{0, 2, 0}, {0, 0, 1}, {0, 1}, {1, 1, 1, 1}}};
    const u16 idx[3] = {0, 1, 2};
    MeshDesc md;
    md.vertices = Span<const Vertex3>(tri, 3);
    md.indices16 = Span<const u16>(idx, 3);
    Handle m1 = rw3_mesh_create(w, md);
    KV_CHECK(c, !m1.is_null());
    const Mesh3Record* r1 = w.meshes.get(m1);
    KV_CHECK(c, r1->box.max == (point3{2, 2, 0}) && nearly(r1->sphere.radius, sqrt(2.0f)));
    const u16 bad[3] = {0, 1, 7};
    MeshDesc mb = md;
    mb.indices16 = Span<const u16>(bad, 3);
    KV_CHECK(c, rw3_mesh_create(w, mb).is_null());
    MeshDesc unindexed;
    unindexed.vertices = Span<const Vertex3>(tri, 3);
    Handle m2 = rw3_mesh_create(w, unindexed);
    KV_CHECK(c, w.meshes.get(m2)->first_vertex == 3 && w.indices.len == 6 && w.indices[5] == 2);
    KV_CHECK(c, w.vertices_dirty_a == 0 && w.vertices_dirty_b == 6);

    // Materials: a mask material draws after the opaques.
    Material3Desc mask;
    mask.alpha_mode = AlphaMode3::Mask;
    Handle mat = rw3_material_create(w, mask);
    KV_CHECK(c, rw3_pipeline_of(mask) == 2);

    // Instances: two in one group, one in another; the draw order puts the mask group last.
    Mesh3Delta ds[] = {tick_delta(), set_of(10, m1, mat, point3{1, 0, 0}), set_of(11, m1, Handle{}, point3{2, 0, 0}),
                       set_of(12, m1, Handle{}, point3{3, 0, 0})};
    rw3_apply(w, Span<const Mesh3Delta>(ds, 4));
    KV_CHECK(c, w.instances.live == 3 && w.groups.len == 2);
    rw3_frame(w);
    KV_CHECK(c, w.draw_order.len == 2 && w.groups[w.draw_order[0]].pipeline == 0 && w.groups[w.draw_order[1]].pipeline == 2);
    KV_CHECK(c, w.pipeline_count[0] == 1 && w.pipeline_first[2] == 1 && w.groups[w.draw_order[0]].live == 2);
    KV_CHECK(c, !w.draws_dirty);

    // A move in a later tick keeps where it was as prev; a second move in the same tick does
    // not; a snap has no history; a frame with nothing new does not rebuild the draws.
    Mesh3Delta mv[] = {tick_delta(), set_of(11, m1, Handle{}, point3{5, 0, 0}), set_of(11, m1, Handle{}, point3{6, 0, 0})};
    rw3_apply(w, Span<const Mesh3Delta>(mv, 3));
    const GpuInstance3& g11 = w.instances.items[*w.instance_of_entity.find(Handle{11})].gpu;
    KV_CHECK(c, g11.prev_pos[0] == 2.0f && g11.cur_pos[0] == 6.0f && g11.stamp == w.tick);
    Mesh3Delta sn[] = {set_of(12, m1, Handle{}, point3{9, 0, 0}, true)};
    rw3_apply(w, Span<const Mesh3Delta>(sn, 1));
    const GpuInstance3& g12 = w.instances.items[*w.instance_of_entity.find(Handle{12})].gpu;
    KV_CHECK(c, g12.prev_pos[0] == 9.0f && g12.cur_pos[0] == 9.0f);
    rw3_frame(w);
    KV_CHECK(c, w.draw_order.len == 2);

    // The mask group empties: the draws are made again without it.
    Mesh3Delta rm[] = {Mesh3Delta{Mesh3DeltaKind::Remove, Handle{10}, RenderMesh3State{}}};
    rw3_apply(w, Span<const Mesh3Delta>(rm, 1));
    KV_CHECK(c, w.draws_dirty);
    rw3_frame(w);
    KV_CHECK(c, w.draw_order.len == 1 && w.instances.live == 2);
    GpuInstance3 dead[1];
    rw3_stage_instances(w, 0, 1, dead);
    KV_CHECK(c, dead[0].flags == 0); // a removed row uploads as nothing

    // A material destroyed: its instances fall back to the default's group.
    Mesh3Delta back[] = {set_of(13, m2, mat, point3{})};
    rw3_apply(w, Span<const Mesh3Delta>(back, 1));
    rw3_material_destroy(w, mat);
    const GpuInstance3& g13 = w.instances.items[*w.instance_of_entity.find(Handle{13})].gpu;
    KV_CHECK(c, g13.material == 0 && w.groups[g13.group].material == 0);

    // A mesh destroyed: its groups stop drawing; its geometry is reused only after the
    // frames in flight.
    u32 first = w.meshes.get(m2)->first_vertex;
    rw3_mesh_destroy(w, m2);
    rw3_frame(w);
    KV_CHECK(c, w.draw_order.len == 1); // m1's opaque group alone
    Handle m3 = rw3_mesh_create(w, unindexed);
    KV_CHECK(c, w.meshes.get(m3)->first_vertex != first);
    for (u32 i = 0; i < 4; ++i) rw3_frame(w);
    Handle m4 = rw3_mesh_create(w, unindexed);
    KV_CHECK(c, w.meshes.get(m4)->first_vertex == first);

    // The view block: a camera at +z looking down -z sees the origin ahead.
    w.view = View3{};
    w.view.position = point3{0, 0, 10};
    GpuView3 vb;
    rw3_view_block(w, 16.0f / 9.0f, 0.25f, vb);
    mat4 vp;
    __builtin_memcpy(&vp, vb.view_proj, sizeof vp);
    vec4 clip = vp * vec4{0, 0, 0, 1};
    KV_CHECK(c, nearly(clip.x, 0.0f) && clip.w > 0.0f && clip.z / clip.w > 0.0f && clip.z / clip.w < 1.0f);
    KV_CHECK(c, vb.alpha == 0.25f && vb.tick == w.tick && vb.rows == w.instances.len);

    rw3_free(w);
}
