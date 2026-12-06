// model3's asset layer and module record (korvid/model3/model3.h, module.h): a .mok read as a
// blob, its textures as blobs beside it, built on the main thread once all are in, and built
// again when any of them is read again from a changed file.
#include "korvid/model3/module.h"
#include "korvid/asset/blob.h"
#include "korvid/asset/scope.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid_abi/core/kv_handle.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/pool.h"
#include "korvid/core/profile.h"
#include "korvid/mok/mok.h"
#include "korvid/render/renderer.h"
#include <string.h>

namespace kv {

namespace {

struct Model3Record {
    Model3Asset   pub;              // first: what model3_asset hands out
    PathBuf       path;
    AssetError    error = AssetError::None;
    u32           refs = 0;
    Handle        blob;             // the .mok, held
    Array<Handle> textures;         // its .ktex blobs, held
    u32           seen = 0;         // the generations it was built from, summed
    bool          told = false;     // a failure said once
};

struct Model3State_ {
    Pool<Model3Record> models;
    AssetPathIndex     by_path;
    Allocator*         general = nullptr;
    u16                kind = 0;
    u32                built = 0, failed = 0;
};

Model3State_* state(Engine& e) { return engine_module_state_as<Model3State_>(e, "model3"); }

void* rec_resolve(kv_handle h, void* ctx) { return ((Model3State_*)ctx)->models.get(Handle{h}); }
const char* rec_path_of(void* ctx, Handle h) { Model3Record* m = ((Model3State_*)ctx)->models.get(h); return m ? m->path.c_str() : nullptr; }
const char* rec_name_of(kv_handle h, void* ctx) { return rec_path_of(ctx, Handle{h}); }
kv_handle rec_find_name(const char* name, void* ctx) {
    LocalPath k;
    return ((Model3State_*)ctx)->by_path.find(asset_path_key(name, k), rec_path_of, ctx).bits;
}
const char* state_name(Model3State s) { return s == Model3State::Ready ? "ready" : s == Model3State::Failed ? "failed" : "pending"; }
int rec_describe(kv_handle h, void* ctx, char* out, size_t cap) {
    Model3Record* m = ((Model3State_*)ctx)->models.get(Handle{h});
    if (!m) return format(out, cap, "stale");
    return format(out, cap, "'%s' %s, %u nodes, %u primitives, %u textures, generation %u", m->path.c_str(), state_name(m->pub.state),
                  m->pub.model.nodes.len, m->pub.model.primitives.len, m->pub.model.textures.len, m->pub.generation);
}

u32* rec_refs(void* user, Handle h) { Model3Record* m = ((Model3State_*)user)->models.get(h); return m ? &m->refs : nullptr; }
AssetState rec_state(void* user, Handle h) {
    Model3Record* m = ((Model3State_*)user)->models.get(h);
    return !m || m->pub.state == Model3State::Failed ? AssetState::Failed : m->pub.state == Model3State::Ready ? AssetState::Ready : AssetState::Pending;
}
const char* rec_path(void* user, Handle h) { Model3Record* m = ((Model3State_*)user)->models.get(h); return m ? m->path.c_str() : ""; }

void release(Engine& e, Model3Record& m) {
    model3_free(renderer_get(e), m.pub.model);
    asset_unref(e, m.blob);
    for (Handle t : m.textures) asset_unref(e, t);
    m.blob = Handle{};
    m.textures.free();
}

void rec_retire(Engine& e, void* user, Handle h) {
    Model3State_& s = *(Model3State_*)user;
    Model3Record* m = s.models.get(h);
    if (!m) return;
    release(e, *m);
    s.by_path.remove(m->path.c_str(), h);
    m->path.free();
    s.models.destroy(h);
}

void fail(Engine& e, Model3State_& s, Handle h, Model3Record& m, AssetError err, const char* why) {
    m.error = err;
    if (m.pub.state != Model3State::Ready) m.pub.state = Model3State::Failed; // a built model stays as it was
    if (m.told) return;
    m.told = true;
    ++s.failed;
    KV_WARN("model3", "model '%s': %s%s%s", m.path.c_str(), asset_error_name(err), why ? ": " : "", why ? why : "");
    if (m.pub.state == Model3State::Failed) e.events.emit(AssetFailed{h, err});
}

struct ReadCtx { Engine* e; };
bool read_texture(void* user, const char* path, const u8** data, usize* size) {
    Engine& e = *((ReadCtx*)user)->e;
    const BlobAsset* b = asset_blob(e, asset_load_blob(e, path, Handle{}));
    if (!b || b->state != AssetState::Ready) return false;
    *data = b->data;
    *size = b->size;
    return true;
}

// The .mok in: its textures asked for; all in, built (again, when a generation moved).
void advance(Engine& e, Model3State_& s, Handle h, Model3Record& m) {
    const BlobAsset* b = asset_blob(e, m.blob);
    if (!b || b->state == AssetState::Pending) return;
    if (b->state == AssetState::Failed) { fail(e, s, h, m, b->error, "the file"); return; }
    u32 seen = b->generation + 1;
    for (Handle t : m.textures) {
        const BlobAsset* tb = asset_blob(e, t);
        if (!tb || tb->state == AssetState::Pending) return;
        seen += tb->generation;
    }
    if (m.pub.state != Model3State::Pending && seen == m.seen) return;

    // The bytes 16-aligned for the reader, then its textures asked for.
    Allocator* a = s.general;
    u8* bytes = (u8*)alloc_in(a, b->size + 16, 16);
    if (!bytes) {
        m.seen = seen;
        fail(e, s, h, m, AssetError::Read, "no memory for a copy of its bytes");
        return;
    }
    memcpy(bytes, b->data, b->size);
    MokView v;
    const char* why = nullptr;
    if (!mok_read(bytes, b->size, &v, &why)) {
        free_in(a, bytes, b->size + 16);
        m.seen = seen;
        fail(e, s, h, m, AssetError::Parse, why);
        return;
    }
    bool asked = false;
    for (const MokMaterial& mm : v.materials) {
        const MokTexture* ts[5] = {&mm.base_color_tex, &mm.metal_rough_tex, &mm.normal_tex, &mm.occlusion_tex, &mm.emissive_tex};
        for (const MokTexture* t : ts) {
            if (t->path == kMokNone) continue;
            Handle tb = asset_load_blob(e, v.str(t->path), Handle{});
            bool have = false;
            for (Handle x : m.textures) have |= x == tb;
            if (tb.is_null() || have) continue;
            asset_ref(e, tb);
            m.textures.push(tb);
            asked = true;
        }
    }
    if (asked) { free_in(a, bytes, b->size + 16); return; } // built once they are in

    ReadCtx rc{&e};
    Model3 built;
    bool ok = model3_build(renderer_get(e), bytes, b->size, read_texture, &rc, built, &why);
    free_in(a, bytes, b->size + 16);
    m.seen = seen;
    if (!ok) { fail(e, s, h, m, AssetError::Parse, why); return; }
    bool again = m.pub.state == Model3State::Ready;
    model3_free(renderer_get(e), m.pub.model); // the rows spawned from it draw nothing until spawned again
    m.pub.model = built;
    m.pub.state = Model3State::Ready;
    m.told = false;
    ++s.built;
    if (again) {
        ++m.pub.generation;
        KV_INFO("model3", "model '%s' built again (generation %u)", m.path.c_str(), m.pub.generation);
        e.events.emit(AssetReloaded{h});
    } else {
        KV_INFO("model3", "model '%s' ready: %u nodes, %u primitives, %u materials, %u textures", m.path.c_str(), built.nodes.len,
                built.primitives.len, built.materials.len, built.textures.len);
        e.events.emit(AssetReady{h});
    }
}

// Phase Frame, main thread: the models whose files are in, built.
void model3_load_system(TickContext& ctx) {
    KV_ZONE("model3.load");
    Model3State_& s = ctx.state_as<Model3State_>();
    Engine& e = *ctx.engine;
    for (u32 i = 0; i < s.models.len; ++i)
        if (s.models.is_alive(i)) advance(e, s, s.models.handle_at(i), s.models.items[i]);
}

bool model3_startup(Engine& e, ModuleInstance& self) {
    Model3State_* s = arena_push<Model3State_>(self.arena);
    if (!s) return false;
    s->general = &self.general;
    s->by_path.init(&self.general);
    kv_handle_kind_desc desc{};
    desc.name = "model3.model"; desc.type_key = type_key<Model3Record>(); desc.ctx = s;
    desc.resolve = rec_resolve; desc.describe = rec_describe; desc.flags = KV_HANDLE_GENERATIONAL;
    desc.name_of = rec_name_of; desc.find_name = rec_find_name;
    s->kind = handle_kind_register(desc);
    if (!s->kind) return false;
    s->models.use_kind(s->kind);
    if (!s->models.init(1024, self.general.tag)) return false;
    AssetKindDesc k;
    k.kind = s->kind; k.refs = rec_refs; k.state = rec_state; k.path = rec_path; k.retire = rec_retire; k.user = s;
    if (!asset_kind_register(e, k)) return false;
    self.set_state(s);
    return true;
}

void model3_shutdown(Engine& e, ModuleInstance& self) {
    Model3State_* s = self.state_as<Model3State_>();
    if (!s) return;
    asset_kind_unregister(e, s->kind);
    for (u32 i = 0; i < s->models.len; ++i) {
        if (!s->models.is_alive(i)) continue;
        release(e, s->models.items[i]);
        s->models.items[i].path.free();
    }
    KV_INFO("model3", "%u models built, %u failed", s->built, s->failed);
    kv_handle_kind_unregister(s->kind);
    s->by_path.free();
    s->models.free();
}

constinit const ResourceDesc k_resources[] = {{".models"}};
constinit const SystemDesc   k_systems[]   = {
    {.name = ".load", .phase = Phase::Frame, .fn = model3_load_system, .writes = ".models", .main_thread = true, .runs = RunWhen::Always},
};

} // namespace

KV_MODULE_DEFINE(model3_module) = {
    .name      = "model3",
    .resources = k_resources,
    .systems   = k_systems,
    .startup   = model3_startup,
    .shutdown  = model3_shutdown,
    .memory    = {.reserve = 16 * 1024},
};

Handle model3_load(Engine& e, const char* path) {
    Model3State_* s = state(e);
    if (!s || !path) { KV_ERROR("model3", "cannot load model '%s': model3 is not up", path ? path : "?"); return Handle{}; }
    LocalPath key_;
    path = asset_path_key(path, key_);
    Handle h = s->by_path.find(path, rec_path_of, s);
    if (!h.is_null()) return h;
    Model3Record m{};
    m.path.set(path, s->general);
    m.textures.alloc = s->general;
    h = s->models.create(m);
    if (h.is_null()) { m.path.free(); return h; }
    s->by_path.add(path, h);
    Model3Record* rec = s->models.get(h);
    rec->blob = asset_load_blob(e, path, Handle{});
    asset_ref(e, rec->blob);
    asset_scope_add(e, asset_scope_global(e), h);
    return h;
}

const Model3Asset* model3_asset(Engine& e, Handle model) {
    Model3State_* s = state(e);
    Model3Record* m = s ? s->models.get(model) : nullptr;
    return m ? &m->pub : nullptr;
}

} // namespace kv
