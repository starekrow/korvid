// The formats: halves and octahedra exact where they must be, a written .mok read back, the
// reader refusing what is wrong, and the mip levels as the filter says.
#include "korvid/mok/ktex.h"
#include "korvid/mok/mok.h"
#include "korvid/core/memory.h"
#include "korvid/core/test.h"
#include <string.h>

namespace {

using namespace kv;

// The bytes, copied to 16-aligned memory as a loaded file is.
struct Aligned {
    u8* p = nullptr;
    usize n = 0;
    Aligned(const Array<u8>& a) : n(a.len) { p = (u8*)alloc_in(mem_general(), n ? n : 16, 16); KV_TEST_HAVE(p); memcpy(p, a.data, n); }
    ~Aligned() { free_in(mem_general(), p, n ? n : 16); }
};

void small_model(MokWriter& w) {
    w.init(mem_general());
    MokMaterial m{};
    m.name = w.add_string("red");
    m.base_color[0] = 1; m.base_color[3] = 1;
    m.roughness = 0.5f;
    m.base_color_tex.path = w.add_string("samples/red.ktex");
    m.metal_rough_tex.path = m.normal_tex.path = m.occlusion_tex.path = m.emissive_tex.path = kMokNone;
    w.materials.push(m);
    for (u32 i = 0; i < 3; ++i) {
        MokVertex v{};
        v.pos[0] = (u16)(i * 30000);
        v.color[0] = v.color[1] = v.color[2] = v.color[3] = 255;
        w.vertices.push(v);
    }
    const u16 idx[3] = {0, 1, 2};
    memcpy(w.indices.push_n(6), idx, 6);
    MokPrimitive p{};
    p.material = 0; p.vertex_count = 3; p.index_count = 3; p.index_width = 2;
    w.primitives.push(p);
    w.meshes.push(MokMesh{w.add_string("tri"), 0, 1, 0});
    MokNode root{};
    root.name = w.add_string("root"); root.parent = kMokNone; root.mesh = 0; root.extras = w.add_string("{\"spawn\":1}");
    root.rotation[3] = 1; root.scale[0] = root.scale[1] = root.scale[2] = 1;
    w.nodes.push(root);
    MokNode child = root;
    child.name = w.add_string("child"); child.parent = 0; child.mesh = kMokNone; child.extras = kMokNone;
    w.nodes.push(child);
    w.roots.push(0);
    // Colliders of the root: a cube as a hull, one triangle as a mesh, a box.
    point3 corners[8];
    for (u32 i = 0; i < 8; ++i) corners[i] = point3{i & 1 ? 1.0f : -1.0f, i & 2 ? 1.0f : -1.0f, i & 4 ? 1.0f : -1.0f};
    Hull3Storage cube;
    hull3_build(corners, 8, &cube);
    MokCollider hull{};
    hull.node = 0; hull.name = w.add_string("root_col"); hull.shape = (u32)MokColliderShape::Hull; hull.layer = 2; hull.surface = 5;
    hull.rotation[3] = 1;
    hull.first_point = w.collider_points.len; hull.point_count = cube.point_count;
    for (u32 i = 0; i < cube.point_count; ++i) w.collider_points.push(cube.points[i]);
    hull.first_plane = w.collider_planes.len; hull.plane_count = cube.plane_count;
    for (u32 i = 0; i < cube.plane_count; ++i) w.collider_planes.push(cube.planes[i]);
    hull.first_edge = w.collider_edges.len / 2; hull.edge_count = cube.edge_count;
    for (u32 i = 0; i < cube.edge_count * 2; ++i) w.collider_edges.push(cube.edges[i]);
    w.colliders.push(hull);
    MokCollider mesh{};
    mesh.node = kMokNone; mesh.name = kMokNone; mesh.shape = (u32)MokColliderShape::Mesh; mesh.layer = 1;
    mesh.rotation[3] = 1;
    mesh.first_point = w.collider_points.len; mesh.point_count = 3;
    w.collider_points.push(point3{0, 0, 0}); w.collider_points.push(point3{1, 0, 0}); w.collider_points.push(point3{0, 0, 1});
    mesh.first_index = w.collider_indices.len; mesh.index_count = 3;
    w.collider_indices.push(0); w.collider_indices.push(2); w.collider_indices.push(1);
    w.colliders.push(mesh);
    MokCollider box{};
    box.node = 1; box.name = kMokNone; box.shape = (u32)MokColliderShape::Box; box.layer = 1;
    box.rotation[3] = 1; box.half[0] = box.half[1] = box.half[2] = 0.5f;
    w.colliders.push(box);
}

// A two-bone arm: a root node, a shoulder and an elbow joint under it, a skinned triangle
// on the root weighted to both, and a clip that swings the elbow.
void skinned_model(MokWriter& w) {
    w.init(mem_general());
    auto node = [&](const char* name, u32 parent, f32 y) {
        MokNode n{};
        n.name = w.add_string(name); n.parent = parent; n.mesh = kMokNone; n.extras = kMokNone;
        n.translation[1] = y; n.rotation[3] = 1; n.scale[0] = n.scale[1] = n.scale[2] = 1;
        w.nodes.push(n);
    };
    node("arm", kMokNone, 0.0f);
    node("shoulder", 0, 1.0f);
    node("elbow", 1, 1.0f);
    w.roots.push(0);
    for (u32 i = 0; i < 3; ++i) {
        MokVertex v{};
        v.pos[1] = (u16)(i * 30000);
        w.vertices.push(v);
        MokSkinVertex sv{};
        sv.joints[0] = 0; sv.joints[1] = 1;
        sv.weights[0] = (u8)(255 - i * 100); sv.weights[1] = (u8)(i * 100);
        w.skin_vertices.push(sv);
    }
    const u16 idx[3] = {0, 1, 2};
    memcpy(w.indices.push_n(6), idx, 6);
    MokPrimitive p{};
    p.material = kMokNone; p.vertex_count = 3; p.index_count = 3; p.index_width = 2;
    p.flags = kMokHasSkin; p.first_skin_vertex = 0;
    w.primitives.push(p);
    w.meshes.push(MokMesh{w.add_string("skin"), 0, 1, 0});
    w.nodes[0].mesh = 0;
    w.nodes[0].skin = 0;
    w.skins.push(MokSkin{w.add_string("arm_skin"), 0, 2, 1});
    w.skin_joints.push(1); w.skin_joints.push(2);
    affine3 a{}, b{};
    a.t = vec3{0, -1, 0}; b.t = vec3{0, -2, 0}; // the inverse of each joint's place in the model
    w.inverse_binds.push(a); w.inverse_binds.push(b);
    // The clip: the elbow turns a quarter about z over a second, linearly; and steps up.
    MokTrack turn{};
    turn.node = 2; turn.node_name = w.add_string("elbow"); turn.channel = (u32)MokChannel::Rotation; turn.interp = (u32)MokInterp::Linear;
    turn.first_key = w.key_times.len; turn.key_count = 2; turn.first_value = w.key_values.len;
    w.key_times.push(0.0f); w.key_times.push(1.0f);
    const f32 q[8] = {0, 0, 0, 1, 0, 0, 0.70710678f, 0.70710678f};
    for (f32 f : q) w.key_values.push(f);
    w.tracks.push(turn);
    MokTrack lift{};
    lift.node = 1; lift.node_name = w.add_string("shoulder"); lift.channel = (u32)MokChannel::Translation; lift.interp = (u32)MokInterp::Step;
    lift.first_key = w.key_times.len; lift.key_count = 2; lift.first_value = w.key_values.len;
    w.key_times.push(0.0f); w.key_times.push(0.5f);
    const f32 t[6] = {0, 1, 0, 0, 1.5f, 0};
    for (f32 f : t) w.key_values.push(f);
    w.tracks.push(lift);
    w.clips.push(MokClip{w.add_string("swing"), 1.0f, 0, 2});
}

} // namespace

void test_mok_packing(kv::TestCtx& c) {
    using namespace kv;
    c.begin("mok packing");
    // Every finite half survives the trip through a float and back.
    bool all = true;
    for (u32 h = 0; h < 0x10000; ++h) {
        if (((h >> 10) & 0x1F) == 0x1F) continue;
        if (mok_half(mok_half_to_float((u16)h)) != h) { all = false; break; }
    }
    KV_CHECK(c, all);
    KV_CHECK(c, mok_half(1.0f) == 0x3C00 && mok_half(-2.0f) == 0xC000 && mok_half(0.5f) == 0x3800);
    KV_CHECK(c, mok_half(65520.0f) == 0x7C00 && mok_half(65504.0f) == 0x7BFF);
    KV_CHECK(c, mok_half(5.96046448e-8f) == 0x0001 && mok_half(2.98023224e-8f) == 0x0000); // the smallest subnormal; half of it ties to even
    KV_CHECK(c, mok_half(1.0f + 1.0f / 2048.0f) == 0x3C00 && mok_half(1.0f + 3.0f / 2048.0f) == 0x3C02); // ties to even
    // Octahedral normals come back within 1e-4.
    f32 worst = 0.0f;
    for (i32 a = -10; a <= 10; ++a)
        for (i32 b = -10; b <= 10; ++b) {
            vec3 n = normalize(vec3{(f32)a, (f32)b, (f32)((a * b) % 7 - 3)});
            if (length(n) == 0.0f) continue;
            i16 e[2];
            mok_oct_encode(n, e);
            f32 d = length(mok_oct_decode(e) - n);
            if (d > worst) worst = d;
        }
    KV_CHECK(c, worst < 1e-4f);
}

void test_mok_file(kv::TestCtx& c) {
    using namespace kv;
    c.begin("mok file");
    MokWriter w;
    small_model(w);
    Array<u8> bytes;
    bytes.alloc = mem_general();
    w.write(bytes);
    {
        Aligned a(bytes);
        MokView v;
        const char* why = nullptr;
        KV_CHECK(c, mok_read(a.p, a.n, &v, &why));
        KV_CHECK(c, v.meshes.len == 1 && v.primitives.len == 1 && v.vertices.len == 3 && v.materials.len == 1 && v.nodes.len == 2 && v.roots.len == 1);
        KV_CHECK(c, !strcmp(v.str(v.meshes[0].name), "tri") && !strcmp(v.str(v.materials[0].base_color_tex.path), "samples/red.ktex"));
        KV_CHECK(c, !strcmp(v.str(v.nodes[0].extras), "{\"spawn\":1}") && v.nodes[1].parent == 0 && v.vertices[1].pos[0] == 30000);
        // The colliders: the hull in place with its planes and edges, the mesh, the box.
        KV_CHECK(c, v.colliders.len == 3 && v.colliders[0].shape == (u32)MokColliderShape::Hull && v.colliders[0].node == 0 && v.colliders[0].surface == 5);
        KV_CHECK(c, !strcmp(v.str(v.colliders[0].name), "root_col"));
        hull3 h = v.hull(v.colliders[0]);
        f32 t = 0.0f;
        KV_CHECK(c, h.point_count == 8 && h.plane_count == 6 && h.edge_count == 12 && ray3_hull(ray3{point3{0, 5, 0}, vec3{0, -1, 0}}, h, &t) && nearly(t, 4.0f));
        KV_CHECK(c, v.colliders[1].node == kMokNone && v.colliders[1].index_count == 3 && v.collider_indices[v.colliders[1].first_index + 1] == 2);
        KV_CHECK(c, v.colliders[2].shape == (u32)MokColliderShape::Box && v.colliders[2].half[1] == 0.5f);
        // Wrong in each way the reader must catch.
        KV_CHECK(c, !mok_read(a.p, a.n - 16, &v, &why));        // its size
        a.p[0] ^= 1;
        KV_CHECK(c, !mok_read(a.p, a.n, &v, &why));             // its magic
        a.p[0] ^= 1;
    }
    w.free();
    auto refused = [&](void (*spoil)(MokWriter&)) {
        MokWriter bad;
        small_model(bad);
        spoil(bad);
        Array<u8> b;
        b.alloc = mem_general();
        bad.write(b);
        Aligned a(b);
        MokView v;
        const char* why = nullptr;
        bool ok = mok_read(a.p, a.n, &v, &why);
        b.free();
        bad.free();
        return !ok && why;
    };
    KV_CHECK(c, refused([](MokWriter& b) { u16 big = 7; memcpy(b.indices.data + 2, &big, 2); }));        // an index past the vertices
    KV_CHECK(c, refused([](MokWriter& b) { b.nodes[0].parent = 1; }));                                    // a cycle
    KV_CHECK(c, refused([](MokWriter& b) { b.primitives[0].material = 4; }));                             // a material past the end
    KV_CHECK(c, refused([](MokWriter& b) { b.materials[0].normal_tex.path = 100000; }));                  // a string past the end
    KV_CHECK(c, refused([](MokWriter& b) { b.primitives[0].vertex_count = 9; }));                         // vertices past the end
    KV_CHECK(c, refused([](MokWriter& b) { b.colliders[0].node = 9; }));                                  // a collider of no node
    KV_CHECK(c, refused([](MokWriter& b) { b.colliders[0].shape = 17; }));                                // of no shape
    KV_CHECK(c, refused([](MokWriter& b) { b.collider_edges[3] = 8; }));                                  // an edge to no corner
    KV_CHECK(c, refused([](MokWriter& b) { b.colliders[0].plane_count = 900; }));                         // planes past the end
    KV_CHECK(c, refused([](MokWriter& b) { b.collider_indices[0] = 3; }));                                // a mesh index past its points
    KV_CHECK(c, refused([](MokWriter& b) { b.colliders[1].index_count = 2; }));                           // not triangles
    KV_CHECK(c, refused([](MokWriter& b) { b.colliders[1].point_count = 4000; }));                        // points past the end
    bytes.free();
}

void test_mok_skins(kv::TestCtx& c) {
    using namespace kv;
    c.begin("mok skins and clips");
    // A model with no skin and no clip writes the sections it always had.
    {
        MokWriter w;
        small_model(w);
        Array<u8> bytes;
        bytes.alloc = mem_general();
        w.write(bytes);
        MokHeader h;
        memcpy(&h, bytes.data, sizeof h);
        KV_CHECK(c, h.version == 3 && h.sections == 13);
        bytes.free();
        w.free();
    }
    MokWriter w;
    skinned_model(w);
    Array<u8> bytes;
    bytes.alloc = mem_general();
    w.write(bytes);
    {
        Aligned a(bytes);
        MokView v;
        const char* why = nullptr;
        KV_CHECK(c, mok_read(a.p, a.n, &v, &why));
        KV_CHECK(c, v.skins.len == 1 && v.skins[0].joint_count == 2 && v.skins[0].skeleton == 1 && !strcmp(v.str(v.skins[0].name), "arm_skin"));
        KV_CHECK(c, v.skin_joints.len == 2 && v.skin_joints[1] == 2 && v.inverse_binds.len == 2 && v.inverse_binds[1].t.y == -2.0f);
        KV_CHECK(c, v.nodes[0].skin == 0 && v.nodes[1].skin == kMokNone && (v.primitives[0].flags & kMokHasSkin));
        KV_CHECK(c, v.skin_vertices.len == 3 && v.skin_vertices[2].weights[1] == 200 && v.skin_vertices[2].joints[1] == 1);
        KV_CHECK(c, v.clips.len == 1 && !strcmp(v.str(v.clips[0].name), "swing") && v.clips[0].track_count == 2);
        KV_CHECK(c, v.tracks[0].channel == (u32)MokChannel::Rotation && v.key_values[v.tracks[0].first_value + 7] > 0.7f);
        KV_CHECK(c, !strcmp(v.str(v.tracks[1].node_name), "shoulder") && v.tracks[1].interp == (u32)MokInterp::Step);
    }
    auto refused = [&](void (*spoil)(MokWriter&)) {
        MokWriter bad;
        skinned_model(bad);
        spoil(bad);
        Array<u8> b;
        b.alloc = mem_general();
        bad.write(b);
        Aligned a(b);
        MokView v;
        const char* why = nullptr;
        bool ok = mok_read(a.p, a.n, &v, &why);
        b.free();
        bad.free();
        return !ok && why;
    };
    KV_CHECK(c, !refused([](MokWriter&) {}));                                                            // as made, it is read
    KV_CHECK(c, refused([](MokWriter& b) { b.skin_vertices[1].weights[0] += 1; }));                    // weights that sum to 256
    KV_CHECK(c, refused([](MokWriter& b) { b.skin_vertices[0].joints[0] = 2; }));                      // a joint past the skin's two
    KV_CHECK(c, refused([](MokWriter& b) { b.nodes[0].skin = kMokNone; }));                            // a skinned mesh with no skin
    KV_CHECK(c, refused([](MokWriter& b) { b.nodes[0].skin = 3; }));                                   // a skin past the end
    KV_CHECK(c, refused([](MokWriter& b) { b.skin_joints[0] = 9; }));                                  // a joint that is no node
    KV_CHECK(c, refused([](MokWriter& b) { b.skins[0].joint_count = 3; }));                            // joints past the end
    KV_CHECK(c, refused([](MokWriter& b) { b.skins[0].joint_count = kMokMaxJoints + 1; }));            // too many joints
    KV_CHECK(c, refused([](MokWriter& b) { b.inverse_binds.pop(); }));                                 // a joint without its inverse bind
    KV_CHECK(c, refused([](MokWriter& b) { b.primitives[0].first_skin_vertex = 2; }));                 // a stream past the end
    KV_CHECK(c, refused([](MokWriter& b) { b.key_times[1] = -1.0f; }));                                // keys that go back
    KV_CHECK(c, refused([](MokWriter& b) { b.key_values[7] = 2.0f; }));                                // a rotation that is not unit
    KV_CHECK(c, refused([](MokWriter& b) { b.tracks[0].channel = 3; }));                               // no channel
    KV_CHECK(c, refused([](MokWriter& b) { b.tracks[1].key_count = 9; }));                             // keys past the end
    KV_CHECK(c, refused([](MokWriter& b) { b.clips[0].track_count = 3; }));                            // tracks past the end
    bytes.free();
    w.free();
}

void test_ktex(kv::TestCtx& c) {
    using namespace kv;
    c.begin("ktex");
    // A 3 x 2 color image: black, white, black / white, black, white; full alpha.
    const u8 px[6 * 4] = {0, 0, 0, 255, 255, 255, 255, 255, 0, 0, 0, 255, 255, 255, 255, 255, 0, 0, 0, 255, 255, 255, 255, 255};
    Array<u8> out;
    out.alloc = mem_general();
    ktex_make(px, 3, 2, KtexFormat::RGBA8_SRGB, true, out);
    Aligned a(out);
    KtexView v;
    const char* why = nullptr;
    KV_CHECK(c, ktex_read(a.p, a.n, &v, &why));
    KV_CHECK(c, v.levels == 2 && v.level_width[1] == 1 && v.level_height[1] == 1);
    // The 1 x 1 level: two black and two white in linear light, half of white: sRGB 188.
    KV_CHECK(c, v.pixels[1][0] == 188 && v.pixels[1][3] == 255);
    // As data: the bytes' mean.
    Array<u8> d;
    d.alloc = mem_general();
    ktex_make(px, 3, 2, KtexFormat::RGBA8_UNORM, true, d);
    Aligned b(d);
    KV_CHECK(c, ktex_read(b.p, b.n, &v, &why) && v.pixels[1][0] == 128);
    // A 5 x 3 image: three levels, 5x3, 2x1, 1x1.
    u8 big[5 * 3 * 4];
    for (u32 i = 0; i < sizeof big; ++i) big[i] = (u8)(i * 37);
    Array<u8> e;
    e.alloc = mem_general();
    ktex_make(big, 5, 3, KtexFormat::RGBA8_SRGB, true, e);
    Aligned f(e);
    KV_CHECK(c, ktex_read(f.p, f.n, &v, &why) && v.levels == 3 && v.level_width[1] == 2 && v.level_height[1] == 1);
    KV_CHECK(c, !ktex_read(f.p, 20, &v, &why));
    out.free(); d.free(); e.free();
}
