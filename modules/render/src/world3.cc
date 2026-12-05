// The 3D render world (korvid/render/world3.h): the 3D path's linked half.
#include "korvid/render/world3.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include <string.h>

namespace kv {

namespace {

constexpr u32 kNone = 0xFFFFFFFFu;

void mark(Array<u64>& bits, u32 i) {
    u32 word = i / 64;
    if (word >= bits.len) bits.resize_fill(word + 1, 0);
    bits[word] |= 1ull << (i % 64);
}

// A run of n from the free runs (first fit), or past the end of an array of `len`.
u32 take_range(Array<Range3>& free, u32 n, u32* len) {
    for (u32 i = 0; i < free.len; ++i) {
        Range3& r = free[i];
        if (r.count < n) continue;
        u32 at = r.first;
        r.first += n;
        r.count -= n;
        if (r.count == 0) { free[i] = free[free.len - 1]; free.pop(); }
        return at;
    }
    u32 at = *len;
    *len += n;
    return at;
}

void dirty_range(u32* a, u32* b, u32 first, u32 count) {
    if (*a == *b) { *a = first; *b = first + count; return; }
    if (first < *a) *a = first;
    if (first + count > *b) *b = first + count;
}

void write_placement(f32 pos[4], f32 rot[4], f32 scale[4], const Placement3& p) {
    pos[0] = p.position.x; pos[1] = p.position.y; pos[2] = p.position.z; pos[3] = 0.0f;
    rot[0] = p.rotation.x; rot[1] = p.rotation.y; rot[2] = p.rotation.z; rot[3] = p.rotation.w;
    scale[0] = p.scale.x; scale[1] = p.scale.y; scale[2] = p.scale.z; scale[3] = 0.0f;
}

void count_out(RenderWorld3& w, u32 group) {
    Group3& g = w.groups[group];
    if (g.live && --g.live == 0) w.draws_dirty = true;
    if (g.pipeline == kR3PipeBlend) w.blended_dirty = true;
}

void count_in(RenderWorld3& w, u32 group) {
    Group3& g = w.groups[group];
    if (g.live++ == 0) w.draws_dirty = true;
    if (g.pipeline == kR3PipeBlend) w.blended_dirty = true;
}

// A group's key: its mesh slot, whether it takes decals (3D slice 5), its material row.
u64 group_key(u32 mesh, u32 material, bool no_decals) { return ((u64)mesh << 32) | (no_decals ? 0x80000000ull : 0ull) | material; }

// The group of a mesh slot and a material row, taking decals or not: found, or made. A mesh that
// is gone (kNone) still has a group, which draws nothing.
u32 group_for(RenderWorld3& w, u32 mesh, u32 material, bool no_decals) {
    u64 key = group_key(mesh, material, no_decals);
    if (u32* g = w.group_of.find(key)) return *g;
    Group3 g;
    g.mesh = mesh;
    g.material = material;
    g.no_decals = no_decals;
    g.pipeline = rw3_pipeline_of(w.materials.items[material].desc, w.meshes.is_alive(mesh) ? w.meshes.items[mesh].format : 0);
    u32 id = w.groups.len;
    w.groups.push(g);
    w.group_of.set(key, id);
    w.groups_dirty = true;
    return id;
}

// An instance moved to another group (its material or mesh changed, or went away).
void regroup(RenderWorld3& w, u32 slot, u32 group) {
    RenderInstance3& in = w.instances.items[slot];
    if (in.group == group) return;
    count_out(w, in.group);
    count_in(w, group);
    in.group = group;
    in.gpu.group = group;
    mark(w.instance_dirty, slot);
}

Material3Record record_of(RenderWorld3& w, const Material3Desc& d) {
    Material3Record m;
    m.desc = d;
    m.desc.name = "";
    m.name = name_intern(d.name && *d.name ? d.name : "material3");
    if (d.alpha_mode == AlphaMode3::Blend && !w.blend_supported) { // this backend does not blend yet
        m.desc.alpha_mode = AlphaMode3::Mask;
        m.desc.alpha_cutoff = 0.5f;
        if (w.blend_mask_told < 8) {
            ++w.blend_mask_told;
            KV_INFO("render3", "material '%s' blends: this renderer draws it as a mask at 0.5", name_str(m.name));
        }
    }
    return m;
}

} // namespace

u32 rw3_pipeline_of(const Material3Desc& m, u32 format) {
    if (m.alpha_mode == AlphaMode3::Blend) return kR3PipeBlend;
    return (m.alpha_mode == AlphaMode3::Mask ? 2u : 0u) + (m.double_sided ? 1u : 0u) + (format ? 4u : 0u);
}

u32 rw3_sampler_of(const TextureMap3& m) {
    u32 mag = m.mag == Filter3::Nearest ? 0u : 1u;
    u32 min = (u32)m.min < 3 ? (u32)m.min : 2u;
    u32 ws = (u32)m.wrap_s < 3 ? (u32)m.wrap_s : 0u, wt = (u32)m.wrap_t < 3 ? (u32)m.wrap_t : 0u;
    return ((mag * 3 + min) * 3 + ws) * 3 + wt;
}

void rw3_material_maps(const Material3Desc& m, Handle out[kR3Maps]) {
    out[0] = m.base_color_map.texture;
    out[1] = m.metal_rough_map.texture;
    out[2] = m.normal_map.texture;
    out[3] = m.occlusion_map.texture;
    out[4] = m.emissive_map.texture;
}

bool rw3_init(RenderWorld3& w, Allocator* general) {
    w.instance_of_entity.init(general);
    w.light_of_entity.init(general);
    w.group_of.init(general);
    w.vertices.alloc = w.indices.alloc = w.qvertices.alloc = general;
    w.qskin.alloc = w.palette.alloc = w.palettes.alloc = w.skin_slots.alloc = general;
    w.free_vertices.alloc = w.free_indices.alloc = w.retiring_vertices.alloc = w.retiring_indices.alloc = general;
    w.free_qvertices.alloc = w.retiring_qvertices.alloc = general;
    w.groups.alloc = w.draw_order.alloc = general;
    w.debug_lines.alloc = general;
    w.blended.alloc = w.particles.alloc = w.particle_runs.alloc = w.particle_items.alloc = w.decals.alloc = general;
    w.instance_dirty.alloc = w.material_dirty.alloc = w.mesh_dirty.alloc = general;
    if (!w.meshes.init(kR3MaxMeshes, general->tag) || !w.materials.init(kR3MaxMaterials, general->tag) ||
        !w.instances.init(kR3MaxInstances, general->tag) || !w.lights.init(kR3MaxLights, general->tag))
        return false;
    Material3Desc d;
    d.name = "default3";
    rw3_material_create(w, d); // row 0
    return true;
}

void rw3_free(RenderWorld3& w) {
    w.meshes.free();
    w.materials.free();
    w.instances.free();
    w.instance_of_entity.free();
    w.lights.free();
    w.light_of_entity.free();
    w.group_of.free();
    w.vertices.free(); w.indices.free(); w.qvertices.free();
    w.qskin.free(); w.palette.free(); w.palettes.free(); w.skin_slots.free();
    w.free_vertices.free(); w.free_indices.free(); w.retiring_vertices.free(); w.retiring_indices.free();
    w.free_qvertices.free(); w.retiring_qvertices.free();
    w.groups.free(); w.draw_order.free();
    w.debug_lines.free();
    w.blended.free(); w.particles.free(); w.particle_runs.free(); w.particle_items.free(); w.decals.free();
    w.instance_dirty.free(); w.material_dirty.free(); w.mesh_dirty.free();
}

// ---- meshes -------------------------------------------------------------------------------

Handle rw3_mesh_create(RenderWorld3& w, const MeshDesc& desc) {
    const char* name = desc.name && *desc.name ? desc.name : "mesh3";
    bool q = desc.qvertices.len > 0;
    if (q && desc.vertices.len) { KV_ERROR("render3", "mesh '%s': both float and quantized vertices", name); return Handle{}; }
    if (desc.skin.len && desc.skin.len != desc.qvertices.len) { KV_ERROR("render3", "mesh '%s': a skin stream of %u for %u quantized vertices", name, (u32)desc.skin.len, (u32)desc.qvertices.len); return Handle{}; }
    u32 nv = q ? (u32)desc.qvertices.len : (u32)desc.vertices.len;
    u32 ni = desc.indices16.len ? (u32)desc.indices16.len : desc.indices32.len ? (u32)desc.indices32.len : nv;
    if (nv == 0 || ni == 0 || ni % 3 != 0 || (desc.indices16.len && desc.indices32.len)) {
        KV_ERROR("render3", "mesh '%s': %u vertices and %u indices make no triangles", name, nv, ni);
        return Handle{};
    }
    for (u32 i = 0; i < ni; ++i) {
        u32 v = desc.indices16.len ? desc.indices16[i] : desc.indices32.len ? desc.indices32[i] : i;
        if (v >= nv) { KV_ERROR("render3", "mesh '%s': index %u is %u, past its %u vertices", name, i, v, nv); return Handle{}; }
    }
    Mesh3Record m;
    m.name = name_intern(name);
    m.vertex_count = nv;
    m.index_count = ni;
    u32 ilen = w.indices.len;
    m.format = q ? 1u : 0u;
    if (q) {
        u32 vlen = w.qvertices.len;
        m.first_vertex = take_range(w.free_qvertices, nv, &vlen);
        if (vlen > w.qvertices.len) w.qvertices.resize_fill(vlen, Vertex3Q{});
        if (vlen > w.qskin.len) w.qskin.resize_fill(vlen, SkinVertex3{});
        memcpy(&w.qvertices[m.first_vertex], desc.qvertices.data, sizeof(Vertex3Q) * nv);
        m.skinned = desc.skin.len > 0;
        if (m.skinned) {
            memcpy(&w.qskin[m.first_vertex], desc.skin.data, sizeof(SkinVertex3) * nv);
            dirty_range(&w.qskin_dirty_a, &w.qskin_dirty_b, m.first_vertex, nv);
            ++w.skinned_meshes;
        }
        dirty_range(&w.qvertices_dirty_a, &w.qvertices_dirty_b, m.first_vertex, nv);
        for (u32 k = 0; k < 3; ++k) { m.qmin[k] = desc.qmin[k]; m.qmax[k] = desc.qmax[k]; }
    } else {
        u32 vlen = w.vertices.len;
        m.first_vertex = take_range(w.free_vertices, nv, &vlen);
        if (vlen > w.vertices.len) w.vertices.resize_fill(vlen, Vertex3{});
        memcpy(&w.vertices[m.first_vertex], desc.vertices.data, sizeof(Vertex3) * nv);
        dirty_range(&w.vertices_dirty_a, &w.vertices_dirty_b, m.first_vertex, nv);
    }
    m.first_index = take_range(w.free_indices, ni, &ilen);
    if (ilen > w.indices.len) w.indices.resize_fill(ilen, 0u);
    for (u32 i = 0; i < ni; ++i)
        w.indices[m.first_index + i] = desc.indices16.len ? desc.indices16[i] : desc.indices32.len ? desc.indices32[i] : i;
    dirty_range(&w.indices_dirty_a, &w.indices_dirty_b, m.first_index, ni);

    aabb3 box = aabb3_empty();
    if (q) {
        // The box the positions are fractions of; the vertices' own extent within it.
        vec3 lo{m.qmin[0], m.qmin[1], m.qmin[2]}, size = vec3{m.qmax[0], m.qmax[1], m.qmax[2]} - lo;
        for (const Vertex3Q& v : desc.qvertices)
            box = aabb3_grow(box, as_point(lo + vec3{v.pos[0] / 65535.0f * size.x, v.pos[1] / 65535.0f * size.y, v.pos[2] / 65535.0f * size.z}));
    } else {
        for (const Vertex3& v : desc.vertices) box = aabb3_grow(box, point3{v.position[0], v.position[1], v.position[2]});
    }
    m.box = box;
    m.sphere = sphere3_of(box);
    // A pose may reach past the cooked box (an arm raised): a skinned mesh is culled by a
    // sphere twice the size. The cook growing the bounds by the clips is 3D slice 4's to come.
    if (m.skinned) m.sphere.radius *= 2.0f;

    Handle h = w.meshes.create(m);
    if (h.is_null()) { KV_ERROR("render3", "mesh '%s': the mesh table is full (%u)", name, kR3MaxMeshes); return h; }
    mark(w.mesh_dirty, h.index());
    ++w.version;
    return h;
}

void rw3_mesh_destroy(RenderWorld3& w, Handle mesh) {
    Mesh3Record* m = w.meshes.get(mesh);
    if (!m) return;
    (m->format ? w.retiring_qvertices : w.retiring_vertices).push(Range3{m->first_vertex, m->vertex_count, w.frame});
    if (m->skinned) --w.skinned_meshes;
    w.retiring_indices.push(Range3{m->first_index, m->index_count, w.frame});
    u32 slot = mesh.index();
    // Its groups stop drawing, and a mesh made later in the slot gets groups of its own.
    for (u32 g = 0; g < w.groups.len; ++g) {
        if (w.groups[g].mesh != slot) continue;
        w.group_of.remove(group_key(slot, w.groups[g].material, w.groups[g].no_decals));
        w.groups[g].mesh = kNone;
        w.groups_dirty = w.draws_dirty = true;
    }
    w.meshes.destroy(mesh);
    mark(w.mesh_dirty, slot);
    ++w.version;
}

// ---- materials ----------------------------------------------------------------------------

Handle rw3_material_create(RenderWorld3& w, const Material3Desc& desc) {
    Handle h = w.materials.create(record_of(w, desc));
    if (h.is_null()) { KV_ERROR("render3", "material '%s': the material table is full (%u)", desc.name ? desc.name : "", kR3MaxMaterials); return h; }
    mark(w.material_dirty, h.index());
    ++w.version;
    return h;
}

bool rw3_material_set(RenderWorld3& w, Handle material, const Material3Desc& desc) {
    Material3Record* m = w.materials.get(material);
    if (!m) return false;
    u32 before = rw3_pipeline_of(m->desc);
    *m = record_of(w, desc);
    u32 row = material.index();
    mark(w.material_dirty, row);
    ++w.version;
    u32 after = rw3_pipeline_of(m->desc);
    if (after != before) {
        for (Group3& g : w.groups)
            if (g.material == row) g.pipeline = rw3_pipeline_of(m->desc, w.meshes.is_alive(g.mesh) ? w.meshes.items[g.mesh].format : 0);
        w.groups_dirty = w.draws_dirty = true;
        if (before == kR3PipeBlend || after == kR3PipeBlend) w.blended_dirty = true;
    }
    return true;
}

void rw3_material_destroy(RenderWorld3& w, Handle material) {
    if (!w.materials.valid(material) || material.index() == 0) return;
    u32 row = material.index();
    // Its instances fall back to the default: a rare path, which visits them.
    for (u32 i = 0; i < w.instances.len; ++i) {
        if (!w.instances.is_alive(i)) continue;
        RenderInstance3& in = w.instances.items[i];
        if (in.gpu.material != row) continue;
        in.gpu.material = 0;
        regroup(w, i, group_for(w, w.groups[in.group].mesh, 0, w.groups[in.group].no_decals));
    }
    w.materials.destroy(material);
    mark(w.material_dirty, row);
    ++w.version;
}

u32 rw3_material_row_of(const RenderWorld3& w, Handle material) {
    return !material.is_null() && w.materials.valid(material) ? material.index() : 0;
}

u32 rw3_mesh_slot_of(const RenderWorld3& w, Handle mesh) {
    return !mesh.is_null() && w.meshes.valid(mesh) ? mesh.index() : kNone;
}

// ---- instances ----------------------------------------------------------------------------

void rw3_apply(RenderWorld3& w, Span<const Mesh3Delta> deltas) {
    for (const Mesh3Delta& d : deltas) {
        ++w.deltas_applied;
        switch (d.kind) {
        case Mesh3DeltaKind::Tick:
            // Rows keep their stamps: a row's current placement becomes its previous the
            // first time it is set in a later tick. Nothing is visited.
            ++w.tick;
            if (w.sets_this_tick) ++w.version; // last tick's rows stop interpolating
            w.sets_this_tick = 0;
            break;
        case Mesh3DeltaKind::Set: {
            const RenderMesh3State& st = d.state;
            u32 material = rw3_material_row_of(w, st.material);
            u32 group = group_for(w, rw3_mesh_slot_of(w, st.mesh), material, !st.decals);
            u32 slot;
            RenderInstance3* in;
            if (u32* found = w.instance_of_entity.find(d.entity)) {
                slot = *found;
                in = &w.instances.items[slot];
                if (in->gpu.stamp != w.tick) { // the first Set this tick: where it is now is where it was
                    memcpy(in->gpu.prev_pos, in->gpu.cur_pos, sizeof(f32) * 12);
                    in->gpu.stamp = w.tick;
                }
                if (st.snap) write_placement(in->gpu.prev_pos, in->gpu.prev_rot, in->gpu.prev_scale, st.placement);
                regroup(w, slot, group);
            } else {
                RenderInstance3 fresh;
                fresh.entity = d.entity;
                fresh.group = group;
                Handle h = w.instances.create(fresh);
                if (h.is_null()) { KV_ERROR("render3", "the 3D world is full (%u instances)", kR3MaxInstances); break; }
                slot = h.index();
                in = &w.instances.items[slot];
                w.instance_of_entity.set(d.entity, slot);
                count_in(w, group);
                write_placement(in->gpu.prev_pos, in->gpu.prev_rot, in->gpu.prev_scale, st.placement); // born here
                in->gpu.stamp = w.tick;
            }
            write_placement(in->gpu.cur_pos, in->gpu.cur_rot, in->gpu.cur_scale, st.placement);
            in->gpu.material  = material;
            in->gpu.group     = group;
            in->gpu.flags     = kR3Alive;
            in->gpu.palette   = 0;
            in->gpu.view_mask = st.view_mask;
            in->gpu.sort_bias = st.sort_bias;
            if (st.facing != Billboard3Facing::None) {
                w.has_billboards = true;
                in->gpu.flags |= kR3Billboard | (st.facing == Billboard3Facing::Camera ? kR3FaceCamera : st.facing == Billboard3Facing::Axis ? kR3FaceAxis : 0u);
                for (u32 k = 0; k < 4; ++k) in->billboard.uv[k] = st.uv[k];
                in->billboard.tint[0] = st.tint.r; in->billboard.tint[1] = st.tint.g; in->billboard.tint[2] = st.tint.b; in->billboard.tint[3] = st.tint.a;
                in->billboard.pivot[0] = st.pivot[0]; in->billboard.pivot[1] = st.pivot[1];
            }
            if (!st.skin_owner.is_null() && in->skin_owner.is_null()) w.skin_slots.push(slot);
            in->skin_owner = st.skin_owner;
            in->skin_node  = st.skin_node;
            mark(w.instance_dirty, slot);
            ++w.sets_this_tick;
            ++w.version;
            break;
        }
        case Mesh3DeltaKind::Remove: {
            u32* found = w.instance_of_entity.find(d.entity);
            if (!found) break;
            u32 slot = *found;
            count_out(w, w.instances.items[slot].group);
            w.instances.items[slot].skin_owner = Handle{}; // its skin slot goes stale
            w.instances.destroy(w.instances.handle_at(slot));
            w.instance_of_entity.remove(d.entity);
            mark(w.instance_dirty, slot);
            ++w.version;
            break;
        }
        }
    }
}

// ---- the frame ----------------------------------------------------------------------------

namespace {

void retire(Array<Range3>& retiring, Array<Range3>& free, u64 frame, u32 in_flight) {
    for (u32 i = 0; i < retiring.len;) {
        if (frame > retiring[i].freed_at + in_flight) {
            free.push(retiring[i]);
            retiring[i] = retiring[retiring.len - 1];
            retiring.pop();
        } else {
            ++i;
        }
    }
}

bool draw_before(const RenderWorld3& w, u32 a, u32 b) {
    const Group3& x = w.groups[a];
    const Group3& y = w.groups[b];
    if (x.pipeline != y.pipeline) return x.pipeline < y.pipeline;
    if (x.no_decals != y.no_decals) return !x.no_decals; // those that take decals first
    if (x.material != y.material) return x.material < y.material;
    if (x.mesh != y.mesh) return x.mesh < y.mesh;
    return a < b;
}

} // namespace

void rw3_build_draws(RenderWorld3& w) {
    w.draw_order.clear();
    for (u32 g = 0; g < w.groups.len; ++g)
        if (w.groups[g].live && w.groups[g].mesh != kNone && w.groups[g].pipeline != kR3PipeBlend) w.draw_order.push(g);
    // Insertion sort: the list is short, and made again only when a group empties or fills.
    for (u32 i = 1; i < w.draw_order.len; ++i)
        for (u32 j = i; j > 0 && draw_before(w, w.draw_order[j], w.draw_order[j - 1]); --j) {
            u32 t = w.draw_order[j]; w.draw_order[j] = w.draw_order[j - 1]; w.draw_order[j - 1] = t;
        }
    for (u32 p = 0; p < kR3Pipelines; ++p) w.pipeline_first[p] = w.pipeline_count[p] = w.pipeline_decals[p] = 0;
    for (u32 i = 0; i < w.draw_order.len; ++i) {
        const Group3& g = w.groups[w.draw_order[i]];
        u32 p = g.pipeline;
        if (!w.pipeline_count[p]) w.pipeline_first[p] = i;
        ++w.pipeline_count[p];
        if (!g.no_decals) ++w.pipeline_decals[p];
    }
    w.draws_dirty = false;
}

// ---- lights -------------------------------------------------------------------------------
void rw3_apply_lights(RenderWorld3& w, Span<const Light3Delta> deltas) {
    for (const Light3Delta& d : deltas) {
        ++w.deltas_applied;
        switch (d.kind) {
        case Light3DeltaKind::Tick:
            ++w.light_tick;
            ++w.version; // last tick's lights stop interpolating
            break;
        case Light3DeltaKind::Set: {
            RenderLight3* l;
            if (u32* found = w.light_of_entity.find(d.entity)) {
                l = &w.lights.items[*found];
                if (l->stamp != w.light_tick) { l->prev = l->state.position; l->stamp = w.light_tick; }
            } else {
                RenderLight3 fresh;
                fresh.entity = d.entity;
                Handle h = w.lights.create(fresh);
                if (h.is_null()) { KV_ERROR("render3", "the 3D world is full of lights (%u)", kR3MaxLights); break; }
                l = &w.lights.items[h.index()];
                w.light_of_entity.set(d.entity, h.index());
                l->prev = d.state.position; // born here
                l->stamp = w.light_tick;
            }
            l->state = d.state;
            if (d.state.snap) l->prev = d.state.position;
            ++w.version;
            break;
        }
        case Light3DeltaKind::Remove: {
            u32* found = w.light_of_entity.find(d.entity);
            if (!found) break;
            w.lights.destroy(w.lights.handle_at(*found));
            w.light_of_entity.remove(d.entity);
            ++w.version;
            break;
        }
        }
    }
}

u32 rw3_light_table(const RenderWorld3& w, f32 alpha, GpuLight3* out, u32 cap) { return rw3_light_table(w, w.view, alpha, out, cap); }

u32 rw3_light_table(const RenderWorld3& w, const View3& v, f32 alpha, GpuLight3* out, u32 cap) {
    u32 n = 0;
    for (u32 i = 0; i < w.lights.len && n < cap; ++i) {
        if (!w.lights.is_alive(i)) continue;
        const RenderLight3& l = w.lights.items[i];
        if (!(l.state.view_mask & v.view_mask) || !(l.state.candela > 0.0f)) continue;
        f32 t = l.stamp == w.light_tick ? alpha : 1.0f;
        point3 p = lerp(l.prev, l.state.position, t);
        GpuLight3& g = out[n++];
        g.position[0] = p.x; g.position[1] = p.y; g.position[2] = p.z;
        g.position[3] = l.state.range > 0.0f ? l.state.range : 0.0f;
        g.color[0] = l.state.color.r * l.state.candela;
        g.color[1] = l.state.color.g * l.state.candela;
        g.color[2] = l.state.color.b * l.state.candela;
        g.color[3] = 0.0f;
    }
    return n;
}

void rw3_choose_lights(const GpuLight3* lights, u32 n, point3 center, f32 radius, u32 out[kR3LightsEach]) {
    f32 score[kR3LightsEach] = {};
    for (u32 k = 0; k < kR3LightsEach; ++k) out[k] = kR3Culled;
    for (u32 i = 0; i < n; ++i) {
        const GpuLight3& l = lights[i];
        vec3 to{l.position[0] - center.x, l.position[1] - center.y, l.position[2] - center.z};
        f32 d = length(to) - radius;
        d = d > 0.0f ? d : 0.0f;
        if (l.position[3] > 0.0f && d >= l.position[3]) continue;
        f32 dd = d * d > 0.01f ? d * d : 0.01f;
        f32 sc = (l.color[0] * 0.2126f + l.color[1] * 0.7152f + l.color[2] * 0.0722f) / dd;
        if (sc <= score[kR3LightsEach - 1]) continue;
        u32 at = kR3LightsEach - 1;
        while (at > 0 && sc > score[at - 1]) { score[at] = score[at - 1]; out[at] = out[at - 1]; --at; }
        score[at] = sc;
        out[at] = i;
    }
}

void rw3_particle_lights(const RenderWorld3& w, u32 vi, const GpuLight3* lights, u32 n, GpuParticleRun3* runs) {
    if (vi >= kR3MaxViews) return;
    for (u32 i = 0; i < w.particle_runs.len; ++i) {
        GpuParticleRun3& run = runs[i];
        u32 row = w.materials.is_alive(run.material) ? run.material : 0;
        bool lit = row < w.materials.len && w.materials.is_alive(row) && !w.materials.items[row].desc.unlit;
        if (!n || !lit) { for (u32 k = 0; k < kR3LightsEach; ++k) run.lights[vi][k] = kR3Culled; continue; }
        rw3_choose_lights(lights, n, point3{run.center[0], run.center[1], run.center[2]}, run.center[3], run.lights[vi]);
    }
}

void rw3_palette_begin(RenderWorld3& w) {
    // Poses left out last frame: said when their number changes, not once a pose a frame.
    if (w.palette_dropped != w.palette_dropped_said) {
        if (w.palette_dropped) KV_WARN("render3", "the frame's palette is full (%u joint matrices): %u poses drawn as cooked", kR3MaxPalette, w.palette_dropped);
        w.palette_dropped_said = w.palette_dropped;
    }
    w.palette_dropped = 0;
    if (w.palettes.len) ++w.version; // the poses drawn last frame are gone
    w.palette.len = 0;
    w.palettes.len = 0;
}

bool rw3_palette_set(RenderWorld3& w, Handle owner, u32 node, Span<const affine3> joints) {
    if (w.palette.len + joints.len > kR3MaxPalette) { ++w.palette_dropped; return false; } // said at the next frame's begin
    w.palettes.push(Palette3{owner, node, w.palette.len, (u32)joints.len});
    for (const affine3& j : joints) w.palette.push(j);
    ++w.version;
    return true;
}

u32 rw3_palette_rows(const RenderWorld3& w, f32* out, u32 cap) {
    u32 n = w.palette.len < cap ? w.palette.len : cap;
    for (u32 i = 0; i < n; ++i) {
        const affine3& a = w.palette[i];
        f32* o = out + (usize)i * 12;
        o[0] = a.m.x.x; o[1] = a.m.y.x; o[2]  = a.m.z.x; o[3]  = a.t.x;
        o[4] = a.m.x.y; o[5] = a.m.y.y; o[6]  = a.m.z.y; o[7]  = a.t.y;
        o[8] = a.m.x.z; o[9] = a.m.y.z; o[10] = a.m.z.z; o[11] = a.t.z;
    }
    return n;
}

namespace {

// Each skinned instance given its palette's place, or drawn as cooked; a row whose place or
// flag changed is uploaded again. The stale (removed, or no longer skinned) leave the list.
void resolve_skins(RenderWorld3& w) {
    u32 kept = 0;
    for (u32 k = 0; k < w.skin_slots.len; ++k) {
        u32 slot = w.skin_slots[k];
        if (!w.instances.is_alive(slot)) continue;
        RenderInstance3& in = w.instances.items[slot];
        if (in.skin_owner.is_null()) continue;
        bool listed = false; // the slot once only, however often it was pushed
        for (u32 j = 0; j < kept && !listed; ++j) listed = w.skin_slots[j] == slot;
        if (listed) continue;
        w.skin_slots[kept++] = slot;
        const Mesh3Record* mesh = nullptr;
        if (in.group < w.groups.len) mesh = w.meshes.is_alive(w.groups[in.group].mesh) ? &w.meshes.items[w.groups[in.group].mesh] : nullptr;
        const Palette3* p = nullptr;
        for (const Palette3& x : w.palettes)
            if (x.owner == in.skin_owner && x.node == in.skin_node) { p = &x; break; }
        u32 flags = (in.gpu.flags & ~kR3Skinned) | (p && mesh && mesh->skinned ? kR3Skinned : 0u);
        u32 first = p && mesh && mesh->skinned ? p->first : 0u;
        if (flags != in.gpu.flags || first != in.gpu.palette) {
            in.gpu.flags = flags;
            in.gpu.palette = first;
            mark(w.instance_dirty, slot);
        }
    }
    w.skin_slots.len = kept;
}

} // namespace

void rw3_frame(RenderWorld3& w) {
    ++w.frame;
    resolve_skins(w);
    retire(w.retiring_vertices, w.free_vertices, w.frame, w.frames_in_flight);
    retire(w.retiring_indices, w.free_indices, w.frame, w.frames_in_flight);
    retire(w.retiring_qvertices, w.free_qvertices, w.frame, w.frames_in_flight);
    if (w.draws_dirty) rw3_build_draws(w);
    if (w.blended_dirty) rw3_build_blended(w);
}

void rw3_particles(RenderWorld3& w, Span<const ParticleRun3> runs, Span<const Particle3> particles) {
    w.particles.clear();
    w.particle_runs.clear();
    w.particle_items.clear();
    w.soft_runs = 0;
    u32 dropped = 0;
    u32 room = kR3MaxBlended > w.blended.len ? kR3MaxBlended - w.blended.len : 0; // items the blended list holds after the instances
    for (u32 r = 0; r < runs.len && w.particle_runs.len < kR3MaxRuns; ++r) {
        const ParticleRun3& in = runs[r];
        if (in.first > particles.len || in.count > particles.len - in.first) continue;
        u32 n = in.count;
        if (w.particles.len + n > kR3MaxParticles) { dropped += n - (kR3MaxParticles - w.particles.len); n = kR3MaxParticles - w.particles.len; }
        if (!n) continue;
        u32 index = w.particle_runs.len;
        bool group = in.sort == ParticleSort3::Group || in.ribbon; // a ribbon is drawn whole
        if (group && room < 1) { dropped += n; continue; } // the blended list is full: this run is not drawn
        if (!group && room < n) { dropped += n - room; n = room; } // as many of its particles as the list holds
        if (!n) continue;
        room -= group ? 1 : n;
        GpuParticleRun3 g{};
        g.first = w.particles.len;
        g.count = n;
        g.material = rw3_material_row_of(w, in.material);
        g.flags = (in.facing == ParticleFacing3::Velocity ? 1u : 0u) | (group ? 2u : 0u) | (in.facing == ParticleFacing3::Axis ? 4u : 0u) | (in.ribbon ? 8u : 0u) |
                  (in.facing == ParticleFacing3::Fixed ? 16u : 0u);
        g.cols = in.cols ? in.cols : 1;
        g.rows = in.rows ? in.rows : 1;
        g.view_mask = in.view_mask;
        g.stretch = in.stretch;
        g.center[0] = in.center[0]; g.center[1] = in.center[1]; g.center[2] = in.center[2]; g.center[3] = in.radius;
        {
            vec3 a{in.axis[0], in.axis[1], in.axis[2]};
            f32 al = length(a);
            a = al > 1e-6f ? a * (1.0f / al) : vec3{0.0f, 1.0f, 0.0f};
            g.axis[0] = a.x; g.axis[1] = a.y; g.axis[2] = a.z;
        }
        g.pivot[0] = in.pivot[0]; g.pivot[1] = in.pivot[1];
        g.pivot[2] = in.soft > 0.0f ? in.soft : 0.0f;
        for (auto& view : g.lights) for (u32& l : view) l = kR3Culled; // each backend chooses them a view at a time (rw3_particle_lights)
        if (g.pivot[2] > 0.0f) ++w.soft_runs;
        w.particle_runs.push(g);
        Particle3* dst = w.particles.push_n(n);
        for (u32 k = 0; k < n; ++k) { dst[k] = particles[in.first + k]; dst[k].run = index; }
        if (group) w.particle_items.push(kR3ItemParticle | kR3ItemGroup | index);
        else for (u32 k = 0; k < n; ++k) w.particle_items.push(kR3ItemParticle | (g.first + k));
    }
    if (dropped && (!w.particles_told_at || w.frame >= w.particles_told_at + 60)) { // said once a second at most
        KV_WARN("render3", "%u particles past what a frame draws (%u particles, %u blended items): not drawn", dropped, kR3MaxParticles, kR3MaxBlended);
        w.particles_told_at = w.frame ? w.frame : 1;
    }
    w.particles_dropped = dropped;
    if (w.particles.len || particles.len) ++w.version; // the CPU renderer's picture moves with them
}

void rw3_decals(RenderWorld3& w, Span<const RenderDecal3> decals) {
    w.decals.clear();
    w.decals_multiply = 0;
    u32 n = decals.len < kR3MaxDecals ? (u32)decals.len : kR3MaxDecals;
    u32 dropped = (u32)decals.len - n;
    // The multiply ones first, then the alpha ones, each in the order given: a backend draws them
    // by two pipelines, one after the other.
    for (u32 pass = 0; pass < 2; ++pass)
        for (u32 i = 0; i < n; ++i) {
            const RenderDecal3& d = decals[i];
            if ((d.blend == DecalBlend3::Multiply) != (pass == 0)) continue;
            affine3 to_world = affine3_trs(d.placement);
            affine3 to_local = inverse(to_world);
            GpuDecal3 g{};
            const affine3* xs[2] = {&to_local, &to_world};
            f32* rows[2] = {g.to_local, g.to_world};
            for (u32 k = 0; k < 2; ++k) { // three rows of a 3x4 matrix: column j of m is where axis j goes
                const affine3& x = *xs[k];
                f32* r = rows[k];
                r[0] = x.m.x.x; r[1] = x.m.y.x; r[2]  = x.m.z.x; r[3]  = x.t.x;
                r[4] = x.m.x.y; r[5] = x.m.y.y; r[6]  = x.m.z.y; r[7]  = x.t.y;
                r[8] = x.m.x.z; r[9] = x.m.y.z; r[10] = x.m.z.z; r[11] = x.t.z;
            }
            for (u32 k = 0; k < 4; ++k) g.uv[k] = d.uv[k];
            g.color[0] = d.color.r; g.color[1] = d.color.g; g.color[2] = d.color.b; g.color[3] = d.color.a;
            g.material = rw3_material_row_of(w, d.material);
            g.flags = (pass == 0 ? 1u : 0u) | (d.lit && pass == 1 ? 2u : 0u) | (d.round ? 4u : 0u) | (d.height_fade ? 8u : 0u);
            g.view_mask = d.view_mask;
            f32 a0 = d.fade_start, a1 = d.fade_end > d.fade_start + 1e-3f ? d.fade_end : d.fade_start + 1e-3f;
            g.fade[0] = cos(a0);
            g.fade[1] = cos(a1);
            w.decals.push(g);
            if (pass == 0) ++w.decals_multiply;
        }
    if (dropped && (!w.decals_told_at || w.frame >= w.decals_told_at + 60)) {
        KV_WARN("render3", "%u decals past the %u a frame draws: not drawn", dropped, kR3MaxDecals);
        w.decals_told_at = w.frame ? w.frame : 1;
    }
    w.decals_dropped = dropped;
    if (w.decals.len || decals.len) ++w.version; // the CPU renderer's picture moves with them
}

void rw3_build_blended(RenderWorld3& w) {
    w.blended.clear();
    u32 past = 0;
    for (u32 i = 0; i < w.instances.len; ++i) {
        if (!w.instances.is_alive(i) || w.groups[w.instances.items[i].group].pipeline != kR3PipeBlend) continue;
        if (w.blended.len < kR3MaxBlended) w.blended.push(i);
        else ++past;
    }
    if (past != w.blended_told) {
        if (past) KV_WARN("render3", "%u blended instances past the %u a view draws: the last by slot are not drawn", past, kR3MaxBlended);
        w.blended_told = past;
    }
    w.blended_dirty = false;
    ++w.blended_version;
}

namespace {

// KHR_texture_transform's matrix, translation * rotation * scale, as two rows; its rotation
// turns uvs clockwise as the texture is seen (glTF's uv origin is the top left).
void map_row(const TextureMap3& m, u32 slot, GpuMap3& out) {
    out = GpuMap3{};
    out.slot = slot;
    out.sampler = rw3_sampler_of(m);
    out.uv_set = m.uv_set < 2 ? m.uv_set : 0;
    f32 c = cos(m.rotation), s = sin(m.rotation);
    out.row0[0] = m.scale[0] * c;  out.row0[1] = m.scale[1] * s; out.row0[2] = m.offset[0];
    out.row1[0] = -m.scale[0] * s; out.row1[1] = m.scale[1] * c; out.row1[2] = m.offset[1];
}

} // namespace

void rw3_material_row(const RenderWorld3& w, u32 row, const u32 slots[kR3Maps], GpuMaterial3& out) {
    out = GpuMaterial3{};
    const Material3Desc& m = w.materials.is_alive(row) ? w.materials.items[row].desc : w.materials.items[0].desc;
    out.base_color[0] = m.base_color.r; out.base_color[1] = m.base_color.g;
    out.base_color[2] = m.base_color.b; out.base_color[3] = m.base_color.a;
    for (u32 k = 0; k < 3; ++k) out.emissive[k] = m.emissive[k] * m.emissive_strength;
    out.metallic = m.metallic;
    out.roughness = m.roughness;
    out.normal_scale = m.normal_scale;
    out.occlusion_strength = m.occlusion_strength;
    out.alpha_mode = m.alpha_mode == AlphaMode3::Mask ? 1u : m.alpha_mode == AlphaMode3::Blend ? 2u : 0u;
    out.flags = (m.double_sided ? 1u : 0u) | (m.unlit ? 2u : 0u) | (m.additive && m.alpha_mode == AlphaMode3::Blend ? 4u : 0u);
    out.alpha_cutoff = m.alpha_cutoff;
    const TextureMap3* maps[kR3Maps] = {&m.base_color_map, &m.metal_rough_map, &m.normal_map, &m.occlusion_map, &m.emissive_map};
    for (u32 i = 0; i < kR3Maps; ++i) map_row(*maps[i], slots[i], out.maps[i]);
}

void rw3_mesh_row(const RenderWorld3& w, u32 slot, GpuMesh3& out) {
    out = GpuMesh3{};
    if (!w.meshes.is_alive(slot)) return; // gone: no indices, nothing drawn
    const Mesh3Record& m = w.meshes.items[slot];
    out.sphere[0] = m.sphere.center.x; out.sphere[1] = m.sphere.center.y;
    out.sphere[2] = m.sphere.center.z; out.sphere[3] = m.sphere.radius;
    out.first_index = m.first_index;
    out.index_count = m.index_count;
    out.vertex_offset = (i32)m.first_vertex;
    out.format = m.format;
    for (u32 k = 0; k < 3; ++k) {
        out.qmin[k] = m.qmin[k];
        out.qscale[k] = (m.qmax[k] - m.qmin[k]) / 65535.0f;
    }
}

void rw3_group_row(const RenderWorld3& w, u32 group, GpuGroup3& out) {
    const Group3& g = w.groups[group];
    out = GpuGroup3{g.mesh, g.material, g.pipeline, 0};
}

void rw3_stage_instances(const RenderWorld3& w, u32 a, u32 b, GpuInstance3* dst) {
    for (u32 i = a; i < b; ++i) dst[i - a] = w.instances.is_alive(i) ? w.instances.items[i].gpu : GpuInstance3{};
}

void rw3_stage_billboards(const RenderWorld3& w, u32 a, u32 b, GpuBillboard3* dst) {
    for (u32 i = a; i < b; ++i)
        dst[i - a] = w.instances.is_alive(i) && (w.instances.items[i].gpu.flags & kR3Billboard) ? w.instances.items[i].billboard : GpuBillboard3{};
}

affine3 rw3_billboard_turn(const affine3& x, u32 flags, vec3 camera, vec3 forward, vec3 right, vec3 up, bool ortho) {
    if (!(flags & (kR3FaceCamera | kR3FaceAxis))) return x;
    // The placement's scale, along its own axes; its rotation replaced.
    f32 sx = length(x.m.x), sy = length(x.m.y), sz = length(x.m.z);
    vec3 r, u, b;
    if (flags & kR3FaceCamera) {
        r = right;
        u = up;
        b = -forward; // toward the camera's plane
    } else {
        u = sy > 0.0f ? x.m.y * (1.0f / sy) : vec3{0, 1, 0};
        vec3 to = ortho ? -forward : camera - x.t;
        vec3 c = cross(u, to);
        f32 cl = length(c);
        r = cl > 1e-6f ? c * (1.0f / cl) : right;
        b = cross(r, u);
    }
    affine3 o;
    o.m = mat3{r * sx, u * sy, b * sz};
    o.t = x.t;
    return o;
}

mat4 view3_view(const View3& v) {
    mat3 r = transpose(quat_to_mat3(v.rotation));
    return mat4_from_mat3(r, -(r * as_vec(v.position)));
}

const char* debug3_view_name(Debug3View v) {
    static const char* const k_names[] = {"shaded", "base color", "normals", "roughness", "metallic", "occlusion", "emissive", "lights", "mip level"};
    return (u32)v < (u32)Debug3View::Count ? k_names[(u32)v] : "?";
}

mat4 view3_projection(const View3& v, f32 aspect) {
    if (v.projection == Projection3::Orthographic) return mat4_ortho(v.height, aspect, v.near_z, v.far_z > v.near_z ? v.far_z : v.near_z + 1000.0f);
    return mat4_perspective(v.fov_y, aspect, v.near_z, v.far_z);
}

void rw3_view_block(const RenderWorld3& w, f32 aspect, f32 alpha, u32 lights, GpuView3& out) { rw3_view_block(w, w.view, aspect, alpha, lights, out); }

void rw3_view_block(const RenderWorld3& w, const View3& v, f32 aspect, f32 alpha, u32 lights, GpuView3& out) {
    out = GpuView3{};
    mat4 vp = view3_projection(v, aspect) * view3_view(v);
    memcpy(out.view_proj, &vp, sizeof out.view_proj);
    mat4 inv = inverse(vp);
    memcpy(out.inv_view_proj, &inv, sizeof out.inv_view_proj);
    vec3 fwd = rotate(v.rotation, vec3{0, 0, -1});
    out.camera[0] = v.position.x; out.camera[1] = v.position.y; out.camera[2] = v.position.z;
    out.camera[3] = v.projection == Projection3::Orthographic ? 1.0f : 0.0f;
    out.forward[0] = fwd.x; out.forward[1] = fwd.y; out.forward[2] = fwd.z;
    vec3 rt = rotate(v.rotation, vec3{1, 0, 0}), upv = rotate(v.rotation, vec3{0, 1, 0});
    out.right[0] = rt.x; out.right[1] = rt.y; out.right[2] = rt.z;
    out.up[0] = upv.x; out.up[1] = upv.y; out.up[2] = upv.z;
    auto put = [](f32 dst[4], const color& c) { dst[0] = c.r; dst[1] = c.g; dst[2] = c.b; dst[3] = c.a; };
    put(out.ambient, v.env.ambient);
    put(out.ambient_ground, v.env.hemisphere ? v.env.ambient_ground : v.env.ambient);
    vec3 up = length_sq(v.env.ambient_up) > 0.0f ? normalize(v.env.ambient_up) : vec3{0, 1, 0};
    out.ambient_up[0] = up.x; out.ambient_up[1] = up.y; out.ambient_up[2] = up.z; out.ambient_up[3] = v.env.hemisphere ? 1.0f : 0.0f;
    u32 suns = 0;
    for (u32 i = 0; i < v.env.sun_count && i < 4; ++i) {
        const DirLight3& d = v.env.suns[i];
        if (!(d.lux > 0.0f) || !(length_sq(d.direction) > 0.0f)) continue;
        vec3 to = -normalize(d.direction);
        out.sun_dir[suns][0] = to.x; out.sun_dir[suns][1] = to.y; out.sun_dir[suns][2] = to.z;
        out.sun_color[suns][0] = d.color.r * d.lux; out.sun_color[suns][1] = d.color.g * d.lux; out.sun_color[suns][2] = d.color.b * d.lux;
        ++suns;
    }
    out.suns = suns;
    out.lights = lights;
    put(out.fog_color, v.env.fog_color);
    out.fog[0] = v.env.fog_start;
    out.fog[1] = v.env.fog_end > v.env.fog_start ? v.env.fog_end : v.env.fog_start + 1e-3f;
    out.fog[2] = v.env.fog_density;
    out.fog[3] = v.debug != Debug3View::None ? 0.0f : (f32)(u32)v.env.fog;
    out.debug = (u32)v.debug;
    put(out.sky_zenith, v.env.sky_zenith);
    put(out.sky_horizon, v.env.sky_horizon);
    put(out.sky_ground, v.env.sky_ground);
    out.sky[0] = v.env.sky_sharpness > 0.0f ? v.env.sky_sharpness : 1.0f;
    out.sky[1] = (f32)(u32)v.env.sky;
    out.sky[2] = v.env.sky_fog ? 1.0f : 0.0f;
    frustum3 f = frustum3_of(vp);
    for (u32 i = 0; i < 6; ++i) {
        out.planes[i][0] = f.planes[i].n.x; out.planes[i][1] = f.planes[i].n.y;
        out.planes[i][2] = f.planes[i].n.z; out.planes[i][3] = f.planes[i].d;
    }
    out.alpha = alpha;
    out.tick = w.tick;
    out.rows = w.instances.len;
    out.draws = w.draw_order.len;
    out.view_mask = v.view_mask;
    out.groups = w.groups.len;
}

ViewPixels3 view3_pixels(const View3& v, u32 width, u32 height) {
    auto edge = [](f32 f, u32 size) -> u32 {
        if (!(f > 0.0f)) return 0; // NaN too
        f32 p = f * (f32)size + 0.5f;
        return p >= (f32)size ? size : (u32)p;
    };
    ViewPixels3 out;
    out.x0 = edge(v.rect[0], width);
    out.y0 = edge(v.rect[1], height);
    out.x1 = edge(v.rect[0] + v.rect[2], width);
    out.y1 = edge(v.rect[1] + v.rect[3], height);
    if (out.x1 < out.x0) out.x1 = out.x0;
    if (out.y1 < out.y0) out.y1 = out.y0;
    return out;
}

void rw3_set_views(RenderWorld3& w, Span<const View3> views) {
    u32 n = (u32)views.len;
    if (n > kR3MaxViews) {
        if (!w.views_told) { w.views_told = true; KV_WARN("render3", "%u views a frame asked for: the first %u are drawn", n, kR3MaxViews); }
        n = kR3MaxViews;
    }
    for (u32 i = 0; i < n; ++i) {
        View3& v = w.views[i] = views[i];
        if ((u32)v.debug >= (u32)Debug3View::Count) v.debug = Debug3View::None;
        if (v.debug != Debug3View::None) { v.exposure = 1.0f; v.tonemap = Tonemap3::None; } // a debug view shows values as themselves
        if (i == 0) v.over_previous = false;
        if (v.over_previous) {
            const View3& b = w.views[i - 1];
            for (u32 k = 0; k < 4; ++k) v.rect[k] = b.rect[k];
            v.exposure = b.exposure;
            v.tonemap = b.tonemap;
            v.layer = b.layer;
        }
    }
    w.view_count = n;
    w.has_view = n > 0;
    if (n) w.view = w.views[0];
}

bool rw3_first_layer(const RenderWorld3& w, i32* first) {
    if (!w.view_count) return false;
    i32 lo = w.views[0].layer;
    for (u32 i = 1; i < w.view_count; ++i) lo = w.views[i].layer < lo ? w.views[i].layer : lo;
    *first = lo;
    return true;
}

bool rw3_next_layer(const RenderWorld3& w, i32 layer, i32* next) {
    bool found = false;
    i32 best = 0;
    for (u32 i = 0; i < w.view_count; ++i) {
        i32 l = w.views[i].layer;
        if (l > layer && (!found || l < best)) { best = l; found = true; }
    }
    if (found) *next = best;
    return found;
}

} // namespace kv
