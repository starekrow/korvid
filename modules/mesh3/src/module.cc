// The Mesh3 component and its extract (korvid/mesh3/module.h). The extract mirrors the sprite
// extract's (sprite/src/extract.cc): side tables per ktable of what the renderer was last told,
// compared row by row against the columns, so a frame where nothing moved sends nothing.
#include "korvid/mesh3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/profile.h"
#include "korvid/math/fields3.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene3/module.h"

namespace kv {

namespace {

struct SentKTable {
    Array<Handle>     sent;        // by row: the handle the renderer knows there, or null
    Array<Mesh3>      sent_meshes; // by row: what it was last told
    Array<Transform3> sent_placements;
    Array<Skin3>      sent_skins;
    Array<f32>        sent_bias;   // by row: its SortBias3 as last told (0 without one)
    Array<u8>         sent_no_decals; // by row: its NoDecals3 as last told (0 without one)
};

struct Mesh3State {
    Array<SentKTable> ktables; // by engine ktable index
    Array<Mesh3Delta> deltas;
    u64               seen_ticks = 0;
    Allocator*        alloc = nullptr;
};

constinit const FieldDesc     k_mesh3_fields[] = {KV_FIELDS(Mesh3, mesh, material, view_mask)};
constinit const FieldDesc     k_skin3_fields[] = {KV_FIELDS(Skin3, owner, node)};
constinit const FieldDesc     k_bias3_fields[] = {KV_FIELDS(SortBias3, meters)};
constinit const FieldDesc     k_nodecals3_fields[] = {KV_FIELDS(NoDecals3, on)};
constinit const ComponentDesc k_components[]   = {KV_COMPONENT(Mesh3, k_mesh3_fields), KV_COMPONENT(Skin3, k_skin3_fields),
                                                  KV_COMPONENT(SortBias3, k_bias3_fields), KV_COMPONENT(NoDecals3, k_nodecals3_fields)};

bool is_mesh_ktable(const KTable& t) { return t.has(ComponentType<Transform3>::id) && t.has(ComponentType<Mesh3>::id); }

Mesh3Delta set_delta(Handle h, const Mesh3& m, const Transform3& t, bool snap, const Skin3& skin, f32 bias, bool no_decals) {
    Mesh3Delta d{};
    d.kind = Mesh3DeltaKind::Set;
    d.entity = h;
    d.state.mesh = m.mesh;
    d.state.material = m.material;
    d.state.placement = t;
    d.state.view_mask = m.view_mask;
    d.state.sort_bias = bias;
    d.state.decals = !no_decals;
    d.state.snap = snap;
    d.state.skin_owner = skin.owner;
    d.state.skin_node = skin.node;
    return d;
}

void extract(Engine& e, Mesh3State& st, u32 ticks) {
    Array<Mesh3Delta>& out = st.deltas;
    const ComponentDesc& tschema = transform3_schema();
    const ComponentDesc& mschema = k_components[0];
    while (st.ktables.len < e.ktables.len) {
        SentKTable t;
        t.sent.alloc = t.sent_meshes.alloc = t.sent_placements.alloc = t.sent_skins.alloc = st.alloc;
        t.sent_bias.alloc = t.sent_no_decals.alloc = st.alloc;
        st.ktables.push(t);
    }
    // More than one tick since the last frame: where each row was as the last tick began goes
    // first, at once, so only the last tick's motion is interpolated.
    if (ticks >= 2) {
        for (KTable& table : e.ktables) {
            if (!is_mesh_ktable(table)) continue;
            SentKTable& et = st.ktables[table.index];
            Span<const Transform3> prev = table.prev_rows_of<Transform3>();
            u32 n = et.sent.len < table.rows() ? et.sent.len : table.rows();
            for (u32 i = 0; i < n; ++i) {
                if (et.sent[i].is_null() || !table.is_alive(i) || table.handle_at(i) != et.sent[i]) continue;
                if (component_equal(tschema, &prev[i], &et.sent_placements[i])) continue;
                out.push(set_delta(et.sent[i], et.sent_meshes[i], prev[i], true, i < et.sent_skins.len ? et.sent_skins[i] : Skin3{}, et.sent_bias[i],
                                    et.sent_no_decals[i] != 0));
                et.sent_placements[i] = prev[i];
            }
        }
    }
    if (ticks >= 1) {
        Mesh3Delta tick{};
        tick.kind = Mesh3DeltaKind::Tick;
        out.push(tick);
    }
    for (KTable& table : e.ktables) {
        if (!is_mesh_ktable(table)) continue;
        SentKTable& et = st.ktables[table.index];
        u32 n = table.rows();
        if (n > et.sent.len) {
            et.sent.resize_fill(n, Handle{});
            et.sent_meshes.resize_fill(n, Mesh3{});
            et.sent_placements.resize_fill(n, Transform3{});
            et.sent_skins.resize_fill(n, Skin3{});
            et.sent_bias.resize_fill(n, 0.0f);
            et.sent_no_decals.resize_fill(n, (u8)0);
        }
        bool undecaled = table.has(ComponentType<NoDecals3>::id);
        Span<NoDecals3> no_decals;
        if (undecaled) no_decals = table.rows_of<NoDecals3>();
        bool biased = table.has(ComponentType<SortBias3>::id);
        Span<SortBias3> biases;
        if (biased) biases = table.rows_of<SortBias3>();
        bool skinned = table.has(ComponentType<Skin3>::id);
        Span<const Skin3> skins;
        if (skinned) { Span<Skin3> all = table.rows_of<Skin3>(); skins = Span<const Skin3>(all.data, all.len); }
        Span<const Transform3> cur  = table.rows_of<Transform3>();
        Span<const Transform3> prev = table.prev_rows_of<Transform3>();
        Span<const Mesh3>      mesh = table.rows_of<Mesh3>();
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
            bool is_new  = et.sent[i].is_null();
            bool moved   = !component_equal(tschema, &cur[i], &et.sent_placements[i]);
            Skin3 skin = skinned ? skins[i] : Skin3{};
            f32 bias = biased ? biases[i].meters : 0.0f;
            u8 nd = undecaled && no_decals[i].on ? 1 : 0;
            bool changed = is_new || !component_equal(mschema, &mesh[i], &et.sent_meshes[i]) ||
                           skin.owner != et.sent_skins[i].owner || skin.node != et.sent_skins[i].node || bias != et.sent_bias[i] ||
                           nd != et.sent_no_decals[i];
            if (!is_new && !moved && !changed) continue;
            // A move whose previous copy already equals the new placement is a teleport.
            bool snap = moved && !is_new && component_equal(tschema, &cur[i], &prev[i]);
            out.push(set_delta(table.handle_at(i), mesh[i], cur[i], snap, skin, bias, nd != 0));
            et.sent[i] = table.handle_at(i);
            et.sent_skins[i] = skin;
            et.sent_bias[i] = bias;
            et.sent_no_decals[i] = nd;
            et.sent_meshes[i] = mesh[i];
            et.sent_placements[i] = cur[i];
        }
    }
}

// Phase Frame: what the ticks since the last frame changed, handed to the renderer.
void mesh3_extract(TickContext& ctx) {
    KV_ZONE("mesh3.extract");
    Mesh3State& s = ctx.state_as<Mesh3State>();
    s.deltas.clear();
    u64 total = ctx.engine->clock.tick_total;
    u32 ticks = (u32)(total - s.seen_ticks);
    s.seen_ticks = total;
    extract(*ctx.engine, s, ticks);
    KV_MARK_V("mesh3 deltas", s.deltas.len);
    if (Renderer* r = renderer_get(*ctx.engine)) renderer3_apply(r, s.deltas.span());
}

bool mesh3_startup(Engine&, ModuleInstance& self) {
    Mesh3State* s = arena_push<Mesh3State>(self.arena);
    if (!s) return false;
    s->alloc = &self.general;
    s->ktables.alloc = s->deltas.alloc = &self.general;
    self.set_state(s);
    return true;
}

void mesh3_shutdown(Engine&, ModuleInstance& self) {
    Mesh3State* s = self.state_as<Mesh3State>();
    if (!s) return;
    for (SentKTable& t : s->ktables) { t.sent.free(); t.sent_meshes.free(); t.sent_placements.free(); t.sent_skins.free(); t.sent_bias.free(); t.sent_no_decals.free(); }
    s->ktables.free();
    s->deltas.free();
}

constinit const SystemDesc k_systems[] = {
    {.name = ".extract", .phase = Phase::Frame, .fn = mesh3_extract, .reads = "*[Mesh3].Transform3, *[Mesh3].Mesh3, *[Skin3].Skin3, *[SortBias3].SortBias3, *[NoDecals3].NoDecals3",
     .main_thread = true},
};

} // namespace

KV_MODULE_DEFINE(mesh3_module) = {
    .name       = "mesh3",
    .components = k_components,
    .systems    = k_systems,
    .startup    = mesh3_startup,
    .shutdown   = mesh3_shutdown,
    .memory     = {.reserve = 16 * 1024},
};

const Array<Mesh3Delta>* mesh3_deltas(Engine& e) {
    Mesh3State* s = engine_module_state_as<Mesh3State>(e, "mesh3");
    return s ? &s->deltas : nullptr;
}

} // namespace kv
