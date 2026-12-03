// Korvid render: the renderer as the game sees it. render's dispatcher defines these, as a
// switch over the backends the build binds (one, or a GPU backend and renderer-cpu: see
// korvid/render/core/api.h); each backend defines them in a namespace of its own. No
// graphics API type appears here; the window is an opaque handle.
//
// Resources are renderer-issued handles wrapping GPU indices: a texture handle's index
// is its bindless slot, a material handle's index is its row. The outer engine keeps
// them and copies the numbers; it never resolves anything per frame. Everything that
// differs between backends is negotiated once through RenderCaps.
#pragma once
#include "korvid/render/material.h"
#include "korvid/render/sprite.h"
#include "korvid/render/ui.h" // KV_RENDER_SURFACES

namespace kv {

struct Engine;
struct Renderer; // opaque; owned by the backend module, which destroys it at its shutdown

// Which backend draws (docs/PRDs/CPU-Renderer-PRD.md). Auto: the first GPU backend the build
// binds that can draw here, else the CPU renderer. Gpu and Cpu insist on that kind.
enum class RendererBackend : u8 { Auto, Gpu, Cpu };

enum class CpuQuality : u8 { Good, Fast };
// "fast" or "good" (a --cpu-quality flag's word, KV_CPU_QUALITY's) into `out`; false for anything else.
inline bool cpu_quality_parse(const char* word, CpuQuality* out) {
    auto is = [](const char* a, const char* b) { while (*a && *a == *b) { ++a; ++b; } return *a == *b; };
    if (!word) return false;
    if (is(word, "good")) *out = CpuQuality::Good;
    else if (is(word, "fast")) *out = CpuQuality::Fast;
    else return false;
    return true;
}

struct RendererDesc {
    RendererBackend backend = RendererBackend::Auto; // as renderer_choose takes it, when nothing has chosen yet
    void* native_window = nullptr; // HostWindow::native_handle(); null for the CPU renderer is headless
    u32   width         = 0;       // current framebuffer size in pixels
    u32   height        = 0;
    bool  vsync         = true;
    // The window is a transparent one (HostWindow::transparent()): the frame's alpha is
    // presented, premultiplied, and what is clear shows what is behind. The clear colour
    // is taken as premultiplied: {0, 0, 0, 0} is nothing. Where the backend or the surface
    // cannot, the frame is opaque and the backend logs it once. Vulkan does it, D3D12
    // (through DirectComposition) and Metal (a layer that is not opaque); the CPU renderer
    // does not yet (docs/PRDs/Engine-Slice-13-PRD.md).
    bool  transparent   = false;
    bool  validation    = KV_DEBUG != 0; // request the validation layers when present
    u32   sprite_rows   = 0;       // the sprite tables' first size, a hint (0: the backend's default); they grow past it
    bool  cpu_shaders   = true;    // the CPU renderer: game shaders run (false: their materials draw with their blend's pipeline, and no post pass)
    u32   cpu_scale     = 0;       // the CPU renderer: draws 1 pixel for N x N of the window's, scaled up to it (0: auto, the window's pixel_scale rounded down)
    // The CPU renderer's 3D detail (render3): Good draws the world at the target's size with
    // each material's filter; Fast at half that each way, nearest, scaled up in the composite.
    CpuQuality cpu_quality = CpuQuality::Good;
};

// Pixel formats the outer engine may hand over. Cooked assets arrive in one of these;
// the runtime never transcodes.
enum class TextureFormat : u8 { RGBA8_SRGB, RGBA8_UNORM, Count };

struct TextureDesc {
    TextureFormat format = TextureFormat::RGBA8_SRGB;
    const char*   name   = ""; // for tools; copied
};

// What the backend is, once, at startup.
struct RenderCaps {
    const char* backend          = "";
    u32         max_textures     = 0;    // bindless slots, including the default at 0
    u32         max_materials    = 0;
    u32         frames_in_flight = 0;
    bool        srgb_output      = false; // the swapchain encodes linear to sRGB in hardware
    bool        ui               = false; // the UI primitive is drawn (korvid/render/ui.h); else its lists are kept and not drawn
    bool        paced            = true;
    bool        mipmaps          = false; // textures keep the mip levels they are given (renderer_texture_upload_levels)  // its present can wait for the display (vsync); false: a frame ends when it is drawn, and the caller paces
    bool        texture_formats[(u32)TextureFormat::Count] = {};
};

struct RenderView {
    f32   alpha = 0.0f;    // interpolation point between previous and current tick, [0, 1)
    rect2 view;            // the world rect that fills the window, +y up, before rotation
    f32   rotation = 0.0f; // the camera's rotation about the rect's center, radians counter-clockwise
    color clear_color{0.09f, 0.09f, 0.11f, 1.0f};
    // Draw and present the main window (the world and its UI lists). False: only the other
    // windows whose lists changed are drawn (renderer_surface_add), and the main one is left
    // as it is, not presented; the uploads still go.
    bool  main_surface = true;
    // When the frame must be begun by, on time_now()'s clock; 0 for no limit. A wait for the
    // slot's previous frame or for the window's image that would last past it gives up, and
    // the frame is not taken (RenderTimes::not_taken): nothing drawn or presented, the world
    // and the lists kept for the next try. A present that blocks is not bounded by it; where
    // a backend cannot bound a wait its page says so (engine slice 14, KR45).
    f64   deadline = 0.0;
    // The longest the main window's image is waited for, in seconds, within the deadline; 0:
    // to the deadline (engine slice 17, KR67). The frame loop gives a tick while other windows
    // are open, so a main window the compositor holds cannot keep them waiting. The other
    // windows' images are never waited for: one not ready is drawn at a later frame
    // (RenderTimes::surfaces_passed).
    f64   main_wait = 0.0;
    // Screen-space sprites are placed in window pixels, center origin, +y up; the renderer
    // knows the window's size and needs nothing more for them.
};

// What kind of window surface the bound backend draws into, for whoever opens the window
// before a renderer exists (the frame loop maps it to platform_hid's WindowSurface). Known
// at link time: the binding decides it.
enum class RendererSurface : u8 { Vulkan, Metal, D3D12, Software };
// The backend renderer_create will make, decided once a process and before the window
// opens, so the window is made for it: `want` if not Auto; else KV_RENDERER in the
// environment ("gpu", "cpu", or a backend's name); else the first bound backend, in the
// binding's order, whose probe says it can draw here (a GPU backend's loader, its device).
// Each refusal is logged with its reason. Its name: "vulkan", "cpu"; "" when none can.
// renderer_surface and renderer_window_surface choose with Auto if nothing has yet.
const char* renderer_choose(RendererBackend want);
// "auto", "gpu", "cpu" (a --renderer flag's word) into `out`; false for anything else.
bool renderer_backend_parse(const char* word, RendererBackend* out);
RendererSurface renderer_surface();
// The same answer as platform_hid's WindowSurface (korvid/platform_hid/host_window.h), by
// value, since render cannot name that type: whoever opens the window writes
// `desc.surface = (WindowSurface)renderer_window_surface();`. The one place the two enums
// meet is the render core, which every backend builds with both in sight.
u8 renderer_window_surface();

// One renderer per process in slice 1. Null if one exists already or creation failed. The
// backend is renderer_choose's (desc.backend's, when nothing chose before); under Auto, a
// GPU backend that fails here gives way to the next bound one, the CPU renderer last.
Renderer*  renderer_create(Engine& engine, const RendererDesc& desc);
// Early teardown only; the backend module's shutdown destroys whatever is still alive.
void       renderer_destroy(Renderer* r);
// The process's renderer, or null before renderer_create.
Renderer*  renderer_get(Engine& engine);
RenderCaps renderer_caps(const Renderer* r);

// The window's framebuffer size changed; the backend recreates what depends on it.
void       renderer_resize(Renderer* r, u32 width, u32 height);
// The window's surface is going away (native_window null: the backend waits for the GPU
// and lets go of everything made from it, before returning) or there is a new one (the
// backend draws to it from the next frame). For an OS that takes the surface while the
// program runs: Android, through platform_surface_hook. Between the two no frame may be
// drawn; renderer_frame without a surface runs its uploads and presents nothing. A backend
// whose surface lives as long as its window returns true and does nothing.
bool       renderer_set_surface(Renderer* r, void* native_window);

// ---- other windows ---------------------------------------------------------------
// Another window the renderer draws UI lists into (docs/PRDs/Engine-Slice-13-PRD.md, KR40):
// `surface` is the window's id, 1 to KV_RENDER_SURFACES - 1 (the main window is 0, the
// renderer's own); `native_window` its handle as RendererDesc::native_window is, its size in
// pixels, and whether it is a transparent one (cleared to nothing, its alpha presented where
// the backend can). One device draws them all; the world (sprites, post) is the main
// window's alone. A surface is drawn and presented in a renderer_render only when its lists
// (renderer_ui_set with its id) or its size changed since it last was. False when the id is
// taken or out of range, or the system refuses the surface (logged).
bool renderer_surface_add(Renderer* r, u32 surface, void* native_window, u32 width, u32 height, bool transparent);
// Lets go of it, and of its lists, after the GPU is done with it.
void renderer_surface_remove(Renderer* r, u32 surface);
// Its window's framebuffer changed size: drawn again at the next frame, at that size.
void renderer_surface_resize(Renderer* r, u32 surface, u32 width, u32 height);
// Its window is hidden, or shown again: a hidden surface is not drawn, whatever its lists, and
// is drawn whole when it is shown.
void renderer_surface_visible(Renderer* r, u32 surface, bool visible);
// Whether a surface other than the main one has something to draw: lists or a size that
// changed since it last presented, and seen. What a frame loop that draws on demand asks.
bool renderer_surface_pending(const Renderer* r);
// How many frames a surface has presented, 0 the main window: for tests and the PRD's count.
u64  renderer_surface_presents(const Renderer* r, u32 surface);
// A surface's lists' version, which moves whenever one of them is set or cleared: a frame loop
// compares the main window's to tell whether its UI changed (RenderView::main_surface).
u64  renderer_ui_version(const Renderer* r, u32 surface);

// ---- the render world -------------------------------------------------------------
// Applies a tick's worth (or a frame's worth) of sprite deltas to the persistent world.
void       renderer_apply(Renderer* r, Span<const SpriteDelta> deltas);
u32        renderer_sprite_count(const Renderer* r);

// Draws the world as of the last deltas, interpolated by view.alpha, and presents; and each
// other window whose lists or size changed (renderer_surface_add). Uploads (textures,
// changed rows) are submitted even when nothing is presented. Returns false when nothing
// was presented (zero-size window, swapchain being rebuilt); that is not an error.
bool       renderer_render(Renderer* r, const RenderView& view);

// Seconds the last renderer_render spent blocked on the GPU or the display (fences,
// acquire, present). The frame loop reads it as its slack: time it may spend on idle
// work before the next render without delaying a frame.
f64        renderer_last_wait(const Renderer* r);

// Where the last renderer_render's time went, in seconds on the wall clock, around each
// call that can block: the slot's previous frame (its fence, or Metal's command buffer),
// acquiring the main window's image, presenting it, and the other windows' acquires and
// presents together. `total` is the whole call. Unlike renderer_last_wait these are
// measured by the core around the backend's calls, so every backend has them, the CPU
// renderer's software present included. Engine slice 14 (KR45) reads them to find what
// holds a frame when a display does not take it.
struct RenderTimes {
    f64 fence = 0.0, acquire = 0.0, present = 0.0, surfaces = 0.0, total = 0.0;
    // The frame missed RenderView::deadline: the slot's previous frame was not done, or the
    // window gave no image in time. Nothing of the main window was drawn; try again later.
    bool not_taken = false;
    // Other windows whose image was not ready, passed over this frame and drawn at a later
    // one (KR67): the caller asks for a frame soon.
    u32  surfaces_passed = 0;
};
RenderTimes renderer_last_times(const Renderer* r);

// Dev builds: from now, one of the calls above is held as a display that takes a frame only
// every `seconds` holds it. A fence or an acquire is ready `seconds` after the last one was
// taken, and gives up at RenderView::deadline as a real one does; a present sleeps the
// whole time, as a present that blocks cannot be cut short. 0 or None stops. For the loop's
// tests and `--dev-stall`; a ship build ignores it.
enum class RenderStall : u8 { None, Fence, Acquire, Present };
void       renderer_dev_stall(Renderer* r, RenderStall where, f64 seconds);

// What the GPU did with the last frame whose results are in (the frame before the one
// rendering now), when the backend measures it: in a dev build while the profiler records,
// by timestamps around the frame's passes and a count of the shader invocations. `valid`
// is false otherwise. The same spans go to the profiler's "gpu" track.
struct RendererGpuStats {
    bool valid = false;
    f64  frame_ms = 0.0, upload_ms = 0.0, sort_ms = 0.0, draw_ms = 0.0;
    u64  vertices = 0, fragments = 0, compute = 0; // shader invocations; 0 when the device cannot count them
    f32  overdraw = 0.0f;                          // fragments over the frame's pixels
};
RendererGpuStats renderer_gpu_stats(const Renderer* r);

// How textures have been written since the renderer was made: whole uploads (each a new image
// behind its slot), updates of a rectangle into the image already there (nothing reallocated),
// and the bytes staged by both.
struct RendererTextureStats {
    u64 uploads = 0, updates = 0, bytes = 0;
};
RendererTextureStats renderer_texture_stats(const Renderer* r);

// Asks for the next presented frame as a binary PPM at `path`. A dev facility: the frame
// loop's --screenshot. The frame that carries it waits for its own fence.
bool       renderer_screenshot(Renderer* r, const char* path);
// Reads the next frame's GPU sort back and verifies it against the rows: every bucket in
// order, rows ascending within a bucket, nothing missing or doubled. The frame loop's
// --check-sort. Logs the result; the renderer counts passes and failures.
bool       renderer_check_sort(Renderer* r);

// ---- the full-frame pass ----------------------------------------------------------
// Layers below `layer` are drawn into a target of the renderer's own; a game's post shader
// (a fragment shader in <exe>/shaders/, named as a material's is, its interface in
// render's shaders/post_fragment.slangh) then draws that image to the window, and the
// layers at and above `layer` draw over it (the HUD, the UI). A null shader turns the pass
// off: the frame is drawn straight to the window, as without one, at no cost. A shader
// that will not load leaves the pass off, logged once; false then, where it is known at
// once. A backend that reads the shader through the I/O queue (D3D12) answers true for one
// it could ask for: the pass is off for the frame or two until the shader has come, and
// stays off, logged, if it does not load.
constexpr u32 KV_POST_PARAMS = 16; // float4s
bool       renderer_post_layer(Renderer* r, i32 layer, const char* shader);
// The post shader's parameters for the frames from the next one on: `count` float4s (at
// most KV_POST_PARAMS; more are dropped), copied.
void       renderer_post_params(Renderer* r, const f32* params, u32 count);

// ---- textures ---------------------------------------------------------------------
// A new texture's slot shows the default texture until the first upload lands, so a
// pending asset renders as a placeholder through the same slot. The slot is the stable
// thing; an upload is a whole image of any size, tightly packed, and replaces what the
// slot showed before. Resident before the next frame that references it.
Handle renderer_texture_create(Renderer* r, const TextureDesc& desc);
bool   renderer_texture_upload(Renderer* r, Handle texture, u32 width, u32 height, const void* pixels, usize bytes);
// Part of a texture changed: `pixels` is the whole image (width x height, tightly packed
// RGBA8, the size it was uploaded at) and (x, y, w, h) what changed. A backend that copies
// a rectangle into the live image copies only that; one that cannot uploads the whole image.
bool   renderer_texture_update(Renderer* r, Handle texture, const void* pixels, u32 width, u32 height, u32 x, u32 y, u32 w, u32 h);
// The image and its mip levels (3D slice 2): `levels` pointers, level 0 width x height, each
// next half the one before (at least 1), tightly packed RGBA8, as a .ktex holds them. A backend
// that keeps no levels (RenderCaps::mipmaps false) keeps level 0. An update afterwards writes
// level 0 alone.
bool   renderer_texture_upload_levels(Renderer* r, Handle texture, u32 width, u32 height, u32 levels, const void* const* pixels);
u32    renderer_texture_levels(const Renderer* r, Handle texture); // levels it holds; 0 if stale
void   renderer_texture_destroy(Renderer* r, Handle texture); // deferred past the frames in flight
u32    renderer_texture_slot(const Renderer* r, Handle texture); // the GPU index; 0 if stale

// ---- materials --------------------------------------------------------------------
// A material is a row of a GPU table; the handle's index is the row. Sprites refer to the
// row, so an edit reaches every sprite that uses it at the next frame.
Handle renderer_material_create(Renderer* r, const MaterialDesc& desc);
bool   renderer_material_set(Renderer* r, Handle material, const MaterialDesc& desc);
bool   renderer_material_get(const Renderer* r, Handle material, MaterialDesc* out); // false if stale
void   renderer_material_destroy(Renderer* r, Handle material); // its sprites fall back to the default
Handle renderer_default_material(const Renderer* r); // default texture, alpha blend, white

} // namespace kv
