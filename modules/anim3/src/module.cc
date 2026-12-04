// The module record and its systems (korvid/anim3/module.h).
#include "korvid/anim3/module.h"
#include "korvid/core/arena.h"
#include "korvid/core/engine.h"
#include "korvid/core/profile.h"
#include "korvid/core/sort.h"
#include "korvid/math/fields3.h"
#include "korvid/model3/model3.h"
#include "korvid/scene3/transform3.h"

namespace kv {

namespace {

// The model an animator plays, once it is built.
const Model3* model_of(Engine& e, Handle h) {
    const Model3Asset* a = model3_asset(e, h);
    return a && a->state == Model3State::Ready && a->model.ok ? &a->model : nullptr;
}

// Phase Sim: every animator's clip times moved by the tick at their rates, its fade along,
// and the end of a clip that does not loop said once.
void anim3_advance(TickContext& ctx) {
    KV_ZONE("anim3.advance");
    f32 dt = (f32)ctx.dt;
    for (KTableRows k : ctx.view<Animator3>()) {
        Span<Animator3> as = k.col<Animator3>();
        for (u32 i = 0; i < k.rows(); ++i) {
            if (!k.alive(i)) continue;
            Animator3& a = as[i];
            const Model3* m = model_of(*ctx.engine, a.model);
            if (!m) continue;
            bool ended = false;
            if (a.clip < m->clips.len) {
                a.time = anim3_advance_time(a.time, dt * a.rate, m->clips[a.clip].duration, a.loop != 0, &ended);
                if (ended && !a.finished) { a.finished = 1; ctx.emit(Anim3Finished{k.handle_at(i), a.clip}); }
            }
            if (a.from != kAnim3None) {
                bool from_ended = false;
                if (a.from < m->clips.len) a.from_time = anim3_advance_time(a.from_time, dt * a.from_rate, m->clips[a.from].duration, a.from_loop != 0, &from_ended);
                a.fade_at += dt;
                if (a.fade_at >= a.fade) { a.from = kAnim3None; a.fade = a.fade_at = 0.0f; }
            }
        }
    }
}

// Phase Sim, after the advance: every Pose3's joints, from its animator's clips, composed
// into the model's space.
void anim3_pose(TickContext& ctx) {
    KV_ZONE("anim3.pose");
    MemScope scope;
    for (KTableRows k : ctx.view<const Animator3, Pose3>()) {
        Span<const Animator3> as = k.col<const Animator3>();
        Span<Pose3> ps = k.col<Pose3>();
        for (u32 i = 0; i < k.rows(); ++i) {
            if (!k.alive(i) || !ps[i].count) continue;
            const Model3* m = model_of(*ctx.engine, as[i].model);
            if (!m || !m->nodes.len) continue;
            Placement3* locals = arena_push_n<Placement3>(*scope.arena, m->nodes.len);
            Placement3* scratch = arena_push_n<Placement3>(*scope.arena, m->nodes.len);
            anim3_locals(*m, as[i], locals, scratch);
            Pose3& p = ps[i];
            for (u32 s = 0; s < p.count; ++s) {
                if (p.node[s] >= m->nodes.len) continue;
                Placement3 at = anim3_model_space(*m, locals, p.node[s]);
                p.position[s] = at.position; p.rotation[s] = at.rotation; p.scale[s] = at.scale;
            }
        }
    }
}

// Phase PostSim, before scene3's compose: each socket's Local3, its joint's placement in the
// model times its offset. The posed are found by handle among every Pose3.
void anim3_socket(TickContext& ctx) {
    KV_ZONE("anim3.socket");
    struct Posed { Handle h; const Pose3* p; };
    MemScope scope;
    Array<Posed> posed = array_in<Posed>(mem_scratch());
    for (KTableRows k : ctx.view<const Pose3>()) {
        Span<const Pose3> ps = k.col<const Pose3>();
        for (u32 i = 0; i < k.rows(); ++i)
            if (k.alive(i)) posed.push(Posed{k.handle_at(i), &ps[i]});
    }
    if (!posed.len) return;
    sort(posed.data, posed.len, sizeof(Posed), [](const void* a, const void* b) {
        Handle x = ((const Posed*)a)->h, y = ((const Posed*)b)->h;
        return x < y ? -1 : y < x ? 1 : 0;
    });
    for (KTableRows k : ctx.view<const Socket3, Local3>()) {
        Span<const Socket3> ss = k.col<const Socket3>();
        Span<Local3> ls = k.col<Local3>();
        for (u32 i = 0; i < k.rows(); ++i) {
            if (!k.alive(i)) continue;
            const Socket3& s = ss[i];
            u32 lo = 0, hi = posed.len;
            while (lo < hi) { u32 mid = (lo + hi) / 2; if (posed[mid].h < s.posed) lo = mid + 1; else hi = mid; }
            if (lo == posed.len || posed[lo].h != s.posed || s.slot >= posed[lo].p->count) continue;
            Placement3 at = placement3_compose(posed[lo].p->at(s.slot), placement3_at(s.offset_position, s.offset_rotation, s.offset_scale));
            ls[i] = local3_at(at.position, at.rotation, at.scale);
        }
    }
}

constinit const FieldDesc k_animator_fields[] = {KV_FIELDS(Animator3, model, clip, time, rate, from, from_time, from_rate, fade, fade_at, loop, from_loop, finished, pad)};
constinit const FieldDesc k_pose_fields[] = {KV_FIELDS(Pose3, node, position, rotation, scale, count, pad)};
constinit const FieldDesc k_socket_fields[] = {KV_FIELDS(Socket3, posed, offset_position, offset_rotation, offset_scale, slot, pad)};
constinit const ComponentDesc k_components[] = {
    KV_COMPONENT(Animator3, k_animator_fields), KV_COMPONENT(Pose3, k_pose_fields), KV_COMPONENT(Socket3, k_socket_fields),
};

constinit const FieldDesc k_finished_fields[] = {KV_FIELDS(Anim3Finished, entity, clip)};
constinit const EventTypeDesc k_events[] = {KV_EVENT_EX(Anim3Finished, k_finished_fields, 0)};

constinit const SystemDesc k_systems[] = {
    {.name = ".advance", .phase = Phase::Sim, .fn = anim3_advance, .writes = "*[Animator3].Animator3", .emits = "Anim3Finished", .state = StateUse::None},
    {.name = ".pose", .phase = Phase::Sim, .fn = anim3_pose, .reads = "*[Animator3].Animator3", .writes = "*[Pose3].Pose3", .after = ".advance", .state = StateUse::None},
    {.name = ".socket", .phase = Phase::PostSim, .fn = anim3_socket, .reads = "*[Pose3].Pose3, *[Socket3].Socket3", .writes = "*[Socket3].Local3",
     .before = "scene3.compose", .state = StateUse::None},
};

} // namespace

KV_MODULE_DEFINE(anim3_module) = {
    .name       = "anim3",
    .events     = k_events,
    .components = k_components,
    .systems    = k_systems,
};

} // namespace kv
