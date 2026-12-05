// The Billboard3 component and its extract (korvid/billboard3/module.h). The extract is mesh3's
// (mesh3/src/module.cc) for rows with a Sprite in place of a Mesh3: side tables per ktable of what
// the renderer was last told, compared row by row against the columns, so a frame where nothing
// moved sends nothing. It sends no Tick: mesh3's extract, before it, marks the ticks for every
// instance in the renderer's one table.
#include "korvid/billboard3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/map.h"
#include "korvid/core/profile.h"
#include "korvid/math/fields.h"
#include "korvid/math/fields3.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene3/module.h"
#include "korvid/sprite/components.h"
#include "korvid/sprite/sprite.h"
#include <stdio.h>

namespace kv {

namespace {

struct SentKTable {
    Array<Handle>     sent;        // by row: the handle the renderer knows there, or null
    Array<Sprite>     sent_sprites; // by row: what it was last told
    Array<Billboard3> sent_boards;
    Array<Transform3> sent_placements;
};

struct Board3State {
    Array<SentKTable> ktables; // by engine ktable index
    Array<Mesh3Delta> deltas;
    u64               seen_ticks = 0;
    Allocator*        alloc = nullptr;
    Handle            quad;            // the renderer's quad mesh, made on the first frame with a renderer
    Map<u64, Handle>  materials;       // (sprite material, lit) -> render3 material
    u32               shaders_told = 0; // sprite materials with a game shader, logged (a few)
    bool              resend = false;   // billboard3_refresh: every row again
};

constinit const FieldDesc     k_board3_fields[] = {KV_FIELDS(Billboard3, facing, lit, pivot, view_mask)};
constinit const ComponentDesc k_components[]    = {KV_COMPONENT(Billboard3, k_board3_fields)};

bool is_board_ktable(const KTable& t) {
    return t.has(ComponentType<Transform3>::id) && t.has(ComponentType<Sprite>::id) && t.has(ComponentType<Billboard3>::id);
}

u64 material_key(Handle sprite_material, bool lit) { return sprite_material.bits * 2 + (lit ? 1u : 0u); }

// The render3 material for a sprite material: its texture, filter and tint; Opaque cut out at
// half alpha, Alpha and Additive blended; two-sided; lit or unlit.
Material3Desc material_of(const MaterialDesc& m, bool lit, char* name, usize name_cap) {
    Material3Desc d;
    snprintf(name, name_cap, "billboard3:%s%s", m.name ? m.name : "material", lit ? ":lit" : "");
    d.name = name;
    d.base_color = m.tint;
    d.base_color_map = texture_map3(m.texture, m.filter == TextureFilter::Nearest ? Filter3::Nearest : Filter3::Linear);
    d.base_color_map.wrap_s = d.base_color_map.wrap_t = Wrap3::Repeat; // a uv rect past [0, 1] repeats, as a sprite's does
    d.alpha_mode = m.blend == BlendMode::Opaque ? AlphaMode3::Mask : AlphaMode3::Blend;
    d.alpha_cutoff = 0.5f;
    d.additive = m.blend == BlendMode::Additive;
    d.double_sided = true;
    d.unlit = !lit;
    d.metallic = 0.0f;
    d.roughness = 1.0f;
    return d;
}

Handle material_for(Engine& e, Board3State& st, Handle sprite_material, bool lit) {
    Renderer* r = renderer_get(e);
    if (!r) return Handle{};
    u64 key = material_key(sprite_material, lit);
    if (Handle* h = st.materials.find(key)) return *h;
    MaterialDesc m;
    if (sprite_material.is_null() || !renderer_material_get(r, sprite_material, &m)) renderer_material_get(r, renderer_default_material(r), &m);
    if (m.shader && st.shaders_told < 8) {
        ++st.shaders_told;
        KV_INFO("billboard3", "material '%s' has a game shader (%s): a billboard draws it with the engine's", m.name ? m.name : "?", m.shader);
    }
    char name[128];
    Handle h = renderer3_material_create(r, material_of(m, lit, name, sizeof name));
    st.materials.set(key, h);
    return h;
}

// The quad: corners at +-0.5 in xy, facing +z, uv with v down from its top; two more vertices
// that no triangle uses put its bounds at +-1, so a quad pivoted at a corner is still inside
// the sphere the cull tests.
Handle make_quad(Renderer* r) {
    const Vertex3 v[6] = {
        {{-0.5f, -0.5f, 0.0f}, {0, 0, 1}, {0, 1}, {1, 1, 1, 1}}, {{0.5f, -0.5f, 0.0f}, {0, 0, 1}, {1, 1}, {1, 1, 1, 1}},
        {{0.5f, 0.5f, 0.0f}, {0, 0, 1}, {1, 0}, {1, 1, 1, 1}},   {{-0.5f, 0.5f, 0.0f}, {0, 0, 1}, {0, 0}, {1, 1, 1, 1}},
        {{-1.0f, -1.0f, 0.0f}, {0, 0, 1}, {0, 0}, {1, 1, 1, 1}}, {{1.0f, 1.0f, 0.0f}, {0, 0, 1}, {0, 0}, {1, 1, 1, 1}},
    };
    const u16 idx[6] = {0, 1, 2, 0, 2, 3};
    MeshDesc d;
    d.vertices = Span<const Vertex3>(v, 6);
    d.indices16 = Span<const u16>(idx, 6);
    d.name = "billboard3 quad";
    return renderer3_mesh_create(r, d);
}

Mesh3Delta set_delta(Engine& e, Board3State& st, Handle h, const Sprite& sp, const Billboard3& b, const Transform3& t, bool snap) {
    Mesh3Delta d{};
    d.kind = Mesh3DeltaKind::Set;
    d.entity = h;
    d.state.mesh = st.quad;
    d.state.material = material_for(e, st, sp.material, b.lit);
    d.state.placement = t;
    d.state.placement.scale = vec3{t.scale.x * sp.size.x, t.scale.y * sp.size.y, t.scale.z};
    d.state.view_mask = b.view_mask;
    d.state.snap = snap;
    d.state.facing = b.facing == Billboard3Facing::None ? Billboard3Facing::Fixed : b.facing;
    d.state.uv[0] = sp.uv.x; d.state.uv[1] = sp.uv.y; d.state.uv[2] = sp.uv.w; d.state.uv[3] = sp.uv.h;
    d.state.tint = sp.tint;
    d.state.pivot[0] = b.pivot.x; d.state.pivot[1] = b.pivot.y;
    return d;
}

void extract(Engine& e, Board3State& st, u32 ticks) {
    Array<Mesh3Delta>& out = st.deltas;
    const ComponentDesc& tschema = transform3_schema();
    const ComponentDesc& bschema = k_components[0];
    const ComponentDesc& sschema = sprite_schema();
    while (st.ktables.len < e.ktables.len) {
        SentKTable t;
        t.sent.alloc = t.sent_sprites.alloc = t.sent_boards.alloc = t.sent_placements.alloc = st.alloc;
        st.ktables.push(t);
    }
    // More than one tick since the last frame: where each row was as the last tick began goes
    // first, so only the last tick's motion is interpolated (mesh3's rule; its Tick is in the
    // same stream before these).
    if (ticks >= 2) {
        for (KTable& table : e.ktables) {
            if (!is_board_ktable(table)) continue;
            SentKTable& et = st.ktables[table.index];
            Span<const Transform3> prev = table.prev_rows_of<Transform3>();
            u32 n = et.sent.len < table.rows() ? et.sent.len : table.rows();
            for (u32 i = 0; i < n; ++i) {
                if (et.sent[i].is_null() || !table.is_alive(i) || table.handle_at(i) != et.sent[i]) continue;
                if (component_equal(tschema, &prev[i], &et.sent_placements[i])) continue;
                out.push(set_delta(e, st, et.sent[i], et.sent_sprites[i], et.sent_boards[i], prev[i], true));
                et.sent_placements[i] = prev[i];
            }
        }
    }
    for (KTable& table : e.ktables) {
        if (!is_board_ktable(table)) continue;
        SentKTable& et = st.ktables[table.index];
        u32 n = table.rows();
        if (n > et.sent.len) {
            et.sent.resize_fill(n, Handle{});
            et.sent_sprites.resize_fill(n, Sprite{});
            et.sent_boards.resize_fill(n, Billboard3{});
            et.sent_placements.resize_fill(n, Transform3{});
        }
        Span<const Transform3> cur  = table.rows_of<Transform3>();
        Span<const Transform3> prev = table.prev_rows_of<Transform3>();
        Span<Sprite>           spr  = table.rows_of<Sprite>();
        Span<Billboard3>       brd  = table.rows_of<Billboard3>();
        for (u32 i = 0; i < et.sent.len; ++i) { // removes first, past the ktable's rows too
            Handle sent = et.sent[i];
            if (sent.is_null() || (table.is_alive(i) && table.handle_at(i) == sent)) continue;
            Mesh3Delta d{};
            d.kind = Mesh3DeltaKind::Remove;
            d.entity = sent;
            out.push(d);
            et.sent[i] = Handle{};
        }
        for (u32 i = 0; i < n; ++i) {
            if (!table.is_alive(i)) continue;
            bool is_new = et.sent[i].is_null() || st.resend;
            bool moved  = !component_equal(tschema, &cur[i], &et.sent_placements[i]);
            bool changed = is_new || !component_equal(bschema, &brd[i], &et.sent_boards[i]) ||
                           !component_equal(sschema, &spr[i], &et.sent_sprites[i]);
            if (!is_new && !moved && !changed) continue;
            bool snap = moved && !et.sent[i].is_null() && prev.len > i && component_equal(tschema, &cur[i], &prev[i]);
            out.push(set_delta(e, st, table.handle_at(i), spr[i], brd[i], cur[i], snap));
            et.sent[i] = table.handle_at(i);
            et.sent_sprites[i] = spr[i];
            et.sent_boards[i] = brd[i];
            et.sent_placements[i] = cur[i];
        }
    }
    st.resend = false;
}

// Phase Frame, after mesh3's: what the ticks since the last frame changed, handed to the renderer.
void billboard3_extract(TickContext& ctx) {
    KV_ZONE("billboard3.extract");
    Board3State& s = ctx.state_as<Board3State>();
    Engine& e = *ctx.engine;
    s.deltas.clear();
    u64 total = e.clock.tick_total;
    u32 ticks = (u32)(total - s.seen_ticks);
    s.seen_ticks = total;
    Renderer* r = renderer_get(e);
    if (r && s.quad.is_null()) s.quad = make_quad(r);
    extract(e, s, ticks);
    KV_MARK_V("billboard3 deltas", s.deltas.len);
    if (r) renderer3_apply(r, s.deltas.span());
}

bool billboard3_startup(Engine&, ModuleInstance& self) {
    Board3State* s = arena_push<Board3State>(self.arena);
    if (!s) return false;
    s->alloc = &self.general;
    s->ktables.alloc = s->deltas.alloc = &self.general;
    s->materials.init(&self.general);
    self.set_state(s);
    return true;
}

void billboard3_shutdown(Engine&, ModuleInstance& self) {
    Board3State* s = self.state_as<Board3State>();
    if (!s) return;
    for (SentKTable& t : s->ktables) { t.sent.free(); t.sent_sprites.free(); t.sent_boards.free(); t.sent_placements.free(); }
    s->ktables.free();
    s->deltas.free();
    s->materials.free();
}

constinit const SystemDesc k_systems[] = {
    {.name = ".extract", .phase = Phase::Frame, .fn = billboard3_extract,
     .reads = "*[Billboard3].Transform3, *[Billboard3].Sprite, *[Billboard3].Billboard3", .after = "mesh3.extract", .main_thread = true},
};

} // namespace

KV_MODULE_DEFINE(billboard3_module) = {
    .name       = "billboard3",
    .components = k_components,
    .systems    = k_systems,
    .startup    = billboard3_startup,
    .shutdown   = billboard3_shutdown,
    .memory     = {.reserve = 16 * 1024},
};

const Array<Mesh3Delta>* billboard3_deltas(Engine& e) {
    Board3State* s = engine_module_state_as<Board3State>(e, "billboard3");
    return s ? &s->deltas : nullptr;
}

Handle billboard3_material(Engine& e, Handle sprite_material, bool lit) {
    Board3State* s = engine_module_state_as<Board3State>(e, "billboard3");
    return s ? material_for(e, *s, sprite_material, lit) : Handle{};
}

void billboard3_refresh(Engine& e) {
    Board3State* s = engine_module_state_as<Board3State>(e, "billboard3");
    Renderer* r = renderer_get(e);
    if (!s || !r) return;
    for (u32 i = 0; i < s->materials.len(); ++i) {
        u64 key = s->materials.keys[i];
        Handle sprite_material{key / 2};
        MaterialDesc m;
        if (sprite_material.is_null() || !renderer_material_get(r, sprite_material, &m)) renderer_material_get(r, renderer_default_material(r), &m);
        char name[128];
        renderer3_material_set(r, s->materials.values[i], material_of(m, (key & 1) != 0, name, sizeof name));
    }
    s->resend = true;
}

} // namespace kv
