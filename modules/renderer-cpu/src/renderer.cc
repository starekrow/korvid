// renderer-cpu: making and ending the renderer, and the contract's rb_ steps
// (korvid/render/core/core.h). Milestone 1 of docs/PRDs/CPU-Renderer-PRD.md: the seam proved
// with a backend that clears its target to the view's color, presents it through the
// window's software surface, and takes screenshots; headless with no window. The sort, the
// tiles and the pixels arrive in milestone 2.
#include "renderer_internal.h"
#include "korvid/renderer-cpu/module.h"
#include "korvid/core/engine.h"
#include "korvid/core/format.h"
#include "korvid/core/job.h"
#include "korvid/core/memory.h"
#include "korvid/core/time.h"
#include "korvid/platform/module.h"
#include "korvid/platform_hid/host_window.h"
#include "korvid/platform_hid/module.h"
#include <stdlib.h>
#include <string.h>

namespace kv { namespace KV_RB_NS {

namespace {

void cpu_free(Renderer* r, Buffer& b) {
    if (b.data) free_in(r->general, b.data, b.size);
    b = Buffer{};
}

} // namespace

bool cpu_alloc(Renderer* r, u64 bytes, Buffer& out) {
    out = Buffer{};
    if (!bytes) return true;
    out.data = (u8*)alloc_in(r->general, (usize)bytes, 16);
    if (!out.data) { KV_ERROR(KV_RB_NAME, "out of memory for %llu bytes", (unsigned long long)bytes); return false; }
    memset(out.data, 0, (usize)bytes);
    out.size = bytes;
    return true;
}

// ---- lifetime -------------------------------------------------------------------------------

Renderer* renderer_create(Engine& engine, const RendererDesc& desc) {
    RendererCpuState* owner = engine_module_state_as<RendererCpuState>(engine, "renderer-cpu");
    if (!owner) { KV_ERROR(KV_RB_NAME, "renderer-cpu module is not started"); return nullptr; }
    if (owner->renderer) { KV_ERROR(KV_RB_NAME, "a renderer already exists"); return nullptr; }
    Allocator* ga = owner->general;
    Renderer* r = (Renderer*)ga->alloc(ga, sizeof(Renderer), alignof(Renderer));
    if (!r) { KV_ERROR(KV_RB_NAME, "no memory for the renderer"); return nullptr; }
    *r = Renderer{};
    r->general    = ga;
    r->owner_slot = &owner->renderer;
    owner->renderer = reinterpret_cast<kv::Renderer*>(r); // the public, opaque type: render's dispatcher reads its first byte
    for (FrameInFlight& f : r->frames) { f.garbage.alloc = ga; f.dirty_slots.alloc = ga; }
    if (desc.native_window) {
        r->window = platform_window(engine);
        if (!r->window || r->window->native_handle() != desc.native_window) {
            KV_ERROR(KV_RB_NAME, "the window to draw into is not the platform's");
            renderer_destroy(r);
            return nullptr;
        }
    }
    if (platform_io(engine)) r->base_path = platform_base_dir(engine); // the platform is up
    r->start_time  = time_now();
    r->validation  = desc.validation;
    r->vsync       = desc.vsync;
    r->transparent = desc.transparent;
    if (desc.transparent) KV_INFO(KV_RB_NAME, "a transparent window: this renderer draws no alpha yet, and presents it opaque");
    r->want_width  = desc.width;
    r->want_height = desc.height;

    bool ok = rc_create_pools(r);
    ok = ok && rb_create_tables(r, desc.sprite_rows > kInitialSpriteRows ? desc.sprite_rows : kInitialSpriteRows);
    ok = ok && cpu_alloc(r, sizeof(GpuMaterial) * kMaxMaterials, r->material_table);
    ok = ok && cpu_alloc(r, sizeof(u32) * (2 * kBucketCount + 4), r->sort_meta); // totals, starts, visible: the GPU's layout
    r->quads.alloc = r->bin_counts.alloc = r->bin_items.alloc = ga;
    r->ui.alloc = r->draws.alloc = ga;
    r->shader_textures.alloc = ga;
    r->game_shaders = desc.cpu_shaders;
    r->scale_setting = desc.cpu_scale;
    r->quality = desc.cpu_quality;
    if (const char* q = getenv("KV_CPU_QUALITY")) {
        if (!cpu_quality_parse(q, &r->quality)) KV_WARN(KV_RB_NAME, "KV_CPU_QUALITY=%s is not fast or good: ignored", q);
    }
    if (const char* sc = getenv("KV_CPU_SCALE")) r->scale_setting = !strcmp(sc, "auto") ? 0u : (u32)atoi(sc);
    if (r->scale_setting > 8) r->scale_setting = 8;
    r->tile_hash.alloc = ga;
    r->quantize8 = getenv("KV_CPU_TARGET8") != nullptr;
    const char* cache = getenv("KV_CPU_TILE_CACHE");
    r->tile_cache = !(cache && cache[0] == '0');
    if (const char* st = getenv("KV_CPU_STATS")) {
        r->stats = true;
        int every = atoi(st);
        if (every > 1) r->stat_every = (u32)every;
    }
    for (FrameInFlight& f : r->frames) ok = ok && cpu_alloc(r, sizeof(f32) * 4 * kLayerCount, f.layers);
    ok = ok && rc_ring_init(r, kInitialRingBytes);
    ok = ok && rc_create_defaults(r);
    if (!ok) {
        renderer_destroy(r);
        return nullptr;
    }
    // The surface's vsync, where the system has it: then the presents pace the frames.
    r->display_paced = r->window && desc.vsync && r->window->software_vsync(true);
    if (r->window) KV_INFO(KV_RB_NAME, "renderer up: into the window's software surface, %s", r->display_paced ? "vsync" : "paced by the frame loop");
    else KV_INFO(KV_RB_NAME, "renderer up: headless, %ux%u", r->want_width, r->want_height);
    return r;
}

void renderer_destroy(Renderer* r) {
    if (!r) return;
    free_in(mem_general(), r->check_keys, sizeof(f32) * (r->check_rows ? r->check_rows : 1));
    r->check_keys = nullptr;
    if (r->presenting && r->window) r->window->present_software();
    for (Surface& s : r->surfaces) if (s.live) { rb_surface_destroy(r, s); s.live = false; }
    for (FrameInFlight& f : r->frames) {
        f.garbage_owned = f.garbage.len; // nothing is in flight: all of it
        rc_run_garbage(r, f);
        cpu_free(r, f.layers);
        cpu_free(r, f.ui);
        f.garbage.free();
        f.dirty_slots.free();
    }
    for (u32 i = 0; i < r->textures.len; ++i) {
        if (!r->textures.is_alive(i)) continue;
        cpu_free(r, r->textures.items[i].pixels);
        for (Buffer& b : r->textures.items[i].mips) cpu_free(r, b);
    }
    cpu_free(r, r->tables.sprites);
    cpu_free(r, r->tables.sorted);
    cpu_free(r, r->tables.bucket_of);
    cpu_free(r, r->sort_meta);
    r->quads.free();
    r->ui.free();
    r->draws.free();
    r->tile_hash.free();
    r->shader_textures.free();
    cpu_free(r, r->post.world);
    r->bin_counts.free();
    r->bin_items.free();
    cpu_free(r, r->material_table);
    cpu_free(r, r->ring.buf);
    cpu_free(r, r->headless);
    cpu_free(r, r->own);
    cpu_free(r, r->xmap);
    cpu_free(r, r->shot_buffer);
    cpu_free(r, r->check_buffer);
    rc_free_pools(r);
    KV_INFO(KV_RB_NAME, "renderer down after %llu frames, %llu deltas, %llu rows uploaded, ring peak %llu KB (%u grows)",
            (unsigned long long)r->frame_count, (unsigned long long)r->world.deltas_applied, (unsigned long long)r->rows_uploaded,
            (unsigned long long)(r->ring.peak / 1024), r->ring.grows);
    if (r->checks_passed || r->checks_failed) KV_INFO(KV_RB_NAME, "sort checks: %u passed, %u failed", r->checks_passed, r->checks_failed);
    if (r->owner_slot) *r->owner_slot = nullptr;
    Allocator* ga = r->general;
    ga->free(ga, r, sizeof(Renderer));
}

Renderer* renderer_get(Engine& engine) {
    RendererCpuState* s = engine_module_state_as<RendererCpuState>(engine, "renderer-cpu");
    return s ? reinterpret_cast<Renderer*>(s->renderer) : nullptr;
}

// The CPU can always draw.
bool renderer_probe(const char** why) {
    *why = "";
    return true;
}

bool renderer_set_surface(Renderer* r, void* native_window) {
    if (!r) return false;
    if (r->presenting && r->window) { r->window->present_software(); r->presenting = false; }
    if (!native_window) r->window = nullptr; // headless until a window comes back
    return true;
}

void renderer_resize(Renderer* r, u32 width, u32 height) {
    if (!r) return;
    r->want_width  = width;
    r->want_height = height;
}

// ---- resources ------------------------------------------------------------------------------

void* rb_buffer_ptr(const RbBuffer& b) { return b.data; }

void rb_buffer_retire(Renderer* r, RbBuffer& b) {
    if (b.data) rc_defer(r, b);
    b = Buffer{};
}

bool rb_ring_buffer(Renderer* r, u64 bytes, RbBuffer& out) { return cpu_alloc(r, bytes, out); }

void rb_garbage_destroy(Renderer* r, const RbGarbage& g) {
    if (g.data) free_in(r->general, g.data, g.size);
}

bool rb_texture_create(Renderer* r, Texture& t) {
    rb_buffer_retire(r, t.pixels);
    for (Buffer& b : t.mips) rb_buffer_retire(r, b);
    for (u32 i = 1, w = t.width, h = t.height; i < t.levels; ++i) {
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
        if (!cpu_alloc(r, (u64)w * h * 4, t.mips[i - 1])) return false;
    }
    t.resident = false;
    t.version = ++r->texture_version;
    return cpu_alloc(r, (u64)t.width * t.height * 4, t.pixels);
}

// A frame never runs while the API is called, so a texture's pixels are copied at once.
bool rb_stage_texture(Renderer* r, u32, Texture& t, const u8* pixels) {
    if (!t.pixels.data) return false;
    memcpy(t.pixels.data, pixels, (usize)t.width * t.height * 4);
    t.resident = true;
    t.version = ++r->texture_version;
    return true;
}

bool rb_stage_texture_region(Renderer* r, u32, Texture& t, const u8* pixels, u32 x, u32 y, u32 w, u32 h) {
    if (!t.pixels.data || x + w > t.width || y + h > t.height) return false;
    for (u32 row = y; row < y + h; ++row) {
        usize at = ((usize)row * t.width + x) * 4;
        memcpy(t.pixels.data + at, pixels + at, (usize)w * 4);
    }
    t.resident = true;
    t.version = ++r->texture_version;
    return true;
}

bool rb_stage_texture_level(Renderer* r, u32, Texture& t, u32 level, const u8* pixels) {
    if (level == 0 || level >= t.levels || !t.mips[level - 1].data) return false;
    memcpy(t.mips[level - 1].data, pixels, (usize)t.mips[level - 1].size);
    t.version = ++r->texture_version;
    return true;
}

void rb_defer_destroy_texture(Renderer* r, Texture& t) {
    rb_buffer_retire(r, t.pixels);
    for (Buffer& b : t.mips) rb_buffer_retire(r, b);
    t.resident = false;
}

// A game shader's CPU form (shader.h's order: the game's, then Slang's). None: false, and the
// core draws its materials with their blend's pipeline, as a GPU does with a shader that will
// not load. Skipped on purpose (the fast path): the same, said once and not as an error.
bool rb_game_pipe_load(Renderer* r, GamePipe& gp) {
    bool skipped = !r->game_shaders;
    gp.fn = skipped ? nullptr : cpu_shader_find(name_str(gp.shader), &skipped);
    if (skipped) {
        KV_INFO(KV_RB_NAME, "game shader '%s' skipped: its sprites draw with the engine's", name_str(gp.shader));
        gp.failed = true;
        return true;
    }
    return gp.fn != nullptr;
}

bool rb_post_set(Renderer* r, i32 layer, Name shader) {
    PostPass& p = r->post;
    p.layer = layer;
    if (shader == p.shader) return !p.failed;
    p.shader = shader;
    p.failed = false;
    p.fn = nullptr;
    if (shader.is_null()) {
        cpu_free(r, p.world);
        p.world_width = p.world_height = 0;
        return true;
    }
    bool skipped = !r->game_shaders;
    p.fn = skipped ? nullptr : cpu_shader_find(name_str(shader), &skipped);
    if (!p.fn) {
        p.failed = true;
        if (skipped) KV_INFO(KV_RB_NAME, "post shader '%s' skipped: the frame is drawn without it", name_str(shader));
        else KV_ERROR(KV_RB_NAME, "post shader '%s' has no CPU form: the frame is drawn without it", name_str(shader));
        return false;
    }
    return true;
}

bool rb_create_tables(Renderer* r, u32 rows) {
    u32 capacity = (rows + kBlockRows - 1) / kBlockRows * kBlockRows;
    Buffer sprites, sorted, bucket_of;
    if (!cpu_alloc(r, (u64)capacity * sizeof(GpuSprite), sprites) || !cpu_alloc(r, (u64)capacity * sizeof(u32), sorted) ||
        !cpu_alloc(r, (u64)capacity * sizeof(u32), bucket_of)) {
        cpu_free(r, sprites);
        cpu_free(r, sorted);
        return false;
    }
    // The rows come over whole: the core marks every row dirty when the tables grow.
    rb_buffer_retire(r, r->tables.sprites);
    rb_buffer_retire(r, r->tables.sorted);
    rb_buffer_retire(r, r->tables.bucket_of);
    r->tables.capacity  = capacity;
    r->tables.sprites   = sprites;
    r->tables.sorted    = sorted;
    r->tables.bucket_of = bucket_of;
    return true;
}

// ---- the frame ------------------------------------------------------------------------------

bool rb_frame_wait(Renderer*, FrameInFlight&, f64*) { return true; } // the last frame ended inside its own renderer_render
void rb_frame_slot(Renderer*, FrameInFlight&, u32) {}               // textures are read where they are

// The window's pixels per drawn pixel, each way, for this frame.
static u32 frame_scale(const Renderer* r) {
    u32 s = r->scale_setting;
    if (!s) {
        f32 ps = r->window ? r->window->pixel_scale() : 1.0f;
        s = ps >= 2.0f ? (u32)ps : 1u; // rounded down: a display at 1.5x draws every pixel, at 2x or 3x its units
    }
    return s < 1 ? 1 : s > 8 ? 8 : s;
}

bool rb_frame_acquire(Renderer* r, FrameInFlight& f, f64*) {
    f.have_image = false;
    f.width = f.height = 0;
    r->target = nullptr;
    r->copy_out = false;
    if (r->main_skipped) return true; // only other windows draw this frame
    if (r->window) {
        u32 W = r->window->width(), H = r->window->height();
        u32 s = frame_scale(r);
        u32 tw = s > 1 ? (W + s - 1) / s : 0, th = s > 1 ? (H + s - 1) / s : 0;
        if (s > 1 && (tw < 16 || th < 16)) { s = 1; tw = th = 0; } // a window too small to divide
        r->window->software_size(tw, th);
        HostWindow::SoftwareFrame sf;
        if (!r->window->software_frame(&sf) || !sf.width || !sf.height) return true; // no image: the frame still takes its uploads
        r->presenting = true;
        r->scale = s;
        bool scaled_by_window = s > 1 && sf.width == tw && sf.height == th;
        r->logical_width  = scaled_by_window ? W : sf.width;
        r->logical_height = scaled_by_window ? H : sf.height;
        if (s > 1 && !scaled_by_window) { // the window's size: drawn smaller here, scaled up at the present
            tw = (sf.width + s - 1) / s;
            th = (sf.height + s - 1) / s;
        } else {
            tw = sf.width;
            th = sf.height;
        }
        r->copy_out = (s > 1 && !scaled_by_window) || sf.rotates;
        if (r->copy_out) {
            u64 bytes = (u64)tw * th * 4;
            if (r->own.size < bytes) {
                cpu_free(r, r->own);
                if (!cpu_alloc(r, bytes, r->own)) { r->window->present_software(); r->presenting = r->copy_out = false; return false; }
            }
            if (sf.rotates && !r->told_rotates) KV_INFO(KV_RB_NAME, "the window's frames rotate: drawn into a target of the renderer's, copied at each present");
            r->told_rotates   = r->told_rotates || sf.rotates;
            r->window_pixels  = sf.pixels;
            r->window_width   = sf.width;
            r->window_height  = sf.height;
            r->window_pitch   = sf.pitch;
            r->target         = r->own.data;
            r->target_pitch   = tw * 4;
        } else {
            r->target         = sf.pixels;
            r->target_pitch   = sf.pitch;
        }
        r->target_width  = tw;
        r->target_height = th;
        r->target_rgba = sf.rgba;
        if (r->scale != r->logged_scale || r->logical_width != r->logged_width) {
            if (r->scale > 1)
                KV_INFO(KV_RB_NAME, "drawing at 1/%u of the window's pixels: %ux%u for %ux%u, scaled up %s", r->scale, r->target_width,
                        r->target_height, r->logical_width, r->logical_height, scaled_by_window ? "by the window" : "here");
            else if (r->logged_scale > 1)
                KV_INFO(KV_RB_NAME, "drawing at the window's pixels: %ux%u", r->target_width, r->target_height);
            r->logged_scale = r->scale;
            r->logged_width = r->logical_width;
        }
        f.have_image = true;
        f.width  = r->logical_width;
        f.height = r->logical_height;
        return true;
    } else {
        u32 w = r->want_width, h = r->want_height;
        if (!w || !h) return true;
        u64 bytes = (u64)w * h * 4;
        if (r->headless.size < bytes) {
            cpu_free(r, r->headless);
            if (!cpu_alloc(r, bytes, r->headless)) return false;
        }
        r->target        = r->headless.data;
        r->target_width  = w;
        r->target_height = h;
        r->target_pitch  = w * 4;
        r->target_rgba   = false;
        r->scale = 1;
        r->logical_width  = w;
        r->logical_height = h;
    }
    f.have_image = true;
    f.width  = r->target_width;
    f.height = r->target_height;
    return true;
}

bool rb_frame_submit(Renderer*, FrameInFlight&) { return true; } // it ran as it was recorded

// The drawn frame into the window's: row by row at the same size, else scaled up,
// nearest-neighbour (a window row from its source row, or a copy of the row above when they
// share one).
struct UpscaleJob {
    const u8* src;
    u32       src_width, src_height, src_pitch;
    u8*       dst;
    u32       dst_width, dst_height, dst_pitch;
    const u32* xmap;
};

static void upscale_rows(u32, u32 begin, u32 end, void* user) {
    const UpscaleJob& j = *(const UpscaleJob*)user;
    u32 prev = ~0u;
    for (u32 y = begin; y < end; ++y) {
        u32 sy = (u32)((u64)y * j.src_height / j.dst_height);
        u32* d = (u32*)(j.dst + (usize)y * j.dst_pitch);
        if (sy == prev) { memcpy(d, j.dst + (usize)(y - 1) * j.dst_pitch, (usize)j.dst_width * 4); continue; }
        const u32* s = (const u32*)(j.src + (usize)sy * j.src_pitch);
        if (!j.xmap) memcpy(d, s, (usize)j.dst_width * 4);
        else for (u32 x = 0; x < j.dst_width; ++x) d[x] = s[j.xmap[x]];
        prev = sy;
    }
}

static void copy_out(Renderer* r) {
    u32 ww = r->window_width;
    bool same = ww == r->target_width && r->window_height == r->target_height;
    if (!same && (r->xmap_from != r->target_width || r->xmap_to != ww)) {
        cpu_free(r, r->xmap);
        if (!cpu_alloc(r, (u64)ww * sizeof(u32), r->xmap)) { r->xmap_from = r->xmap_to = 0; return; }
        u32* m = (u32*)r->xmap.data;
        for (u32 x = 0; x < ww; ++x) m[x] = (u32)((u64)x * r->target_width / ww);
        r->xmap_from = r->target_width;
        r->xmap_to   = ww;
    }
    UpscaleJob j{r->target, r->target_width, r->target_height, r->target_pitch,
                 r->window_pixels, ww, r->window_height, r->window_pitch, same ? nullptr : (const u32*)r->xmap.data};
    jobs_run(r->window_height, 64, upscale_rows, &j, "cpu.copy_out");
}

bool rb_frame_present(Renderer* r, FrameInFlight&, f64*) {
    f64 t0 = r->stats ? time_now() : 0.0;
    if (r->presenting && r->copy_out) copy_out(r);
    if (r->presenting && r->window) r->window->present_software();
    if (r->stats) r->stat_present += time_now() - t0;
    r->presenting = false;
    return true;
}

bool rb_frame_finish(Renderer*, FrameInFlight&) { return true; }

// ---- other windows' surfaces ------------------------------------------------------------

// A surface is a HostWindow (RendererDesc::native_window's kind here) drawn at its own pixels:
// no render scale, no tile cache, its software frame held from acquire to present.
bool rb_surface_create(Renderer*, Surface& s) {
    s.window = (HostWindow*)s.native;
    s.frame = CpuTarget{};
    return s.window != nullptr;
}

void rb_surface_destroy(Renderer*, Surface& s) {
    if (s.frame.pixels && s.window) s.window->present_software(); // let go of a frame still held
    s.frame = CpuTarget{};
    s.window = nullptr;
}

bool rb_surface_acquire(Renderer*, FrameInFlight&, Surface& s, f64*) {
    s.have_image = false;
    s.frame = CpuTarget{};
    if (!s.window) return true;
    s.window->software_size(0, 0);
    HostWindow::SoftwareFrame sf;
    if (!s.window->software_frame(&sf)) return true;
    if (!sf.width || !sf.height) { s.window->present_software(); return true; }
    s.frame = CpuTarget{sf.pixels, sf.width, sf.height, sf.pitch, sf.rgba};
    s.have_image = true;
    s.width  = s.frame.width;
    s.height = s.frame.height;
    return true;
}

bool rb_surface_present(Renderer* r, FrameInFlight&, Surface& s, f64*) {
    f64 t0 = r->stats ? time_now() : 0.0;
    if (s.frame.pixels && s.window) s.window->present_software();
    s.frame = CpuTarget{};
    if (r->stats) r->stat_present += time_now() - t0;
    return true;
}

bool rb_record_begin(Renderer* r, FrameInFlight&) {
    if (r->stats) r->record_start = time_now();
    return true;
}
void rb_upload_begin(Renderer*, FrameInFlight&) {}

void rb_copy_rows(Renderer*, FrameInFlight&, RbBuffer& table, const RingSpan& span, u64 offset, u64 bytes) {
    if (table.data && offset + bytes <= table.size) memcpy(table.data + offset, span.ptr, (usize)bytes);
}

void rb_upload_end(Renderer*, FrameInFlight&) {}

// The world image for a frame of this size, when the post shader is on.
bool rb_post_prepare(Renderer* r, u32 width, u32 height) {
    PostPass& p = r->post;
    // The world image is the target's size: smaller than the window's (`width`, `height`)
    // at a render scale.
    if (r->target) { width = r->target_width; height = r->target_height; }
    if (p.shader.is_null() || p.failed || !p.fn || !width || !height) return false;
    if (p.world_width != width || p.world_height != height) {
        cpu_free(r, p.world);
        p.world_width = p.world_height = 0;
        if (!cpu_alloc(r, (u64)width * height * 4 * sizeof(u16), p.world)) return false;
        p.world_width = width;
        p.world_height = height;
    }
    return true;
}

void rb_read_window(Renderer* r, FrameInFlight&) {
    if (!r->target) return;
    u64 bytes = (u64)r->target_width * r->target_height * 4;
    if (r->shot_buffer.size < bytes) {
        cpu_free(r, r->shot_buffer);
        if (!cpu_alloc(r, bytes, r->shot_buffer)) { r->shot_pending = false; return; }
    }
    for (u32 y = 0; y < r->target_height; ++y)
        memcpy(r->shot_buffer.data + (usize)y * r->target_width * 4, r->target + (usize)y * r->target_pitch, (usize)r->target_width * 4);
    r->shot_width    = r->target_width;
    r->shot_height   = r->target_height;
    r->shot_pitch    = r->target_width * 4;
    r->shot_rgba     = r->target_rgba;
    r->shot_pending  = false;
    r->shot_recorded = true;
}


bool rb_record_end(Renderer* r, FrameInFlight&) {
    if (r->stats) r->stat_record += time_now() - r->record_start;
    return true;
}

} } // namespace kv::KV_RB_NS
