// Korvid render core: the half of the renderer that is compiled into each backend, and the
// contract between the two (docs/PRDs/Engine-Slice-9-PRD.md). The core shares structure, it
// does not hide the backends: it is built inside the bound backend's library, after that
// backend's renderer_internal.h, and sees its types whole.
//
// How a backend takes part. Its src/render_core.cc (.mm for Metal) is two lines:
//
//     #include "renderer_internal.h"
//     #include "korvid/render/core/core.inl"
//
// Its renderer_internal.h, before it includes this header, defines four values:
//
//     KV_RB_NAME         "vulkan": the log channel and RenderCaps::backend
//     KV_RB_CLIP_Y_UP    0 or 1: whether clip space has y up, so the core flips the
//                        projections it pushes (ortho2d targets Vulkan's, y down)
//     KV_RB_SHADER_EXT   ".spv": what follows a compiled shader's name in <exe>/shaders/
//     KV_RB_SURFACE      the RendererSurface the backend draws into
//     KV_RB_FRAME_SCOPE  what opens the block a frame runs in: nothing, or Metal's
//                        @autoreleasepool
//
// and two types, each whatever the backend likes:
//
//     RbBuffer           a GPU buffer and, where it has one, its mapping (a struct, a pointer)
//     RbGarbage          one thing to destroy once the frame that last used it is done
//
// The core uses these for what they are and never asks which backend it is: there is no
// `#if` on a backend's name in the core.
//
// After this header the backend completes the records the core began, by deriving from
// them: plain data on plain data, no virtual anything. The core's functions use the core's
// part; the backend's files see one struct.
//
//     struct Texture       : TextureCore   { the image }
//     struct GamePipe      : GamePipeCore  { the module, the pipeline }
//     struct PostPass      : PostCore      { the target, the pipeline }
//     struct FrameInFlight : FrameCore     { the command buffer, the fence, the sets }
//     struct Surface       : SurfaceCore   { another window's swapchain, its images }
//     struct Renderer      : RenderCore    { the device and everything made from it }
//
// A backend's Renderer has, by these names, what the core's functions reach through it:
//
//     Pool<Texture> textures;                  slot = index; 0 is the default checkerboard
//     GamePipe      game_pipes[kGameSlots];
//     PostPass      post;
//     FrameInFlight frames[kFramesInFlight];
//     Surface       surfaces[kSurfaces];       0 unused: the main window's is the backend's own
//     GpuProfiler   gpu_prof;                  with `RendererGpuStats last`
//
// and its FrameInFlight has `RbBuffer layers`, the layers' offsets for the frame, mapped.
//
// and it defines the rb_ functions declared at the end of this header.
//
// The rules of the seam:
//   1. No templates over the backend, no virtual functions, no tables of function pointers.
//      Plain structs and plain functions: a name has one definition per backend namespace.
//      Each backend compiles this core in kv::KV_RB_NS; render's dispatcher (render/src/
//      dispatch.cc) defines renderer.h's functions once, as a switch over the backends bound
//      (docs/PRDs/CPU-Renderer-PRD.md, "Two backends in one build").
//   2. A function is the core's when its bodies in the backends are the same once the names
//      are normalised. If they are only alike, it stays in the backends.
//   3. The core does not reach into a backend's own state. The backends read and write the
//      core's fields freely: no accessors, no context structs.
//   4. The contract is at the height of a pass ("copy these rows", "draw this run of
//      buckets"), never of an API call.
//   5. What needs no GPU type is not here but in render's linked half (korvid/render/world.h),
//      where it has tests that run without a GPU. A piece that has to be argued into either
//      half is in the wrong one.
//
// Names: rw_ is the linked half's, rc_ this half's, rb_ a backend's.
#pragma once
#include "korvid/core/path.h"
#include "korvid/core/time.h"
#include "korvid/render/core/layout.h"
#include "korvid/render/core/api.h"
#include "korvid/render/world.h"

#ifndef KV_RB_NAME
#error "the backend's renderer_internal.h defines KV_RB_NAME before including korvid/render/core/core.h"
#endif
#ifndef KV_RB_CLIP_Y_UP
#error "the backend's renderer_internal.h defines KV_RB_CLIP_Y_UP (0 or 1)"
#endif
#ifndef KV_RB_SHADER_EXT
#error "the backend's renderer_internal.h defines KV_RB_SHADER_EXT"
#endif
#ifndef KV_RB_SURFACE
#error "the backend's renderer_internal.h defines KV_RB_SURFACE"
#endif
// KV_RB_UI, 1 when the backend draws the UI primitive (its rb_ui_* are real), 0 when they are
// stubs: renderer_caps says so, so a caller can leave the UI out. 0 unless the backend says.
#ifndef KV_RB_UI
#define KV_RB_UI 0
#endif
// KV_RB_PACED, 0 when the backend's present does not wait for the display: the frame loop
// paces it. An expression of the renderer `r` (the CPU's: whether its window's surface has
// vsync). 1 unless the backend says.
#ifndef KV_RB_PACED
#define KV_RB_PACED 1
#endif
#ifndef KV_RB_FRAME_SCOPE
#error "the backend's renderer_internal.h defines KV_RB_FRAME_SCOPE (empty, or @autoreleasepool)"
#endif
// KV_RB_NS, the namespace the backend's code and this core live in (kv::rb_vk), and KV_RB_ID,
// the byte its renderers start with, which render's dispatcher switches on
// (korvid/render/core/api.h names them).
#ifndef KV_RB_NS
#error "the backend's renderer_internal.h defines KV_RB_NS (its namespace in kv)"
#endif
#ifndef KV_RB_ID
#error "the backend's renderer_internal.h defines KV_RB_ID (a KV_RENDER_ID_ value of korvid/render/core/api.h)"
#endif

namespace kv { namespace KV_RB_NS {

struct Renderer;
struct Texture;
struct GamePipe;
struct FrameInFlight;
struct Surface;

// The API in this backend's namespace, declared before the core's code calls any of it (so
// a call from in here is to the backend's own, not to the public kv:: dispatcher's).
#define KV_RB_DECLARE(ret, name, params, args) ret name params;
KV_RENDER_BACKEND_API
KV_RENDER_API(KV_RB_DECLARE)
#undef KV_RB_DECLARE

// ---- the records the backends complete -------------------------------------------------------

// A bindless slot. Its pool index is the slot number. No image yet means the slot shows
// the default texture.
constexpr u32 kMaxTextureLevels = 16;

struct TextureCore {
    u32           width  = 0, height = 0;
    u32           levels = 1;     // mip levels uploaded (renderer_texture_upload_levels), level 0 the largest
    TextureFormat format = TextureFormat::RGBA8_SRGB;
    bool          resident = false;
    Name          name;   // TextureDesc::name, or "texture:<n>"
};

// A game fragment shader with a blend: a pipeline slot of its own. Made when a material
// first names the pair; a shader that will not load or link is `failed`, and its slot draws
// with the engine's pipeline of its blend.
struct GamePipeCore {
    Name      shader;
    BlendMode blend = BlendMode::Alpha;
    bool      used = false, failed = false;
};

// The full-frame pass as the game set it (renderer_post_layer, renderer_post_params).
struct PostCore {
    Name shader;              // the game's post shader; null: the pass is off
    i32  layer = 0;           // the first layer drawn over it
    bool failed = false;      // the shader would not load or link: off, logged
    f32  params[KV_POST_PARAMS * 4] = {};
    u32  param_count = 0;
};

// A span of host-visible memory for the frame being recorded. It carries its buffer: the
// ring may grow, and retire the buffer the span is in, before the frame is submitted.
struct RingSpan {
    RbBuffer buffer{};
    u64      offset = 0;
    void*    ptr    = nullptr;
};

// The frame ring: one host-visible buffer; a frame's allocations are released when that
// frame is done. Growth retires the old buffer through the garbage queue.
struct FrameRing {
    RbBuffer buf{};
    u64      size  = 0;
    u64      head  = 0; // next free byte
    u64      tail  = 0; // first byte still owned by a frame in flight
    u64      used  = 0; // bytes between tail and head, gaps included
    u64      frame_bytes = 0; // taken by the frame being recorded so far
    u64      peak  = 0;
    u32      grows = 0;
};

struct FrameCore {
    // Destroyed once this slot's next frame is done: what was queued up to its submit
    // (garbage_owned) goes at the slot's next wait; what was queued after it (between
    // frames: a staging buffer, a replaced texture) waits for the frame after, which may use
    // it, as may the other frame still in flight.
    Array<RbGarbage> garbage;
    u32              garbage_owned = 0;
    Array<u32>       dirty_slots;     // texture slots to rewrite in this frame's set
    u64              ring_end   = 0;  // the ring head when this frame was submitted
    u64              ring_bytes = 0;  // what the frame took, released when it is done
    bool             submitted  = false;
    bool             have_image = false; // rb_frame_acquire's answer: there is an image to draw into,
    u32              width = 0, height = 0; // and its size in pixels (0 when there is none)
    // The UI lists as this slot's frames read them: host-visible, rewritten only when the
    // world's lists moved past `ui_version` (korvid/render/ui.h).
    RbBuffer         ui{};
    u64              ui_capacity = 0;
    u64              ui_version  = 0;
    bool             ui_failed   = false; // the backend could not make it: no UI from this slot
    // The other surfaces this frame draws and presents (bit per surface, 0 never set): those
    // whose lists or size changed since they were last presented, and that had an image.
    u32              surfaces = 0;
};

// Another window the renderer draws UI into (renderer_surface_add; docs/PRDs/Engine-Slice-13-PRD.md,
// KR40), by the window's id: 1 to kSurfaces - 1. The main window is surface 0 and is the
// backend's own swapchain, not one of these. Only UI lists draw on it, never the world.
constexpr u32 kSurfaces = KV_RENDER_SURFACES;
struct SurfaceCore {
    bool  live = false;
    void* native = nullptr;       // as RendererDesc::native_window: the window's handle (a HostWindow* for the CPU renderer)
    bool  transparent = false;    // the window is a transparent one: cleared to nothing, presented with alpha where it can be
    u32   want_width = 0, want_height = 0; // the window's size in pixels, as last given
    bool  resized = true;         // drawn at the next frame, whatever its lists
    bool  hidden = false;         // its window is not seen (renderer_surface_visible): not drawn
    u64   drawn_version = 0;      // the world's ui_surface_version it last presented
    u64   drawing_version = 0;    // the one the frame recording now draws
    bool  have_image = false;     // rb_surface_acquire's answer, and the image's size
    bool  passed = false;         // rb_surface_acquire's: no image ready now, not waited for (KR67)
    u32   width = 0, height = 0;
};

// The two passes of a frame that draw sprites: the world's, into the post pass's target
// (only when a post shader is on), and the window's. A third draws another window's lists and no
// sprites: on RenderCore::surface_at, the one rb_surface_acquire gave an image.
enum class RcPass : u8 { World, Window, Surface };

// The sort, in the order its kernels run (sprite_sort.slang): each step's label for a
// capture tool and its workgroups. rc_sort_steps fills them; a backend's rb_sort dispatches
// its four pipelines in this order, each one's writes visible to the next, then one group
// per bucket that holds keyed rows (rw_next_keyed) through the key sort.
constexpr u32 kSortSteps = 4;
struct SortStep { const char* label; u32 groups; };

// The GPU tables and the sort scratch, all sized for `capacity` sprite rows.
struct SpriteTables {
    u32      capacity = 0; // rows; a multiple of kBlockRows
    RbBuffer sprites{};    // GpuSprite[capacity]
    RbBuffer bucket_of{};  // u32[capacity]: each row's bucket, or ~0 when culled or dead
    RbBuffer block_hist{}; // u32[blocks * kBucketCount]: counts, then offsets, per block
    RbBuffer sorted{};     // u32[capacity]: row indices in draw order
    u32      blocks() const { return capacity / kBlockRows; }
};

struct RenderCore {
    u8          backend_id = KV_RB_ID; // first: the byte render's dispatcher reads through the public, opaque kv::Renderer
    kv::Renderer** owner_slot = nullptr; // the module state's pointer to this (the public type); nulled on destroy
    Allocator*  general    = nullptr; // the owning module's attributed general allocator
    const char* base_path  = "";      // the executable's directory, where shaders/ is: the platform's (platform_base_dir), which outlives the renderer
    bool        validation = false;
    bool        vsync      = true;
    bool        transparent = false;  // RendererDesc::transparent: present with the frame's alpha, premultiplied
    u32         want_width = 0, want_height = 0;
    f64         start_time = 0.0;     // the render time's zero

    RenderWorld      world; // the sprites, the materials, what is dirty, the bucket counts (korvid/render/world.h)
    Handle           default_material;
    u16              texture_kind = 0, material_kind = 0;
    Map<u64, Handle> texture_by_name;  // Name::hash -> the first live texture with the name
    u32              textures_made = 0;
    RendererTextureStats texture_stats; // what renderer_texture_stats reports
    u64              rows_uploaded = 0;

    SpriteTables tables;
    RbBuffer     material_table{}; // GpuMaterial[kMaxMaterials]
    RbBuffer     sort_meta{};      // u32 totals[kBucketCount], starts[kBucketCount], visible
    RbBuffer     indirect{};       // a draw's four words per bucket (VkDrawIndirectCommand's layout)
    FrameRing    ring;

    u32 frame_index = 0;
    u64 frame_count = 0;

    // A requested screenshot: the next presented frame is copied to a host buffer after its
    // draws (the backend's part, which fills in what it copied) and written as a PPM once the
    // frame is done. A dev facility; it stalls.
    PathBuf  shot_path;
    bool     shot_pending   = false;
    bool     shot_recorded  = false;
    RbBuffer shot_buffer{};
    u32      shot_width = 0, shot_height = 0;
    u32      shot_pitch = 0;       // bytes a row in the buffer; 0: width * 4
    bool     shot_rgba  = false;   // the buffer's bytes are R, G, B, A; else B, G, R, A
    // A requested sort check: the sort's outputs are read back after the frame and verified
    // against the rows' buckets. Dev only; stalls like the screenshot.
    bool     check_pending  = false;
    bool     check_recorded = false;
    RbBuffer check_buffer{};
    u32      check_rows = 0;
    f32*     check_keys = nullptr;  // each row's key as the checked frame computed it
    u32      checks_passed = 0, checks_failed = 0;

    f64 last_wait = 0.0; // seconds blocked in the last renderer_render
    RenderTimes last_times{}; // where the last renderer_render's time went (renderer_last_times)
    RenderStall stall = RenderStall::None; // renderer_dev_stall: dev builds only
    f64         stall_seconds = 0.0;
    f64         stall_ready = 0.0;   // when the stalled call's next frame is ready; 0: not yet set
    // This frame's RenderView::deadline (0: none), and whether a wait gave up at it: the
    // backend's rb_frame_wait or rb_frame_acquire sets not_taken instead of failing.
    f64  deadline  = 0.0;
    bool not_taken = false;
    // When the main window's acquire gives up: the deadline, or sooner by RenderView::main_wait.
    f64  acquire_by = 0.0;

    // The surfaces (SurfaceCore): what each has presented, 0 the main window's; the one a
    // Surface pass draws into; and whether this frame leaves the main window alone
    // (RenderView::main_surface false), which rb_frame_acquire reads: no image.
    u64  presents[kSurfaces] = {};
    u32  surface_at = 0;
    bool main_skipped = false;
};

// What is left of the frame's deadline, in nanoseconds, for an API's timeout: UINT64_MAX with
// no deadline, 0 once it has passed.
inline u64 rc_timeout_ns(const RenderCore* r) {
    if (r->deadline <= 0.0) return ~0ull;
    f64 left = r->deadline - time_now();
    return left > 0.0 ? (u64)(left * 1e9) : 0ull;
}
// The main window's acquire's, by acquire_by (KR67).
inline u64 rc_acquire_timeout_ns(const RenderCore* r) {
    if (r->acquire_by <= 0.0) return ~0ull;
    f64 left = r->acquire_by - time_now();
    return left > 0.0 ? (u64)(left * 1e9) : 0ull;
}
inline u32 rc_acquire_timeout_ms(const RenderCore* r) {
    if (r->acquire_by <= 0.0) return ~0u;
    f64 left = r->acquire_by - time_now();
    return left > 0.0 ? (u32)(left * 1e3) + 1u : 0u;
}
// The same in whole milliseconds, rounded up, for Win32's waits: INFINITE (~0u) with none.
inline u32 rc_timeout_ms(const RenderCore* r) {
    if (r->deadline <= 0.0) return ~0u;
    f64 left = r->deadline - time_now();
    return left > 0.0 ? (u32)(left * 1e3) + 1u : 0u;
}

// ---- the core's functions (core.inl) ---------------------------------------------------------

// The texture and material pools and their handle kinds, the name maps, the world.
bool rc_create_pools(Renderer* r);
void rc_free_pools(Renderer* r);
// The default texture (slot 0, a checkerboard) and the default material (row 0), after the
// pools, the tables and the ring exist.
bool rc_create_defaults(Renderer* r);

// A material row as the GPU holds it: the record's, or the default's when the row is dead,
// its texture resolved to a bindless slot. For the frame's upload of dirty rows.
void rc_material_row(Renderer* r, u32 row, GpuMaterial& out);
// The pipeline slot for a material: its blend's, or a game shader's (assigned here, loaded
// and built by rb_game_pipe_load).
u32  rc_material_slot(Renderer* r, Name shader, BlendMode blend);
// The slot is rewritten in each frame's set once that frame is done.
void rc_mark_slot_dirty(Renderer* r, u32 slot);

// Deferred destruction: queued on the slot of the next frame to be submitted (the one being
// recorded, or between frames the one about to be), destroyed after that frame is done, so
// nothing the GPU may still read is freed early. Frames on one queue finish in submission
// order, so that also covers everything earlier frames referenced. What is queued between
// frames may be what the next frame uses (a staging buffer its upload reads) or what the
// frame still in flight reads (a texture replaced meanwhile), so it waits for the next
// frame, not the wait that opens it (slice 7 found the staging buffer freed before its copy).
void rc_defer(Renderer* r, RbGarbage g);
void rc_run_garbage(Renderer* r, FrameInFlight& f); // what the slot's last frame owned; that frame is done

// The frame ring. Allocation is for the frame being recorded; release happens when that
// frame is done. A span is valid until the frame is submitted; its buffer is kept alive
// through the garbage queue if the ring grows meanwhile.
bool     rc_ring_init(Renderer* r, u64 bytes);
RingSpan rc_ring_alloc(Renderer* r, u64 bytes, u64 align);
void     rc_ring_submitted(Renderer* r, FrameInFlight& f); // close the frame's span
void     rc_ring_release(Renderer* r, FrameInFlight& f);   // the frame is done

// --check-sort and --screenshot: the CPU's halves. The backend records the readback (and
// sets check_recorded or shot_recorded); once the frame is done the core verifies or writes.
bool rc_snapshot_keys(Renderer* r, f32 alpha); // when the check is recorded; false: no memory, it waits
bool rc_verify_sort(Renderer* r);
bool rc_write_screenshot(Renderer* r);

void rc_sort_steps(const Renderer* r, SortStep out[kSortSteps]);

// ---- the backend's functions the core calls --------------------------------------------------

// A buffer's mapping (null when it has none or there is no buffer), and its retirement
// through the garbage queue, which leaves `b` empty.
void* rb_buffer_ptr(const RbBuffer& b);
void  rb_buffer_retire(Renderer* r, RbBuffer& b);
// The ring's buffer: host-visible, mapped, a copy's source, `bytes` long.
bool  rb_ring_buffer(Renderer* r, u64 bytes, RbBuffer& out);
void  rb_garbage_destroy(Renderer* r, const RbGarbage& g);

// The image for t's size and format; any image the slot had retires with the frame.
bool rb_texture_create(Renderer* r, Texture& t);
// Stages the pixels (the ring, or a one-off buffer) and queues the upload for the next frame.
bool rb_stage_texture(Renderer* r, u32 slot, Texture& t, const u8* pixels);
// Stages the rectangle (x, y, w, h) of the whole image `pixels` (t's size) and queues its
// copy into t's live image, which keeps the rest. False when the backend cannot (the
// caller uploads the whole image instead).
bool rb_stage_texture_region(Renderer* r, u32 slot, Texture& t, const u8* pixels, u32 x, u32 y, u32 w, u32 h);
void rb_defer_destroy_texture(Renderer* r, Texture& t);

// Loads the game shader gp.shader (<exe>/shaders/<name> KV_RB_SHADER_EXT) and builds its
// pipeline if the backend can yet (else when it builds the engine's). False when the shader
// did not load; a shader that loads and does not link sets gp.failed. A backend may ask the
// I/O queue for it instead and answer true: the slot draws with the engine's pipeline of
// its blend until the shader has come, and gp.failed is set then if it does not load.
bool rb_game_pipe_load(Renderer* r, GamePipe& gp);

// The post pass's shader changed (r->post.shader is still the old one): the backend drops
// the old pipeline, loads the new, sets r->post. False: it would not load; the pass is off.
bool rb_post_set(Renderer* r, i32 layer, Name shader);

// ---- the frame (frame.inl): the steps of renderer_render that are the backend's ----------------
// Each takes the frame in flight being recorded; what a backend needs from one step to the
// next (a command buffer, an open encoder, the image's index) it keeps in its FrameInFlight.

// Blocks until this slot's last frame is done on the GPU, and takes that frame's timings.
// Adds what it waited, in seconds. False: the device is gone.
// Waits no longer than r->deadline (rc_timeout_ns): a wait that gives up sets r->not_taken
// and returns true, having changed nothing.
bool rb_frame_wait(Renderer* r, FrameInFlight& f, f64* waited);
// One texture slot written into this frame's own set (or table, or argument buffer).
void rb_frame_slot(Renderer* r, FrameInFlight& f, u32 slot);
// The image this frame draws into: f.have_image, f.width, f.height. Rebuilds what a resize
// or a new surface asks for first. No image (no surface, no area, a swapchain out of date)
// is not an error: the frame still sends its uploads. False: give the frame up. With
// r->main_skipped it takes no image and does the rest.
// No image by r->deadline: f.have_image false and r->not_taken set, and the frame still runs
// its uploads, as when the swapchain is out of date.
bool rb_frame_acquire(Renderer* r, FrameInFlight& f, f64* waited);
bool rb_frame_submit(Renderer* r, FrameInFlight& f);
bool rb_frame_present(Renderer* r, FrameInFlight& f, f64* waited); // nothing when there is no image
bool rb_frame_finish(Renderer* r, FrameInFlight& f);               // blocks until the frame just submitted is done
// Another window's surface (SurfaceCore), made when it is added from its native handle and
// size, and let go of when it is removed (after the GPU is done with it). acquire gives the
// frame its image (s.have_image, s.width, s.height), rebuilding what a resize asks for
// first, and makes it the target of the Surface pass that follows (r->surface_at is set by
// the core); present shows it once the frame is submitted. No image is not an error.
bool rb_surface_create(Renderer* r, Surface& s);
void rb_surface_destroy(Renderer* r, Surface& s);
bool rb_surface_acquire(Renderer* r, FrameInFlight& f, Surface& s, f64* waited);
bool rb_surface_present(Renderer* r, FrameInFlight& f, Surface& s, f64* waited);
// Sprite tables for at least `rows` rows; the old ones retire with the frame.
bool rb_create_tables(Renderer* r, u32 rows);

bool rb_record_begin(Renderer* r, FrameInFlight& f);
// The uploads: begin records the staged textures and readies the tables to be copied into;
// each run of dirty rows is one copy from its span of the ring; end readies the tables to
// be read.
void rb_upload_begin(Renderer* r, FrameInFlight& f);
void rb_copy_rows(Renderer* r, FrameInFlight& f, RbBuffer& table, const RingSpan& span, u64 offset, u64 bytes);
void rb_upload_end(Renderer* r, FrameInFlight& f);
// The compute sort over the tables (rc_sort_steps), then its outputs copied where
// rc_verify_sort will read them (sets check_recorded). rb_sort_end is called whether or not
// the frame sorted: the outputs readied for the draws, the GPU's mark.
void rb_sort(Renderer* r, FrameInFlight& f, const PushData& push);
void rb_read_sort(Renderer* r, FrameInFlight& f);
void rb_sort_end(Renderer* r, FrameInFlight& f, bool sorted);
// The post pass's target for an image of this size; false: the frame draws straight to the window.
bool rb_post_prepare(Renderer* r, u32 width, u32 height);
// A pass that clears to the view's color; then, in it: the post shader's triangle (the
// window's pass only), the sprites' bindings, and a run of buckets drawn (returns the draw
// calls it took).
void rb_pass_begin(Renderer* r, FrameInFlight& f, RcPass pass, const RenderView& view);
void rb_pass_post(Renderer* r, FrameInFlight& f, const RenderView& view);
void rb_bind_sprites(Renderer* r, FrameInFlight& f, const PushData& push);
u32  rb_draw_run(Renderer* r, FrameInFlight& f, const DrawRun& run);
void rb_pass_end(Renderer* r, FrameInFlight& f, RcPass pass);
// The window's image copied where rc_write_screenshot will read it (sets shot_recorded).
void rb_read_window(Renderer* r, FrameInFlight& f);
// The UI lists. rb_ui_buffer makes f.ui at least `bytes` long (host-visible, mapped, read by
// the UI shader as its list buffer) and points this slot's bindings at it; the old one
// retires with the frame. False when it cannot: that slot draws no UI. rb_ui_draw draws one
// layer's list, `push.ui_base` its region and `push.ui_count` its items, inside a pass whose
// sprite bindings are made (rb_bind_sprites).
bool rb_ui_buffer(Renderer* r, FrameInFlight& f, u64 bytes);
void rb_ui_draw(Renderer* r, FrameInFlight& f, const PushData& push);
bool rb_record_end(Renderer* r, FrameInFlight& f);

// ---- mip levels (3D slice 2) ---------------------------------------------------------------
// A backend that keeps a texture's mip levels defines KV_RB_MIPS 1 and this: level `level`
// (1 and up; level 0 is rb_stage_texture's) of t, t.levels of them made by rb_texture_create,
// tightly packed at its size (each level half the one before, at least 1). Without it, a
// texture uploaded with levels keeps level 0 alone.
#ifndef KV_RB_MIPS
#define KV_RB_MIPS 0
#endif
#if KV_RB_MIPS
bool rb_stage_texture_level(Renderer* r, u32 slot, Texture& t, u32 level, const u8* pixels);
#endif

// ---- the 3D pass (render3; docs/design/render3-seam.md) -----------------------------------
// One pointer per backend, the one exception to the seam's rule 1: null unless the program
// links render3, whose startup calls this backend's r3_install. That function and the
// whole 3D half live in sources the backend compiles alone, out of its unity file, so a
// program without render3 references none of them and the linker leaves them out. The
// frame (frame.inl) calls the hook at each point the 3D path works in; null, the frame is
// the 2D one it always was.
enum class Rc3Point : u8 {
    Begin,     // first: whether a 3D view draws this frame, and the lowest world layer of its views (*layer)
    Uploads,   // inside the uploads, every frame, image or not: the instance and material rows
    Compute,   // after the sprite sort, when a 3D view draws: the cull, the scan, the scatter
    World,     // before the sprite passes, likewise: the world target's own pass
    Composite, // inside the pass that draws a world layer (*layer), before its buckets: the
               // views at that layer composited over what is below them, then their debug
               // lines; *layer moved to the next views' layer, or left as it is when none
    Destroy,   // the renderer is going (rc_free_pools; the device idle, if it has one): f is null
};
typedef bool (*Rc3Hook)(Renderer* r, FrameInFlight* f, const RenderView& view, Rc3Point at, i32* layer);
extern Rc3Hook rc_hook3;

} } // namespace kv::KV_RB_NS
