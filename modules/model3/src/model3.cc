// A cooked model made into the renderer's things, and placed (korvid/model3/model3.h).
#include "korvid/model3/model3.h"
#include "korvid/core/ktable.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/math/math3.h"
#include "korvid/mesh3/mesh3.h"
#include "korvid/mok/ktex.h"
#include "korvid/mok/mok.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene/parent.h"
#include "korvid/scene3/transform3.h"
#include <string.h>

namespace kv {

static_assert(sizeof(MokVertex) == sizeof(Vertex3Q) && offsetof(MokVertex, uv0) == offsetof(Vertex3Q, uv0) &&
                  offsetof(MokVertex, color) == offsetof(Vertex3Q, color),
              "a .mok's vertices are render's quantized vertices, byte for byte");

namespace {

Filter3 filter_of(u8 f) { return f == 0 ? Filter3::Nearest : f == 1 ? Filter3::Linear : Filter3::Trilinear; }

TextureMap3 map_of(const MokTexture& t, Handle texture) {
    TextureMap3 m;
    m.texture = texture;
    m.mag = t.mag_linear ? Filter3::Linear : Filter3::Nearest;
    m.min = filter_of(t.min_filter);
    m.wrap_s = (Wrap3)(t.wrap_s < 3 ? t.wrap_s : 0);
    m.wrap_t = (Wrap3)(t.wrap_t < 3 ? t.wrap_t : 0);
    m.uv_set = t.uv_set;
    m.offset[0] = t.offset[0]; m.offset[1] = t.offset[1];
    m.rotation = t.rotation;
    m.scale[0] = t.scale[0]; m.scale[1] = t.scale[1];
    return m;
}

// Each node's world placement, the model at `at`: parents first, whatever the order.
void world_of(const Model3& m, const Placement3& at, Array<Placement3>& world) {
    world.clear();
    world.resize_fill(m.nodes.len, Placement3{});
    MemScope scope;
    u8* done = arena_push_n<u8>(*scope.arena, m.nodes.len + 1);
    if (!done) return; // no memory to order them: every node is left at the origin
    memset(done, 0, m.nodes.len + 1);
    for (u32 left = m.nodes.len, pass = 0; left && pass <= m.nodes.len; ++pass)
        for (u32 i = 0; i < m.nodes.len; ++i) {
            if (done[i]) continue;
            u32 p = m.nodes[i].parent;
            if (p < m.nodes.len && !done[p]) continue;
            world[i] = placement3_compose(p < m.nodes.len ? world[p] : at, m.nodes[i].local);
            done[i] = 1;
            --left;
        }
}

} // namespace

u32 model3_node_find(const Model3& m, Name name) {
    for (u32 i = 0; i < m.nodes.len; ++i)
        if (m.nodes[i].name == name) return i;
    return 0xFFFFFFFFu;
}

u32 model3_clip_find(const Model3& m, Name name) {
    for (u32 i = 0; i < m.clips.len; ++i)
        if (m.clips[i].name == name) return i;
    return 0xFFFFFFFFu;
}

void model3_free(Renderer* r, Model3& m) {
    if (r) {
        for (Handle h : m.meshes) renderer3_mesh_destroy(r, h);
        for (Handle h : m.materials) renderer3_material_destroy(r, h);
        for (Handle h : m.textures) renderer_texture_destroy(r, h);
    }
    m.nodes.free(); m.primitives.free(); m.roots.free();
    m.meshes.free(); m.materials.free(); m.textures.free(); m.strings.free();
    m.colliders.free(); m.collider_points.free(); m.collider_planes.free(); m.collider_edges.free(); m.collider_indices.free();
    m.skins.free(); m.skin_joints.free(); m.inverse_binds.free(); m.clips.free(); m.tracks.free(); m.key_times.free(); m.key_values.free();
    m.ok = false;
}

bool model3_build(Renderer* r, const u8* bytes, usize size, Model3ReadFn read, void* user, Model3& out, const char** why) {
    model3_free(r, out);
    Allocator* a = mem_general();
    out.nodes.alloc = a; out.primitives.alloc = a; out.roots.alloc = a;
    out.meshes.alloc = a; out.materials.alloc = a; out.textures.alloc = a; out.strings.alloc = a;
    out.colliders.alloc = a; out.collider_points.alloc = a; out.collider_planes.alloc = a; out.collider_edges.alloc = a; out.collider_indices.alloc = a;
    out.skins.alloc = a; out.skin_joints.alloc = a; out.inverse_binds.alloc = a; out.clips.alloc = a; out.tracks.alloc = a;
    out.key_times.alloc = a; out.key_values.alloc = a;
    MokView v;
    if (!mok_read(bytes, size, &v, why)) return false;

    // The textures, once each by path.
    MemScope scope;
    u32 max_tex = (u32)v.materials.len * 5;
    u32* tex_path = arena_push_n<u32>(*scope.arena, max_tex + 1);
    Handle* tex_handle = arena_push_n<Handle>(*scope.arena, max_tex + 1);
    if (!tex_path || !tex_handle) { if (why) *why = "no memory for its texture table"; return false; }
    u32 ntex = 0;
    auto texture = [&](u32 path) -> Handle {
        if (path == kMokNone) return Handle{};
        for (u32 i = 0; i < ntex; ++i)
            if (tex_path[i] == path) return tex_handle[i];
        Handle h;
        const u8* data = nullptr;
        usize n = 0;
        KtexView kv;
        const char* kwhy = nullptr;
        // A .ktex read where its bytes are may not be aligned for the level table: copied.
        if (r && read && read(user, v.str(path), &data, &n)) {
            u8* copy = (u8*)alloc_in(a, n ? n : 16, 16);
            if (copy) memcpy(copy, data, n);
            else kwhy = "no memory for a copy of its bytes";
            if (copy && ktex_read(copy, n, &kv, &kwhy)) {
                TextureDesc d;
                d.name = v.str(path);
                d.format = kv.format == KtexFormat::RGBA8_SRGB ? TextureFormat::RGBA8_SRGB : TextureFormat::RGBA8_UNORM;
                h = renderer_texture_create(r, d);
                const void* levels[kKtexMaxLevels];
                for (u32 i = 0; i < kv.levels; ++i) levels[i] = kv.pixels[i];
                if (!h.is_null() && renderer_texture_upload_levels(r, h, kv.width, kv.height, kv.levels, levels)) out.textures.push(h);
                else if (!h.is_null()) { renderer_texture_destroy(r, h); h = Handle{}; }
            } else {
                KV_WARN("model3", "texture '%s': %s; its map draws white", v.str(path), kwhy);
            }
            if (copy) free_in(a, copy, n ? n : 16);
        } else if (r) {
            KV_WARN("model3", "texture '%s' would not read; its map draws white", v.str(path));
        }
        tex_path[ntex] = path;
        tex_handle[ntex] = h;
        ++ntex;
        return h;
    };

    for (const MokMaterial& mm : v.materials) {
        Material3Desc d;
        d.name = v.str(mm.name);
        d.base_color = color{mm.base_color[0], mm.base_color[1], mm.base_color[2], mm.base_color[3]};
        d.alpha_mode = mm.alpha_mode == (u32)MokAlpha::Blend ? AlphaMode3::Blend : mm.alpha_mode == (u32)MokAlpha::Mask ? AlphaMode3::Mask : AlphaMode3::Opaque;
        d.alpha_cutoff = mm.alpha_cutoff;
        d.double_sided = (mm.flags & kMokDoubleSided) != 0;
        d.unlit = (mm.flags & kMokUnlit) != 0;
        d.metallic = mm.metallic;
        d.roughness = mm.roughness;
        d.normal_scale = mm.normal_scale;
        d.occlusion_strength = mm.occlusion_strength;
        for (u32 k = 0; k < 3; ++k) d.emissive[k] = mm.emissive[k];
        d.emissive_strength = mm.emissive_strength;
        d.base_color_map = map_of(mm.base_color_tex, texture(mm.base_color_tex.path));
        d.metal_rough_map = map_of(mm.metal_rough_tex, texture(mm.metal_rough_tex.path));
        d.normal_map = map_of(mm.normal_tex, texture(mm.normal_tex.path));
        d.occlusion_map = map_of(mm.occlusion_tex, texture(mm.occlusion_tex.path));
        d.emissive_map = map_of(mm.emissive_tex, texture(mm.emissive_tex.path));
        Handle h = r ? renderer3_material_create(r, d) : Handle{};
        out.materials.push(h);
    }

    for (const MokPrimitive& p : v.primitives) {
        MeshDesc d;
        d.qvertices = Span<const Vertex3Q>((const Vertex3Q*)(v.vertices.data + p.first_vertex), p.vertex_count);
        for (u32 k = 0; k < 3; ++k) { d.qmin[k] = p.box_min[k]; d.qmax[k] = p.box_max[k]; }
        bool skinned = (p.flags & kMokHasSkin) != 0;
        static_assert(sizeof(MokSkinVertex) == sizeof(SkinVertex3), "the cooked skin stream is the GPU's");
        if (skinned) d.skin = Span<const SkinVertex3>((const SkinVertex3*)(v.skin_vertices.data + p.first_skin_vertex), p.vertex_count);
        if (p.index_width == 2) d.indices16 = Span<const u16>((const u16*)(v.indices + p.index_offset), p.index_count);
        else d.indices32 = Span<const u32>((const u32*)(v.indices + p.index_offset), p.index_count);
        Model3Primitive mp;
        mp.mesh = r ? renderer3_mesh_create(r, d) : Handle{};
        mp.material = p.material != kMokNone ? out.materials[p.material] : Handle{};
        mp.box = aabb3{point3{p.box_min[0], p.box_min[1], p.box_min[2]}, point3{p.box_max[0], p.box_max[1], p.box_max[2]}};
        mp.skinned = skinned;
        if (!mp.mesh.is_null()) out.meshes.push(mp.mesh);
        out.primitives.push(mp);
    }

    // The nodes; their extras copied out of the bytes, the pointers made once all are in.
    Array<u32> extras_at;
    extras_at.alloc = a;
    for (const MokNode& n : v.nodes) {
        Model3Node nd;
        nd.name = name_intern(v.str(n.name));
        nd.parent = n.parent;
        if (n.mesh != kMokNone) {
            nd.first_primitive = v.meshes[n.mesh].first_primitive;
            nd.primitive_count = v.meshes[n.mesh].primitive_count;
        }
        nd.local = placement3_at(point3{n.translation[0], n.translation[1], n.translation[2]},
                                 quat{n.rotation[0], n.rotation[1], n.rotation[2], n.rotation[3]}, vec3{n.scale[0], n.scale[1], n.scale[2]});
        nd.skin = n.skin;
        const char* ex = v.str(n.extras);
        extras_at.push(out.strings.len);
        usize len = strlen(ex) + 1;
        memcpy(out.strings.push_n(len), ex, len);
        out.nodes.push(nd);
    }
    for (u32 i = 0; i < out.nodes.len; ++i) out.nodes[i].extras = out.strings.data + extras_at[i];
    extras_at.free();
    for (u32 root : v.roots) out.roots.push(root);

    // The colliders: their arrays copied whole (a collider's ranges are the file's), the
    // pointers made once the arrays are in.
    for (const point3& p : v.collider_points) out.collider_points.push(p);
    for (const plane3& p : v.collider_planes) out.collider_planes.push(p);
    for (u64 k = 0; k < v.collider_edges_size; ++k) out.collider_edges.push(v.collider_edges[k]);
    for (u32 ix : v.collider_indices) out.collider_indices.push(ix);
    for (const MokCollider& mc : v.colliders) {
        Model3Collider c;
        c.name = name_intern(v.str(mc.name));
        c.node = mc.node;
        c.shape = (Model3ColliderShape)mc.shape;
        c.layer = mc.layer;
        c.surface = mc.surface;
        c.a = point3{mc.a[0], mc.a[1], mc.a[2]};
        c.b = point3{mc.b[0], mc.b[1], mc.b[2]};
        c.rotation = quat{mc.rotation[0], mc.rotation[1], mc.rotation[2], mc.rotation[3]};
        c.half = vec3{mc.half[0], mc.half[1], mc.half[2]};
        c.radius = mc.radius;
        if (mc.shape == (u32)MokColliderShape::Hull)
            c.hull = hull3{out.collider_points.data + mc.first_point, out.collider_planes.data + mc.first_plane, out.collider_edges.data + (usize)mc.first_edge * 2,
                           mc.point_count, mc.plane_count, mc.edge_count};
        if (mc.shape == (u32)MokColliderShape::Mesh) {
            c.points = Span<const point3>(out.collider_points.data + mc.first_point, mc.point_count);
            c.indices = Span<const u32>(out.collider_indices.data + mc.first_index, mc.index_count);
        }
        out.colliders.push(c);
    }

    // The skins and the clips, copied as they are.
    for (const MokSkin& s : v.skins) {
        Model3Skin k;
        k.name = name_intern(v.str(s.name));
        k.first_joint = s.first_joint;
        k.joint_count = s.joint_count;
        out.skins.push(k);
    }
    for (u32 j : v.skin_joints) out.skin_joints.push(j);
    for (const affine3& ib : v.inverse_binds) out.inverse_binds.push(ib);
    for (const MokClip& c : v.clips) {
        Model3Clip k;
        k.name = name_intern(v.str(c.name));
        k.duration = c.duration;
        k.first_track = c.first_track;
        k.track_count = c.track_count;
        out.clips.push(k);
    }
    for (const MokTrack& t : v.tracks) {
        Model3Track k;
        k.node = t.node;
        k.node_name = name_intern(v.str(t.node_name));
        k.channel = (Model3Channel)t.channel;
        k.step = t.interp == (u32)MokInterp::Step;
        k.first_key = t.first_key;
        k.key_count = t.key_count;
        k.first_value = t.first_value;
        out.tracks.push(k);
    }
    for (f32 x : v.key_times) out.key_times.push(x);
    for (f32 x : v.key_values) out.key_values.push(x);

    // Its box at the origin.
    Array<Placement3> world;
    world.alloc = a;
    world_of(out, Placement3{}, world);
    out.box = aabb3_empty();
    for (u32 i = 0; i < out.nodes.len; ++i)
        for (u32 k = 0; k < out.nodes[i].primitive_count; ++k) {
            // A skinned primitive's vertices are in the model's space already (glTF's rule:
            // its node's placement does not move it).
            const Model3Primitive& pr = out.primitives[out.nodes[i].first_primitive + k];
            aabb3 b = pr.skinned ? pr.box : aabb3_transform(affine3_trs(world[i]), pr.box);
            out.box = aabb3{pmin(out.box.min, b.min), pmax(out.box.max, b.max)};
        }
    world.free();
    if (!aabb3_valid(out.box)) out.box = aabb3{};
    out.ok = true;
    return true;
}

void model3_node_placements(const Model3& m, const Placement3& at, Array<Placement3>& out) { world_of(m, at, out); }

bool model3_collider_convex(const Model3Collider& c, const Placement3& node, convex3* out) {
    switch (c.shape) {
    case Model3ColliderShape::Hull: *out = convex3_of(&c.hull, point3{}); break;
    case Model3ColliderShape::Box: *out = convex3_of(obb3{c.a, c.rotation, c.half}); break;
    case Model3ColliderShape::Sphere: *out = convex3_of(sphere3{c.a, c.radius}); break;
    case Model3ColliderShape::Capsule: *out = convex3_of(capsule3{c.a, c.b, c.radius}); break;
    case Model3ColliderShape::Mesh: return false;
    }
    *out = convex3_placed(*out, node.position, node.rotation);
    return true;
}

void model3_instances(const Model3& m, const Placement3& at, Array<Model3Instance>& out) {
    Array<Placement3> world;
    world.alloc = mem_general();
    world_of(m, at, world);
    for (u32 i = 0; i < m.nodes.len; ++i)
        for (u32 k = 0; k < m.nodes[i].primitive_count; ++k) {
            const Model3Primitive& p = m.primitives[m.nodes[i].first_primitive + k];
            out.push(Model3Instance{p.mesh, p.material, p.skinned ? at : world[i]}); // a skin: at the root
        }
    world.free();
}

Handle model3_spawn(KTable& table, const Model3& m, const Placement3& at, Handle* nodes) {
    if (nodes) for (u32 i = 0; i < m.nodes.len; ++i) nodes[i] = Handle{};
    if (!m.ok) return Handle{};
    Array<Placement3> world;
    world.alloc = mem_general();
    world_of(m, at, world);
    MemScope scope;
    Handle* row = arena_push_n<Handle>(*scope.arena, m.nodes.len + 1);
    if (!row) { KV_WARN("model3", "no memory to spawn a model of %u nodes", m.nodes.len); world.free(); return Handle{}; }
    Handle root = table.spawn(Transform3{at}, local3_at(point3{}), Parent{}, Mesh3{});
    if (root.is_null()) { world.free(); return root; }
    for (u32 i = 0; i < m.nodes.len; ++i) row[i] = Handle{};
    // Parents before children, as world_of orders them.
    for (u32 left = m.nodes.len, pass = 0; left && pass <= m.nodes.len; ++pass)
        for (u32 i = 0; i < m.nodes.len; ++i) {
            if (!row[i].is_null()) continue;
            u32 p = m.nodes[i].parent;
            if (p < m.nodes.len && row[p].is_null()) continue;
            const Placement3& l = m.nodes[i].local;
            row[i] = table.spawn(Transform3{world[i]}, local3_at(l.position, l.rotation, l.scale), Parent{p < m.nodes.len ? row[p] : root}, Mesh3{});
            if (row[i].is_null()) { world.free(); return root; } // the table is full: what fit is there
            if (nodes) nodes[i] = row[i];
            --left;
            for (u32 k = 0; k < m.nodes[i].primitive_count; ++k) {
                const Model3Primitive& pr = m.primitives[m.nodes[i].first_primitive + k];
                // A skinned primitive hangs from the root, not its node: its vertices and its
                // palette are in the model's space (glTF's rule: the node's placement does not
                // move a skinned mesh).
                Handle prim = pr.skinned ? table.spawn(Transform3{at}, local3_at(point3{}), Parent{root}, mesh3_of(pr.mesh, pr.material))
                                         : table.spawn(Transform3{world[i]}, local3_at(point3{}), Parent{row[i]}, mesh3_of(pr.mesh, pr.material));
                if (pr.skinned && m.nodes[i].skin != 0xFFFFFFFFu)
                    if (Skin3* sk = prim.is_null() ? nullptr : table.get<Skin3>(prim)) { sk->owner = root; sk->node = i; }
            }
        }
    world.free();
    return root;
}

Handle model3_node(const Model3& m, const Handle* nodes, Name name) {
    u32 n = nodes ? model3_node_find(m, name) : 0xFFFFFFFFu;
    return n < m.nodes.len ? nodes[n] : Handle{};
}

} // namespace kv
