// The 3D render world without a GPU: meshes packed and validated, instances by delta with
// their stamps, groups counted and drawn in pipeline order, geometry reused only after the
// frames in flight, materials falling back to the default.
#include "korvid/render/world3.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"
#include <string.h>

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
    rw3_view_block(w, 16.0f / 9.0f, 0.25f, 0, vb);
    mat4 vp;
    memcpy(&vp, vb.view_proj, sizeof vp);
    vec4 clip = vp * vec4{0, 0, 0, 1};
    KV_CHECK(c, nearly(clip.x, 0.0f) && clip.w > 0.0f && clip.z / clip.w > 0.0f && clip.z / clip.w < 1.0f);
    KV_CHECK(c, vb.alpha == 0.25f && vb.tick == w.tick && vb.rows == w.instances.len);
    // Its inverse takes the clip point back; no light by default.
    mat4 inv;
    memcpy(&inv, vb.inv_view_proj, sizeof inv);
    vec4 home = inv * clip;
    KV_CHECK(c, nearly(home.x / home.w, 0.0f, 1e-4f) && nearly(home.z / home.w, 0.0f, 1e-3f));
    KV_CHECK(c, vb.suns == 0 && vb.lights == 0 && vb.ambient[0] == 0.0f && vb.fog[3] == 0.0f && vb.sky[1] == 0.0f);
    // A sun: toward the light, times its lux; one with no lux is left out.
    w.view.env.sun_count = 2;
    w.view.env.suns[0].direction = vec3{0, -2, 0};
    w.view.env.suns[0].lux = 3.0f;
    w.view.env.suns[1].lux = 0.0f;
    w.view.env.fog = Fog3::Exp2;
    rw3_view_block(w, 1.0f, 0.0f, 0, vb);
    KV_CHECK(c, vb.suns == 1 && vb.sun_dir[0][1] == 1.0f && vb.sun_color[0][0] == 3.0f && vb.fog[3] == 3.0f);

    // Point lights: a row by entity, interpolated in the light tick it was set, packed in the
    // view's mask; a tick ends the interpolation; a remove takes it out.
    Light3Delta ld[3]{};
    ld[0].kind = Light3DeltaKind::Set;
    ld[0].entity = Handle{0x0000000100000010ull};
    ld[0].state.position = point3{0, 1, 0};
    ld[0].state.candela = 2.0f;
    ld[0].state.range = 4.0f;
    ld[1] = ld[0];
    ld[1].entity = Handle{0x0000000100000011ull};
    ld[1].state.view_mask = 0;   // seen by no view
    ld[2] = ld[0];
    ld[2].entity = Handle{0x0000000100000012ull};
    ld[2].state.candela = 0.0f;  // dark: left out
    rw3_apply_lights(w, Span<const Light3Delta>(ld, 3));
    GpuLight3 table[8];
    KV_CHECK(c, w.lights.live == 3 && rw3_light_table(w, 0.5f, table, 8) == 1);
    KV_CHECK(c, table[0].position[1] == 1.0f && table[0].position[3] == 4.0f && table[0].color[0] == 2.0f);
    Light3Delta tick{};
    tick.kind = Light3DeltaKind::Tick;
    ld[0].state.position = point3{0, 3, 0};
    rw3_apply_lights(w, Span<const Light3Delta>(&tick, 1));
    rw3_apply_lights(w, Span<const Light3Delta>(ld, 1));
    rw3_light_table(w, 0.5f, table, 8);
    KV_CHECK(c, nearly(table[0].position[1], 2.0f));
    rw3_apply_lights(w, Span<const Light3Delta>(&tick, 1));
    rw3_light_table(w, 0.5f, table, 8);
    KV_CHECK(c, nearly(table[0].position[1], 3.0f));
    Light3Delta gone{};
    gone.kind = Light3DeltaKind::Remove;
    gone.entity = ld[0].entity;
    rw3_apply_lights(w, Span<const Light3Delta>(&gone, 1));
    KV_CHECK(c, w.lights.live == 2 && rw3_light_table(w, 0.5f, table, 8) == 0);

    rw3_free(w);
}

// Skins (3D slice 4): a quantized mesh with a skin stream, its sphere grown; a skinned instance
// given its palette's place at the frame's begin, drawn as cooked when its palette is gone, and
// the palette as the GPU reads it (rows of a 3x4 matrix).
void test_world3_skins(kv::TestCtx& c) {
    using namespace kv;
    c.begin("world3 skins");
    RenderWorld3 w;
    KV_CHECK(c, rw3_init(w, mem_general()));
    Vertex3Q q[3] = {};
    q[1].pos[0] = 65535; q[2].pos[1] = 65535;
    SkinVertex3 sk[3] = {{{0, 0, 0, 0}, {255, 0, 0, 0}}, {{1, 0, 0, 0}, {255, 0, 0, 0}}, {{0, 1, 0, 0}, {128, 127, 0, 0}}};
    MeshDesc md;
    md.qvertices = Span<const Vertex3Q>(q, 3);
    md.qmax[0] = md.qmax[1] = 2.0f;
    md.skin = Span<const SkinVertex3>(sk, 3);
    Handle mesh = rw3_mesh_create(w, md);
    const Mesh3Record* rec = w.meshes.get(mesh);
    KV_CHECK(c, rec && rec->skinned && w.qskin.len == w.qvertices.len && w.qskin[rec->first_vertex + 2].weights[1] == 127);
    KV_CHECK(c, rec && nearly(rec->sphere.radius, 2.0f * sqrt(2.0f))); // twice the box's sphere
    MeshDesc short_skin = md;
    short_skin.skin = Span<const SkinVertex3>(sk, 2);
    KV_CHECK(c, rw3_mesh_create(w, short_skin).is_null()); // a stream that is not one a vertex

    Mesh3Delta d{};
    d.kind = Mesh3DeltaKind::Set;
    d.entity = Handle{20};
    d.state.mesh = mesh;
    d.state.placement = placement3_at(point3{});
    d.state.skin_owner = Handle{99};
    d.state.skin_node = 3;
    Mesh3Delta plain = d;
    plain.entity = Handle{21};
    plain.state.skin_owner = Handle{};
    Mesh3Delta both[2] = {d, plain};
    rw3_apply(w, Span<const Mesh3Delta>(both, 2));
    u32 slot = *w.instance_of_entity.find(Handle{20}), other = *w.instance_of_entity.find(Handle{21});
    // No palette yet: drawn as cooked.
    rw3_frame(w);
    KV_CHECK(c, !(w.instances.items[slot].gpu.flags & kR3Skinned));
    // Two palettes: the instance's is the second, from joint 2.
    affine3 a[2] = {}, b[2] = {};
    b[1].t = vec3{0, 5, 0};
    rw3_palette_begin(w);
    KV_CHECK(c, rw3_palette_set(w, Handle{98}, 3, Span<const affine3>(a, 2)) && rw3_palette_set(w, Handle{99}, 3, Span<const affine3>(b, 2)));
    for (u64& x : w.instance_dirty) x = 0;
    rw3_frame(w);
    const GpuInstance3& g = w.instances.items[slot].gpu;
    KV_CHECK(c, (g.flags & kR3Skinned) && (g.flags & kR3Alive) && g.palette == 2 && (w.instance_dirty[slot / 64] >> (slot % 64) & 1));
    KV_CHECK(c, !(w.instances.items[other].gpu.flags & kR3Skinned));
    f32 rows[4 * 12];
    KV_CHECK(c, rw3_palette_rows(w, rows, 4) == 4 && rows[36] == 1.0f && rows[43] == 5.0f && rows[41] == 1.0f); // joint 3: identity, 5 up
    // Next frame, no palettes: as cooked again.
    rw3_palette_begin(w);
    rw3_frame(w);
    KV_CHECK(c, !(w.instances.items[slot].gpu.flags & kR3Skinned));
    rw3_free(w);
}

// Several views (3D slice 5): their rectangles in pixels, what rw3_set_views makes of them,
// and the layers the composite walks.
void test_world3_views(kv::TestCtx& c) {
    using namespace kv;
    c.begin("world3 views");
    // Two halves of an odd width share the middle edge, and cover every pixel once.
    View3 a, b;
    a.rect[2] = 0.5f;
    b.rect[0] = 0.5f;
    b.rect[2] = 0.5f;
    ViewPixels3 pa = view3_pixels(a, 101, 60), pb = view3_pixels(b, 101, 60);
    KV_CHECK(c, pa.x0 == 0 && pa.x1 == pb.x0 && pb.x1 == 101 && pa.y0 == 0 && pa.y1 == 60);
    // Outside the window, or NaN: empty, never past it.
    View3 off;
    off.rect[0] = 1.5f;
    ViewPixels3 po = view3_pixels(off, 100, 50);
    KV_CHECK(c, po.x0 == po.x1 && po.x1 == 100);
    off.rect[0] = __builtin_nanf("");
    po = view3_pixels(off, 100, 50);
    KV_CHECK(c, po.x0 == 0 && po.x1 <= 100);

    RenderWorld3 w;
    KV_CHECK(c, rw3_init(w, mem_general()));
    // An over_previous view takes the one before's rectangle, exposure, tonemap and layer; the
    // first view can be over nothing; a debug view shows values as themselves.
    View3 vs[5];
    vs[0].over_previous = true;
    vs[0].layer = 2;
    vs[0].exposure = 3.0f;
    vs[0].rect[2] = 0.25f;
    vs[1].over_previous = true;
    vs[1].fov_y = 0.5f;
    vs[2].layer = -1;
    vs[2].debug = Debug3View::Normals;
    vs[3].layer = 7;
    rw3_set_views(w, Span<const View3>(vs, 4));
    KV_CHECK(c, w.view_count == 4 && w.has_view && !w.views[0].over_previous && w.view.layer == 2);
    KV_CHECK(c, w.views[1].rect[2] == 0.25f && w.views[1].exposure == 3.0f && w.views[1].layer == 2 && w.views[1].fov_y == 0.5f);
    KV_CHECK(c, w.views[2].exposure == 1.0f && w.views[2].tonemap == Tonemap3::None);
    i32 l = 0;
    KV_CHECK(c, rw3_first_layer(w, &l) && l == -1);
    KV_CHECK(c, rw3_next_layer(w, l, &l) && l == 2);
    KV_CHECK(c, rw3_next_layer(w, l, &l) && l == 7);
    KV_CHECK(c, !rw3_next_layer(w, l, &l) && l == 7);
    // At most four: the fifth is left out.
    rw3_set_views(w, Span<const View3>(vs, 5));
    KV_CHECK(c, w.view_count == kR3MaxViews);
    // None: no view.
    rw3_set_views(w, Span<const View3>{});
    KV_CHECK(c, w.view_count == 0 && !w.has_view && !rw3_first_layer(w, &l));
    // A view's own light table: a light outside its mask is not in it.
    Light3Delta ld[3] = {};
    ld[0].kind = Light3DeltaKind::Tick;
    ld[1].kind = Light3DeltaKind::Set;
    ld[1].entity = Handle{1};
    ld[1].state.candela = 1.0f;
    ld[1].state.view_mask = 1;
    ld[2].kind = Light3DeltaKind::Set;
    ld[2].entity = Handle{2};
    ld[2].state.candela = 1.0f;
    ld[2].state.view_mask = 2;
    rw3_apply_lights(w, Span<const Light3Delta>(ld, 3));
    View3 m1, m2;
    m1.view_mask = 1;
    m2.view_mask = 3;
    GpuLight3 out[4];
    KV_CHECK(c, rw3_light_table(w, m1, 0.0f, out, 4) == 1 && rw3_light_table(w, m2, 0.0f, out, 4) == 2);
    rw3_free(w);
}

// Blending (3D slice 5): Blend materials' groups are left out of the draw order and listed by
// slot in the blended list, made again when one joins or leaves; a world that does not blend
// draws them as a mask at 0.5; the key orders farther first and moves with the sort bias.
void test_world3_blend(kv::TestCtx& c) {
    using namespace kv;
    c.begin("world3 blending");
    RenderWorld3 w;
    KV_CHECK(c, rw3_init(w, mem_general()));
    w.blend_supported = true;
    Vertex3 tri[3] = {{{-1, -1, 0}, {0, 0, 1}, {0, 0}, {1, 1, 1, 1}}, {{1, -1, 0}, {0, 0, 1}, {1, 0}, {1, 1, 1, 1}}, {{0, 1, 0}, {0, 0, 1}, {0, 1}, {1, 1, 1, 1}}};
    MeshDesc md;
    md.vertices = Span<const Vertex3>(tri, 3);
    Handle mesh = rw3_mesh_create(w, md);
    Material3Desc glass;
    glass.alpha_mode = AlphaMode3::Blend;
    glass.base_color = color{1, 1, 1, 0.5f};
    Handle mat = rw3_material_create(w, glass);
    KV_CHECK(c, w.materials.get(mat)->desc.alpha_mode == AlphaMode3::Blend && rw3_pipeline_of(w.materials.get(mat)->desc) == kR3PipeBlend);
    Mesh3Delta ds[] = {tick_delta(), set_of(1, mesh, Handle{}, point3{0, 0, 0}), set_of(2, mesh, mat, point3{1, 0, 0}), set_of(3, mesh, mat, point3{2, 0, 0})};
    rw3_apply(w, Span<const Mesh3Delta>(ds, 4));
    rw3_frame(w);
    KV_CHECK(c, w.draw_order.len == 1 && w.blended.len == 2);
    u64 version = w.blended_version;
    rw3_frame(w); // nothing joined or left: not made again
    KV_CHECK(c, w.blended_version == version);
    Mesh3Delta rm{};
    rm.kind = Mesh3DeltaKind::Remove;
    rm.entity = Handle{2};
    rw3_apply(w, Span<const Mesh3Delta>(&rm, 1));
    rw3_frame(w);
    KV_CHECK(c, w.blended.len == 1 && w.blended_version != version && w.draw_order.len == 1);
    // The material turned opaque: its instance leaves the list for the draw order.
    Material3Desc solid = glass;
    solid.alpha_mode = AlphaMode3::Opaque;
    rw3_material_set(w, mat, solid);
    rw3_frame(w);
    KV_CHECK(c, w.blended.len == 0 && w.draw_order.len == 2);
    rw3_free(w);

    // A world that does not blend (D3D12 and Metal until their milestones): a mask at 0.5.
    RenderWorld3 v;
    KV_CHECK(c, rw3_init(v, mem_general()));
    glass.alpha_cutoff = 0.9f;
    Handle m2 = rw3_material_create(v, glass);
    const Material3Desc& d = v.materials.get(m2)->desc;
    KV_CHECK(c, d.alpha_mode == AlphaMode3::Mask && d.alpha_cutoff == 0.5f && rw3_pipeline_of(d) != kR3PipeBlend);
    rw3_free(v);

    // The key: farther along the view first, the bias pulling toward the camera, culled last.
    const f32 cam[3] = {0, 0, 10}, fwd[3] = {0, 0, -1};
    const f32 near_c[3] = {0, 0, 5}, far_c[3] = {0, 0, -5}, behind[3] = {0, 0, 20};
    u32 kn = rw3_blend_key(cam, fwd, near_c, 0.0f), kf = rw3_blend_key(cam, fwd, far_c, 0.0f), kb = rw3_blend_key(cam, fwd, behind, 0.0f);
    KV_CHECK(c, kf < kn && kn < kb && kb < kR3Culled);
    KV_CHECK(c, rw3_blend_key(cam, fwd, far_c, 11.0f) > kn); // pulled 11 m nearer: in front of the near one
}

// Billboards (3D slice 5): the turn the cull gives a quad. Facing the camera, its axes are the
// view's, its scale kept; about its axis, its up stays its own and its face turns to the camera;
// fixed, it is as placed.
void test_world3_billboards(kv::TestCtx& c) {
    using namespace kv;
    c.begin("world3 billboards");
    affine3 x = affine3_trs(placement3_at(point3{2, 0, 0}, quat_axis_angle(vec3_z(), 0.3f), vec3{2, 3, 1}));
    vec3 cam{2, 5, 10}, fwd = normalize(vec3{0, -0.5f, -1}), right{1, 0, 0}, up = normalize(cross(right, fwd));
    affine3 f = rw3_billboard_turn(x, kR3Billboard | kR3FaceCamera, cam, fwd, right, up, false);
    KV_CHECK(c, nearly(f.m.x.x, 2.0f) && nearly(length(f.m.y), 3.0f) && nearly(dot(normalize(f.m.z), fwd), -1.0f) && f.t == x.t);
    affine3 a = rw3_billboard_turn(x, kR3Billboard | kR3FaceAxis, cam, fwd, right, up, false);
    vec3 own_up = normalize(x.m.y);
    vec3 to = normalize(cam - a.t);
    KV_CHECK(c, nearly(dot(normalize(a.m.y), own_up), 1.0f) && nearly(dot(normalize(a.m.z), own_up), 0.0f) && dot(normalize(a.m.z), to) > 0.0f);
    affine3 fixed = rw3_billboard_turn(x, kR3Billboard, cam, fwd, right, up, false);
    KV_CHECK(c, fixed.m.x == x.m.x && fixed.m.y == x.m.y && fixed.m.z == x.m.z);
}

// Particles (3D slice 5): a run's soft distance goes to its GPU row (pivot.z), and the world counts
// the soft runs, which split a backend's world pass around a read of the depth.
void test_world3_particles(kv::TestCtx& c) {
    using namespace kv;
    c.begin("world3 particles");
    RenderWorld3 w;
    KV_CHECK(c, rw3_init(w, mem_general()));
    Particle3 parts[3] = {};
    ParticleRun3 runs[2];
    runs[0].first = 0; runs[0].count = 2; runs[0].soft = 0.4f;
    runs[1].first = 2; runs[1].count = 1; runs[1].sort = ParticleSort3::Group;
    rw3_particles(w, Span<const ParticleRun3>(runs, 2), Span<const Particle3>(parts, 3));
    KV_CHECK(c, w.particle_runs.len == 2 && w.particle_runs[0].pivot[2] == 0.4f && w.particle_runs[1].pivot[2] == 0.0f);
    KV_CHECK(c, w.soft_runs == 1 && w.particle_items.len == 3 && w.particles[2].run == 1);
    runs[0].soft = -1.0f; // a soft distance below 0 is none
    rw3_particles(w, Span<const ParticleRun3>(runs, 2), Span<const Particle3>(parts, 3));
    KV_CHECK(c, w.soft_runs == 0 && w.particle_runs[0].pivot[2] == 0.0f);
    // Point lights (milestone 5): a lit run takes the view's lights that reach it, brightest at
    // its distance first, in the view's place; an unlit run (the default material) takes none.
    KV_CHECK(c, w.particle_runs[0].lights[1][0] == kR3Culled && w.particle_runs[0].lights[0][3] == kR3Culled);
    Material3Desc lit;
    lit.unlit = false;
    runs[0].material = rw3_material_create(w, lit);
    rw3_particles(w, Span<const ParticleRun3>(runs, 2), Span<const Particle3>(parts, 3));
    GpuLight3 table[3] = {};
    const f32 at[3] = {5.0f, 1.0f, 2.0f}, range[3] = {0.0f, 0.0f, 1.0f};
    for (u32 i = 0; i < 3; ++i) { table[i].position[0] = at[i]; table[i].position[3] = range[i]; table[i].color[0] = table[i].color[1] = table[i].color[2] = 1.0f; }
    rw3_particle_lights(w, 1, table, 3, w.particle_runs.data);
    const u32* l0 = w.particle_runs[0].lights[1];
    KV_CHECK(c, l0[0] == 1 && l0[1] == 0 && l0[2] == kR3Culled && l0[3] == kR3Culled); // the third's range falls short
    KV_CHECK(c, w.particle_runs[1].lights[1][0] == kR3Culled && w.particle_runs[0].lights[0][0] == kR3Culled);
    rw3_particles(w, Span<const ParticleRun3>(), Span<const Particle3>());
    KV_CHECK(c, w.soft_runs == 0 && w.particle_runs.len == 0);
    rw3_free(w);
}
