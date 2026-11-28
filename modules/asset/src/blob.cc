#include "korvid/asset/blob.h"
#include "korvid/core/format.h"
#include "korvid/core/engine.h"
#include "korvid/core/hash.h"
#include "korvid/core/log.h"
#include "korvid/core/utf8.h"
#include "korvid/platform/io.h"
#include "asset_internal.h"
#include <string.h>

namespace kv {

namespace {

void* blob_resolve(kv_handle h, void* ctx) { return ((AssetState_*)ctx)->blobs.get(Handle{h}); }
const char* blob_path_of(void* ctx, Handle h) { auto* a = ((AssetState_*)ctx)->blobs.get(h); return a ? a->path.c_str() : nullptr; }
const char* blob_name_of(kv_handle h, void* ctx) { return blob_path_of(ctx, Handle{h}); }
kv_handle blob_find_name(const char* name, void* ctx) {
    LocalPath k;
    return ((AssetState_*)ctx)->blob_by_path.find(asset_path_key(name, k), blob_path_of, ctx).bits;
}
int blob_describe(kv_handle h, void* ctx, char* out, size_t cap) {
    BlobAsset* b = ((AssetState_*)ctx)->blobs.get(Handle{h});
    if (!b) return format(out, cap, "stale");
    const char* st = b->state == AssetState::Ready ? "ready" : b->state == AssetState::Failed ? "failed" : "pending";
    return format(out, cap, "'%s' %s %llu bytes", b->path.c_str(), st, (unsigned long long)b->size);
}

void fail_blob(Engine& e, AssetState_& s, Handle h, BlobAsset& b, AssetError err) {
    b.state = AssetState::Failed;
    b.error = err;
    b.io    = Handle{};
    ++s.blobs_failed;
    KV_WARN("asset", "'%s': %s", b.path.c_str(), asset_error_name(err));
    e.events.emit(AssetFailed{h, err});
}

// A read has landed (reaped): the first load's, or a reload's, which replaces the bytes when
// they changed and keeps them when the read failed.
void land(Engine& e, AssetState_& s, Handle h, BlobAsset& b, IoCompletion c) {
    bool re = b.reread;
    b.reread = false;
    if (c.status != IoStatus::Done) {
        AssetError err = c.not_found() ? AssetError::NotFound : AssetError::Read;
        if (re) asset_reload_failed(e, h, b.path.c_str(), err, nullptr);
        else fail_blob(e, s, h, b, err);
        return;
    }
    u64 hash = hash_bytes(c.bytes.data, c.bytes.size);
    if (re && hash == b.hash) { c.bytes.free(); asset_reload_unchanged(b.path.c_str()); return; }
    // The read's bytes are the blob's as they come: the file, a NUL after it, from s.general.
    free_in(s.general, b.data, b.size + 1); // a reload's old bytes; nothing on a first load
    b.data = c.bytes.data;
    b.size = c.bytes.size;
    b.hash = hash;
    if (re) { asset_reloaded(e, h, b.path.c_str(), b.generation); return; }
    b.state = AssetState::Ready;
    ++s.blobs_loaded;
    KV_INFO("asset", "'%s' ready: %llu bytes", b.path.c_str(), (unsigned long long)b.size);
    e.events.emit(AssetReady{h});
}

} // namespace

bool asset_blobs_init(Engine&, AssetState_& s, ModuleInstance& self) {
    s.blob_by_path.init(&self.general);
    kv_handle_kind_desc desc{};
    desc.name = "asset.blob"; desc.type_key = type_key<BlobAsset>(); desc.ctx = &s;
    desc.resolve = blob_resolve; desc.name_of = blob_name_of; desc.find_name = blob_find_name; desc.describe = blob_describe; desc.flags = KV_HANDLE_GENERATIONAL;
    s.blob_kind = handle_kind_register(desc);
    if (!s.blob_kind) return false;
    s.blobs.use_kind(s.blob_kind);
    return s.blobs.init(4096, self.general.tag);
}

void asset_blobs_shutdown(Engine& e, AssetState_& s) {
    IoQueue* io = platform_io(e);
    for (u32 i = 0; i < s.blobs.len; ++i) {
        if (!s.blobs.is_alive(i)) continue;
        BlobAsset& b = s.blobs.items[i];
        if (io && !b.io.is_null()) io->cancel(b.io);
        free_in(s.general, b.data, b.size + 1);
        b.path.free();
    }
    KV_INFO("asset", "%u blobs loaded, %u failed", s.blobs_loaded, s.blobs_failed);
    kv_handle_kind_unregister(s.blob_kind);
    s.blob_by_path.free();
    s.blobs.free();
}

// Phase PreSim, main thread: files that arrived become blobs, with a NUL after them.
void asset_blobs_pump(TickContext& ctx) {
    AssetState_& s = ctx.state_as<AssetState_>();
    Engine& e = *ctx.engine;
    IoQueue* io = platform_io(e);
    if (!io) return;
    asset_reap_orphans(e, s, s.blob_kind);
    for (u32 i = 0; i < io->completions(asset_io_owner(s.blob_kind)).len;) {
        IoCompletion c = io->completions(asset_io_owner(s.blob_kind))[i];
        if (!asset_is_kind(s, c.user, s.blob_kind)) { ++i; continue; }
        Handle h{c.user};
        BlobAsset* b = s.blobs.get(h);
        if (!b || b->io != c.request) { ++i; continue; }
        io->reap(c.request);
        b->io = Handle{};
        land(e, s, h, *b, c);
        asset_reread_after(e, s.general, h, asset_reread_of(*b));
    }
}

Handle blob_load(Engine& e, AssetState_& s, const char* path) {
    IoQueue* io = platform_io(e);
    if (!io || !path) { KV_ERROR("asset", "cannot load '%s': asset and platform must be up", path ? path : "?"); return Handle{}; }
    LocalPath key_;
    path = asset_path_key(path, key_);
    if (Handle existing = s.blob_by_path.find(path, blob_path_of, &s); !existing.is_null()) return existing;
    BlobAsset b{};
    b.path.set(path, s.general);
    Handle h = s.blobs.create(b);
    if (h.is_null()) { b.path.free(); return Handle{}; }
    s.blob_by_path.add(path, h);
    IoRequest req;
    req.path  = path;
    req.alloc = s.general;
    req.user  = h.bits;
    req.owner = asset_io_owner(h.kind());
    Handle iq = io->read_asset(req);
    BlobAsset* rec = s.blobs.get(h);
    if (iq.is_null()) { fail_blob(e, s, h, *rec, AssetError::Read); return h; }
    rec->io = iq;
    return h;
}

void blob_retire(Engine& e, AssetState_& s, Handle h) {
    BlobAsset* b = s.blobs.get(h);
    if (!b) return;
    IoQueue* io = platform_io(e);
    if (io && !b->io.is_null()) io->cancel(b->io);
    free_in(s.general, b->data, b->size + 1);
    s.blob_by_path.remove(b->path.c_str(), h);
    KV_INFO("asset", "'%s' retired", b->path.c_str());
    b->path.free();
    s.blobs.destroy(h);
}

Handle asset_load_blob(Engine& e, const char* path, Handle scope) {
    AssetState_* s = asset_state(e);
    if (!s) { KV_ERROR("asset", "cannot load '%s': the asset module is not up", path ? path : "?"); return Handle{}; }
    return asset_hold(*s, scope, blob_load(e, *s, path));
}

Handle asset_load_blob(Engine& e, const char* path) { return asset_load_blob(e, path, asset_scope_global(e)); }

const BlobAsset* asset_blob(Engine& e, Handle asset) {
    AssetState_* s = asset_state(e);
    return s ? s->blobs.get(asset) : nullptr;
}

} // namespace kv
