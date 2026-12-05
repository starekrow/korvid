// The decal3 module (korvid/decal3/module.h): each frame, the rows' decals, the spawned ones and
// the blob shadows, to the renderer; a render3 material a texture, made as it is first named.
#include "korvid/decal3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/map.h"
#include "korvid/core/profile.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene3/module.h"

namespace kv {

namespace {

constexpr u32 kDefaultCap = 256;

struct SpawnedDecal {
    Decal3     desc;
    Placement3 at;
    f32        life = 0.0f, age = 0.0f;
};

struct ModuleState {
    Array<SpawnedDecal>      spawned;       // oldest first
    Array<RenderDecal3> out;           // this frame's
    Map<u64, Handle>    materials;     // by texture: the render3 material that shows it
    u32                 cap = kDefaultCap;
    bool                enabled = true;
};

constinit const FieldDesc     k_decal3_fields[] = {KV_FIELDS(Decal3, texture, uv, color, blend, fade_start, fade_end, lit, view_mask)};
constinit const FieldDesc     k_blob3_fields[]  = {KV_FIELDS(BlobShadow3, radius, strength, height, view_mask)};
constinit const ComponentDesc k_components[]    = {KV_COMPONENT(Decal3, k_decal3_fields, CompCosmetic),
                                                   KV_COMPONENT(BlobShadow3, k_blob3_fields, CompCosmetic)};

ModuleState* state_of(Engine& e) { return engine_module_state_as<ModuleState>(e, "decal3"); }

// The material that shows `texture`: its base color map, linear and clamped; null for none.
Handle material_of(ModuleState& s, Renderer* r, Handle texture) {
    if (texture.is_null() || !r) return Handle{};
    if (Handle* h = s.materials.find(texture.bits)) return *h;
    Material3Desc d;
    d.name = "decal3";
    d.base_color_map = texture_map3(texture, Filter3::Linear);
    d.base_color_map.wrap_s = d.base_color_map.wrap_t = Wrap3::Clamp;
    d.unlit = true;
    Handle h = renderer3_material_create(r, d);
    s.materials.set(texture.bits, h);
    return h;
}

RenderDecal3 render_of(ModuleState& s, Renderer* r, const Decal3& d, const Placement3& at) {
    RenderDecal3 o;
    o.placement = at;
    o.material = material_of(s, r, d.texture);
    o.uv[0] = d.uv.x; o.uv[1] = d.uv.y; o.uv[2] = d.uv.w; o.uv[3] = d.uv.h;
    o.color = d.color;
    o.blend = d.blend;
    o.fade_start = d.fade_start;
    o.fade_end = d.fade_end;
    o.lit = d.lit;
    o.view_mask = d.view_mask;
    return o;
}

void trim(ModuleState& s) {
    if (s.spawned.len <= s.cap) return;
    u32 drop = s.spawned.len - s.cap;
    for (u32 i = drop; i < s.spawned.len; ++i) s.spawned[i - drop] = s.spawned[i];
    s.spawned.len = s.cap;
}

// Phase Frame: the rows' decals and blob shadows at the frame's alpha, the spawned ones aged.
void decal3_draw(TickContext& ctx) {
    KV_ZONE("decal3.draw");
    ModuleState& s = ctx.state_as<ModuleState>();
    Engine& e = *ctx.engine;
    Renderer* r = renderer_get(e);
    s.out.clear();
    if (!s.enabled) {
        if (r) renderer3_decals(r, s.out.span());
        return;
    }
    f32 dt = (f32)ctx.dt;
    f32 alpha = e.clock.alpha();
    // SpawnedDecal: aged; those past their life go; each fades over its last second.
    u32 kept = 0;
    for (u32 i = 0; i < s.spawned.len; ++i) {
        SpawnedDecal& p = s.spawned[i];
        p.age += dt;
        if (p.life > 0.0f && p.age >= p.life) continue;
        s.spawned[kept++] = p;
    }
    s.spawned.len = kept;
    // Multiply first: the renderer orders them so anyway, and a shadow under a stain reads right.
    for (const SpawnedDecal& p : s.spawned) {
        RenderDecal3 d = render_of(s, r, p.desc, p.at);
        if (p.life > 0.0f) {
            f32 left = p.life - p.age;
            if (left < 1.0f) d.color.a *= left;
        }
        s.out.push(d);
    }
    for (KTable& table : e.ktables) {
        if (!table.has(ComponentType<Transform3>::id)) continue;
        bool decals = table.has(ComponentType<Decal3>::id), blobs = table.has(ComponentType<BlobShadow3>::id);
        if (!decals && !blobs) continue;
        Span<Transform3> cur = table.rows_of<Transform3>();
        Span<const Transform3> prev = table.prev_rows_of<Transform3>();
        Span<Decal3> ds;
        Span<BlobShadow3> bs;
        if (decals) ds = table.rows_of<Decal3>();
        if (blobs) bs = table.rows_of<BlobShadow3>();
        for (u32 i = 0; i < table.rows(); ++i) {
            if (!table.is_alive(i)) continue;
            Placement3 place = prev.len > i ? lerp(prev[i], cur[i], alpha) : cur[i];
            if (decals) s.out.push(render_of(s, r, ds[i], place));
            if (blobs) s.out.push(decal3_blob(bs[i], place.position));
        }
    }
    KV_MARK_V("decal3 decals", s.out.len);
    if (r) renderer3_decals(r, s.out.span());
}

bool decal3_startup(Engine&, ModuleInstance& self) {
    ModuleState* s = arena_push<ModuleState>(self.arena);
    if (!s) return false;
    s->spawned.alloc = s->out.alloc = &self.general;
    s->materials.init(&self.general);
    self.set_state(s);
    return true;
}

void decal3_shutdown(Engine& e, ModuleInstance& self) {
    ModuleState* s = self.state_as<ModuleState>();
    if (!s) return;
    if (Renderer* r = renderer_get(e)) {
        for (u32 i = 0; i < s->materials.len(); ++i) renderer3_material_destroy(r, s->materials.values[i]);
        renderer3_decals(r, Span<const RenderDecal3>{});
    }
    s->materials.free();
    s->spawned.free();
    s->out.free();
}

constinit const SystemDesc k_systems[] = {
    {.name = ".draw", .phase = Phase::Frame, .fn = decal3_draw,
     .reads = "*[Decal3].Transform3, *[Decal3].Decal3, *[BlobShadow3].Transform3, *[BlobShadow3].BlobShadow3", .main_thread = true},
};

} // namespace

KV_MODULE_DEFINE(decal3_module) = {
    .name       = "decal3",
    .components = k_components,
    .systems    = k_systems,
    .startup    = decal3_startup,
    .shutdown   = decal3_shutdown,
    .memory     = {.reserve = 16 * 1024},
};

RenderDecal3 decal3_blob(const BlobShadow3& b, point3 at) {
    // The box's top a little above the row (its feet may sink into the floor), its bottom
    // `height` below; whole at the top, nothing at the bottom.
    constexpr f32 kAbove = 0.1f;
    f32 h = b.height > 0.01f ? b.height : 0.01f;
    RenderDecal3 d;
    d.placement = placement3_at(point3{at.x, at.y + (kAbove - h) * 0.5f, at.z}, quat{}, vec3{b.radius * 2.0f, h + kAbove, b.radius * 2.0f});
    d.color = kv::color{0.0f, 0.0f, 0.0f, b.strength};
    d.blend = DecalBlend3::Multiply;
    d.lit = false;
    d.round = true;
    d.height_fade = true;
    d.fade_start = 1.5f; // a body's side, or a wall it stands by, takes it too
    d.fade_end = 1.9f;
    d.view_mask = b.view_mask;
    return d;
}

void decal3_spawn(Engine& e, const Decal3& desc, const Placement3& at, f32 life) {
    ModuleState* s = state_of(e);
    if (!s || !s->enabled || !s->cap) return;
    SpawnedDecal p;
    p.desc = desc;
    p.at = at;
    p.life = life > 0.0f ? life : 0.0f;
    s->spawned.push(p);
    trim(*s);
}

void decal3_set_cap(Engine& e, u32 cap) {
    ModuleState* s = state_of(e);
    if (!s) return;
    s->cap = cap;
    trim(*s);
}

u32 decal3_cap(Engine& e) {
    ModuleState* s = state_of(e);
    return s ? s->cap : 0;
}

void decal3_clear(Engine& e) {
    if (ModuleState* s = state_of(e)) s->spawned.clear();
}

void decal3_enable(Engine& e, bool on) {
    ModuleState* s = state_of(e);
    if (!s || s->enabled == on) return;
    s->enabled = on;
    if (!on) s->spawned.clear();
}

u32 decal3_spawned(Engine& e) {
    ModuleState* s = state_of(e);
    return s ? s->spawned.len : 0;
}

u32 decal3_drawn(Engine& e) {
    ModuleState* s = state_of(e);
    return s ? s->out.len : 0;
}

} // namespace kv
