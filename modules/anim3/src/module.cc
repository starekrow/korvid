// The module record and its systems (korvid/anim3/module.h).
#include "korvid/anim3/module.h"
#include "korvid/core/arena.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/profile.h"
#include "korvid/core/sort.h"
#include "korvid/math/fields3.h"
#include "korvid/model3/model3.h"
#include "korvid/render/renderer.h"
#include "korvid/render3/render3.h"
#include "korvid/scene3/transform3.h"

namespace kv {

namespace {

// A clip file's tracks bound to a model's nodes by name: made once a pair, made again when
// either is built again from a changed file.
struct Binding {
    Handle     model, clips;
    u32        model_gen = 0, clips_gen = 0;
    Array<u32> bind; // a node of the model a track of the clips, or none
};

struct Anim3State {
    Array<Binding> binds;
    Allocator*     general = nullptr;
};

// The model an animator plays, once it is built.
const Model3* model_of(Engine& e, Handle h) {
    const Model3Asset* a = model3_asset(e, h);
    return a && a->state == Model3State::Ready && a->model.ok ? &a->model : nullptr;
}

// Where an animator's clips are: another file once it is built, or the model.
const Model3* clips_of(Engine& e, const Animator3& a, const Model3* m) { return a.clips.is_null() ? m : model_of(e, a.clips); }

// The binding of `clips` on `model`, made or remade here; the first time a pair meets, how
// many tracks found their node is said, and a pair that shares no name is warned of.
const u32* binding(Engine& e, Anim3State& s, Handle model, Handle clips) {
    const Model3Asset* ma = model3_asset(e, model);
    const Model3Asset* ca = model3_asset(e, clips);
    if (!ma || !ca) return nullptr;
    Binding* b = nullptr;
    for (Binding& x : s.binds)
        if (x.model == model && x.clips == clips) { b = &x; break; }
    bool fresh = !b;
    if (!b) {
        b = s.binds.push_n(1);
        *b = Binding{};
        b->model = model; b->clips = clips; b->bind.alloc = s.general;
        b->model_gen = ma->generation + 1; // made below
    }
    if (fresh || b->model_gen != ma->generation || b->clips_gen != ca->generation) {
        b->bind.resize_fill(ca->model.tracks.len, kAnim3None);
        anim3_bind(ma->model, ca->model, b->bind.data);
        b->model_gen = ma->generation;
        b->clips_gen = ca->generation;
        u32 found = anim3_bound_count(b->bind.data, b->bind.len);
        if (b->bind.len && !found) KV_WARN("anim3", "a model and a clip file share no node name: its clips move nothing");
        else if (fresh) KV_INFO("anim3", "clips bound by name: %u of %u tracks found their node", found, b->bind.len);
    }
    return b->bind.data;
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
            const Model3* m = clips_of(*ctx.engine, a, model_of(*ctx.engine, a.model));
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
    Anim3State& st = ctx.state_as<Anim3State>();
    MemScope scope;
    for (KTableRows k : ctx.view<const Animator3, Pose3>()) {
        Span<const Animator3> as = k.col<const Animator3>();
        Span<Pose3> ps = k.col<Pose3>();
        for (u32 i = 0; i < k.rows(); ++i) {
            if (!k.alive(i) || !ps[i].count) continue;
            const Model3* m = model_of(*ctx.engine, as[i].model);
            if (!m || !m->nodes.len) continue;
            const Model3* clips = nullptr;
            const u32* bind = nullptr;
            if (!as[i].clips.is_null()) {
                clips = model_of(*ctx.engine, as[i].clips);
                if (!clips) continue; // not in yet
                bind = binding(*ctx.engine, st, as[i].model, as[i].clips);
                if (!bind && clips->tracks.len) continue;
            }
            Placement3* locals = arena_push_n<Placement3>(*scope.arena, m->nodes.len);
            Placement3* scratch = arena_push_n<Placement3>(*scope.arena, m->nodes.len);
            if (!locals || !scratch) continue; // no memory this tick: the pose stays as it was
            anim3_locals(*m, as[i], locals, scratch, clips, bind);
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

// A time drawn between ticks: the clip's time this tick, moved back by the part of the tick
// the frame has not reached, wrapped into a looping clip.
f32 drawn_time(f32 time, f32 back, f32 duration, bool loop) {
    f32 t = time - back;
    if (t >= 0.0f) return t;
    return loop && duration > 0.0f ? t + duration * (1.0f + floor(-t / duration)) : 0.0f;
}

// Phase Frame: the poses drawn. Each animator's clips at the frame's point between ticks,
// every skinned node of its model given its joint matrices: the joint's placement in the
// model times its inverse bind, in the model's space (a skinned primitive's row is at the
// model's root, not its node: model3_spawn). Handed to render3 as palettes
// keyed by the animator's entity, which model3_spawn's Skin3 rows name.
void anim3_draw(TickContext& ctx) {
    KV_ZONE("anim3.draw");
    Engine& e = *ctx.engine;
    Renderer* r = renderer_get(e);
    if (!r) return;
    Anim3State& st = ctx.state_as<Anim3State>();
    renderer3_palette_begin(r);
    f32 back = (1.0f - (f32)e.clock.alpha()) * (f32)e.clock.tick_dt;
    MemScope scope;
    for (KTableRows k : ctx.view<const Animator3>()) {
        Span<const Animator3> as = k.col<const Animator3>();
        for (u32 i = 0; i < k.rows(); ++i) {
            if (!k.alive(i)) continue;
            const Model3* m = model_of(e, as[i].model);
            if (!m || !m->skins.len) continue;
            const Model3* clips = nullptr;
            const u32* bind = nullptr;
            if (!as[i].clips.is_null()) {
                clips = model_of(e, as[i].clips);
                if (!clips) continue;
                bind = binding(e, st, as[i].model, as[i].clips);
            }
            const Model3& from = clips ? *clips : *m;
            Animator3 a = as[i];
            if (a.clip < from.clips.len) a.time = drawn_time(a.time, back * a.rate, from.clips[a.clip].duration, a.loop != 0);
            if (a.from < from.clips.len) a.from_time = drawn_time(a.from_time, back * a.from_rate, from.clips[a.from].duration, a.from_loop != 0);
            a.fade_at = a.fade_at > back ? a.fade_at - back : 0.0f;
            u32 n = m->nodes.len;
            Placement3* locals = arena_push_n<Placement3>(*scope.arena, n);
            Placement3* scratch = arena_push_n<Placement3>(*scope.arena, n);
            if (!locals || !scratch) continue; // no memory this frame: the palettes stay as they were
            anim3_locals(*m, a, locals, scratch, clips, bind);
            for (u32 node = 0; node < n; ++node) {
                u32 sk = m->nodes[node].skin;
                if (sk >= m->skins.len || !m->nodes[node].primitive_count) continue;
                affine3* joints = arena_push_n<affine3>(*scope.arena, m->skins[sk].joint_count);
                if (!joints) continue; // as above
                u32 count = anim3_palette(*m, locals, node, joints);
                renderer3_palette_set(r, k.handle_at(i), node, Span<const affine3>(joints, count));
            }
        }
    }
}

bool anim3_startup(Engine&, ModuleInstance& self) {
    Anim3State* s = arena_push<Anim3State>(self.arena);
    if (!s) return false;
    s->general = &self.general;
    s->binds.alloc = &self.general;
    self.set_state(s);
    return true;
}

void anim3_shutdown(Engine&, ModuleInstance& self) {
    if (Anim3State* s = self.state_as<Anim3State>()) {
        for (Binding& b : s->binds) b.bind.free();
        s->binds.free();
    }
}

constinit const FieldDesc k_animator_fields[] = {KV_FIELDS(Animator3, model, clips, clip, time, rate, from, from_time, from_rate, fade, fade_at, loop, from_loop, finished, pad)};
constinit const FieldDesc k_pose_fields[] = {KV_FIELDS(Pose3, node, position, rotation, scale, count, pad)};
constinit const FieldDesc k_socket_fields[] = {KV_FIELDS(Socket3, posed, offset_position, offset_rotation, offset_scale, slot, pad)};
constinit const ComponentDesc k_components[] = {
    KV_COMPONENT(Animator3, k_animator_fields), KV_COMPONENT(Pose3, k_pose_fields), KV_COMPONENT(Socket3, k_socket_fields),
};

constinit const FieldDesc k_finished_fields[] = {KV_FIELDS(Anim3Finished, entity, clip)};
constinit const EventTypeDesc k_events[] = {KV_EVENT_EX(Anim3Finished, k_finished_fields, 0)};

constinit const SystemDesc k_systems[] = {
    {.name = ".advance", .phase = Phase::Sim, .fn = anim3_advance, .writes = "*[Animator3].Animator3", .emits = "Anim3Finished", .state = StateUse::None},
    // Its state is the bindings it makes as pairs meet: content, not sim state.
    {.name = ".pose", .phase = Phase::Sim, .fn = anim3_pose, .reads = "*[Animator3].Animator3", .writes = "*[Pose3].Pose3", .after = ".advance"},
    {.name = ".draw", .phase = Phase::Frame, .fn = anim3_draw, .reads = "*[Animator3].Animator3", .main_thread = true, .runs = RunWhen::Always},
    {.name = ".socket", .phase = Phase::PostSim, .fn = anim3_socket, .reads = "*[Pose3].Pose3, *[Socket3].Socket3", .writes = "*[Socket3].Local3",
     .before = "scene3.compose", .state = StateUse::None},
};

} // namespace

KV_MODULE_DEFINE(anim3_module) = {
    .name       = "anim3",
    .events     = k_events,
    .components = k_components,
    .systems    = k_systems,
    .startup    = anim3_startup,
    .shutdown   = anim3_shutdown,
    .memory     = {.reserve = 64 * 1024},
};

} // namespace kv
