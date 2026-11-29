// Korvid asset_render: textures (korvid/asset_render/texture.h). A PNG read through the I/O
// queue, decoded and uploaded in the pump, the kind registered with the asset module.
#include "korvid/asset_render/texture.h"
#include "korvid/asset/reload.h"
#include "korvid/asset/scope.h"
#include "korvid/core/format.h"
#include "korvid/image/image.h"
#include "korvid/core/engine.h"
#include "korvid/core/hash.h"
#include "korvid/core/log.h"
#include "korvid/core/utf8.h"
#include "korvid/platform/io.h"
#include "korvid/render/renderer.h"
#include "asset_render_internal.h"
#include <string.h>

namespace kv {

namespace {

// A program's own pixels (asset_texture_set): a place no mount can take, never read.
bool pixels_path(const char* p) { return p && strncmp(p, "/pixels/", 8) == 0 && p[8]; }

void* asset_resolve(kv_handle h, void* ctx) { return ((AssetRenderState*)ctx)->textures.get(Handle{h}); }
const char* texture_path_of(void* ctx, Handle h) { auto* a = ((AssetRenderState*)ctx)->textures.get(h); return a ? a->path.c_str() : nullptr; }
const char* asset_name_of(kv_handle h, void* ctx) { return texture_path_of(ctx, Handle{h}); }
kv_handle asset_find_name(const char* name, void* ctx) {
    LocalPath k;
    return ((AssetRenderState*)ctx)->by_path.find(asset_path_key(name, k), texture_path_of, ctx).bits;
}
int asset_describe(kv_handle h, void* ctx, char* out, size_t cap) {
    TextureAsset* t = ((AssetRenderState*)ctx)->textures.get(Handle{h});
    if (!t) return format(out, cap, "stale");
    const char* st = t->state == AssetState::Ready ? "ready" : t->state == AssetState::Failed ? "failed" : "pending";
    return format(out, cap, "'%s' %s %ux%u", t->path.c_str(), st, t->width, t->height);
}

void fail_asset(Engine& e, AssetRenderState& s, Handle h, TextureAsset& t, AssetError err, const char* detail) {
    t.state = AssetState::Failed;
    t.error = err;
    t.io    = Handle{};
    ++s.failed;
    KV_WARN("asset_render", "'%s': %s%s%s", t.path.c_str(), asset_error_name(err), detail ? ": " : "", detail ? detail : "");
    e.events.emit(AssetFailed{h, err});
}

// A read of the file has landed (reaped): the first load's, or a reload's. A reload that
// cannot be used keeps the texture as it was; one whose bytes are the same does nothing.
void land(Engine& e, AssetRenderState& s, Renderer* r, Handle h, TextureAsset& t, IoCompletion c) {
    bool re = t.reread;
    t.reread = false;
    if (c.status != IoStatus::Done) {
        AssetError err = c.not_found() ? AssetError::NotFound : AssetError::Read;
        if (re) asset_reload_failed(e, h, t.path.c_str(), err, nullptr);
        else fail_asset(e, s, h, t, err, nullptr);
        return;
    }
    u64 hash = hash_bytes(c.bytes.data, c.bytes.size);
    if (re && hash == t.hash) { c.bytes.free(); asset_reload_unchanged(t.path.c_str()); return; }
    Image img; // PNG, JPEG or BMP, by the file's first bytes (engine slice 16, KR51)
    const char* why = nullptr;
    bool ok = image_decode(c.bytes.data, c.bytes.size, ImageOptions{}, s.general, img, &why);
    c.bytes.free();
    if (!ok) {
        if (re) asset_reload_failed(e, h, t.path.c_str(), AssetError::Decode, why);
        else fail_asset(e, s, h, t, AssetError::Decode, why);
        return;
    }
    // The same renderer texture, new pixels: a new size makes a new image behind the handle,
    // the old one destroyed once the frames in flight are done with it.
    bool uploaded = r && renderer_texture_upload(r, t.texture, img.width, img.height, img.rgba, (usize)img.width * img.height * 4);
    free_in(s.general, img.rgba, (usize)img.width * img.height * 4);
    if (!uploaded) {
        if (re) asset_reload_failed(e, h, t.path.c_str(), AssetError::Upload, nullptr);
        else fail_asset(e, s, h, t, AssetError::Upload, nullptr);
        return;
    }
    t.width  = img.width;
    t.height = img.height;
    t.hash   = hash;
    if (re) { asset_reloaded(e, h, t.path.c_str(), t.generation); return; }
    t.state = AssetState::Ready;
    ++s.loaded;
    KV_INFO("asset_render", "'%s' ready: %ux%u in slot %u", t.path.c_str(), t.width, t.height, renderer_texture_slot(r, t.texture));
    e.events.emit(AssetReady{h});
}

} // namespace

// Phase PreSim: completions reaped by the last platform pump become textures and events.
void asset_textures_pump(TickContext& ctx) {
    AssetRenderState& s = ctx.state_as<AssetRenderState>();
    Engine& e = *ctx.engine;
    IoQueue* io = platform_io(e);
    Renderer* r = renderer_get(e);
    if (!io) return;
    asset_render_reap_orphans(e, s, s.kind);
    // Scan what has finished, take what is ours. Reaping removes the entry, so the index
    // only advances past entries that stay.
    for (u32 i = 0; i < io->completions(asset_io_owner(s.kind)).len;) {
        IoCompletion c = io->completions(asset_io_owner(s.kind))[i];
        if (Handle{c.user}.kind() != s.kind) { ++i; continue; }
        Handle h{c.user};
        TextureAsset* t = s.textures.get(h);
        if (!t || t->io != c.request) { ++i; continue; } // retired (reaped below), or no longer awaited
        io->reap(c.request);
        t->io = Handle{};
        land(e, s, r, h, *t, c);
        if (TextureAsset* again = s.textures.get(h)) asset_reread_after(e, s.general, h, asset_reread_of(*again));
    }
}

namespace {

u32* texture_refs(void* user, Handle h) { TextureAsset* t = ((AssetRenderState*)user)->textures.get(h); return t ? &t->refs : nullptr; }
AssetState texture_state(void* user, Handle h) { TextureAsset* t = ((AssetRenderState*)user)->textures.get(h); return t ? t->state : AssetState::Failed; }
u64 texture_bytes(void* user, Handle h) { TextureAsset* t = ((AssetRenderState*)user)->textures.get(h); return t ? (u64)t->width * t->height * 4 : 0; }
const char* texture_path(void* user, Handle h) { return texture_path_of(user, h); }
void texture_retire(Engine& e, void* user, Handle h);
Handle texture_load(Engine& e, void*, const char* path, Handle scope) { return asset_load_texture(e, path, scope); }

u32 texture_reload(Engine& e, void* user, const char* path) {
    AssetRenderState& s = *(AssetRenderState*)user;
    if (!path) {
        u32 n = 0;
        for (u32 i = 0; i < s.textures.len; ++i)
            if (s.textures.is_alive(i) && !pixels_path(s.textures.items[i].path.c_str()) &&
                asset_reread(e, s.general, s.textures.handle_at(i), asset_reread_of(s.textures.items[i]))) ++n;
        return n;
    }
    LocalPath key_;
    path = asset_path_key(path, key_);
    if (pixels_path(path)) return 0; // a program's pixels have no file to read again
    Handle h = s.by_path.find(path, texture_path_of, &s);
    TextureAsset* t = s.textures.get(h);
    return t && asset_reread(e, s.general, h, asset_reread_of(*t)) ? 1 : 0;
}

} // namespace

bool asset_textures_init(Engine& e, AssetRenderState& s, ModuleInstance& self) {
    s.by_path.init(&self.general);
    kv_handle_kind_desc desc{};
    desc.name = "asset_render.texture"; desc.type_key = type_key<TextureAsset>(); desc.ctx = &s;
    desc.resolve = asset_resolve; desc.name_of = asset_name_of; desc.find_name = asset_find_name; desc.describe = asset_describe; desc.flags = KV_HANDLE_GENERATIONAL;
    s.kind = handle_kind_register(desc);
    if (!s.kind) return false;
    s.textures.use_kind(s.kind);
    if (!s.textures.init(4096, self.general.tag)) return false;
    AssetKindDesc k;
    k.kind = s.kind; k.refs = texture_refs; k.state = texture_state; k.bytes = texture_bytes; k.path = texture_path; k.retire = texture_retire;
    k.reload = texture_reload; k.suffix = ".png .jpg .jpeg .bmp"; k.load = texture_load; k.user = &s;
    if (!asset_kind_register(e, k)) { KV_ERROR("asset_render", "could not register textures with the asset module: is it up?"); return false; }
    return true;
}

void asset_textures_shutdown(Engine& e, AssetRenderState& s) {
    asset_kind_unregister(e, s.kind);
    // Renderer textures belong to the renderer and go with it; cancel reads still in flight.
    IoQueue* io = platform_io(e);
    for (u32 i = 0; i < s.textures.len; ++i) {
        if (!s.textures.is_alive(i)) continue;
        if (io && !s.textures.items[i].io.is_null()) io->cancel(s.textures.items[i].io);
        s.textures.items[i].path.free();
    }
    KV_INFO("asset_render", "%u textures loaded, %u failed", s.loaded, s.failed);
    kv_handle_kind_unregister(s.kind);
    s.by_path.free();
    s.textures.free();
}

Handle asset_load_texture(Engine& e, const char* path, Handle scope) {
    AssetRenderState* s = asset_render_state(e);
    if (!s) { KV_ERROR("asset_render", "cannot load '%s': asset_render is not up", path ? path : "?"); return Handle{}; }
    return asset_hold(e, scope, texture_load(e, *s, path));
}

Handle asset_load_texture(Engine& e, const char* path) { return asset_load_texture(e, path, asset_scope_global(e)); }

namespace {

void free_kept(AssetRenderState& s, TextureAsset& t) {
    usize n = (usize)t.width * t.height;
    if (t.pixels) free_in(s.general, (void*)t.pixels, n * 4);
    if (t.index) free_in(s.general, (void*)t.index, n);
    t.pixels = t.index = nullptr;
}

void texture_retire(Engine& e, void* user, Handle h) {
    AssetRenderState& s = *(AssetRenderState*)user;
    TextureAsset* t = s.textures.get(h);
    if (!t) return;
    free_kept(s, *t);
    IoQueue* io = platform_io(e);
    if (io && !t->io.is_null()) io->cancel(t->io); // its completion is reaped as an orphan
    if (Renderer* r = renderer_get(e)) renderer_texture_destroy(r, t->texture);
    s.by_path.remove(t->path.c_str(), h);
    KV_INFO("asset_render", "'%s' retired", t->path.c_str());
    t->path.free();
    s.textures.destroy(h);
}

} // namespace

namespace {

// `giving`: asset_texture_set's, which gives the pixels next, so a /pixels path is left
// Pending, not failed with its warning (KR64).
Handle texture_make(Engine& e, AssetRenderState& st, const char* path, bool giving) {
    AssetRenderState* s = &st;
    Renderer* r = renderer_get(e);
    IoQueue* io = platform_io(e);
    if (!r || !io || !path) { KV_ERROR("asset_render", "cannot load '%s': asset_render, the renderer and the platform must be up", path ? path : "?"); return Handle{}; }

    LocalPath key_;
    path = asset_path_key(path, key_);
    // The same path is the same asset.
    if (Handle existing = s->by_path.find(path, texture_path_of, s); !existing.is_null()) return existing;

    TextureAsset t{};
    t.path.set(path, s->general);
    t.state = AssetState::Pending;
    // The slot exists from now on and shows the placeholder; the upload brings the image.
    TextureDesc td;
    td.name = path;
    t.texture = renderer_texture_create(r, td);
    if (t.texture.is_null()) { t.path.free(); return Handle{}; }
    Handle h = s->textures.create(t);
    if (h.is_null()) { renderer_texture_destroy(r, t.texture); t.path.free(); return Handle{}; }
    s->by_path.add(path, h);

    if (pixels_path(path)) { // given by the program, not read: nothing there until it is
        if (giving) return h;
        TextureAsset* rec = s->textures.get(h);
        fail_asset(e, *s, h, *rec, AssetError::NotFound, "not given yet (asset_texture_set)");
        return h;
    }

    IoRequest req;
    req.path  = path;
    req.alloc = s->general;
    req.user  = h.bits;
    req.owner = asset_io_owner(h.kind());
    Handle iq = io->read_asset(req);
    if (iq.is_null()) {
        TextureAsset* rec = s->textures.get(h);
        fail_asset(e, *s, h, *rec, AssetError::Read, "could not submit");
        return h;
    }
    s->textures.get(h)->io = iq;
    return h;
}

} // namespace

Handle texture_load(Engine& e, AssetRenderState& st, const char* path) { return texture_make(e, st, path, false); }

Handle asset_texture_set(Engine& e, const char* path, const AssetPixels& px) {
    AssetRenderState* s = asset_render_state(e);
    Renderer* r = renderer_get(e);
    if (!s || !r) { KV_ERROR("asset_render", "cannot give '%s': asset_render and the renderer must be up", path ? path : "?"); return Handle{}; }
    LocalPath key_;
    const char* key = path ? asset_path_key(path, key_) : nullptr;
    if (!pixels_path(key)) { KV_ERROR("asset_render", "cannot give '%s': a program's pixels go under /pixels/", path ? path : "(null)"); return Handle{}; }
    u32 w = px.width, h = px.height;
    bool paletted = !px.rgba && px.index && px.palette && px.palette_count;
    if (!w || !h || w > 16384 || h > 16384 || (!px.rgba && !paletted)) {
        KV_ERROR("asset_render", "cannot give '%s': %ux%u, %s", key, w, h, px.rgba || paletted ? "not a size a texture takes" : "no pixels (rgba, or index and palette)");
        return Handle{};
    }
    usize n = (usize)w * h;
    // A palette image's colours, spread: what the texture shows. An index past the palette is black.
    const u8* rgba = px.rgba;
    u8* spread = nullptr;
    if (paletted) {
        spread = (u8*)alloc_in(s->general, n * 4);
        if (!spread) { KV_ERROR("asset_render", "cannot give '%s': out of memory", key); return Handle{}; }
        for (usize i = 0; i < n; ++i) {
            u32 v = px.index[i];
            if (v < px.palette_count) memcpy(spread + i * 4, px.palette + v * 4, 4);
            else { spread[i * 4] = spread[i * 4 + 1] = spread[i * 4 + 2] = 0; spread[i * 4 + 3] = 255; }
        }
        rgba = spread;
    }
    Handle hd = texture_make(e, *s, key, true); // found (Failed if a screen asked first), or made Pending
    TextureAsset* t = s->textures.get(hd);
    if (!t) { free_in(s->general, spread, n * 4); return Handle{}; }
    if (!t->held) { t->held = true; asset_hold(e, asset_scope_global(e), hd); } // held for the run
    bool was_ready = t->state == AssetState::Ready;
    bool same = was_ready && t->width == w && t->height == h;
    if (!same) free_kept(*s, *t);
    bool ok = same ? renderer_texture_update(r, t->texture, rgba, w, h, 0, 0, w, h)
                   : renderer_texture_upload(r, t->texture, w, h, rgba, n * 4);
    if (ok && px.keep) {
        if (!t->pixels) t->pixels = (const u8*)alloc_in(s->general, n * 4);
        if (t->pixels) memcpy((void*)t->pixels, rgba, n * 4);
        if (px.index && !t->index) t->index = (const u8*)alloc_in(s->general, n);
        if (px.index && t->index) memcpy((void*)t->index, px.index, n);
        else if (!px.index && t->index) { free_in(s->general, (void*)t->index, n); t->index = nullptr; }
    } else if (ok) {
        free_kept(*s, *t); // given without keep: nothing kept from before
    }
    free_in(s->general, spread, n * 4);
    if (!ok) { KV_ERROR("asset_render", "cannot give '%s': the upload failed", key); return hd; }
    t->width  = w;
    t->height = h;
    t->given  = true;
    t->error  = AssetError::None;
    if (was_ready) {
        ++t->generation; // not asset_reloaded: a visualizer gives sixty a second, and each is not news for the log
        e.events.emit(AssetReloaded{hd});
    } else {
        if (t->state == AssetState::Failed && s->failed) --s->failed;
        t->state = AssetState::Ready;
        ++s->loaded;
        KV_INFO("asset_render", "'%s' given: %ux%u in slot %u", key, w, h, renderer_texture_slot(r, t->texture));
        e.events.emit(AssetReady{hd});
    }
    return hd;
}

bool asset_texture_drop(Engine& e, const char* path) {
    AssetRenderState* s = asset_render_state(e);
    if (!s || !path) return false;
    LocalPath key_;
    const char* key = asset_path_key(path, key_);
    Handle h = s->by_path.find(key, texture_path_of, s);
    TextureAsset* t = s->textures.get(h);
    if (!t || !t->given) return false;
    free_kept(*s, *t);
    t->given = false;
    if (t->state == AssetState::Ready && s->loaded) --s->loaded;
    fail_asset(e, *s, h, *t, AssetError::NotFound, "dropped (asset_texture_drop)");
    return true;
}

const TextureAsset* asset_texture(Engine& e, Handle asset) {
    AssetRenderState* s = asset_render_state(e);
    return s ? s->textures.get(asset) : nullptr;
}

} // namespace kv
