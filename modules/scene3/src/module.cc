#include "korvid/scene3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/profile.h"
#include "korvid/math/fields3.h"
#include "korvid/scene/module.h"

namespace kv {

namespace {

struct Scene3State {
    Scene3Stats stats;
    bool        cycle_logged = false;
    bool        flat_logged  = false; // a parent with a Transform2 and no Transform3
};

struct ChildRef { u32 table; u32 row; };

// Whether `h` is an entity a 3D child can hang from.
bool parent_ok(Engine& e, Handle h, KTable** out) {
    KTable* pt = engine_ktable_of(e, h);
    *out = pt;
    return pt && pt->valid(h) && pt->has(ComponentType<Transform3>::id);
}

// The depth of a child: 1 for the child of a root, one more per parent that is itself a
// 3D child. 0 for a cycle or a chain past scene's cap. Stops at a parent that is not a 3D
// child: that one composes on its own, or is an orphan handled on its own.
u32 depth_of(Engine& e, KTable* child_ktable, u32 row) {
    u32 d = 1;
    KTable* t = child_ktable;
    Handle h = t->handle_at(row);
    for (;;) {
        const Parent* p = t->get<Parent>(h);
        if (!p || p->parent.is_null()) return d;
        KTable* pt = nullptr;
        if (!parent_ok(e, p->parent, &pt) || !pt->has(ComponentType<Parent>::id) || !pt->has(ComponentType<Local3>::id)) return d;
        if (++d > KV_SCENE_MAX_DEPTH) return 0;
        t = pt;
        h = p->parent;
    }
}

template <class T> T& at(KTable& t, u32 row) {
    const Column* c = t.column<T>();
    return *(T*)(c->data + (usize)row * c->stride);
}

// Phase PostSim, every tick, after scene.compose: orphans and depths per child row, then
// composition by depth so a parent is final before its children read it.
void scene3_compose(TickContext& ctx) {
    KV_ZONE("scene3.compose");
    Scene3State& st = ctx.state_as<Scene3State>();
    Engine& e = *ctx.engine;
    MemScope scope;
    Array<ChildRef> by_depth[KV_SCENE_MAX_DEPTH + 1];
    for (Array<ChildRef>& a : by_depth) a = array_in<ChildRef>(mem_scratch());
    Scene3Stats s;

    for (KTableRows k : ctx.view<Transform3, const Local3, Parent>()) {
        Span<Parent> parents = k.col<Parent>();
        for (u32 i = 0; i < k.rows(); ++i) {
            if (!k.alive(i)) continue;
            Parent& p = parents[i];
            if (p.parent.is_null()) continue;
            KTable* pt = nullptr;
            if (!parent_ok(e, p.parent, &pt)) {
                if (pt && pt->valid(p.parent) && !st.flat_logged) {
                    st.flat_logged = true;
                    KV_WARN("scene3", "a child in %s has a parent in %s, which has no Transform3: an orphan", k.ktable->name, pt->name);
                }
                ++s.orphaned;
                if (p.orphan == OrphanPolicy::Detach) p.parent = Handle{};
                else ctx.destroy(k.handle_at(i));
                continue;
            }
            u32 d = depth_of(e, k.ktable, i);
            if (d == 0) {
                ++s.cycles;
                if (!st.cycle_logged) {
                    st.cycle_logged = true;
                    char text[96];
                    kv_handle_describe(k.handle_at(i).bits, text, sizeof text);
                    KV_WARN("scene3", "parent chain of %s is a cycle or deeper than %u: left as a root", text, KV_SCENE_MAX_DEPTH);
                }
                continue;
            }
            if (d > s.max_depth) s.max_depth = d;
            by_depth[d].push(ChildRef{k.ktable->index, i});
        }
    }

    for (u32 d = 1; d <= s.max_depth; ++d) {
        for (ChildRef r : by_depth[d]) {
            KTable& t = e.ktables[r.table];
            const Parent& p = at<Parent>(t, r.row);
            const Transform3* pw = engine_ktable_of(e, p.parent)->get<Transform3>(p.parent);
            at<Transform3>(t, r.row) = transform3_compose(*pw, at<Local3>(t, r.row));
            ++s.composed;
        }
    }
    st.stats = s;
    if (s.composed) KV_MARK_V("scene3 composed", s.composed);
}

bool scene3_startup(Engine&, ModuleInstance& self) {
    Scene3State* s = arena_push<Scene3State>(self.arena);
    if (!s) return false;
    self.set_state(s);
    return true;
}

constinit const FieldDesc k_transform3_fields[] = {KV_FIELDS(Transform3, position, rotation, scale)};
constinit const FieldDesc k_local3_fields[]     = {KV_FIELDS(Local3, position, rotation, scale)};
constinit const ComponentDesc k_components[] = {
    KV_COMPONENT(Transform3, k_transform3_fields, CompPrev),
    KV_COMPONENT(Local3, k_local3_fields),
};

constinit const SystemDesc k_systems[] = {
    {.name = ".compose", .phase = Phase::PostSim, .fn = scene3_compose, .reads = "*[Local3].Local3",
     .writes = "*[Transform3].Transform3, *[Parent].Parent", .after = "scene.compose", .runs = RunWhen::Always},
};

} // namespace

KV_MODULE_DEFINE(scene3_module) = {
    .name       = "scene3",
    .components = k_components,
    .systems    = k_systems,
    .startup    = scene3_startup,
    .memory     = {.reserve = 16 * 1024},
};

const ComponentDesc& transform3_schema() { return k_components[0]; }

bool scene3_attach(KTable& table, Handle child, Handle parent, const Local3& local, OrphanPolicy orphan) {
    Parent* p = table.get<Parent>(child);
    Local3* l = table.get<Local3>(child);
    if (!p || !l) return false;
    p->parent = parent;
    p->orphan = orphan;
    *l = local;
    return true;
}

bool scene3_detach(KTable& table, Handle child) {
    Parent* p = table.get<Parent>(child);
    if (!p || !table.get<Local3>(child)) return false;
    p->parent = Handle{};
    return true;
}

const Scene3Stats* scene3_stats(Engine& e) {
    Scene3State* s = engine_module_state_as<Scene3State>(e, "scene3");
    return s ? &s->stats : nullptr;
}

} // namespace kv
