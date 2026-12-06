// level3 (korvid/level3/level3.h): the .lok as an asset, and the level built from it.
#include "korvid/level3/module.h"
#include "korvid/level3/level3.h"
#include "korvid/asset/blob.h"
#include "korvid/asset/scope.h"
#include "korvid/collision3/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid_abi/core/kv_handle.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/pool.h"
#include "korvid/core/profile.h"
#include "korvid/light3/light3.h"
#include "korvid/mesh3/mesh3.h"
#include "korvid/model3/model3.h"
#include "korvid/scene3/transform3.h"
#include <string.h>

namespace kv {

namespace {

struct Level3Record {
    Level3Asset   pub;          // first: what level3_asset hands out
    PathBuf       path;
    AssetError    error = AssetError::None;
    u32           refs = 0;
    Handle        blob;         // the .lok, held
    u8*           bytes = nullptr; // its bytes, 16-aligned: what pub.lok points into
    usize         size = 0;
    Array<Handle> models;       // model3's, by the file's order
    u32           seen = 0;     // the blob's generation it was read from, plus one
    u32           model_seen = 0; // the models' generations when it was last built from, summed
    bool          told = false;
};

struct Level3State {
    Pool<Level3Record> levels;
    AssetPathIndex     by_path;
    Allocator*         general = nullptr;
    u16                kind = 0;
    // The level that is built.
    Handle             built;       // its record
    Handle             root2;       // `level`'s root it was built under
    Handle             root3;       // ours
    Level3Stats        stats;
    u32                piece_ktable = 0, light_ktable = 0, root_ktable = 0;
};

Level3State* state(Engine& e) { return engine_module_state_as<Level3State>(e, "level3"); }

void* rec_resolve(kv_handle h, void* ctx) { return ((Level3State*)ctx)->levels.get(Handle{h}); }
const char* rec_path_of(void* ctx, Handle h) { Level3Record* m = ((Level3State*)ctx)->levels.get(h); return m ? m->path.c_str() : nullptr; }
const char* rec_name_of(kv_handle h, void* ctx) { return rec_path_of(ctx, Handle{h}); }
kv_handle rec_find_name(const char* name, void* ctx) {
    LocalPath k;
    return ((Level3State*)ctx)->by_path.find(asset_path_key(name, k), rec_path_of, ctx).bits;
}
int rec_describe(kv_handle h, void* ctx, char* out, size_t cap) {
    Level3Record* m = ((Level3State*)ctx)->levels.get(Handle{h});
    if (!m) return format(out, cap, "stale");
    return format(out, cap, "'%s' %s, %u models, %u pieces, %u entities, generation %u", m->path.c_str(),
                  m->pub.state == AssetState::Ready ? "ready" : m->pub.state == AssetState::Failed ? "failed" : "pending", m->pub.lok.models.len,
                  m->pub.lok.pieces.len, m->pub.lok.entities.len, m->pub.generation);
}
u32* rec_refs(void* user, Handle h) { Level3Record* m = ((Level3State*)user)->levels.get(h); return m ? &m->refs : nullptr; }
AssetState rec_state(void* user, Handle h) { Level3Record* m = ((Level3State*)user)->levels.get(h); return m ? m->pub.state : AssetState::Failed; }
const char* rec_path(void* user, Handle h) { Level3Record* m = ((Level3State*)user)->levels.get(h); return m ? m->path.c_str() : ""; }

// The built level's rows and its static world, gone. Its bytes may be about to be.
void tear_down(Engine& e, Level3State& s) {
    if (s.stats.static_id) collision3_static_remove(e, s.stats.static_id);
    if (KTable* t = engine_ktable(e, s.piece_ktable)) t->destroy_all();
    if (KTable* t = engine_ktable(e, s.light_ktable)) t->destroy_all();
    if (KTable* t = engine_ktable(e, s.root_ktable)) t->destroy_all();
    s.built = s.root2 = s.root3 = Handle{};
    u32 reloads = s.stats.reloads;
    s.stats = Level3Stats{};
    s.stats.reloads = reloads;
}

void release(Engine& e, Level3State& s, Handle h, Level3Record& m) {
    if (s.built == h) tear_down(e, s); // the static world reads these bytes in place
    asset_unref(e, m.blob);
    for (Handle mh : m.models) asset_unref(e, mh);
    m.blob = Handle{};
    m.models.free();
    if (m.bytes) free_in(s.general, m.bytes, m.size + 16);
    m.bytes = nullptr;
    m.pub.lok = LokView{};
}

void rec_retire(Engine& e, void* user, Handle h) {
    Level3State& s = *(Level3State*)user;
    Level3Record* m = s.levels.get(h);
    if (!m) return;
    release(e, s, h, *m);
    s.by_path.remove(m->path.c_str(), h);
    m->path.free();
    s.levels.destroy(h);
}

void fail(Engine& e, Handle h, Level3Record& m, AssetError err, const char* why) {
    m.error = err;
    if (m.pub.state != AssetState::Ready) m.pub.state = AssetState::Failed; // a level that was read stays as it was
    if (m.told) return;
    m.told = true;
    KV_WARN("level3", "level '%s': %s%s%s", m.path.c_str(), asset_error_name(err), why ? ": " : "", why ? why : "");
    if (m.pub.state == AssetState::Failed) e.events.emit(AssetFailed{h, err});
}

// The .lok in: read, its models asked for; all in, Ready. A file read again after that, or
// a model built again, asks `level` for the level again if it is the one that is built.
void advance(Engine& e, Level3State& s, Handle h, Level3Record& m) {
    const BlobAsset* b = asset_blob(e, m.blob);
    if (!b || b->state == AssetState::Pending) return;
    if (b->state == AssetState::Failed) { fail(e, h, m, b->error, "the file"); return; }
    u32 seen = b->generation + 1;
    if (seen != m.seen) {
        if (m.pub.state == AssetState::Ready) {
            // Changed under a level that is read: the whole level again, through `level`,
            // which releases this record and loads a new one.
            m.seen = seen;
            if (s.built == h && level_map(e) == h && level_state(e) == LevelState::Active) {
                ++s.stats.reloads;
                KV_INFO("level3", "level '%s' changed: loading it again", m.path.c_str());
                level_reload(e);
            }
            return;
        }
        u8* bytes = (u8*)alloc_in(s.general, b->size + 16, 16);
        m.seen = seen;
        if (!bytes) { fail(e, h, m, AssetError::Read, "no memory for a copy of its bytes"); return; }
        memcpy(bytes, b->data, b->size);
        LokView v;
        const char* why = nullptr;
        if (!lok_read(bytes, b->size, &v, &why)) {
            free_in(s.general, bytes, b->size + 16);
            fail(e, h, m, AssetError::Parse, why);
            return;
        }
        m.bytes = bytes;
        m.size = b->size;
        m.pub.lok = v;
        for (u32 path : v.models) {
            Handle mh = model3_load(e, v.str(path));
            asset_ref(e, mh);
            m.models.push(mh);
        }
    }
    if (!m.bytes) return;
    u32 model_seen = 0;
    for (Handle mh : m.models) {
        const Model3Asset* ma = model3_asset(e, mh);
        if (!ma || ma->state == Model3State::Pending) return;
        if (ma->state == Model3State::Failed) { fail(e, h, m, AssetError::Parse, "one of its models did not load"); return; }
        model_seen += ma->generation;
    }
    if (m.pub.state == AssetState::Pending) {
        m.model_seen = model_seen;
        m.pub.state = AssetState::Ready;
        m.told = false;
        KV_INFO("level3", "level '%s' ready: %u models, %u pieces, %u entities, %u lights, %u static shapes", m.path.c_str(), m.pub.lok.models.len,
                m.pub.lok.pieces.len, m.pub.lok.entities.len, m.pub.lok.lights.len, m.pub.lok.statics.item_count());
        e.events.emit(AssetReady{h});
    } else if (model_seen != m.model_seen) {
        // A model built again: its old meshes are gone, and the pieces drawn from them with them.
        m.model_seen = model_seen;
        if (s.built == h && level_map(e) == h && level_state(e) == LevelState::Active) {
            ++s.stats.reloads;
            KV_INFO("level3", "a model of level '%s' changed: loading the level again", m.path.c_str());
            level_reload(e);
        }
    }
}

// Phase Frame, main thread.
void level3_load_system(TickContext& ctx) {
    KV_ZONE("level3.load");
    Level3State& s = ctx.state_as<Level3State>();
    Engine& e = *ctx.engine;
    for (u32 i = 0; i < s.levels.len; ++i)
        if (s.levels.is_alive(i)) advance(e, s, s.levels.handle_at(i), s.levels.items[i]);
}

// Phase PreSim, main thread, after level.run: `level`'s root gone, ours goes.
void level3_watch_system(TickContext& ctx) {
    Level3State& s = ctx.state_as<Level3State>();
    if (s.root2.is_null()) return;
    KTable* t = engine_ktable_of(*ctx.engine, s.root2);
    if (t && t->valid(s.root2)) return;
    tear_down(*ctx.engine, s);
}

bool level3_startup(Engine& e, ModuleInstance& self) {
    Level3State* s = arena_push<Level3State>(self.arena);
    if (!s) return false;
    s->general = &self.general;
    s->by_path.init(&self.general);
    kv_handle_kind_desc desc{};
    desc.name = "level3.level"; desc.type_key = type_key<Level3Record>(); desc.ctx = s;
    desc.resolve = rec_resolve; desc.describe = rec_describe; desc.flags = KV_HANDLE_GENERATIONAL;
    desc.name_of = rec_name_of; desc.find_name = rec_find_name;
    s->kind = handle_kind_register(desc);
    if (!s->kind) return false;
    s->levels.use_kind(s->kind);
    if (!s->levels.init(64, self.general.tag)) return false;
    AssetKindDesc k;
    k.kind = s->kind; k.refs = rec_refs; k.state = rec_state; k.path = rec_path; k.retire = rec_retire; k.user = s;
    if (!asset_kind_register(e, k)) return false;
    self.set_state(s);
    return true;
}

void level3_shutdown(Engine& e, ModuleInstance& self) {
    Level3State* s = self.state_as<Level3State>();
    if (!s) return;
    asset_kind_unregister(e, s->kind);
    for (u32 i = 0; i < s->levels.len; ++i) {
        if (!s->levels.is_alive(i)) continue;
        release(e, *s, s->levels.handle_at(i), s->levels.items[i]);
        s->levels.items[i].path.free();
    }
    kv_handle_kind_unregister(s->kind);
    s->by_path.free();
    s->levels.free();
}

constinit u32 g_piece_ktable = 0, g_light_ktable = 0, g_root_ktable = 0;
constinit const KTableDesc k_ktables[] = {
    {.name = ".root", .components = "Transform3", .capacity = 8, .id = &g_root_ktable},
    // A row a primitive, written once and never again: the extract skips a still ktable
    // nobody has spawned into or destroyed from since it last looked.
    {.name = ".piece", .components = "Transform3, Mesh3", .capacity = 65536, .id = &g_piece_ktable, .cosmetic = true, .still = true},
    {.name = ".light", .components = "Transform3, Light3", .capacity = 1024, .id = &g_light_ktable, .cosmetic = true},
};
constinit const ResourceDesc k_resources[] = {{".levels"}};
constinit const SystemDesc   k_systems[]   = {
    {.name = ".load", .phase = Phase::Frame, .fn = level3_load_system, .writes = ".levels", .main_thread = true, .runs = RunWhen::Always},
    {.name = ".watch", .phase = Phase::PreSim, .fn = level3_watch_system, .writes = ".root, .piece, .light", .after = "level.run", .main_thread = true, .runs = RunWhen::Always},
};

Level3Record* current(Engine& e, Level3State* s) {
    if (!s) return nullptr;
    Level3Record* m = s->levels.get(level_map(e));
    return m && m->pub.state == AssetState::Ready ? m : nullptr;
}

} // namespace

KV_MODULE_DEFINE(level3_module) = {
    .name      = "level3",
    .ktables   = k_ktables,
    .resources = k_resources,
    .systems   = k_systems,
    .startup   = level3_startup,
    .shutdown  = level3_shutdown,
    .memory    = {.reserve = 16 * 1024},
};

Handle level3_load(Engine& e, const char* map, Handle scope) {
    Level3State* s = state(e);
    if (!s || !map) { KV_ERROR("level3", "cannot load level '%s': level3 is not up", map ? map : "?"); return Handle{}; }
    s->piece_ktable = g_piece_ktable; s->light_ktable = g_light_ktable; s->root_ktable = g_root_ktable;
    LocalPath key_;
    map = asset_path_key(map, key_);
    Handle h = s->by_path.find(map, rec_path_of, s);
    if (h.is_null()) {
        Level3Record m{};
        m.path.set(map, s->general);
        m.models.alloc = s->general;
        h = s->levels.create(m);
        if (h.is_null()) { m.path.free(); return h; }
        s->by_path.add(map, h);
        Level3Record* rec = s->levels.get(h);
        rec->blob = asset_load_blob(e, map, Handle{});
        asset_ref(e, rec->blob);
    }
    return asset_hold(e, scope, h);
}

const Level3Asset* level3_asset(Engine& e, Handle level) {
    Level3State* s = state(e);
    Level3Record* m = s ? s->levels.get(level) : nullptr;
    return m ? &m->pub : nullptr;
}

Handle level3_spawn(TickContext& ctx, const LevelBuild& build) {
    Engine& e = *ctx.engine;
    Level3State* s = state(e);
    Level3Record* m = s ? s->levels.get(build.map) : nullptr;
    if (!m || m->pub.state != AssetState::Ready) { KV_ERROR("level3", "level3_spawn: the build's map is not a level that is ready"); return Handle{}; }
    if (!s->root3.is_null()) tear_down(e, *s);
    const LokView& v = m->pub.lok;
    KTable& roots = *ctx.write_ktable(g_root_ktable);
    KTable& pieces = *ctx.write_ktable(g_piece_ktable);
    KTable& lights = *ctx.write_ktable(g_light_ktable);
    Handle root = roots.spawn(Transform3{});
    if (root.is_null()) { KV_ERROR("level3", "level3_spawn: level3.root is full"); return root; }
    s->built = build.map;
    s->root2 = build.root;
    s->root3 = root;
    bool full = false;
    for (const LokPiece& p : v.pieces) {
        const Model3Asset* ma = model3_asset(e, m->models[p.model]);
        if (!ma || p.node >= ma->model.nodes.len) continue; // a model cooked since without that node: nothing to draw there
        const Model3Node& nd = ma->model.nodes[p.node];
        Transform3 at = transform3_at(point3{p.translation[0], p.translation[1], p.translation[2]}, quat{p.rotation[0], p.rotation[1], p.rotation[2], p.rotation[3]},
                                      vec3{p.scale[0], p.scale[1], p.scale[2]});
        for (u32 k = 0; k < nd.primitive_count && !full; ++k) {
            const Model3Primitive& pr = ma->model.primitives[nd.first_primitive + k];
            if (pieces.spawn(at, mesh3_of(pr.mesh, pr.material)).is_null()) full = true;
            else ++s->stats.pieces;
        }
    }
    if (full) KV_ERROR("level3", "level '%s': level3.piece is full at %u rows; the rest of the level is not drawn (--capacity level3.piece=N)", m->path.c_str(), s->stats.pieces);
    for (const LokLight& l : v.lights) {
        if (lights.spawn(transform3_at(point3{l.position[0], l.position[1], l.position[2]}), light3_of(color_rgba(l.color[0], l.color[1], l.color[2]), l.candela, l.range)).is_null()) break;
        ++s->stats.lights;
    }
    s->stats.static_id = collision3_static_add(e, v.static_bytes, (usize)v.static_size, Placement3{}, root);
    KV_INFO("level3", "level '%s' built: %u piece rows, %u lights, %u static shapes, %u entities for the game", m->path.c_str(), s->stats.pieces, s->stats.lights,
            v.statics.item_count(), v.entities.len);
    return root;
}

Handle level3_root(Engine& e) {
    Level3State* s = state(e);
    return s ? s->root3 : Handle{};
}

const LokView* level3_view(Engine& e) {
    Level3Record* m = current(e, state(e));
    return m ? &m->pub.lok : nullptr;
}

Span<const LokEntity> level3_entities(Engine& e) {
    const LokView* v = level3_view(e);
    return v ? v->entities : Span<const LokEntity>();
}

const LokEntity* level3_entity_find(Engine& e, const char* name) {
    const LokView* v = level3_view(e);
    if (!v) return nullptr;
    for (const LokEntity& ent : v->entities)
        if (!strcmp(v->str(ent.name), name)) return &ent;
    return nullptr;
}

const char* level3_entity_name(Engine& e, const LokEntity& entity) {
    const LokView* v = level3_view(e);
    return v ? v->str(entity.name) : "";
}
const char* level3_entity_class(Engine& e, const LokEntity& entity) {
    const LokView* v = level3_view(e);
    return v ? v->str(entity.cls) : "";
}
Placement3 level3_entity_placement(const LokEntity& ent) {
    return placement3_at(point3{ent.translation[0], ent.translation[1], ent.translation[2]}, quat{ent.rotation[0], ent.rotation[1], ent.rotation[2], ent.rotation[3]});
}
const LokProp* level3_property(Engine& e, const LokEntity& entity, const char* key) {
    const LokView* v = level3_view(e);
    return v ? lok_prop(*v, v->props_of(entity), key) : nullptr;
}

const Level3Stats* level3_stats(Engine& e) {
    Level3State* s = state(e);
    return s ? &s->stats : nullptr;
}

} // namespace kv
