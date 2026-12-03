// The Light3 component and its extract (korvid/light3/module.h): mesh3's extract, over a
// light's position and its settings.
#include "korvid/light3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/profile.h"
#include "korvid/math/fields3.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene3/module.h"

namespace kv {

namespace {

struct SentKTable {
    Array<Handle> sent;      // by row: the handle the renderer knows there, or null
    Array<Light3> sent_lights;
    Array<point3> sent_at;
};

struct Light3State {
    Array<SentKTable>  ktables; // by engine ktable index
    Array<Light3Delta> deltas;
    u64                seen_ticks = 0;
    Allocator*         alloc = nullptr;
};

constinit const FieldDesc     k_light3_fields[] = {KV_FIELDS(Light3, color, candela, range, view_mask)};
constinit const ComponentDesc k_components[]    = {KV_COMPONENT(Light3, k_light3_fields)};

bool is_light_ktable(const KTable& t) { return t.has(ComponentType<Transform3>::id) && t.has(ComponentType<Light3>::id); }

Light3Delta set_delta(Handle h, const Light3& l, point3 at, bool snap) {
    Light3Delta d{};
    d.kind = Light3DeltaKind::Set;
    d.entity = h;
    d.state.position = at;
    d.state.color = l.color;
    d.state.candela = l.candela;
    d.state.range = l.range;
    d.state.view_mask = l.view_mask;
    d.state.snap = snap;
    return d;
}

void extract(Engine& e, Light3State& st, u32 ticks) {
    Array<Light3Delta>& out = st.deltas;
    const ComponentDesc& lschema = k_components[0];
    while (st.ktables.len < e.ktables.len) {
        SentKTable t;
        t.sent.alloc = t.sent_lights.alloc = t.sent_at.alloc = st.alloc;
        st.ktables.push(t);
    }
    if (ticks >= 2) {
        for (KTable& table : e.ktables) {
            if (!is_light_ktable(table)) continue;
            SentKTable& et = st.ktables[table.index];
            Span<const Transform3> prev = table.prev_rows_of<Transform3>();
            u32 n = et.sent.len < table.rows() ? et.sent.len : table.rows();
            for (u32 i = 0; i < n; ++i) {
                if (et.sent[i].is_null() || !table.is_alive(i) || table.handle_at(i) != et.sent[i]) continue;
                if (prev[i].position == et.sent_at[i]) continue;
                out.push(set_delta(et.sent[i], et.sent_lights[i], prev[i].position, true));
                et.sent_at[i] = prev[i].position;
            }
        }
    }
    if (ticks >= 1) out.push(Light3Delta{Light3DeltaKind::Tick, Handle{}, RenderLight3State{}});
    for (KTable& table : e.ktables) {
        if (!is_light_ktable(table)) continue;
        SentKTable& et = st.ktables[table.index];
        u32 n = table.rows();
        if (n > et.sent.len) {
            et.sent.resize_fill(n, Handle{});
            et.sent_lights.resize_fill(n, Light3{});
            et.sent_at.resize_fill(n, point3{});
        }
        Span<const Transform3> cur  = table.rows_of<Transform3>();
        Span<const Transform3> prev = table.prev_rows_of<Transform3>();
        Span<const Light3>     lit  = table.rows_of<Light3>();
        for (u32 i = 0; i < et.sent.len; ++i) { // removes first, past the ktable's rows too
            Handle sent = et.sent[i];
            if (sent.is_null() || (table.is_alive(i) && table.handle_at(i) == sent)) continue;
            out.push(Light3Delta{Light3DeltaKind::Remove, sent, RenderLight3State{}});
            et.sent[i] = Handle{};
        }
        for (u32 i = 0; i < n; ++i) {
            if (!table.is_alive(i)) continue;
            bool is_new  = et.sent[i].is_null();
            bool moved   = !(cur[i].position == et.sent_at[i]);
            bool changed = is_new || !component_equal(lschema, &lit[i], &et.sent_lights[i]);
            if (!is_new && !moved && !changed) continue;
            bool snap = moved && !is_new && cur[i].position == prev[i].position;
            out.push(set_delta(table.handle_at(i), lit[i], cur[i].position, snap));
            et.sent[i] = table.handle_at(i);
            et.sent_lights[i] = lit[i];
            et.sent_at[i] = cur[i].position;
        }
    }
}

// Phase Frame: what the ticks since the last frame changed, handed to the renderer.
void light3_extract(TickContext& ctx) {
    KV_ZONE("light3.extract");
    Light3State& s = ctx.state_as<Light3State>();
    s.deltas.clear();
    u64 total = ctx.engine->clock.tick_total;
    u32 ticks = (u32)(total - s.seen_ticks);
    s.seen_ticks = total;
    extract(*ctx.engine, s, ticks);
    KV_MARK_V("light3 deltas", s.deltas.len);
    if (Renderer* r = renderer_get(*ctx.engine)) renderer3_lights(r, s.deltas.span());
}

bool light3_startup(Engine&, ModuleInstance& self) {
    Light3State* s = arena_push<Light3State>(self.arena);
    if (!s) return false;
    s->alloc = &self.general;
    s->ktables.alloc = s->deltas.alloc = &self.general;
    self.set_state(s);
    return true;
}

void light3_shutdown(Engine&, ModuleInstance& self) {
    Light3State* s = self.state_as<Light3State>();
    if (!s) return;
    for (SentKTable& t : s->ktables) { t.sent.free(); t.sent_lights.free(); t.sent_at.free(); }
    s->ktables.free();
    s->deltas.free();
}

constinit const SystemDesc k_systems[] = {
    {.name = ".extract", .phase = Phase::Frame, .fn = light3_extract, .reads = "*[Light3].Transform3, *[Light3].Light3", .main_thread = true},
};

} // namespace

KV_MODULE_DEFINE(light3_module) = {
    .name       = "light3",
    .components = k_components,
    .systems    = k_systems,
    .startup    = light3_startup,
    .shutdown   = light3_shutdown,
    .memory     = {.reserve = 16 * 1024},
};

const Array<Light3Delta>* light3_deltas(Engine& e) {
    Light3State* s = engine_module_state_as<Light3State>(e, "light3");
    return s ? &s->deltas : nullptr;
}

} // namespace kv
