// The model format (korvid/mok/mok.h).
#include "korvid/mok/mok.h"
#include <string.h>

namespace kv {

namespace {

const char* fail(const char** why, const char* text) { if (why) *why = text; return nullptr; }

usize align16(usize n) { return (n + 15) & ~(usize)15; }

} // namespace

// ---- halves and octahedra ---------------------------------------------------------------------

u16 mok_half(f32 v) {
    u32 x = math_bits::of(v);
    u32 sign = (x >> 16) & 0x8000u;
    u32 mag = x & 0x7FFFFFFFu;
    if (mag >= 0x7F800000u) return (u16)(sign | 0x7C00u | (mag > 0x7F800000u ? 0x200u : 0u)); // inf, nan
    if (mag >= 0x477FF000u) return (u16)(sign | 0x7C00u);                                     // past 65504 after rounding
    if (mag < 0x38800000u) {                                                                   // a subnormal half, or zero
        if (mag < 0x33000000u) return (u16)sign;
        u32 e = mag >> 23, m = (mag & 0x7FFFFFu) | 0x800000u;
        u32 shift = 126 - e; // 14 + (113 - e) - 1 ... the mantissa's place in a subnormal half
        u32 shifted = m >> (shift - 0);
        u32 rem = m & ((1u << shift) - 1u), half = 1u << (shift - 1);
        u32 h = shifted;
        if (rem > half || (rem == half && (h & 1u))) ++h;
        return (u16)(sign | h);
    }
    u32 h = ((mag >> 13) - (112u << 10));
    u32 rem = mag & 0x1FFFu;
    if (rem > 0x1000u || (rem == 0x1000u && (h & 1u))) ++h;
    return (u16)(sign | h);
}

f32 mok_half_to_float(u16 h) {
    u32 sign = (u32)(h & 0x8000u) << 16, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
    if (e == 0) {
        if (m == 0) return math_bits::f32_of(sign);
        f32 v = (f32)m * (1.0f / 16777216.0f); // m * 2^-24
        return sign ? -v : v;
    }
    if (e == 31) return math_bits::f32_of(sign | 0x7F800000u | (m << 13));
    return math_bits::f32_of(sign | ((e + 112u) << 23) | (m << 13));
}

namespace {

i16 snorm16(f32 v) {
    v = v < -1.0f ? -1.0f : v > 1.0f ? 1.0f : v;
    f32 s = v * 32767.0f;
    return (i16)(s >= 0.0f ? (i32)(s + 0.5f) : -(i32)(-s + 0.5f));
}

f32 sign_not_zero(f32 v) { return v >= 0.0f ? 1.0f : -1.0f; }

} // namespace

void mok_oct_encode(vec3 n, i16 out[2]) {
    f32 l1 = fabs(n.x) + fabs(n.y) + fabs(n.z);
    if (!(l1 > 0.0f)) { out[0] = out[1] = 0; return; }
    f32 x = n.x / l1, y = n.y / l1;
    if (n.z < 0.0f) {
        f32 ox = (1.0f - fabs(y)) * sign_not_zero(x), oy = (1.0f - fabs(x)) * sign_not_zero(y);
        x = ox;
        y = oy;
    }
    out[0] = snorm16(x);
    out[1] = snorm16(y);
}

vec3 mok_oct_decode(const i16 in[2]) {
    f32 x = (f32)in[0] / 32767.0f, y = (f32)in[1] / 32767.0f;
    vec3 n{x, y, 1.0f - fabs(x) - fabs(y)};
    if (n.z < 0.0f) {
        f32 ox = (1.0f - fabs(n.y)) * sign_not_zero(n.x), oy = (1.0f - fabs(n.x)) * sign_not_zero(n.y);
        n.x = ox;
        n.y = oy;
    }
    return normalize(n);
}

// ---- reading ----------------------------------------------------------------------------------

namespace {

bool finite(f32 x) { return (math_bits::of(x) & 0x7F800000u) != 0x7F800000u; }

// Skins: joints that are nodes, each skin at most kMokMaxJoints; every skinned primitive's
// stream in the file, drawn only under nodes with a skin, its joints below every such skin's
// count and its weights summing to 255.
bool skins_ok(const MokView& v, const char** why) {
    for (const MokSkin& sk : v.skins) {
        if ((sk.name != kMokNone && sk.name >= v.strings_size) || (sk.skeleton != kMokNone && sk.skeleton >= v.nodes.len)) return fail(why, "a skin's fields"), false;
        if (sk.joint_count == 0 || sk.joint_count > kMokMaxJoints || sk.first_joint > v.skin_joints.len || sk.joint_count > v.skin_joints.len - sk.first_joint)
            return fail(why, "a skin's joints"), false;
        for (u32 j = 0; j < sk.joint_count; ++j)
            if (v.skin_joints[sk.first_joint + j] >= v.nodes.len) return fail(why, "a skin's joint that is not a node"), false;
    }
    for (const MokPrimitive& pr : v.primitives) {
        if (!(pr.flags & kMokHasSkin)) continue;
        if (pr.first_skin_vertex > v.skin_vertices.len || pr.vertex_count > v.skin_vertices.len - pr.first_skin_vertex) return fail(why, "a primitive's skin stream"), false;
        for (u32 i = 0; i < pr.vertex_count; ++i) {
            const MokSkinVertex& sv = v.skin_vertices[pr.first_skin_vertex + i];
            if ((u32)sv.weights[0] + sv.weights[1] + sv.weights[2] + sv.weights[3] != 255) return fail(why, "a skinned vertex's weights do not sum to 255"), false;
        }
    }
    for (const MokNode& nd : v.nodes) {
        if (nd.mesh == kMokNone) continue;
        const MokMesh& m = v.meshes[nd.mesh];
        for (u32 k = 0; k < m.primitive_count; ++k) {
            const MokPrimitive& pr = v.primitives[m.first_primitive + k];
            if (!(pr.flags & kMokHasSkin)) continue;
            if (nd.skin == kMokNone) return fail(why, "a skinned mesh under a node with no skin"), false;
            u32 joints = v.skins[nd.skin].joint_count;
            for (u32 i = 0; i < pr.vertex_count; ++i) {
                const MokSkinVertex& sv = v.skin_vertices[pr.first_skin_vertex + i];
                for (u32 j = 0; j < 4; ++j)
                    if (sv.weights[j] && sv.joints[j] >= joints) return fail(why, "a skinned vertex's joint past its skin's"), false;
            }
        }
    }
    return true;
}

// Clips: tracks in the file, on a node of it or by name, of a known channel and
// interpolation; keys in the file, times finite from 0 and never going back, values finite,
// rotations unit.
bool clips_ok(const MokView& v, const char** why) {
    for (const MokClip& cl : v.clips) {
        if (cl.name >= v.strings_size || !finite(cl.duration) || cl.duration < 0.0f) return fail(why, "a clip's fields"), false;
        if (cl.first_track > v.tracks.len || cl.track_count > v.tracks.len - cl.first_track) return fail(why, "a clip's tracks"), false;
    }
    for (const MokTrack& t : v.tracks) {
        if ((t.node != kMokNone && t.node >= v.nodes.len) || t.node_name >= v.strings_size) return fail(why, "a track's node"), false;
        if (t.channel > (u32)MokChannel::Scale || t.interp > (u32)MokInterp::Linear) return fail(why, "a track's channel or interpolation"), false;
        u32 width = t.channel == (u32)MokChannel::Rotation ? 4 : 3;
        if (t.key_count == 0 || t.first_key > v.key_times.len || t.key_count > v.key_times.len - t.first_key) return fail(why, "a track's key times"), false;
        if (t.first_value > v.key_values.len || (u64)t.key_count * width > v.key_values.len - t.first_value) return fail(why, "a track's key values"), false;
        f32 last = 0.0f;
        for (u32 k = 0; k < t.key_count; ++k) {
            f32 at = v.key_times[t.first_key + k];
            if (!finite(at) || at < last) return fail(why, "a track's key times go back"), false;
            last = at;
        }
        for (u32 k = 0; k < t.key_count * width; ++k)
            if (!finite(v.key_values[t.first_value + k])) return fail(why, "a track's key value is not finite"), false;
        if (width == 4)
            for (u32 k = 0; k < t.key_count; ++k) {
                const f32* q = &v.key_values[t.first_value + k * 4];
                f32 l = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
                if (l < 0.99f || l > 1.01f) return fail(why, "a track's rotation key is not unit"), false;
            }
    }
    return true;
}

} // namespace

bool mok_read(const u8* data, usize size, MokView* out, const char** why) {
    *out = MokView{};
    if (!data || ((usize)data & 15) != 0) return fail(why, "the bytes are not 16-aligned"), false;
    if (size < sizeof(MokHeader)) return fail(why, "too short for a header"), false;
    MokHeader h;
    memcpy(&h, data, sizeof h);
    if (h.magic != kMokMagic) return fail(why, "not a .mok"), false;
    if (h.version != kMokVersion) return fail(why, "a .mok of another version"), false;
    if (h.file_size != size) return fail(why, "its size is not the header's"), false;
    if (h.sections > (u32)MokSection::Count || sizeof(MokHeader) + (usize)h.sections * sizeof(MokSectionEntry) > size)
        return fail(why, "its section table runs past the file"), false;
    const MokSectionEntry* table = (const MokSectionEntry*)(data + sizeof(MokHeader));
    const void* base[(u32)MokSection::Count] = {};
    u64 bytes[(u32)MokSection::Count] = {};
    u32 counts[(u32)MokSection::Count] = {};
    for (u32 i = 0; i < h.sections; ++i) {
        const MokSectionEntry& e = table[i];
        if (e.kind == 0 || e.kind >= (u32)MokSection::Count) return fail(why, "a section of an unknown kind"), false;
        if (base[e.kind]) return fail(why, "a section twice"), false;
        if ((e.offset & 15) != 0 || e.offset > size || e.size > size - e.offset) return fail(why, "a section runs past the file"), false;
        base[e.kind] = data + e.offset;
        bytes[e.kind] = e.size;
        counts[e.kind] = e.count;
    }
    auto items = [&](MokSection s, usize item, const void** p, u32* n) -> bool {
        u32 k = (u32)s;
        *p = base[k];
        *n = base[k] ? counts[k] : 0;
        return (u64)*n * item == (base[k] ? bytes[k] : 0);
    };
    const void* p;
    u32 n;
    MokView v;
    v.strings = (const char*)base[(u32)MokSection::Strings];
    v.strings_size = (u32)bytes[(u32)MokSection::Strings];
    if (v.strings_size && v.strings[v.strings_size - 1] != 0) return fail(why, "the strings do not end"), false;
    if (!items(MokSection::Meshes, sizeof(MokMesh), &p, &n)) return fail(why, "the meshes' size"), false;
    v.meshes = Span<const MokMesh>((const MokMesh*)p, n);
    if (!items(MokSection::Primitives, sizeof(MokPrimitive), &p, &n)) return fail(why, "the primitives' size"), false;
    v.primitives = Span<const MokPrimitive>((const MokPrimitive*)p, n);
    if (!items(MokSection::Vertices, sizeof(MokVertex), &p, &n)) return fail(why, "the vertices' size"), false;
    v.vertices = Span<const MokVertex>((const MokVertex*)p, n);
    v.indices = (const u8*)base[(u32)MokSection::Indices];
    v.indices_size = bytes[(u32)MokSection::Indices];
    if (!items(MokSection::Materials, sizeof(MokMaterial), &p, &n)) return fail(why, "the materials' size"), false;
    v.materials = Span<const MokMaterial>((const MokMaterial*)p, n);
    if (!items(MokSection::Nodes, sizeof(MokNode), &p, &n)) return fail(why, "the nodes' size"), false;
    v.nodes = Span<const MokNode>((const MokNode*)p, n);
    if (!items(MokSection::Roots, sizeof(u32), &p, &n)) return fail(why, "the roots' size"), false;
    v.roots = Span<const u32>((const u32*)p, n);

    if (!items(MokSection::Colliders, sizeof(MokCollider), &p, &n)) return fail(why, "the colliders' size"), false;
    v.colliders = Span<const MokCollider>((const MokCollider*)p, n);
    if (!items(MokSection::ColliderPoints, sizeof(point3), &p, &n)) return fail(why, "the collider points' size"), false;
    v.collider_points = Span<const point3>((const point3*)p, n);
    if (!items(MokSection::ColliderPlanes, sizeof(plane3), &p, &n)) return fail(why, "the collider planes' size"), false;
    v.collider_planes = Span<const plane3>((const plane3*)p, n);
    v.collider_edges = (const u8*)base[(u32)MokSection::ColliderEdges];
    u64 edge_bytes = bytes[(u32)MokSection::ColliderEdges];
    v.collider_edges_size = edge_bytes;
    if (!items(MokSection::ColliderIndices, sizeof(u32), &p, &n)) return fail(why, "the collider indices' size"), false;
    v.collider_indices = Span<const u32>((const u32*)p, n);
    if (!items(MokSection::Skins, sizeof(MokSkin), &p, &n)) return fail(why, "the skins' size"), false;
    v.skins = Span<const MokSkin>((const MokSkin*)p, n);
    if (!items(MokSection::SkinJoints, sizeof(u32), &p, &n)) return fail(why, "the skin joints' size"), false;
    v.skin_joints = Span<const u32>((const u32*)p, n);
    if (!items(MokSection::InverseBinds, sizeof(affine3), &p, &n)) return fail(why, "the inverse binds' size"), false;
    v.inverse_binds = Span<const affine3>((const affine3*)p, n);
    if (!items(MokSection::SkinVertices, sizeof(MokSkinVertex), &p, &n)) return fail(why, "the skin vertices' size"), false;
    v.skin_vertices = Span<const MokSkinVertex>((const MokSkinVertex*)p, n);
    if (!items(MokSection::Clips, sizeof(MokClip), &p, &n)) return fail(why, "the clips' size"), false;
    v.clips = Span<const MokClip>((const MokClip*)p, n);
    if (!items(MokSection::Tracks, sizeof(MokTrack), &p, &n)) return fail(why, "the tracks' size"), false;
    v.tracks = Span<const MokTrack>((const MokTrack*)p, n);
    if (!items(MokSection::KeyTimes, sizeof(f32), &p, &n)) return fail(why, "the key times' size"), false;
    v.key_times = Span<const f32>((const f32*)p, n);
    if (!items(MokSection::KeyValues, sizeof(f32), &p, &n)) return fail(why, "the key values' size"), false;
    v.key_values = Span<const f32>((const f32*)p, n);
    if (v.skin_joints.len != v.inverse_binds.len) return fail(why, "a skin joint without its inverse bind"), false;

    auto str_ok = [&](u32 at) { return at == kMokNone || at < v.strings_size; };
    auto tex_ok = [&](const MokTexture& t) { return str_ok(t.path) && t.uv_set < 2 && t.min_filter < 3 && t.wrap_s < 3 && t.wrap_t < 3; };
    for (const MokMaterial& m : v.materials) {
        if (!str_ok(m.name) || m.alpha_mode > (u32)MokAlpha::Blend) return fail(why, "a material's fields"), false;
        if (!tex_ok(m.base_color_tex) || !tex_ok(m.metal_rough_tex) || !tex_ok(m.normal_tex) || !tex_ok(m.occlusion_tex) || !tex_ok(m.emissive_tex))
            return fail(why, "a material's texture"), false;
    }
    for (const MokMesh& m : v.meshes)
        if (!str_ok(m.name) || m.first_primitive > v.primitives.len || m.primitive_count > v.primitives.len - m.first_primitive)
            return fail(why, "a mesh's primitives"), false;
    for (const MokPrimitive& pr : v.primitives) {
        if (pr.material != kMokNone && pr.material >= v.materials.len) return fail(why, "a primitive's material"), false;
        if (pr.first_vertex > v.vertices.len || pr.vertex_count > v.vertices.len - pr.first_vertex) return fail(why, "a primitive's vertices"), false;
        if (pr.index_width != 2 && pr.index_width != 4) return fail(why, "a primitive's index width"), false;
        if (pr.index_count % 3 || (pr.index_offset & (pr.index_width - 1)) || pr.index_offset > v.indices_size ||
            (u64)pr.index_count * pr.index_width > v.indices_size - pr.index_offset)
            return fail(why, "a primitive's indices"), false;
        for (u32 i = 0; i < pr.index_count; ++i) {
            u32 ix;
            if (pr.index_width == 2) { u16 s; memcpy(&s, v.indices + pr.index_offset + (u64)i * 2, 2); ix = s; }
            else memcpy(&ix, v.indices + pr.index_offset + (u64)i * 4, 4);
            if (ix >= pr.vertex_count) return fail(why, "an index past its primitive's vertices"), false;
        }
    }
    for (const MokNode& nd : v.nodes) {
        if (!str_ok(nd.name) || !str_ok(nd.extras)) return fail(why, "a node's strings"), false;
        if (nd.mesh != kMokNone && nd.mesh >= v.meshes.len) return fail(why, "a node's mesh"), false;
        if (nd.parent != kMokNone && nd.parent >= v.nodes.len) return fail(why, "a node's parent"), false;
        if (nd.skin != kMokNone && nd.skin >= v.skins.len) return fail(why, "a node's skin"), false;
    }
    // Acyclic: every chain of parents ends within the node count.
    for (u32 i = 0; i < v.nodes.len; ++i) {
        u32 at = i, steps = 0;
        while (v.nodes[at].parent != kMokNone) {
            at = v.nodes[at].parent;
            if (++steps > v.nodes.len) return fail(why, "the nodes' parents make a cycle"), false;
        }
    }
    for (u32 r : v.roots)
        if (r >= v.nodes.len || v.nodes[r].parent != kMokNone) return fail(why, "a root that is not a root node"), false;
    for (const MokCollider& cl : v.colliders) {
        if (!str_ok(cl.name) || (cl.node != kMokNone && cl.node >= v.nodes.len) || cl.shape > (u32)MokColliderShape::Capsule) return fail(why, "a collider's fields"), false;
        if (cl.first_point > v.collider_points.len || cl.point_count > v.collider_points.len - cl.first_point) return fail(why, "a collider's points"), false;
        if (cl.first_plane > v.collider_planes.len || cl.plane_count > v.collider_planes.len - cl.first_plane) return fail(why, "a collider's planes"), false;
        if ((u64)cl.first_edge * 2 > edge_bytes || (u64)cl.edge_count * 2 > edge_bytes - (u64)cl.first_edge * 2) return fail(why, "a collider's edges"), false;
        if (cl.first_index > v.collider_indices.len || cl.index_count > v.collider_indices.len - cl.first_index) return fail(why, "a collider's indices"), false;
        if (cl.shape == (u32)MokColliderShape::Hull) {
            if (cl.point_count < 4 || cl.point_count > k_hull3_max_points || cl.plane_count < 4 || cl.plane_count > k_hull3_max_planes || cl.edge_count > k_hull3_max_edges)
                return fail(why, "a hull collider's counts"), false;
            for (u32 i = 0; i < cl.edge_count * 2; ++i)
                if (v.collider_edges[(usize)cl.first_edge * 2 + i] >= cl.point_count) return fail(why, "a hull collider's edge names no corner of it"), false;
        }
        if (cl.shape == (u32)MokColliderShape::Mesh) {
            if (cl.index_count % 3) return fail(why, "a mesh collider's indices are not triangles"), false;
            for (u32 i = 0; i < cl.index_count; ++i)
                if (v.collider_indices[cl.first_index + i] >= cl.point_count) return fail(why, "a mesh collider's index past its points"), false;
        }
    }
    if (!skins_ok(v, why) || !clips_ok(v, why)) return false;
    *out = v;
    return true;
}

// ---- writing ----------------------------------------------------------------------------------

void MokWriter::init(Allocator* a) {
    strings.alloc = a; meshes.alloc = a; primitives.alloc = a; vertices.alloc = a;
    indices.alloc = a; materials.alloc = a; nodes.alloc = a; roots.alloc = a;
    colliders.alloc = a; collider_points.alloc = a; collider_planes.alloc = a; collider_edges.alloc = a; collider_indices.alloc = a;
    skins.alloc = a; skin_joints.alloc = a; inverse_binds.alloc = a; skin_vertices.alloc = a;
    clips.alloc = a; tracks.alloc = a; key_times.alloc = a; key_values.alloc = a;
}

void MokWriter::free() {
    strings.free(); meshes.free(); primitives.free(); vertices.free();
    indices.free(); materials.free(); nodes.free(); roots.free();
    colliders.free(); collider_points.free(); collider_planes.free(); collider_edges.free(); collider_indices.free();
    skins.free(); skin_joints.free(); inverse_binds.free(); skin_vertices.free();
    clips.free(); tracks.free(); key_times.free(); key_values.free();
}

u32 MokWriter::add_string(const char* s) {
    if (!s) return kMokNone;
    u32 at = strings.len;
    usize n = strlen(s) + 1;
    memcpy(strings.push_n((u32)n), s, n);
    return at;
}

void MokWriter::write(Array<u8>& out) const {
    struct Part { MokSection kind; u32 count; const void* data; u64 size; };
    const Part parts[] = {
        {MokSection::Strings, strings.len, strings.data, strings.len},
        {MokSection::Meshes, meshes.len, meshes.data, (u64)meshes.len * sizeof(MokMesh)},
        {MokSection::Primitives, primitives.len, primitives.data, (u64)primitives.len * sizeof(MokPrimitive)},
        {MokSection::Vertices, vertices.len, vertices.data, (u64)vertices.len * sizeof(MokVertex)},
        {MokSection::Indices, indices.len, indices.data, indices.len},
        {MokSection::Materials, materials.len, materials.data, (u64)materials.len * sizeof(MokMaterial)},
        {MokSection::Nodes, nodes.len, nodes.data, (u64)nodes.len * sizeof(MokNode)},
        {MokSection::Roots, roots.len, roots.data, (u64)roots.len * sizeof(u32)},
        {MokSection::Colliders, colliders.len, colliders.data, (u64)colliders.len * sizeof(MokCollider)},
        {MokSection::ColliderPoints, collider_points.len, collider_points.data, (u64)collider_points.len * sizeof(point3)},
        {MokSection::ColliderPlanes, collider_planes.len, collider_planes.data, (u64)collider_planes.len * sizeof(plane3)},
        {MokSection::ColliderEdges, collider_edges.len, collider_edges.data, collider_edges.len},
        {MokSection::ColliderIndices, collider_indices.len, collider_indices.data, (u64)collider_indices.len * sizeof(u32)},
        // Version 3's: written only when there are any, so a model with no skin and no clip
        // has the sections it had.
        {MokSection::Skins, skins.len, skins.data, (u64)skins.len * sizeof(MokSkin)},
        {MokSection::SkinJoints, skin_joints.len, skin_joints.data, (u64)skin_joints.len * sizeof(u32)},
        {MokSection::InverseBinds, inverse_binds.len, inverse_binds.data, (u64)inverse_binds.len * sizeof(affine3)},
        {MokSection::SkinVertices, skin_vertices.len, skin_vertices.data, (u64)skin_vertices.len * sizeof(MokSkinVertex)},
        {MokSection::Clips, clips.len, clips.data, (u64)clips.len * sizeof(MokClip)},
        {MokSection::Tracks, tracks.len, tracks.data, (u64)tracks.len * sizeof(MokTrack)},
        {MokSection::KeyTimes, key_times.len, key_times.data, (u64)key_times.len * sizeof(f32)},
        {MokSection::KeyValues, key_values.len, key_values.data, (u64)key_values.len * sizeof(f32)},
    };
    constexpr u32 kAlways = 13; // the sections before version 3's
    const u32 all = (u32)(sizeof parts / sizeof parts[0]);
    Part kept[all];
    u32 n = 0;
    for (u32 i = 0; i < all; ++i)
        if (i < kAlways || parts[i].count) kept[n++] = parts[i];
    usize start = out.len;
    usize at = align16(sizeof(MokHeader) + n * sizeof(MokSectionEntry));
    MokSectionEntry table[all];
    for (u32 i = 0; i < n; ++i) {
        table[i] = MokSectionEntry{(u32)kept[i].kind, kept[i].count, (u64)at, kept[i].size, 0};
        at = align16(at + (usize)kept[i].size);
    }
    MokHeader h{kMokMagic, kMokVersion, n, 0, (u64)at, {0, 0}};
    u8* dst = out.push_n((u32)at);
    memset(dst, 0, at);
    memcpy(dst, &h, sizeof h);
    memcpy(dst + sizeof h, table, n * sizeof(MokSectionEntry));
    for (u32 i = 0; i < n; ++i)
        if (kept[i].size) memcpy(dst + table[i].offset, kept[i].data, (usize)kept[i].size);
    (void)start;
}

} // namespace kv
