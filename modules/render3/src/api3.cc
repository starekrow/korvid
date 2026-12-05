// render3.h's functions, once: each finds the drawing backend's 3D world (r3_world, in that
// backend's src/render3.cc) by the byte a renderer starts with, as render's dispatch.cc does,
// and works on it through the linked half (render's world3.cc). The backend reads the world when it
// draws.
#include "korvid/render3/render3.h"
#include "korvid/render/world3.h"
#include "korvid/render/core/api.h"

namespace kv {

struct Renderer;

#define KV_R3_DECLARE(ns) namespace ns { struct Renderer; RenderWorld3* r3_world(Renderer* r); bool r3_supported(); }
#ifdef KV_BIND_RENDER_RENDERER_VULKAN
KV_R3_DECLARE(rb_vk)
#define KV_R3_IF_VULKAN(M) M(rb_vk, KV_RENDER_ID_VULKAN)
#else
#define KV_R3_IF_VULKAN(M)
#endif
#ifdef KV_BIND_RENDER_RENDERER_METAL
KV_R3_DECLARE(rb_mt)
#define KV_R3_IF_METAL(M) M(rb_mt, KV_RENDER_ID_METAL)
#else
#define KV_R3_IF_METAL(M)
#endif
#ifdef KV_BIND_RENDER_RENDERER_D3D12
KV_R3_DECLARE(rb_d3d)
#define KV_R3_IF_D3D12(M) M(rb_d3d, KV_RENDER_ID_D3D12)
#else
#define KV_R3_IF_D3D12(M)
#endif
#ifdef KV_BIND_RENDER_RENDERER_CPU
KV_R3_DECLARE(rb_cpu)
#define KV_R3_IF_CPU(M) M(rb_cpu, KV_RENDER_ID_CPU)
#else
#define KV_R3_IF_CPU(M)
#endif
#define KV_R3_BOUND(M) KV_R3_IF_VULKAN(M) KV_R3_IF_METAL(M) KV_R3_IF_D3D12(M) KV_R3_IF_CPU(M)

namespace {

u8 backend_of(const Renderer* r) { return r ? *reinterpret_cast<const u8*>(r) : 0; }

RenderWorld3* world_of(const Renderer* r) {
    Renderer* m = const_cast<Renderer*>(r);
    switch (backend_of(r)) {
#define KV_R3_WORLD_CASE(ns, id) case id: return ns::r3_world(reinterpret_cast<ns::Renderer*>(m));
    KV_R3_BOUND(KV_R3_WORLD_CASE)
    default: return nullptr;
    }
}

} // namespace

bool renderer3_supported(const Renderer* r) {
    switch (backend_of(r)) {
#define KV_R3_SUPPORTED_CASE(ns, id) case id: return ns::r3_supported();
    KV_R3_BOUND(KV_R3_SUPPORTED_CASE)
    default: return false;
    }
}

Handle renderer3_mesh_create(Renderer* r, const MeshDesc& desc) {
    RenderWorld3* w = world_of(r);
    return w ? rw3_mesh_create(*w, desc) : Handle{};
}

void renderer3_mesh_destroy(Renderer* r, Handle mesh) {
    if (RenderWorld3* w = world_of(r)) rw3_mesh_destroy(*w, mesh);
}

bool renderer3_mesh_bounds(const Renderer* r, Handle mesh, aabb3* box, sphere3* sphere) {
    RenderWorld3* w = world_of(r);
    const Mesh3Record* m = w ? w->meshes.get(mesh) : nullptr;
    if (!m) return false;
    if (box) *box = m->box;
    if (sphere) *sphere = m->sphere;
    return true;
}

Handle renderer3_material_create(Renderer* r, const Material3Desc& desc) {
    RenderWorld3* w = world_of(r);
    return w ? rw3_material_create(*w, desc) : Handle{};
}

bool renderer3_material_set(Renderer* r, Handle material, const Material3Desc& desc) {
    RenderWorld3* w = world_of(r);
    return w && rw3_material_set(*w, material, desc);
}

void renderer3_material_destroy(Renderer* r, Handle material) {
    if (RenderWorld3* w = world_of(r)) rw3_material_destroy(*w, material);
}

Handle renderer3_default_material(const Renderer* r) {
    RenderWorld3* w = world_of(r);
    return w ? w->materials.handle_at(0) : Handle{};
}

void renderer3_apply(Renderer* r, Span<const Mesh3Delta> deltas) {
    if (RenderWorld3* w = world_of(r)) rw3_apply(*w, deltas);
}

void renderer3_palette_begin(Renderer* r) {
    if (RenderWorld3* w = world_of(r)) rw3_palette_begin(*w);
}

bool renderer3_palette_set(Renderer* r, Handle owner, u32 node, Span<const affine3> joints) {
    RenderWorld3* w = world_of(r);
    return w && rw3_palette_set(*w, owner, node, joints);
}

void renderer3_particles(Renderer* r, Span<const ParticleRun3> runs, Span<const Particle3> particles) {
    if (RenderWorld3* w = world_of(r)) rw3_particles(*w, runs, particles);
}

void renderer3_decals(Renderer* r, Span<const RenderDecal3> decals) {
    if (RenderWorld3* w = world_of(r)) rw3_decals(*w, decals);
}

void renderer3_lights(Renderer* r, Span<const Light3Delta> deltas) {
    if (RenderWorld3* w = world_of(r)) rw3_apply_lights(*w, deltas);
}

u32 renderer3_light_count(const Renderer* r) {
    RenderWorld3* w = world_of(r);
    return w ? w->lights.live : 0;
}

u32 renderer3_instance_count(const Renderer* r) {
    RenderWorld3* w = world_of(r);
    return w ? w->instances.live : 0;
}

void renderer3_view(Renderer* r, const View3* view) {
    renderer3_views(r, view ? Span<const View3>{view, 1} : Span<const View3>{});
}

void renderer3_views(Renderer* r, Span<const View3> views) {
    if (RenderWorld3* w = world_of(r)) rw3_set_views(*w, views);
}

#if KV_DEV
void renderer3_debug_lines(Renderer* r, Span<const DebugLine3> lines) {
    RenderWorld3* w = world_of(r);
    if (!w || !lines.len) return;
    DebugLine3* dst = w->debug_lines.push_n((u32)lines.len);
    for (u32 i = 0; i < (u32)lines.len; ++i) dst[i] = lines[i];
}
#endif

Render3Stats renderer3_stats(const Renderer* r) {
    Render3Stats s;
    RenderWorld3* w = world_of(r);
    if (!w) return s;
    s.instances = w->instances.live;
    s.groups = w->groups.len;
    s.draws = w->draw_order.len;
    s.meshes = w->meshes.live;
    s.materials = w->materials.live;
    s.lights = w->lights.live;
    s.rows_uploaded = w->rows_uploaded;
    return s;
}

} // namespace kv
