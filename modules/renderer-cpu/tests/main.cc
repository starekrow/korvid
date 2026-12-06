// renderer-cpu without a window (docs/PRDs/CPU-Renderer-PRD.md, milestone 1): made headless,
// a frame clears its target to the view's color as sRGB bytes, a screenshot reads it, and
// it ends cleanly; the tile hashes leave a tile undrawn exactly when its draws are as they
// were (milestone 3). Called through the backend's namespace: render's dispatcher is the
// program's, and this test links no other backend.
#include "korvid/core/path.h"
#include "../src/renderer_internal.h"
#include "korvid/renderer-cpu/module.h"
#include "korvid/render/ui.h"
#include "korvid/render/world3.h"
#include "korvid/renderer-cpu/shader.h"
#include "korvid/core/engine.h"
#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/core/test.h"
#include "korvid/platform/io.h"
#include "korvid/platform/module.h"
#include <stdio.h>
#include <string.h>

namespace kv { namespace rb_cpu { RenderWorld3* r3_world(Renderer* r); } } // the 3D half's (src/render3.cc)

namespace {

using namespace kv;

void test_headless(TestCtx& c) {
    c.begin("renderer-cpu headless");
    const ModuleDesc* const list[] = {&platform_module, &renderer_cpu_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    RendererDesc d;
    d.backend = RendererBackend::Cpu;
    d.width = 64;
    d.height = 32;
    rb_cpu::Renderer* r = rb_cpu::renderer_create(e, d);
    KV_CHECK(c, r && r->backend_id == KV_RENDER_ID_CPU && rb_cpu::renderer_get(e) == r);
    RenderCaps caps = rb_cpu::renderer_caps(r);
    KV_CHECK(c, caps.backend && !strcmp(caps.backend, "cpu"));

    // A frame: the clear, as sRGB bytes (linear 0.5 is 188; 0.0 is 0; 1.0 is 255).
    RenderView v;
    v.clear_color = color{0.5f, 0.0f, 1.0f, 1.0f};
    char path[600];
    LocalPath dir;
    KV_CHECK(c, io_make_temp_dir("kv-cpu-test", dir));
    snprintf(path, sizeof path, "%s/shot.ppm", dir.c_str());
    KV_CHECK(c, rb_cpu::renderer_screenshot(r, path));
    KV_CHECK(c, rb_cpu::renderer_render(r, v));
    KV_CHECK(c, r->target_width == 64 && r->target_height == 32);
    const u8* px = r->headless.data + (31 * 64 + 63) * 4; // the last pixel, B, G, R, A
    KV_CHECK(c, px[0] == 255 && px[1] == 0 && px[2] == 188 && px[3] == 255);
    // The screenshot: a P6 of the same, in R, G, B.
    FILE* f = fopen(path, "rb");
    KV_CHECK(c, f != nullptr);
    if (f) {
        char head[32] = {};
        KV_CHECK(c, fread(head, 1, 13, f) == 13 && !memcmp(head, "P6\n64 32\n255\n", 13));
        u8 rgb[3] = {};
        KV_CHECK(c, fread(rgb, 1, 3, f) == 3 && rgb[0] == 188 && rgb[1] == 0 && rgb[2] == 255);
        fclose(f);
    }
    io_remove_tree(dir.c_str());

    // A resize takes at the next frame.
    rb_cpu::renderer_resize(r, 20, 10);
    KV_CHECK(c, rb_cpu::renderer_render(r, v) && r->target_width == 20 && r->target_height == 10);
    rb_cpu::renderer_destroy(r);
    KV_CHECK(c, rb_cpu::renderer_get(e) == nullptr);
    engine_shutdown(e);
}

// The 3D world (render3): a box on the CPU. A frame like the last draws no tile and does not
// draw the world again; a move draws the world again, and the tiles it changed.
void test_tile_cache_3d(TestCtx& c) {
    c.begin("renderer-cpu 3D and the tile hashes");
    const ModuleDesc* const list[] = {&platform_module, &renderer_cpu_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    RendererDesc d;
    d.backend = RendererBackend::Cpu;
    d.width = 200;
    d.height = 130;
    rb_cpu::Renderer* r = rb_cpu::renderer_create(e, d);
    KV_CHECK(c, r != nullptr);
    if (!r) { engine_shutdown(e); return; }
    r->tile_cache = true;
    RenderWorld3* w = rb_cpu::r3_world(r);
    KV_CHECK(c, w != nullptr);
    Vertex3 tri[3] = {{{-1, -1, 0}, {0, 0, 1}, {0, 0}, {1, 1, 1, 1}}, {{1, -1, 0}, {0, 0, 1}, {1, 0}, {1, 1, 1, 1}}, {{0, 1, 0}, {0, 0, 1}, {0, 1}, {1, 1, 1, 1}}};
    MeshDesc md;
    md.vertices = Span<const Vertex3>(tri, 3);
    Handle mesh = rw3_mesh_create(*w, md);
    Mesh3Delta ds[2] = {};
    ds[0].kind = Mesh3DeltaKind::Tick;
    ds[1].kind = Mesh3DeltaKind::Set;
    ds[1].entity = Handle{7};
    ds[1].state.mesh = mesh;
    ds[1].state.placement = placement3_at(point3{0, 0, 0});
    rw3_apply(*w, Span<const Mesh3Delta>(ds, 2));
    View3 view;
    view.position = point3{0, 0, 4};
    rw3_set_views(*w, Span<const View3>(&view, 1));
    RenderView v;
    KV_CHECK(c, rb_cpu::renderer_render(r, v) && r->tiles_drawn == 12);
    u8 corner = r->headless.data[(65 * 200 + 100) * 4]; // the triangle covers the centre
    KV_CHECK(c, corner > 200);
    KV_CHECK(c, rb_cpu::renderer_render(r, v) && r->tiles_drawn == 0 && r->tiles_skipped == 12);
    // A move in a new tick: drawn again, at alpha 0 still where it was, so the tiles hash as before
    // until the alpha moves.
    ds[1].state.placement = placement3_at(point3{0.5f, 0, 0});
    rw3_apply(*w, Span<const Mesh3Delta>(ds, 2));
    v.alpha = 0.5f;
    KV_CHECK(c, rb_cpu::renderer_render(r, v) && r->tiles_drawn == 12); // the composite covers every tile
    KV_CHECK(c, rb_cpu::renderer_render(r, v) && r->tiles_drawn == 0);
    rb_cpu::renderer_destroy(r);
    engine_shutdown(e);
}

// A box in one tile of a 200 x 130 target (4 x 3 tiles): a frame like the last draws no tile,
// a change draws the tiles it touches, and what they draw is what drawing every tile does.
void test_tile_cache(TestCtx& c) {
    c.begin("renderer-cpu tile hashes");
    const ModuleDesc* const list[] = {&platform_module, &renderer_cpu_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    RendererDesc d;
    d.backend = RendererBackend::Cpu;
    d.width = 200;
    d.height = 130;
    rb_cpu::Renderer* r = rb_cpu::renderer_create(e, d);
    KV_CHECK(c, r != nullptr);
    if (!r) { engine_shutdown(e); return; }
    KV_CHECK(c, rb_cpu::renderer_caps(r).ui && !rb_cpu::renderer_caps(r).paced);
    r->tile_cache = true;
    RenderView v;
    UiList ui;
    ui.init(mem_general());
    UiBox b;
    b.rect = rect2{70, 70, 40, 30}; // inside tile (1, 1): x 64-127, y 64-127, its grown quad too
    b.radius[0] = b.radius[1] = b.radius[2] = b.radius[3] = 6.0f;
    b.fill = color{0.9f, 0.2f, 0.1f, 1.0f};
    ui.box(b);
    rb_cpu::renderer_ui_set(r, 0, ui);
    KV_CHECK(c, rb_cpu::renderer_render(r, v) && r->tiles_drawn == 12 && r->tiles_skipped == 0);
    KV_CHECK(c, rb_cpu::renderer_render(r, v) && r->tiles_drawn == 0 && r->tiles_skipped == 12);
    // The box's color changes: its tile only.
    ui.clear();
    b.fill = color{0.1f, 0.3f, 0.9f, 0.8f};
    ui.box(b);
    rb_cpu::renderer_ui_set(r, 0, ui);
    KV_CHECK(c, rb_cpu::renderer_render(r, v) && r->tiles_drawn == 1 && r->tiles_skipped == 11);
    usize bytes = (usize)200 * 130 * 4;
    u8* cached = (u8*)alloc_in(mem_general(), bytes);
    KV_TEST_HAVE(cached);
    memcpy(cached, r->headless.data, bytes);
    // Every tile drawn again: the same bytes.
    r->tile_cache = false;
    memset(r->headless.data, 0, bytes);
    KV_CHECK(c, rb_cpu::renderer_render(r, v) && r->tiles_drawn == 12);
    KV_CHECK(c, memcmp(cached, r->headless.data, bytes) == 0);
    // The clear color changes: every tile.
    r->tile_cache = true;
    KV_CHECK(c, rb_cpu::renderer_render(r, v) && r->tiles_drawn == 12); // the cache starts over
    v.clear_color = color{0.2f, 0.2f, 0.2f, 1.0f};
    KV_CHECK(c, rb_cpu::renderer_render(r, v) && r->tiles_drawn == 12);
    free_in(mem_general(), cached, bytes);
    ui.free();
    rb_cpu::renderer_destroy(r);
    engine_shutdown(e);
}

// A region of a sheet (Krome slice 7, KR28): the red middle cell of a blue, red, blue strip
// drawn at 1.5x, 2x and 2.75x, linear and nearest. Held half a texel inside its uv rect, no
// pixel of it reads the blue beside it.
void test_region(TestCtx& c) {
    c.begin("renderer-cpu a region of a sheet");
    const ModuleDesc* const list[] = {&platform_module, &renderer_cpu_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    RendererDesc d;
    d.backend = RendererBackend::Cpu;
    d.width = 64;
    d.height = 16;
    rb_cpu::Renderer* r = rb_cpu::renderer_create(e, d);
    KV_CHECK(c, r != nullptr);
    if (!r) { engine_shutdown(e); return; }
    u8 sheet[12 * 4 * 4];
    for (u32 y = 0; y < 4; ++y)
        for (u32 x = 0; x < 12; ++x) {
            u8* p = sheet + (y * 12 + x) * 4;
            bool mid = x >= 4 && x < 8;
            p[0] = mid ? 255 : 0; p[1] = 0; p[2] = mid ? 0 : 255; p[3] = 255;
        }
    TextureDesc td;
    td.name = "test.sheet";
    Handle t = rb_cpu::renderer_texture_create(r, td);
    KV_CHECK(c, rb_cpu::renderer_texture_upload(r, t, 12, 4, sheet, sizeof sheet));
    RenderView v;
    v.clear_color = color{0, 0, 0, 1};
    KV_CHECK(c, rb_cpu::renderer_render(r, v)); // the upload lands
    UiList ui;
    ui.init(mem_general());
    struct Draw { f32 x, size; bool nearest; };
    const Draw draws[] = {{0, 6, false}, {8, 8, false}, {18, 11, false}, {32, 6, true}, {40, 11, true}};
    for (const Draw& dr : draws) {
        UiBox b;
        b.rect = rect2{dr.x, 2, dr.size, dr.size};
        b.fill = color{1, 1, 1, 1};
        b.textured = true;
        b.nearest = dr.nearest;
        b.texture = rb_cpu::renderer_texture_slot(r, t);
        b.uv = rect2{4.0f / 12.0f, 0, 4.0f / 12.0f, 1};
        ui.box(b);
    }
    rb_cpu::renderer_ui_set(r, 0, ui);
    KV_CHECK(c, rb_cpu::renderer_render(r, v));
    u32 red = 0, blue = 0;
    for (const Draw& dr : draws)
        for (u32 y = 2; y < 2 + (u32)dr.size; ++y)
            for (u32 x = (u32)dr.x; x < (u32)(dr.x + dr.size); ++x) {
                const u8* px = r->headless.data + (y * 64 + x) * 4; // B, G, R, A
                red += px[2] == 255;
                blue += px[0] != 0;
            }
    KV_CHECK(c, red == 36 + 64 + 121 + 36 + 121 && blue == 0);
    // Tiled (KR31): two blue texels and two red, every 4 pixels from the rect's left edge,
    // the last cut: blue, blue, red, red, blue, blue, red, red, blue, blue, red.
    ui.clear();
    UiBox tb;
    tb.rect = rect2{3, 2, 11, 4};
    tb.fill = color{1, 1, 1, 1};
    tb.textured = true;
    tb.nearest = true;
    tb.texture = rb_cpu::renderer_texture_slot(r, t);
    tb.uv = rect2{2.0f / 12.0f, 0, 4.0f / 12.0f, 1};
    tb.tile = vec2{4, 4};
    ui.box(tb);
    rb_cpu::renderer_ui_set(r, 0, ui);
    KV_CHECK(c, rb_cpu::renderer_render(r, v));
    char row[12] = {};
    for (u32 x = 0; x < 11; ++x) {
        const u8* px = r->headless.data + (3 * 64 + 3 + x) * 4;
        row[x] = px[0] == 255 && px[2] == 0 ? 'b' : px[2] == 255 && px[0] == 0 ? 'r' : '?';
    }
    KV_CHECK(c, !strcmp(row, "bbrrbbrrbbr"));
    if (strcmp(row, "bbrrbbrrbbr")) KV_ERROR("test", "the tiled row: %s", row);
    const u8* past = r->headless.data + (3 * 64 + 14) * 4; // the rect ends: the clear
    KV_CHECK(c, past[0] == 0 && past[2] == 0);
    // A look computed from the pixels (KR34): the red cell greyed, turned toward green, at
    // half its gain, and at twice (held at 1).
    ui.clear();
    struct Adj { f32 gain, hue, sat; };
    const Adj adj[] = {{1, 0, 0}, {1, 120, 1}, {0.5f, 0, 1}, {2, 0, 1}};
    for (u32 i = 0; i < 4; ++i) {
        UiBox ab;
        ab.rect = rect2{(f32)(i * 8), 8, 6, 6};
        ab.fill = color{1, 1, 1, 1};
        ab.textured = true;
        ab.texture = rb_cpu::renderer_texture_slot(r, t);
        ab.uv = rect2{4.0f / 12.0f, 0, 4.0f / 12.0f, 1};
        ab.gain[0] = ab.gain[1] = ab.gain[2] = adj[i].gain;
        ab.hue = adj[i].hue;
        ab.saturation = adj[i].sat;
        ui.box(ab);
    }
    rb_cpu::renderer_ui_set(r, 0, ui);
    KV_CHECK(c, rb_cpu::renderer_render(r, v));
    auto at = [&](u32 i) { return r->headless.data + (10 * 64 + i * 8 + 3) * 4; }; // B, G, R
    const u8* grey = at(0);
    KV_CHECK(c, grey[0] == grey[1] && grey[1] == grey[2] && grey[2] > 100 && grey[2] < 140); // 0.213 linear
    const u8* turned = at(1);
    KV_CHECK(c, turned[1] > turned[2] && turned[1] > turned[0]);
    const u8* half = at(2);
    KV_CHECK(c, half[2] >= 186 && half[2] <= 189 && half[1] == 0 && half[0] == 0); // 0.5 linear is 188
    const u8* twice = at(3);
    KV_CHECK(c, twice[2] == 255 && twice[1] == 0 && twice[0] == 0);
    if (!(grey[2] > 100 && grey[2] < 140) || !(half[2] >= 186 && half[2] <= 189))
        KV_ERROR("test", "grey %u %u %u, turned %u %u %u, half %u, twice %u", grey[2], grey[1], grey[0], turned[2], turned[1], turned[0], half[2], twice[2]);
    // Confined to a mask (Krome slice 8, KR33): a 2 x 1 map, red then green, its bytes as they
    // are (UNORM), over an 8 x 6 box at half its gain: halved where the map is red, the left
    // half; as drawn where it is green; and by the red channel alone, the other way about.
    {
        const u8 map[8] = {255, 0, 0, 255, 0, 255, 0, 255};
        TextureDesc md;
        md.format = TextureFormat::RGBA8_UNORM;
        md.name = "test.mask";
        Handle mt = rb_cpu::renderer_texture_create(r, md);
        KV_CHECK(c, rb_cpu::renderer_texture_upload(r, mt, 2, 1, map, sizeof map));
        KV_CHECK(c, rb_cpu::renderer_render(r, v)); // the upload lands
        ui.clear();
        for (u32 i = 0; i < 2; ++i) {
            UiBox mb;
            mb.rect = rect2{(f32)(i * 16), 8, 8, 6};
            mb.fill = color{1, 1, 1, 1};
            mb.textured = true;
            mb.texture = rb_cpu::renderer_texture_slot(r, t);
            mb.uv = rect2{4.0f / 12.0f, 0, 4.0f / 12.0f, 1};
            mb.gain[0] = mb.gain[1] = mb.gain[2] = 0.5f;
            mb.mask = rb_cpu::renderer_texture_slot(r, mt);
            mb.mask_rect = mb.rect;
            mb.mask_key = i == 0 ? 0xFF0000u : 0x00u; // the second: red channel 0, the green texel
            mb.mask_red = i == 1;
            ui.box(mb);
        }
        rb_cpu::renderer_ui_set(r, 0, ui);
        KV_CHECK(c, rb_cpu::renderer_render(r, v));
        auto red_at = [&](u32 x) { return r->headless.data[(10 * 64 + x) * 4 + 2]; };
        KV_CHECK(c, red_at(1) >= 186 && red_at(1) <= 189 && red_at(6) == 255);
        KV_CHECK(c, red_at(17) == 255 && red_at(22) >= 186 && red_at(22) <= 189);
        if (!(red_at(1) <= 189 && red_at(6) == 255 && red_at(17) == 255 && red_at(22) <= 189))
            KV_ERROR("test", "masked: %u %u, by red: %u %u", red_at(1), red_at(6), red_at(17), red_at(22));
    }
    ui.free();
    rb_cpu::renderer_destroy(r);
    engine_shutdown(e);
}

// An image at a whole pixel's place and size covers its last column and row whole (engine
// slice 17, KR60): a 344 x 87 image at 1:1 on a magenta box, linear and nearest, reads back
// exactly, every pixel. Before, the UI's pixel step came from two clip-space places near the
// target's middle subtracted, a float's precision lost, so the last column's centre fell a
// little past the image's edge and blended with the magenta by an amount that grew with x.
void image_edges_at(TestCtx& c, u32 TW, u32 TH, u32 W, u32 H, f32 x0, f32 y0);
void test_image_edges(TestCtx& c) {
    c.begin("renderer-cpu an image's last column");
    const u32 sizes[][2] = {{344, 87}, {92, 20}, {136, 36}, {275, 116}};
    for (const auto& z : sizes) {
        image_edges_at(c, z[0] + 8, z[1] + 8, z[0], z[1], 4, 4);
        image_edges_at(c, z[0] * 2 + 50, z[1] + 30, z[0], z[1], 33, 11);
    }
}
void image_edges_at(TestCtx& c, u32 TW, u32 TH, u32 W, u32 H, f32 x0, f32 y0) {
    const ModuleDesc* const list[] = {&platform_module, &renderer_cpu_module};
    Engine e;
    KV_CHECK(c, engine_init(e, list));
    RendererDesc d;
    d.backend = RendererBackend::Cpu;
    d.width = TW;
    d.height = TH;
    rb_cpu::Renderer* r = rb_cpu::renderer_create(e, d);
    KV_CHECK(c, r != nullptr);
    if (!r) { engine_shutdown(e); return; }
    static u8 img[344 * 116 * 4];
    for (u32 y = 0; y < H; ++y)
        for (u32 x = 0; x < W; ++x) {
            u8* p = img + (y * W + x) * 4;
            p[0] = (u8)(x * 3); p[1] = (u8)(y * 5); p[2] = (u8)(x ^ y); p[3] = 255; // R, G, B: no two neighbours alike
        }
    TextureDesc td;
    td.name = "test.edges";
    Handle t = rb_cpu::renderer_texture_create(r, td);
    KV_CHECK(c, rb_cpu::renderer_texture_upload(r, t, W, H, img, (usize)W * H * 4));
    RenderView v;
    v.clear_color = color{0, 0, 0, 1};
    KV_CHECK(c, rb_cpu::renderer_render(r, v)); // the upload lands
    UiList ui;
    ui.init(mem_general());
    for (u32 i = 0; i < 2; ++i) { // linear, then nearest
        UiBox back;
        back.rect = rect2{x0 - 4, y0 - 4, (f32)W + 8, (f32)H + 8};
        back.fill = color{1, 0, 1, 1};
        ui.box(back);
        UiBox b;
        b.rect = rect2{x0, y0, (f32)W, (f32)H};
        b.fill = color{1, 1, 1, 1};
        b.textured = true;
        b.nearest = i == 1;
        b.texture = rb_cpu::renderer_texture_slot(r, t);
        b.uv = rect2{0, 0, 1, 1};
        ui.box(b);
        rb_cpu::renderer_ui_set(r, 0, ui);
        KV_CHECK(c, rb_cpu::renderer_render(r, v));
        ui.clear();
        u32 wrong = 0, last_col = 0, last_row = 0, worst = 0;
        for (u32 y = 0; y < H; ++y)
            for (u32 x = 0; x < W; ++x) {
                const u8* px = r->headless.data + ((u32)(y0 + (f32)y) * TW + (u32)x0 + x) * 4; // B, G, R, A
                const u8* want = img + (y * W + x) * 4;
                u32 dr = px[2] > want[0] ? px[2] - want[0] : want[0] - px[2];
                u32 dg = px[1] > want[1] ? px[1] - want[1] : want[1] - px[1];
                u32 db = px[0] > want[2] ? px[0] - want[2] : want[2] - px[0];
                u32 dm = dr > dg ? (dr > db ? dr : db) : (dg > db ? dg : db);
                if (!dm) continue;
                ++wrong;
                last_col += x == W - 1;
                last_row += y == H - 1;
                worst = dm > worst ? dm : worst;
            }
        KV_CHECK(c, wrong == 0);
        if (wrong) KV_ERROR("test", "%ux%u at (%g, %g) in %ux%u, %s: %u pixels wrong (%u in the last column, %u in the last row), by %u at most",
                            W, H, x0, y0, TW, TH, i ? "nearest" : "linear", wrong, last_col, last_row, worst);
    }
    ui.free();
    rb_cpu::renderer_destroy(r);
    engine_shutdown(e);
}

// The game shaders' registry (shader.h): the game's own form before Slang's, a skipped
// shader found as skipped, an unknown one not at all.
void own_form(const CpuShaderCall&) {}
void slang_form(const CpuShaderCall&) {}

void test_shader_registry(TestCtx& c) {
    c.begin("renderer-cpu shader registry");
    bool skipped = true;
    KV_CHECK(c, rb_cpu::cpu_shader_find("test_unknown", &skipped) == nullptr && !skipped);
    renderer_cpu_shader_generated("test_rings", slang_form);
    KV_CHECK(c, rb_cpu::cpu_shader_find("test_rings", &skipped) == slang_form && !skipped);
    renderer_cpu_shader("test_rings", own_form);
    KV_CHECK(c, rb_cpu::cpu_shader_find("test_rings", &skipped) == own_form);
    renderer_cpu_shader("test_rings", nullptr);
    KV_CHECK(c, rb_cpu::cpu_shader_find("test_rings", &skipped) == slang_form);
    renderer_cpu_shader_skip("test_rings");
    KV_CHECK(c, rb_cpu::cpu_shader_find("test_rings", &skipped) == nullptr && skipped);
    renderer_cpu_shader_skip("test_rings", false);
    KV_CHECK(c, rb_cpu::cpu_shader_find("test_rings", &skipped) == slang_form && !skipped);
}

} // namespace

int main() {
    kv::TestCtx c;
    test_headless(c);
    test_tile_cache(c);
    test_tile_cache_3d(c);
    test_region(c);
    test_image_edges(c);
    test_shader_registry(c);
    kv::names_shutdown();
    kv::mem_shutdown();
    return kv::test_report(c, "renderer_cpu_tests");
}
