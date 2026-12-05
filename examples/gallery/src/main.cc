// The renderer's features in fixed scenes, each drawn and written as a screenshot
// (gallery_<scene>.ppm), then compared with another backend's by kvimagetool.
// It drives the render interface directly: a window, a renderer, a stream
// of sprite deltas built here, and RenderViews with chosen interpolation points. No sim,
// no frame loop, no libm in any position, so two backends' pictures differ only where
// their GPUs do.
//
// The window is opened at whatever size in window units makes the framebuffer exactly
// 960x540 pixels on this display (a Retina Mac: 480x270; a 1x Linux desktop: 960x540), so
// every backend draws the same pixels. Textures are made here; the game shader and the post
// shader are this module's own (shaders/). Neither reads the clock.
//
//   gallery [--out DIR] [--scene NAME] [--headless] [--cpu-quality fast|good]
//   (DIR: where the PPMs go, "." by default)
#include "korvid/gallery/module.h"
#include "korvid/platform/io.h"
#include "korvid/core/format.h"
#include "korvid/core/engine.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/name.h"
#include "korvid/platform/module.h"
#include "korvid/platform_hid/host_window.h"
#include "korvid/platform_hid/module.h"
#include "korvid/render/renderer.h"
#include "korvid/render/ui.h"
#include "korvid/render3/render3.h"
#include "korvid/particle3/particle3.h"
#include "korvid/mesh3/shapes.h"
#include "korvid/anim3/anim3.h"
#include "korvid/model3/model3.h"
#include "korvid/mok/ktex.h"
#include "korvid/platform/paths.h"
#include "korvid/debug3/debug3.h"
#include "korvid/lok/level.h"
#include "korvid/math/math3.h"
#include "korvid/patherizer/patherizer.h"
#include "korvid/core/memory.h"
#include "korvid/decal3/module.h"
#include <string.h>

namespace kv {

namespace {

constexpr u32 kWidth  = 960;
constexpr u32 kHeight = 540;
constexpr f32 kPi     = 3.14159265358979f;

struct Gallery {
    u32 put_mask = 0xFFFFFFFFu; // the view mask put3 gives a mesh unless told one
    bool put_no_decals = false; // put3's meshes take no decals (3D slice 5)
    Engine*     e = nullptr;
    HostWindow* window = nullptr;
    Renderer*   r = nullptr;
    const char* out = ".";
    Handle checker, disc, glyph, sheet, mask;  // textures
    Handle gear[3], badge;               // shapes, rasterized by patherizer (the ui scene)
    Handle opaque_checker, linear_checker, alpha_disc, add_disc, alpha_glyph, tinted_disc, rings; // materials
    Array<SpriteDelta> deltas;
    Array<Handle>      live;             // the entities in the render world now
    // The 3D scenes' (3D slice 1): meshes, materials, the instances in the 3D world now.
    Handle box, sphere, cylinder, cone, capsule, plane, ground, quad;
    Handle red, green, blue, yellow, orange, white3, grey3, ground3, checker3, mask3, ramp[4][24];
    Array<Mesh3Delta> deltas3;
    Array<Handle>     live3;
    Array<DebugLine3> debug3;            // the debug3 scene's lines, handed over every frame
    Array<Model3>     models;            // the model scenes' (3D slice 2), freed at the end
    Array<Light3Delta> lights3;          // the point lights' deltas, and the lights in the world now
    Array<Handle>      live_lights;
    u64 next_entity = 1;
    u32 written = 0, failed = 0;
};

// ---- textures, made here --------------------------------------------------------------------

Handle make_texture(Gallery& g, const char* name, u32 w, u32 h, const u8* rgba, TextureFormat fmt = TextureFormat::RGBA8_SRGB) {
    TextureDesc d;
    d.name = name;
    d.format = fmt;
    Handle t = renderer_texture_create(g.r, d);
    renderer_texture_upload(g.r, t, w, h, rgba, (usize)w * h * 4);
    return t;
}

// Shapes as Krome draws them (docs/PRDs/Krome-Slice-5-PRD.md): rasterized by patherizer at the
// size they are drawn, into sRGB with straight alpha, and drawn as textured UI boxes. A
// one-colour shape (Material's settings icon, every paint currentColor) is rasterized white
// and the box tints it; a coloured one (gradients, a dashed stroke, a clip, group opacity) is
// drawn as it is.
Handle shape_texture(Gallery& g, const char* name, const PathShape& s, u32 w, u32 h) {
    Array<u8> px;
    px.alloc = mem_general();
    u8* p = px.push_n((usize)w * h * 4);
    memset(p, 0, (usize)w * h * 4);
    patherizer_draw(s, PathTarget{p, w, h, w * 4, false}, PathOptions{});
    Handle t = make_texture(g, name, w, h, p);
    px.free();
    return t;
}

void make_shapes(Gallery& g) {
    PathShape s;
    s.init(mem_general());
    // Material Symbols' settings, 20 px grid (modules/krome/assets/icons/settings.svg).
    s.view[0] = 0; s.view[1] = -960; s.view[2] = 960; s.view[3] = 960;
    {
        PathBuilder b(s);
        b.svg_path("m403-96-22-114q-23-9-44.5-21T296-259l-110 37-77-133 87-76q-2-12-3-24t-1-25q0-13 1-25t3-24l-87-76 77-133 110 37q19-16 40.5-28t44.5-21l22-114h154l22 114q23 9 44.5 21t40.5 28l110-37 77 133-87 76q2 12 3 24t1 25q0 13-1 25t-3 24l87 76-77 133-110-37q-19 16-40.5 28T579-210L557-96H403Zm59-72h36l19-99q38-7 71-26t57-48l96 32 18-30-76-67q6-17 9.5-35.5T696-480q0-20-3.5-38.5T683-554l76-67-18-30-96 32q-24-29-57-48t-71-26l-19-99h-36l-19 99q-38 7-71 26t-57 48l-96-32-18 30 76 67q-6 17-9.5 35.5T264-480q0 20 3.5 38.5T277-406l-76 67 18 30 96-32q24 29 57 48t71 26l19 99Zm18-168q60 0 102-42t42-102q0-60-42-102t-102-42q-60 0-102 42t-42 102q0 60 42 102t102 42Zm0-144Z");
        b.fill(s.add_current());
    }
    const u32 sizes[3] = {20, 40, 80};
    const char* names[3] = {"gallery.gear20", "gallery.gear40", "gallery.gear80"};
    for (u32 i = 0; i < 3; ++i) g.gear[i] = shape_texture(g, names[i], s, sizes[i], sizes[i]);

    // A badge: a radial gradient disc (focal, off centre) with a dashed round-capped ring, a
    // star stroked with mitred joins over a linear gradient, clipped to the disc, at 80% opacity.
    s.clear();
    s.view[0] = 0; s.view[1] = 0; s.view[2] = 100; s.view[3] = 100;
    {
        PathBuilder b(s);
        const PathStop warm[3] = {{0.0f, {255, 236, 160, 255}}, {0.6f, {245, 120, 60, 255}}, {1.0f, {150, 30, 80, 255}}};
        PathPaint radial;
        radial.kind = PathPaint::Radial;
        radial.g[0] = 50; radial.g[1] = 50; radial.g[2] = 46; radial.g[3] = 36; radial.g[4] = 34;
        auto circle = [&](f32 cx, f32 cy, f32 r) { // four cubics
            const f32 k = 0.5522847f * r;
            b.move_to(cx + r, cy);
            b.cubic_to(cx + r, cy + k, cx + k, cy + r, cx, cy + r);
            b.cubic_to(cx - k, cy + r, cx - r, cy + k, cx - r, cy);
            b.cubic_to(cx - r, cy - k, cx - k, cy - r, cx, cy - r);
            b.cubic_to(cx + k, cy - r, cx + r, cy - k, cx + r, cy);
            b.close();
        };
        circle(50, 50, 46);
        b.fill(s.add_gradient(radial, warm, 3));
        u32 clip = b.begin_group();
        circle(50, 50, 40);
        b.fill(s.add_solid(255, 255, 255, 255));
        b.end_group(clip);
        s.clips.push(clip);
        u32 group = b.begin_group(0.8f, 1 + clip);
        const PathStop cool[2] = {{0.0f, {120, 220, 255, 255}}, {1.0f, {40, 70, 200, 255}}};
        PathPaint linear;
        linear.kind = PathPaint::Linear;
        linear.g[0] = 20; linear.g[1] = 20; linear.g[2] = 80; linear.g[3] = 80;
        // A five-pointed star, its points precomputed (no libm in the picture).
        const f32 star[10][2] = {{50, 8}, {60.6f, 35.4f}, {90, 37}, {67, 55.6f}, {74.7f, 84}, {50, 68}, {25.3f, 84}, {33, 55.6f}, {10, 37}, {39.4f, 35.4f}};
        b.move_to(star[0][0], star[0][1]);
        for (u32 i = 1; i < 10; ++i) b.line_to(star[i][0], star[i][1]);
        b.close();
        PathStroke st;
        st.width = 4; st.join = LineJoin::Miter; st.miter_limit = 4;
        b.fill_and_stroke(s.add_gradient(linear, cool, 2), FillRule::NonZero, s.add_solid(255, 255, 255, 255), st);
        b.end_group(group);
        PathStroke ring;
        ring.width = 3; ring.cap = LineCap::Round;
        const f32 dash[2] = {6, 6};
        circle(50, 50, 46);
        b.stroke(s.add_solid(255, 250, 240, 255), ring, 1.0f, dash, 2);
    }
    g.badge = shape_texture(g, "gallery.badge", s, 120, 120);
    s.free();
}

void make_textures(Gallery& g) {
    // An 8x8 checker in two colors, for filtering and repeats.
    u8 checker[8 * 8 * 4];
    for (u32 y = 0; y < 8; ++y)
        for (u32 x = 0; x < 8; ++x) {
            u8* p = checker + (y * 8 + x) * 4;
            bool a = ((x + y) & 1) == 0;
            p[0] = a ? 230 : 40; p[1] = a ? 200 : 90; p[2] = a ? 60 : 200; p[3] = 255;
        }
    g.checker = make_texture(g, "gallery.checker", 8, 8, checker);
    // A sheet of three 4x4 cells across: blue, a red and yellow checker, blue. The ui scene
    // draws the middle one alone, as Krome draws a region, and none of the blue may show.
    u8 sheet[12 * 4 * 4];
    for (u32 y = 0; y < 4; ++y)
        for (u32 x = 0; x < 12; ++x) {
            u8* p = sheet + (y * 12 + x) * 4;
            bool mid = x >= 4 && x < 8, a = ((x + y) & 1) == 0;
            p[0] = mid ? 230 : 30; p[1] = mid ? (a ? 210 : 40) : 60; p[2] = mid ? 40 : 230; p[3] = 255;
        }
    g.sheet = make_texture(g, "gallery.sheet", 12, 4, sheet);
    // A 2x2 mask, its bytes as they are: red at the top left and bottom right, green and
    // (90, 0, 0) at the others, for a look confined to where a mask is a box's own.
    const u8 mask[2 * 2 * 4] = {255, 0, 0, 255, 0, 255, 0, 255, 90, 0, 0, 255, 255, 0, 0, 255};
    g.mask = make_texture(g, "gallery.mask", 2, 2, mask, TextureFormat::RGBA8_UNORM);
    // A 64x64 disc: white, alpha falling off toward the rim, for blending and linear filtering.
    static u8 disc[64 * 64 * 4];
    for (u32 y = 0; y < 64; ++y)
        for (u32 x = 0; x < 64; ++x) {
            u8* p = disc + (y * 64 + x) * 4;
            i32 dx = (i32)x * 2 - 63, dy = (i32)y * 2 - 63;
            i32 d2 = dx * dx + dy * dy; // integers: no libm in the picture
            i32 a = d2 >= 64 * 64 ? 0 : 255 - (255 * d2) / (64 * 64);
            p[0] = p[1] = p[2] = 255; p[3] = (u8)a;
        }
    g.disc = make_texture(g, "gallery.disc", 64, 64, disc);
    // A 16x16 "F": asymmetric every way, so a flip or a turn shows.
    static const char* glyph_rows[16] = {
        "................", ".##############.", ".##############.", ".###............", ".###............", ".###............",
        ".###############", ".###############", ".###............", ".###............", ".###............", ".###............",
        ".###............", ".###............", ".###............", "................"};
    u8 glyph[16 * 16 * 4];
    for (u32 y = 0; y < 16; ++y)
        for (u32 x = 0; x < 16; ++x) {
            u8* p = glyph + (y * 16 + x) * 4;
            bool on = glyph_rows[y][x] == '#';
            p[0] = on ? 255 : 0; p[1] = on ? 255 : 0; p[2] = on ? 255 : 0; p[3] = on ? 255 : 0;
        }
    g.glyph = make_texture(g, "gallery.glyph", 16, 16, glyph);
    make_shapes(g);
}

Handle make_material(Gallery& g, const char* name, Handle tex, BlendMode blend, TextureFilter filter, color tint,
                     const char* shader = nullptr, color p1 = color_white()) {
    MaterialDesc d;
    d.name    = name;
    d.texture = tex;
    d.blend   = blend;
    d.filter  = filter;
    d.tint    = tint;
    d.shader  = shader ? name_str(name_intern(shader)) : nullptr;
    d.params[4] = p1.r; d.params[5] = p1.g; d.params[6] = p1.b; d.params[7] = p1.a;
    return renderer_material_create(g.r, d);
}

void make_materials(Gallery& g) {
    g.opaque_checker = make_material(g, "gallery.opaque_checker", g.checker, BlendMode::Opaque, TextureFilter::Nearest, color_white());
    g.linear_checker = make_material(g, "gallery.linear_checker", g.checker, BlendMode::Opaque, TextureFilter::Linear, color_white());
    g.alpha_disc     = make_material(g, "gallery.alpha_disc", g.disc, BlendMode::Alpha, TextureFilter::Linear, color_white());
    g.add_disc       = make_material(g, "gallery.add_disc", g.disc, BlendMode::Additive, TextureFilter::Linear, color_white());
    g.alpha_glyph    = make_material(g, "gallery.alpha_glyph", g.glyph, BlendMode::Alpha, TextureFilter::Nearest, color_white());
    g.tinted_disc    = make_material(g, "gallery.tinted_disc", g.disc, BlendMode::Alpha, TextureFilter::Linear, color_rgba(1.0f, 0.4f, 0.4f, 1.0f));
    g.rings          = make_material(g, "gallery.rings", g.disc, BlendMode::Alpha, TextureFilter::Linear, color_white(), "gallery_rings",
                                     color_rgba(0.2f, 0.5f, 1.0f, 1.0f));
}

// ---- the render world -------------------------------------------------------------------------

struct Sprite {
    Placement2   placement;
    Handle       material;
    rect2        uv{0, 0, 1, 1};
    vec2         size{64, 64};
    color        tint = color_white();
    i32          layer = 0;
    SpriteSpace  space = SpriteSpace::World;
    ScreenAnchor anchor = ScreenAnchor::Center;
    SpriteSort   sort = SpriteSort::Row;
    f32          order = 0.0f;
};

Sprite at(f32 x, f32 y, Handle material, f32 size = 64.0f) {
    Sprite s;
    s.placement.position = point2{x, y};
    s.material = material;
    s.size = vec2{size, size};
    return s;
}

RenderSpriteState state_of(const Sprite& s, bool snap) {
    RenderSpriteState st{};
    st.placement = s.placement;
    st.material  = s.material;
    st.uv        = s.uv;
    st.size      = s.size;
    st.tint      = s.tint;
    st.layer     = s.layer;
    st.space     = s.space;
    st.anchor    = s.anchor;
    st.sort      = s.sort;
    st.order     = s.order;
    st.snap      = snap;
    return st;
}

// A new sprite, set in the current tick: where it is is where it was.
Handle add(Gallery& g, const Sprite& s) {
    Handle h = Handle::make(0, 1, (u32)g.next_entity++); // an entity the renderer keys by; no ktable behind it
    g.deltas.push(SpriteDelta{SpriteDeltaKind::Set, h, state_of(s, true)});
    g.live.push(h);
    return h;
}

// The same sprite moved in the current tick: the renderer interpolates from where it was.
void move(Gallery& g, Handle h, const Sprite& s) { g.deltas.push(SpriteDelta{SpriteDeltaKind::Set, h, state_of(s, false)}); }

void tick(Gallery& g) { g.deltas.push(SpriteDelta{SpriteDeltaKind::Tick, Handle{}, RenderSpriteState{}}); }

void clear(Gallery& g) {
    for (Handle h : g.live) g.deltas.push(SpriteDelta{SpriteDeltaKind::Remove, h, RenderSpriteState{}});
    g.live.clear();
}

void flush(Gallery& g) {
    renderer_apply(g.r, g.deltas.span());
    g.deltas.clear();
}

RenderView view_of(f32 alpha) {
    RenderView v;
    v.alpha = alpha;
    v.view  = rect2{-(f32)kWidth * 0.5f, -(f32)kHeight * 0.5f, (f32)kWidth, (f32)kHeight}; // one world unit a pixel, centered
    v.clear_color = color_rgba(0.09f, 0.09f, 0.11f, 1.0f);
    return v;
}

// A few frames so uploads land and nothing is half-made, then one kept as a screenshot.
void render(Gallery& g, const RenderView& view) {
#if KV_DEV
    if (g.debug3.len) renderer3_debug_lines(g.r, g.debug3.span()); // a frame's lines last that frame
#endif
    renderer_render(g.r, view);
}

void shoot(Gallery& g, const char* scene, const RenderView& view) {
    for (u32 i = 0; i < 4; ++i) { platform_pump(*g.e); render(g, view); }
    char path[512];
    format(path, sizeof path, "%s/gallery_%s.ppm", g.out, scene);
    io_remove(path);
    renderer_screenshot(g.r, path);
    for (u32 i = 0; i < 8; ++i) {
        platform_pump(*g.e);
        render(g, view);
        IoBytes shot; // the frame that carries it writes it before render returns
        if (io_read_file(path, &shot)) {
            bool any = shot.size > 0;
            shot.free();
            if (any) { ++g.written; KV_INFO("gallery", "%s", path); return; }
        }
    }
    ++g.failed;
    KV_ERROR("gallery", "no screenshot for '%s'", scene);
}

// ---- the scenes -------------------------------------------------------------------------------

// Every blend over an opaque background, layered: alpha discs, additive discs over them, an
// opaque glyph over both, tints.
void scene_blends(Gallery& g) {
    Sprite bg = at(0, 0, g.opaque_checker);
    // The uv repeats the checker: 64 units a repeat, 8 a texel, so every texel edge falls on a
    // pixel edge. (At 900x480, 7.5 a texel, edges fell on pixel centres, where each backend's
    // rounding picked a side and the references could not agree.)
    bg.size = vec2{960, 512}; bg.uv = rect2{0, 0, 15, 8}; bg.layer = -10;
    add(g, bg);
    for (i32 i = 0; i < 5; ++i) {
        Sprite a = at(-320.0f + 120.0f * (f32)i, 60, g.alpha_disc, 140);
        a.tint = color_rgba(0.2f * (f32)i, 0.6f, 1.0f - 0.2f * (f32)i, 0.4f + 0.15f * (f32)i);
        add(g, a);
        Sprite b = at(-320.0f + 120.0f * (f32)i, -40, g.add_disc, 140);
        b.layer = 1;
        b.tint = color_rgba(1.0f, 0.3f + 0.15f * (f32)i, 0.2f, 1.0f);
        add(g, b);
    }
    Sprite op = at(0, -160, g.alpha_glyph, 96);
    op.layer = 2;
    add(g, op);
    Sprite tinted = at(300, -160, g.tinted_disc, 120);
    tinted.layer = 2;
    add(g, tinted);
}

// Rotations, scales, mirrors and uv rects on the asymmetric glyph.
void scene_transform(Gallery& g) {
    for (i32 i = 0; i < 8; ++i) {
        Sprite s = at(-385.0f + 110.0f * (f32)i, 140, g.alpha_glyph, 80);
        s.placement.rotation = (f32)i * kPi * 0.25f;
        add(g, s);
    }
    const vec2 scales[] = {{1, 1}, {-1, 1}, {1, -1}, {-1, -1}, {2, 1}, {1, 0.5f}};
    for (i32 i = 0; i < 6; ++i) {
        Sprite s = at(-340.0f + 136.0f * (f32)i, 0, g.alpha_glyph, 80);
        s.placement.scale = scales[i];
        add(g, s);
    }
    // The glyph's top half, its left half, and the whole repeated 3x2.
    Sprite top = at(-200, -150, g.alpha_glyph, 96);  top.uv = rect2{0, 0, 1, 0.5f};
    Sprite left = at(0, -150, g.alpha_glyph, 96);    left.uv = rect2{0, 0, 0.5f, 1};
    Sprite rep = at(200, -150, g.alpha_glyph, 96);   rep.uv = rect2{0, 0, 3, 2}; rep.size = vec2{144, 96};
    add(g, top); add(g, left); add(g, rep);
}

// The checker magnified with each filter, and the disc magnified with linear.
void scene_filter(Gallery& g) {
    Sprite n = at(-240, 0, g.opaque_checker, 320);
    Sprite l = at(160, 0, g.linear_checker, 320);
    Sprite d = at(400, 150, g.alpha_disc, 150);
    d.layer = 1;
    add(g, n); add(g, l); add(g, d);
}

// Sorting within a layer: by key (row order reversed), by feet (lower on screen in front),
// and row order where keys tie.
void scene_sort(Gallery& g) {
    for (i32 i = 0; i < 6; ++i) { // keyed: the first added drawn last
        Sprite s = at(-380.0f + 40.0f * (f32)i, 120, g.alpha_disc, 120);
        s.tint = color_rgba(1.0f - 0.15f * (f32)i, 0.3f, 0.15f * (f32)i, 1.0f);
        s.sort = SpriteSort::Key;
        s.order = (f32)(10 - i);
        add(g, s);
    }
    for (i32 i = 0; i < 6; ++i) { // feet: a staircase going up and right, each in front of the next
        Sprite s = at(-60.0f + 40.0f * (f32)i, -60.0f + 30.0f * (f32)i, g.alpha_disc, 120);
        s.tint = color_rgba(0.3f, 1.0f - 0.15f * (f32)i, 0.2f + 0.15f * (f32)i, 1.0f);
        s.sort = SpriteSort::Feet;
        s.order = -60.0f;
        s.layer = 1;
        add(g, s);
    }
    for (i32 i = 0; i < 6; ++i) { // equal keys: row order
        Sprite s = at(220.0f + 30.0f * (f32)i, -150, g.alpha_disc, 120);
        s.tint = color_rgba(0.2f + 0.15f * (f32)i, 0.2f, 1.0f, 1.0f);
        s.sort = SpriteSort::Key;
        s.order = 5.0f;
        s.layer = 2;
        add(g, s);
    }
}

// Interpolation: glyphs moved, turned and scaled between the last two ticks, drawn at an
// interpolation point; a sprite not set in the last tick stays where it is.
Handle g_moving[4];
void scene_interpolate_setup(Gallery& g) {
    for (i32 i = 0; i < 4; ++i) {
        Sprite s = at(-300.0f, 120.0f - 80.0f * (f32)i, g.alpha_glyph, 64);
        g_moving[i] = add(g, s);
    }
    Sprite still = at(0, -200, g.tinted_disc, 80);
    add(g, still);
    flush(g);
    tick(g);
    for (i32 i = 0; i < 4; ++i) {
        Sprite s = at(300.0f, 120.0f - 80.0f * (f32)i, g.alpha_glyph, 64);
        if (i >= 1) s.placement.rotation = kPi;        // half a turn
        if (i >= 2) s.placement.scale = vec2{2, 2};      // doubled
        if (i == 3) s.placement.position.y += 40.0f;     // and up
        move(g, g_moving[i], s);
    }
}

// The camera zoomed in and turned; screen sprites at the window's corners and center,
// untouched by it.
RenderView scene_camera(Gallery& g) {
    Sprite bg = at(0, 0, g.opaque_checker);
    bg.size = vec2{600, 400}; bg.uv = rect2{0, 0, 6, 4};
    add(g, bg);
    for (i32 i = 0; i < 3; ++i) {
        Sprite s = at(-150.0f + 150.0f * (f32)i, 0, g.alpha_glyph, 80);
        s.layer = 1;
        add(g, s);
    }
    const ScreenAnchor anchors[] = {ScreenAnchor::TopLeft, ScreenAnchor::TopRight, ScreenAnchor::BottomLeft, ScreenAnchor::BottomRight, ScreenAnchor::Center};
    for (i32 i = 0; i < 5; ++i) {
        Sprite s = at(0, 0, g.alpha_glyph, 48);
        s.space = SpriteSpace::Screen;
        s.anchor = anchors[i];
        s.layer = 10;
        s.tint = color_rgba(1.0f, 0.8f, 0.2f, 1.0f);
        // Inset from the corner it is measured from (the anchor's direction, inward).
        i32 ax = 0, ay = 0;
        screen_anchor_dir(anchors[i], &ax, &ay);
        s.placement.position = point2{-40.0f * (f32)ax, -40.0f * (f32)ay};
        add(g, s);
    }
    RenderView v = view_of(0.0f);
    v.view = rect2{-240, -135, 480, 270}; // twice the zoom
    v.rotation = kPi / 6.0f;              // a sixth of a turn
    return v;
}

// A game's sprite shader, and a post shader over the layers below 5; a glyph above it.
void scene_shaders(Gallery& g) {
    Sprite bg = at(0, 0, g.opaque_checker);
    bg.size = vec2{960, 512}; bg.uv = rect2{0, 0, 15, 8}; bg.layer = -10; // 8 units a texel, as in blends
    add(g, bg);
    for (i32 i = 0; i < 3; ++i) add(g, at(-300.0f + 300.0f * (f32)i, 40, g.rings, 200));
    Sprite over = at(0, -180, g.alpha_glyph, 96);
    over.layer = 5; // at the post layer: drawn over the post pass, untouched by it
    add(g, over);
    renderer_post_layer(g.r, 5, "gallery_post");
    const f32 params[4] = {0.2f, 1.0f, 0.4f, 0.6f};
    renderer_post_params(g.r, params, 1);
}

// The UI primitive (korvid/render/ui.h): boxes with every corner, border, gradient and
// shadow it has, an image in a box, a region of a sheet, glyphs, and clips nested in clips, over a sprite
// background, with a sprite on the layer above the list drawn over it.
UiBox ui_box(f32 x, f32 y, f32 w, f32 h, color fill, f32 radius = 0.0f) {
    UiBox b;
    b.rect = rect2{x, y, w, h};
    b.fill = fill;
    for (f32& r : b.radius) r = radius;
    return b;
}

void scene_ui(Gallery& g, UiList& l) {
    Sprite bg = at(0, 0, g.opaque_checker);
    bg.size = vec2{960, 512}; bg.uv = rect2{0, 0, 15, 8}; bg.layer = -10;
    add(g, bg);
    Sprite over = at(380, -200, g.alpha_glyph, 64);
    over.layer = 1; // above the list's layer
    add(g, over);

    const color panel = color_rgba(0.13f, 0.15f, 0.19f, 1.0f), accent = color_rgba(0.35f, 0.63f, 1.0f, 1.0f);
    const color white = color_white();
    // A panel with a soft shadow, a border and rounded corners.
    UiBox card = ui_box(40, 40, 400, 220, panel, 12);
    card.border = 1; card.border_color = color_rgba(1, 1, 1, 0.18f);
    card.shadow_color = color_rgba(0, 0, 0, 0.6f); card.shadow_blur = 18; card.shadow_offset = vec2{0, 8};
    l.box(card);
    // Corners: none, small, pill, one each, and a circle.
    f32 x = 64;
    const f32 radii[] = {0, 4, 14};
    for (f32 r : radii) { l.box(ui_box(x, 64, 80, 28, accent, r)); x += 96; }
    UiBox odd = ui_box(x, 64, 64, 28, accent);
    odd.radius[0] = 14; odd.radius[1] = 0; odd.radius[2] = 14; odd.radius[3] = 0;
    l.box(odd);
    l.box(ui_box(64, 108, 40, 40, color_rgba(1.0f, 0.55f, 0.2f, 1.0f), 20));
    // Borders of one and two pixels, with and without a fill.
    UiBox b1 = ui_box(120, 108, 120, 40, color_rgba(0, 0, 0, 0), 6);
    b1.border = 1; b1.border_color = white;
    l.box(b1);
    UiBox b2 = ui_box(256, 108, 160, 40, color_rgba(0.2f, 0.22f, 0.28f, 1.0f), 6);
    b2.border = 2; b2.border_color = accent;
    l.box(b2);
    // Gradients: down, across, and on the diagonal.
    const f32 angles[] = {90, 0, 45};
    x = 64;
    for (f32 a : angles) {
        UiBox gr = ui_box(x, 168, 112, 72, color_rgba(0.95f, 0.3f, 0.45f, 1.0f), 8);
        gr.gradient = true; gr.fill2 = color_rgba(0.25f, 0.2f, 0.9f, 1.0f); gr.angle = a;
        l.box(gr);
        x += 124;
    }
    // An image in a rounded box, and the glyph as text would be drawn, in two colors.
    UiBox img = ui_box(480, 40, 160, 120, white, 16);
    img.textured = true; img.texture = renderer_texture_slot(g.r, g.checker); img.uv = rect2{0, 0, 2, 1.5f};
    l.box(img);
    for (u32 i = 0; i < 6; ++i) {
        UiGlyph gl;
        gl.rect = rect2{480.0f + 24.0f * (f32)i, 180, 16, 16};
        gl.uv = rect2{0, 0, 1, 1};
        gl.texture = renderer_texture_slot(g.r, g.glyph);
        gl.tint = i & 1 ? accent : white;
        l.glyph(gl);
    }
    // Clips: a box clipped by a rect that cuts its corner, and inside a clipped rect, glyphs
    // and a box that run past both edges of a second, smaller one.
    u32 outer = l.clip(rect2{680, 40, 240, 200});
    UiBox frame = ui_box(670, 30, 140, 100, accent, 20);
    frame.clip = outer;
    l.box(frame);
    u32 inner = l.clip(rect2{700, 150, 160, 60});
    UiBox under = ui_box(690, 140, 200, 40, color_rgba(0.9f, 0.9f, 0.3f, 1.0f), 10);
    under.clip = inner;
    l.box(under);
    for (u32 i = 0; i < 10; ++i) {
        UiGlyph gl;
        gl.rect = rect2{684.0f + 20.0f * (f32)i, 186, 24, 24};
        gl.uv = rect2{0, 0, 1, 1};
        gl.texture = renderer_texture_slot(g.r, g.glyph);
        gl.tint = color_rgba(0.1f, 0.1f, 0.1f, 1.0f);
        gl.clip = inner;
        l.glyph(gl);
    }
    // A translucent box over the card's edge, and a shadow spread wider than its box.
    UiBox glass = ui_box(360, 220, 200, 120, color_rgba(1, 1, 1, 0.25f), 18);
    glass.border = 1; glass.border_color = color_rgba(1, 1, 1, 0.5f);
    l.box(glass);
    UiBox lifted = ui_box(120, 340, 240, 120, panel, 10);
    lifted.shadow_color = color_rgba(0.35f, 0.63f, 1.0f, 0.8f); lifted.shadow_blur = 24; lifted.shadow_spread = 6;
    l.box(lifted);
    // Shapes (patherizer): a one-colour icon at 20, 40 and 80 px, white and tinted, and a
    // coloured badge, each drawn at the size it was rasterized.
    f32 gx = 600;
    for (u32 i = 0; i < 3; ++i) {
        f32 sz = (f32)(20u << i);
        for (u32 k = 0; k < 2; ++k) {
            UiBox ic = ui_box(gx, 280.0f + (f32)k * 100.0f, sz, sz, k ? accent : white);
            ic.textured = true; ic.texture = renderer_texture_slot(g.r, g.gear[i]); ic.uv = rect2{0, 0, 1, 1};
            l.box(ic);
        }
        gx += sz + 24.0f;
    }
    // A region of a sheet (Krome slice 7): the middle cell at 6x and 11x nearest, then at 6x,
    // 11x and 2.75x linear, each sample held half a texel inside it.
    const f32 cells[][2] = {{384, 24}, {416, 44}, {468, 24}, {500, 44}, {552, 11}};
    for (u32 i = 0; i < 5; ++i) {
        UiBox cell = ui_box(cells[i][0], 380, cells[i][1], cells[i][1], white);
        cell.textured = true; cell.nearest = i < 2; cell.texture = renderer_texture_slot(g.r, g.sheet);
        cell.uv = rect2{4.0f / 12.0f, 0, 4.0f / 12.0f, 1};
        l.box(cell);
    }
    // Tiled (Krome slice 7): the sheet's two blue columns and two of the checker, every 12
    // pixels from the box's top left, nearest, the last column and row cut.
    UiBox tiled = ui_box(384, 432, 150, 40, white);
    tiled.textured = true; tiled.nearest = true; tiled.texture = renderer_texture_slot(g.r, g.sheet);
    tiled.uv = rect2{2.0f / 12.0f, 0, 4.0f / 12.0f, 1}; tiled.tile = vec2{12, 12};
    l.box(tiled);
    // A look computed from the pixels (Krome slice 7): the sheet's middle cell greyed, its hue
    // turned 120 degrees, at half its gain, and at 1.6 (held at 1).
    const f32 adjust[][3] = {{1, 0, 0}, {1, 120, 1}, {0.5f, 0, 1}, {1.6f, 0, 1}};
    for (u32 i = 0; i < 4; ++i) {
        UiBox ab = ui_box(384.0f + 28.0f * (f32)i, 486, 24, 24, white);
        ab.textured = true; ab.nearest = true; ab.texture = renderer_texture_slot(g.r, g.sheet);
        ab.uv = rect2{4.0f / 12.0f, 0, 4.0f / 12.0f, 1};
        ab.gain[0] = ab.gain[1] = ab.gain[2] = adjust[i][0]; ab.hue = adjust[i][1]; ab.saturation = adjust[i][2];
        l.box(ab);
    }
    // Confined to a mask (Krome slice 8): the cell greyed only where the 2x2 mask is red, and
    // only where its red channel is 90.
    for (u32 i = 0; i < 2; ++i) {
        UiBox mb = ui_box(384.0f + 28.0f * (f32)(4 + i), 486, 24, 24, white);
        mb.textured = true; mb.nearest = true; mb.texture = renderer_texture_slot(g.r, g.sheet);
        mb.uv = rect2{4.0f / 12.0f, 0, 4.0f / 12.0f, 1};
        mb.saturation = 0.0f;
        mb.mask = renderer_texture_slot(g.r, g.mask);
        mb.mask_rect = mb.rect;
        mb.mask_key = i == 0 ? 0xFF0000u : 90u;
        mb.mask_red = i == 1;
        l.box(mb);
    }
    UiBox badge = ui_box(800, 280, 120, 120, white);
    badge.textured = true; badge.texture = renderer_texture_slot(g.r, g.badge); badge.uv = rect2{0, 0, 1, 1};
    l.box(badge);
    renderer_ui_set(g.r, 0, l);
}


// ---- the 3D scenes (3D slice 1) ------------------------------------------------------------

Handle mesh_of(Gallery& g, MeshData& m) {
    Handle h = renderer3_mesh_create(g.r, m.desc());
    return h;
}

Handle material3(Gallery& g, const char* name, color c, Handle tex = Handle{}, Filter3 filter = Filter3::Linear,
                 AlphaMode3 mode = AlphaMode3::Opaque, bool two_sided = false) {
    Material3Desc d;
    d.name = name;
    d.base_color = c;
    d.base_color_map = texture_map3(tex, filter);
    d.alpha_mode = mode;
    d.double_sided = two_sided;
    return renderer3_material_create(g.r, d);
}

void make_meshes3(Gallery& g) {
    MeshData m;
    g.box      = mesh_of(g, shape3_box(m, vec3{1, 1, 1}));
    g.sphere   = mesh_of(g, shape3_sphere(m, 0.5f, 32, 16));
    g.cylinder = mesh_of(g, shape3_cylinder(m, 0.5f, 1.0f, 32));
    g.cone     = mesh_of(g, shape3_cone(m, 0.5f, 1.0f, 32));
    g.capsule  = mesh_of(g, shape3_capsule(m, 0.35f, 1.2f, 32, 8));
    g.plane    = mesh_of(g, shape3_plane(m, vec2{1, 1}));
    g.ground   = mesh_of(g, shape3_plane(m, vec2{12, 12}, 6));
    { // billboard3's quad (3D slice 5): corners at +-0.5 facing +z, two unused vertices for its bounds
        const Vertex3 v[6] = {
            {{-0.5f, -0.5f, 0.0f}, {0, 0, 1}, {0, 1}, {1, 1, 1, 1}}, {{0.5f, -0.5f, 0.0f}, {0, 0, 1}, {1, 1}, {1, 1, 1, 1}},
            {{0.5f, 0.5f, 0.0f}, {0, 0, 1}, {1, 0}, {1, 1, 1, 1}},   {{-0.5f, 0.5f, 0.0f}, {0, 0, 1}, {0, 0}, {1, 1, 1, 1}},
            {{-1.0f, -1.0f, 0.0f}, {0, 0, 1}, {0, 0}, {1, 1, 1, 1}}, {{1.0f, 1.0f, 0.0f}, {0, 0, 1}, {0, 0}, {1, 1, 1, 1}},
        };
        const u16 idx[6] = {0, 1, 2, 0, 2, 3};
        MeshDesc d;
        d.vertices = Span<const Vertex3>(v, 6);
        d.indices16 = Span<const u16>(idx, 6);
        d.name = "gallery board quad";
        g.quad = renderer3_mesh_create(g.r, d);
    }
    m.free();
    g.red     = material3(g, "red", color_rgba(0.8f, 0.1f, 0.08f));
    g.green   = material3(g, "green", color_rgba(0.1f, 0.6f, 0.15f));
    g.blue    = material3(g, "blue", color_rgba(0.1f, 0.25f, 0.8f));
    g.yellow  = material3(g, "yellow", color_rgba(0.85f, 0.7f, 0.1f));
    g.orange  = material3(g, "orange", color_rgba(0.9f, 0.4f, 0.05f));
    g.white3  = material3(g, "white", color_rgba(0.9f, 0.9f, 0.9f));
    g.grey3   = material3(g, "grey", color_rgba(0.3f, 0.3f, 0.32f));
    g.ground3 = material3(g, "ground", color_rgba(0.7f, 0.7f, 0.7f), g.checker, Filter3::Nearest);
    g.checker3 = material3(g, "checker", color_white(), g.checker, Filter3::Linear);
    g.mask3   = material3(g, "mask", color_rgba(1.0f, 0.9f, 0.6f), g.disc, Filter3::Linear, AlphaMode3::Mask, true);
    const color hues[4] = {color_rgba(1, 1, 1), color_rgba(1, 0, 0), color_rgba(0, 1, 0), color_rgba(0, 0, 1)};
    for (u32 r = 0; r < 4; ++r)
        for (u32 i = 0; i < 24; ++i) {
            f32 t = (f32)i / 23.0f, v = 16.0f * t * t; // 0 to 16, finer near the dark end
            g.ramp[r][i] = material3(g, "ramp", color_rgba(hues[r].r * v, hues[r].g * v, hues[r].b * v));
        }
}

void put3(Gallery& g, Handle mesh, Handle material, const Placement3& p, u32 view_mask = 0) {
    Mesh3Delta d{};
    d.kind = Mesh3DeltaKind::Set;
    d.entity = Handle::make(0, 1, (u32)g.next_entity++);
    d.state.mesh = mesh;
    d.state.material = material;
    d.state.placement = p;
    d.state.view_mask = view_mask ? view_mask : g.put_mask;
    d.state.decals = !g.put_no_decals;
    g.deltas3.push(d);
    g.live3.push(d.entity);
}

// A point light (3D slice 2): its color, its intensity in candela, its range (0: none).
void light3(Gallery& g, point3 at, color c, f32 candela, f32 range = 0.0f) {
    Light3Delta d{};
    d.kind = Light3DeltaKind::Set;
    d.entity = Handle::make(0, 1, (u32)g.next_entity++);
    d.state.position = at;
    d.state.color = c;
    d.state.candela = candela;
    d.state.range = range;
    g.lights3.push(d);
    g.live_lights.push(d.entity);
}

void clear3(Gallery& g) {
    for (Handle h : g.live3) g.deltas3.push(Mesh3Delta{Mesh3DeltaKind::Remove, h, RenderMesh3State{}});
    g.live3.clear();
    renderer3_apply(g.r, g.deltas3.span());
    g.deltas3.clear();
    for (Handle h : g.live_lights) g.lights3.push(Light3Delta{Light3DeltaKind::Remove, h, RenderLight3State{}});
    g.live_lights.clear();
    renderer3_lights(g.r, g.lights3.span());
    g.lights3.clear();
    renderer3_view(g.r, nullptr);
    renderer3_particles(g.r, Span<const ParticleRun3>{}, Span<const Particle3>{}); // 3D slice 5
    renderer3_decals(g.r, Span<const RenderDecal3>{});
}

void flush3(Gallery& g) {
    Mesh3Delta t{};
    t.kind = Mesh3DeltaKind::Tick;
    g.deltas3.push(t);
    renderer3_apply(g.r, g.deltas3.span());
    g.deltas3.clear();
    g.lights3.push(Light3Delta{Light3DeltaKind::Tick, Handle{}, RenderLight3State{}});
    renderer3_lights(g.r, g.lights3.span());
    g.lights3.clear();
}

View3 look(point3 eye, point3 target) {
    View3 v;
    v.position = eye;
    v.rotation = quat_look_rotation(target - eye);
    return v;
}

// Every shape builder, colored; a textured box at both filters; a mask material on a
// two-sided quad; a parented chain composed as scene3 composes; a checkered ground; a sprite
// layer under the world (its sky) and one over it.
void scene_cubes3_objects(Gallery& g) {
    put3(g, g.ground, g.ground3, placement3_at(point3{0, 0, 0}));
    const Handle shapes[5] = {g.box, g.sphere, g.cylinder, g.cone, g.capsule};
    const Handle mats[5] = {g.red, g.green, g.blue, g.yellow, g.orange};
    for (u32 i = 0; i < 5; ++i) {
        f32 y = shapes[i] == g.capsule ? 0.6f : 0.5f;
        put3(g, shapes[i], mats[i], placement3_at(point3{-4.0f + 2.0f * (f32)i, y, 0}, quat_axis_angle(vec3_y(), 0.4f * (f32)i)));
    }
    put3(g, g.box, g.checker3, placement3_at(point3{-4, 0.75f, -3}, quat_axis_angle(vec3{1, 1, 0}, 0.6f), vec3{1.5f, 1.5f, 1.5f}));
    put3(g, g.box, g.ground3, placement3_at(point3{-2, 0.75f, -3}, quat_axis_angle(vec3{0, 1, 1}, 0.5f), vec3{1.5f, 1.5f, 1.5f}));
    put3(g, g.plane, g.mask3, placement3_at(point3{0.5f, 1.0f, -3}, quat_axis_angle(vec3_x(), KV_PI * 0.5f), vec3{1.8f, 1, 1.8f}));
    Placement3 base = placement3_at(point3{3, 0.4f, -3}, quat_axis_angle(vec3_y(), 0.3f), vec3{0.8f, 0.8f, 0.8f});
    Placement3 link = placement3_compose(base, placement3_at(point3{0, 1.0f, 0}, quat_axis_angle(vec3_z(), 0.5f), vec3{0.7f, 0.7f, 0.7f}));
    Placement3 tip  = placement3_compose(link, placement3_at(point3{0, 1.2f, 0}, quat_axis_angle(vec3_x(), 0.7f), vec3{0.6f, 0.6f, 0.6f}));
    put3(g, g.box, g.white3, base);
    put3(g, g.box, g.blue, link);
    put3(g, g.sphere, g.red, tip);
}

void scene_cubes3_sprites(Gallery& g) {
    Sprite sky = at(0, 0, g.opaque_checker);
    sky.size = vec2{960, 544}; sky.uv = rect2{0, 0, 15, 8.5f}; sky.layer = -1;
    sky.tint = color_rgba(0.25f, 0.3f, 0.45f);
    add(g, sky);
    for (i32 i = 0; i < 3; ++i) {
        Sprite hud = at(-400.0f + 60.0f * (f32)i, 220, g.alpha_disc, 48);
        hud.layer = 1;
        hud.tint = color_rgba(1.0f, 0.8f - 0.3f * (f32)i, 0.2f, 0.9f);
        add(g, hud);
    }
}

View3 scene_cubes3(Gallery& g) {
    scene_cubes3_objects(g);
    scene_cubes3_sprites(g);
    View3 v = look(point3{0, 5, 9}, point3{0, 0.5f, -1});
    v.fov_y = 0.9f;
    return v;
}

View3 scene_ortho3(Gallery& g) {
    scene_cubes3_objects(g);
    scene_cubes3_sprites(g);
    View3 v = look(point3{6, 7, 9}, point3{0, 0.5f, -1});
    v.projection = Projection3::Orthographic;
    v.height = 9.0f;
    v.near_z = 0.1f;
    v.far_z = 60.0f;
    return v;
}

// A blended instance with its sort point moved `bias` meters toward the camera (SortBias3).
void put3_biased(Gallery& g, Handle mesh, Handle material, const Placement3& p, f32 bias) {
    put3(g, mesh, material, p);
    g.deltas3[g.deltas3.len - 1].state.sort_bias = bias;
}

// Blended surfaces (3D slice 5), sorted far to near by their centers: three panes of colored
// glass at angles, overlapping, before a box and a ball; a ring of spheres round a pillar, each
// half seen through the others; and the cases the sort gets wrong, at the right: two blended
// boxes through each other (each drawn whole over the other where it is nearer), and a glass
// case round a candle twice, the candle's center behind the case's, so the case is drawn after
// it and its back wall over it (left), and with the candle's sort point moved half a meter
// toward the camera (right), the workaround. Nothing blended lies in another surface's plane:
// the GPU and the CPU renderer settle a tie of depths differently.
View3 scene_blend3(Gallery& g) {
    put3(g, g.ground, g.ground3, placement3_at(point3{0, 0, 0}));
    put3(g, g.box, g.orange, placement3_at(point3{0.2f, 0.5f, -3.2f}));
    put3(g, g.sphere, g.blue, placement3_at(point3{-0.9f, 0.5f, -2.8f}));
    const Handle panes[3] = {material3(g, "glass red", color_rgba(0.9f, 0.1f, 0.1f, 0.45f), Handle{}, Filter3::Linear, AlphaMode3::Blend, true),
                             material3(g, "glass green", color_rgba(0.1f, 0.85f, 0.2f, 0.45f), Handle{}, Filter3::Linear, AlphaMode3::Blend, true),
                             material3(g, "glass blue", color_rgba(0.15f, 0.3f, 0.95f, 0.45f), Handle{}, Filter3::Linear, AlphaMode3::Blend, true)};
    for (u32 i = 0; i < 3; ++i) {
        quat stand = quat_axis_angle(vec3_y(), -0.5f + 0.5f * (f32)i) * quat_axis_angle(vec3_x(), KV_PI * 0.5f);
        put3(g, g.plane, panes[i], placement3_at(point3{-0.7f + 0.7f * (f32)i, 1.1f, -0.8f * (f32)i}, stand, vec3{2.0f, 1, 2.2f}));
    }
    // The ring.
    put3(g, g.cylinder, g.grey3, placement3_at(point3{-4.2f, 0.0f, -1.5f}, quat{}, vec3{0.5f, 2.6f, 0.5f}));
    const Handle ring[2] = {material3(g, "glass white", color_rgba(0.95f, 0.95f, 0.9f, 0.5f), Handle{}, Filter3::Linear, AlphaMode3::Blend),
                            material3(g, "glass yellow", color_rgba(0.95f, 0.75f, 0.1f, 0.5f), Handle{}, Filter3::Linear, AlphaMode3::Blend)};
    for (u32 i = 0; i < 8; ++i) {
        f32 a = KV_PI * 2.0f * (f32)i / 8.0f;
        put3(g, g.sphere, ring[i % 2], placement3_at(point3{-4.2f + 1.1f * cos(a), 1.3f, -1.5f + 1.1f * sin(a)}, quat{}, vec3{0.8f, 0.8f, 0.8f}));
    }
    // What still goes wrong.
    const Handle wrong[2] = {material3(g, "glass rose", color_rgba(0.95f, 0.3f, 0.5f, 0.55f), Handle{}, Filter3::Linear, AlphaMode3::Blend),
                             material3(g, "glass sky", color_rgba(0.3f, 0.7f, 0.95f, 0.55f), Handle{}, Filter3::Linear, AlphaMode3::Blend)};
    put3(g, g.box, wrong[0], placement3_at(point3{3.6f, 0.65f, 0.6f}, quat_axis_angle(vec3_y(), 0.4f), vec3{1.2f, 1.2f, 1.2f}));
    put3(g, g.box, wrong[1], placement3_at(point3{4.1f, 0.8f, 0.3f}, quat_axis_angle(vec3{1, 1, 0}, 0.5f), vec3{1.0f, 1.0f, 1.0f}));
    const Handle case_glass = material3(g, "glass case", color_rgba(0.6f, 0.85f, 0.95f, 0.35f), Handle{}, Filter3::Linear, AlphaMode3::Blend, true);
    const Handle flame = material3(g, "candle", color_rgba(1.0f, 0.6f, 0.15f, 0.8f), Handle{}, Filter3::Linear, AlphaMode3::Blend);
    for (u32 k = 0; k < 2; ++k) {
        f32 x = 2.6f + 1.9f * (f32)k;
        put3(g, g.box, case_glass, placement3_at(point3{x, 0.78f, -2.6f}, quat{}, vec3{1.4f, 1.5f, 1.4f}));
        put3_biased(g, g.cylinder, flame, placement3_at(point3{x, 0.12f, -2.8f}, quat{}, vec3{0.35f, 1.0f, 0.35f}), k ? 0.5f : 0.0f);
    }
    View3 v = look(point3{0, 3.4f, 6.4f}, point3{0, 0.9f, -1.2f});
    v.fov_y = 0.95f;
    v.clear = true;
    v.clear_color = color{0.12f, 0.12f, 0.16f, 1.0f};
    return v;
}

// A billboard (3D slice 5): the quad billboard3 makes, as an instance with its facing, uv rect,
// tint and pivot. The gallery builds what billboard3's extract would send.
void put_board(Gallery& g, Handle material, point3 at, vec2 size, Billboard3Facing facing, rect2 uv = rect2{0, 0, 1, 1},
               color tint = color_white(), vec2 pivot = vec2{0.5f, 0.5f}, quat rot = quat{}) {
    put3(g, g.quad, material, placement3_at(at, rot, vec3{size.x, size.y, 1.0f}));
    RenderMesh3State& st = g.deltas3[g.deltas3.len - 1].state;
    st.facing = facing;
    st.uv[0] = uv.x; st.uv[1] = uv.y; st.uv[2] = uv.w; st.uv[3] = uv.h;
    st.tint = tint;
    st.pivot[0] = pivot.x; st.pivot[1] = pivot.y;
}

// A sprite material as billboard3 makes it into a render3 one: cut out, blended or added;
// two-sided; lit or not.
Handle board_material(Gallery& g, const char* name, Handle tex, BlendMode blend, Filter3 filter, color tint, bool lit = false) {
    Material3Desc d;
    d.name = name;
    d.base_color = tint;
    d.base_color_map = texture_map3(tex, filter);
    d.alpha_mode = blend == BlendMode::Opaque ? AlphaMode3::Mask : AlphaMode3::Blend;
    d.additive = blend == BlendMode::Additive;
    d.double_sided = true;
    d.unlit = !lit;
    d.metallic = 0.0f;
    d.roughness = 1.0f;
    return renderer3_material_create(g.r, d);
}

// Billboards (3D slice 5) from a camera looking down at them: at the left, "F"s cut out (as an
// Opaque sprite material is), turned about their up axis and standing on their feet, one on a
// row leaning right (its axis leans with it); in the middle, discs facing the camera, alpha over
// additive, sorted with a blended pane; behind, an "F" fixed flat on a wall; at the right, the
// sheet's middle cell by its uv rect at nearest, and two "F"s facing the camera under a sun from
// the left, lit (dark on its far side's light) and unlit.
View3 scene_billboard3(Gallery& g) {
    put3(g, g.ground, g.ground3, placement3_at(point3{0, 0, 0}));
    put3(g, g.box, g.grey3, placement3_at(point3{0, 1.0f, -3.6f}, quat{}, vec3{7, 2, 0.3f}));
    const Handle cut = board_material(g, "board F", g.glyph, BlendMode::Opaque, Filter3::Nearest, color_rgba(0.3f, 0.85f, 0.35f));
    for (u32 i = 0; i < 3; ++i)
        put_board(g, cut, point3{-4.6f + 0.9f * (f32)i, 0.0f, -1.0f + 0.8f * (f32)i}, vec2{1.0f, 1.6f}, Billboard3Facing::Axis, rect2{0, 0, 1, 1},
                  color_white(), vec2{0.5f, 0.0f}, quat_axis_angle(vec3_y(), 0.7f * (f32)i));
    put_board(g, cut, point3{-2.0f, 0.0f, 1.0f}, vec2{1.0f, 1.6f}, Billboard3Facing::Axis, rect2{0, 0, 1, 1}, color_white(), vec2{0.5f, 0.0f},
              quat_axis_angle(vec3_z(), -0.35f));
    const Handle soft = board_material(g, "board disc", g.disc, BlendMode::Alpha, Filter3::Linear, color_rgba(1.0f, 0.55f, 0.15f, 0.9f));
    const Handle glow = board_material(g, "board glow", g.disc, BlendMode::Additive, Filter3::Linear, color_rgba(0.25f, 0.5f, 1.0f));
    for (u32 i = 0; i < 3; ++i) {
        put_board(g, soft, point3{-0.6f + 0.6f * (f32)i, 1.2f + 0.2f * (f32)i, 0.4f - 0.5f * (f32)i}, vec2{1.2f, 1.2f}, Billboard3Facing::Camera);
        put_board(g, glow, point3{-0.3f + 0.6f * (f32)i, 0.9f, 0.9f - 0.5f * (f32)i}, vec2{1.0f, 1.0f}, Billboard3Facing::Camera);
    }
    const Handle pane = material3(g, "board pane", color_rgba(0.6f, 0.9f, 1.0f, 0.35f), Handle{}, Filter3::Linear, AlphaMode3::Blend, true);
    put3(g, g.plane, pane, placement3_at(point3{0.3f, 1.0f, -0.4f}, quat_axis_angle(vec3_x(), KV_PI * 0.5f), vec3{2.2f, 1, 1.8f}));
    const Handle wall = board_material(g, "board wall", g.glyph, BlendMode::Opaque, Filter3::Nearest, color_rgba(0.9f, 0.2f, 0.15f));
    put_board(g, wall, point3{-1.5f, 1.2f, -3.43f}, vec2{1.2f, 1.2f}, Billboard3Facing::Fixed);
    const Handle cell = board_material(g, "board sheet", g.sheet, BlendMode::Opaque, Filter3::Nearest, color_white());
    put_board(g, cell, point3{2.4f, 1.6f, -1.0f}, vec2{1.2f, 1.2f}, Billboard3Facing::Camera, rect2{1.0f / 3.0f, 0.0f, 1.0f / 3.0f, 1.0f});
    const Handle lit = board_material(g, "board lit", g.glyph, BlendMode::Opaque, Filter3::Nearest, color_rgba(0.9f, 0.9f, 0.9f), true);
    const Handle unlit = board_material(g, "board unlit", g.glyph, BlendMode::Opaque, Filter3::Nearest, color_rgba(0.9f, 0.9f, 0.9f));
    put_board(g, lit, point3{3.5f, 0.9f, 0.5f}, vec2{1.0f, 1.0f}, Billboard3Facing::Camera);
    put_board(g, unlit, point3{4.6f, 0.9f, 0.5f}, vec2{1.0f, 1.0f}, Billboard3Facing::Camera);
    View3 v = look(point3{0, 4.5f, 6.5f}, point3{0, 0.8f, -1.0f});
    v.fov_y = 0.95f;
    v.clear = true;
    v.clear_color = color{0.1f, 0.1f, 0.14f, 1.0f};
    v.env.ambient = color_rgba(0.2f, 0.2f, 0.22f);
    v.env.sun_count = 1;
    v.env.suns[0].direction = normalize(vec3{1.0f, -0.4f, -0.3f}); // from the left
    v.env.suns[0].lux = 3.0f;
    return v;
}

// Particles (3D slice 5), through particle3's simulation at a fixed step, so the picture is the
// same every run: at the left, smoke rising from behind a blended pane and drifting through it,
// each particle sorted on its own (Each), so the puffs past the pane are drawn over it; at the
// right the same effect drawn as one item (Group), so the pane goes over the whole column; in the middle, additive sparks from a burst, stretched along their
// velocity, falling; a flipbook playing the sheet's three cells; a lit puff under a sun from the
// left beside an unlit one, the lit one lit by an orange point light at its left too; high at the back, puffs rising into a wall, cut off where they meet
// it (left) and soft against it (right, a soft distance of 0.5 m).
View3 scene_particles3(Gallery& g) {
    put3(g, g.ground, g.ground3, placement3_at(point3{0, 0, 0}));
    const Handle pane = material3(g, "particles pane", color_rgba(0.55f, 0.85f, 1.0f, 0.4f), Handle{}, Filter3::Linear, AlphaMode3::Blend, true);
    for (u32 k = 0; k < 2; ++k)
        put3(g, g.plane, pane, placement3_at(point3{-3.2f + 6.4f * (f32)k, 1.3f, 0.6f}, quat_axis_angle(vec3_x(), KV_PI * 0.5f), vec3{1.6f, 1, 2.4f}));
    Emitter3Desc smoke;
    smoke.name = "smoke";
    smoke.rate = 14.0f;
    smoke.shape = EmitterShape3::Cone;
    smoke.angle = 0.25f;
    smoke.radius = 0.15f;
    smoke.lifetime = ParticleRange3{1.6f, 2.0f};
    smoke.speed = ParticleRange3{0.9f, 1.2f};
    smoke.size = ParticleRange3{0.5f, 0.7f};
    smoke.rotation = ParticleRange3{0.0f, 6.28f};
    smoke.spin = ParticleRange3{-0.6f, 0.6f};
    smoke.color_lo = color_rgba(0.45f, 0.4f, 0.4f, 0.85f);
    smoke.color_hi = color_rgba(0.7f, 0.6f, 0.55f, 0.85f);
    smoke.gravity = vec3{0, 0, 1.6f}; // drifting toward the camera, through the pane
    smoke.size_over_life.count = 2;
    smoke.size_over_life.t[1] = 1.0f;
    smoke.size_over_life.v[0][0] = 0.6f;
    smoke.size_over_life.v[1][0] = 1.8f;
    smoke.color_over_life.count = 3;
    smoke.color_over_life.t[1] = 0.2f;
    smoke.color_over_life.t[2] = 1.0f;
    for (u32 c = 0; c < 4; ++c) { smoke.color_over_life.v[0][c] = c == 3 ? 0.0f : 1.0f; smoke.color_over_life.v[1][c] = 1.0f; smoke.color_over_life.v[2][c] = c == 3 ? 0.0f : 1.0f; }
    smoke.texture = g.disc;
    Emitter3Desc sparks;
    sparks.name = "sparks";
    sparks.rate = 0.0f;
    sparks.bursts = 2;
    sparks.burst_count[0] = 40;
    sparks.burst_at[0] = 0.0f;
    sparks.burst_count[1] = 30;
    sparks.burst_at[1] = 0.6f;
    sparks.duration = 1.2f;
    sparks.shape = EmitterShape3::Hemisphere;
    sparks.lifetime = ParticleRange3{0.6f, 1.2f};
    sparks.speed = ParticleRange3{2.5f, 4.5f};
    sparks.size = ParticleRange3{0.05f, 0.08f};
    sparks.gravity = vec3{0, -6.0f, 0};
    sparks.drag = 0.6f;
    sparks.color_lo = color_rgba(1.0f, 0.55f, 0.15f, 1.0f);
    sparks.color_hi = color_rgba(1.0f, 0.85f, 0.4f, 1.0f);
    sparks.additive = true;
    sparks.facing = ParticleFacing3::Velocity;
    sparks.stretch = 0.06f;
    sparks.texture = g.disc;
    Emitter3Desc book;
    book.name = "flipbook";
    book.rate = 3.0f;
    book.lifetime = ParticleRange3{1.5f, 1.5f};
    book.speed = ParticleRange3{0.4f, 0.4f};
    book.shape = EmitterShape3::Cone;
    book.angle = 0.0f;
    book.size = ParticleRange3{0.6f, 0.6f};
    book.texture = g.sheet;
    book.nearest = true;
    book.cols = 3;
    book.frames = 3;
    Emitter3Desc puff = smoke;
    puff.name = "puff";
    puff.rate = 6.0f;
    puff.speed = ParticleRange3{0.3f, 0.4f};
    puff.color_lo = puff.color_hi = color_rgba(0.9f, 0.9f, 0.9f, 0.9f);
    puff.gravity = vec3{0, 0, 0};
    Emitter3Desc lit_puff = puff;
    lit_puff.name = "lit puff";
    lit_puff.lit = true;
    // An orange point light at the lit puff's left (milestone 5): its run's four lights take it.
    light3(g, point3{0.4f, 1.0f, -1.5f}, color_rgba(1.0f, 0.5f, 0.15f), 3.0f, 4.0f);
    put3(g, g.sphere, material3(g, "particles bulb", color_rgba(1.0f, 0.6f, 0.3f)), placement3_at(point3{0.4f, 1.0f, -1.5f}, quat{}, vec3{0.08f, 0.08f, 0.08f}));
    put3(g, g.box, material3(g, "particles wall", color_rgba(0.45f, 0.3f, 0.25f)), placement3_at(point3{0.0f, 2.3f, -3.9f}, quat{}, vec3{4.4f, 1.6f, 1.0f}));
    Emitter3Desc hard = puff;
    hard.name = "hard puff";
    hard.color_lo = hard.color_hi = color_rgba(0.85f, 0.85f, 0.9f, 0.9f);
    hard.size = ParticleRange3{0.9f, 1.1f};
    hard.speed = ParticleRange3{0.15f, 0.2f};
    Emitter3Desc soft = hard;
    soft.name = "soft puff";
    soft.soft = 0.5f;
    struct Play { Emitter3Desc desc; point3 at; ParticleSort3 sort; u32 seed; };
    const Play plays[] = {{smoke, point3{-3.2f, 0.0f, -0.2f}, ParticleSort3::Each, 7},  {smoke, point3{3.2f, 0.0f, -0.2f}, ParticleSort3::Group, 7},
                          {sparks, point3{0.0f, 0.1f, 0.4f}, ParticleSort3::Auto, 3}, {book, point3{-1.2f, 0.4f, -1.6f}, ParticleSort3::Auto, 5},
                          {lit_puff, point3{1.0f, 0.5f, -1.6f}, ParticleSort3::Auto, 9}, {puff, point3{1.9f, 0.5f, -1.6f}, ParticleSort3::Auto, 9},
                          {hard, point3{-1.1f, 2.05f, -3.4f}, ParticleSort3::Auto, 11},   {soft, point3{1.1f, 2.05f, -3.4f}, ParticleSort3::Auto, 11}};
    Array<ParticleRun3> runs;
    Array<Particle3> parts;
    for (const Play& p : plays) {
        Effect3Desc d;
        d.name = p.desc.name;
        d.emitters = Span<const Emitter3Desc>(&p.desc, 1);
        ParticleEffect3 fx;
        particle3_effect_make(fx, g.r, d, mem_general());
        ParticleSim3 sim;
        particle3_sim_init(sim, &fx, p.seed, mem_general());
        affine3 at = affine3_trs(placement3_at(p.at));
        for (u32 k = 0; k < 90; ++k) particle3_sim_step(sim, 1.0f / 60.0f, at, true); // a second and a half
        particle3_sim_output(sim, at, p.sort, runs, parts);
        particle3_sim_free(sim);
        fx.emitters.free(); // the materials stay, as the gallery's do, for the frames that draw them
        fx.materials.free();
    }
    renderer3_particles(g.r, runs.span(), parts.span());
    runs.free();
    parts.free();
    View3 v = look(point3{0, 3.2f, 7.0f}, point3{0, 1.2f, -0.6f});
    v.fov_y = 0.95f;
    v.clear = true;
    v.clear_color = color{0.08f, 0.08f, 0.11f, 1.0f};
    v.env.ambient = color_rgba(0.25f, 0.25f, 0.28f);
    v.env.sun_count = 1;
    v.env.suns[0].direction = normalize(vec3{1.0f, -0.3f, -0.2f});
    v.env.suns[0].lux = 3.0f;
    return v;
}

// Several views (3D slice 5): cubes3's objects from the front in the left half, from the side
// and darker in the right, and from above and brighter in a corner, at a layer over the HUD; a box
// on a mask bit of its own drawn over the left half with a field of view of its own (a weapon
// over the world); a sphere the minimap alone sees (its bit), marking the middle.
u32 scene_views3(Gallery& g, View3 out[kR3MaxViews]) {
    g.put_mask = 1u; // the world's own bit
    scene_cubes3_objects(g);
    g.put_mask = 0xFFFFFFFFu;
    scene_cubes3_sprites(g);
    put3(g, g.box, g.orange, placement3_at(point3{0.35f, -0.3f, -0.9f}, quat_axis_angle(vec3{0.3f, 1, 0}, 0.5f), vec3{0.25f, 0.25f, 0.6f}), 2u);
    put3(g, g.sphere, g.yellow, placement3_at(point3{0, 3.0f, 0}, quat{}, vec3{1.2f, 1.2f, 1.2f}), 4u);
    View3 left = look(point3{0, 5, 9}, point3{0, 0.5f, -1});
    left.fov_y = 0.9f;
    left.rect[2] = 0.5f;
    left.view_mask = 1u;
    View3 weapon;
    weapon.over_previous = true;
    weapon.fov_y = 1.3f;
    weapon.view_mask = 2u;
    View3 right = look(point3{9, 3, -1}, point3{0, 0.5f, -1.5f});
    right.fov_y = 0.8f;
    right.rect[0] = 0.5f;
    right.rect[2] = 0.5f;
    right.exposure = 0.6f;
    right.view_mask = 1u;
    View3 map = look(point3{0, 20, -1.5f}, point3{0, 0, -1.5f});
    map.rotation = quat_axis_angle(vec3_x(), -KV_PI * 0.5f); // straight down, +z toward the bottom of the map
    map.projection = Projection3::Orthographic;
    map.height = 9.0f;
    map.near_z = 0.1f;
    map.far_z = 40.0f;
    map.rect[0] = 0.7f; map.rect[1] = 0.05f; map.rect[2] = 0.26f; map.rect[3] = 0.4f;
    map.clear = true;
    map.clear_color = color{0.05f, 0.08f, 0.05f, 1.0f};
    map.layer = 2;
    map.exposure = 1.8f; // brighter than the halves: its own exposure
    map.view_mask = 1u | 4u;
    out[0] = left;
    out[1] = weapon;
    out[2] = right;
    out[3] = map;
    return 4;
}

#if KV_DEV
// Debug drawing (dev and debug builds): each shape in front of and through a wall, depth
// tested on the left and on top on the right, over a few meshes for the depth to hide them.
View3 scene_debug3(Gallery& g) {
    put3(g, g.ground, g.ground3, placement3_at(point3{0, 0, 0}));
    put3(g, g.box, g.grey3, placement3_at(point3{0, 1.0f, -1.0f}, quat{}, vec3{9, 2, 0.3f})); // a wall the shapes pass through
    Array<DebugLine3> l;
    l.alloc = mem_general();
    for (u32 side = 0; side < 2; ++side) {
        Depth3 d = side ? Depth3::OnTop : Depth3::Tested;
        f32 x0 = side ? 0.5f : -4.5f;
        Debug3Style s = debug3_style(color_rgba(1.0f, 0.85f, 0.1f), 2.0f, d);
        debug3_line(l, point3{x0, 0.3f, 0.5f}, point3{x0 + 3.5f, 1.8f, -2.5f}, s);
        debug3_box(l, aabb3{point3{x0 + 0.2f, 0.2f, -1.6f}, point3{x0 + 1.2f, 1.2f, -0.4f}}, debug3_style(color_rgba(1, 0.3f, 0.2f), 2.0f, d));
        debug3_box(l, placement3_at(point3{x0 + 2.6f, 0.8f, -1.0f}, quat_axis_angle(vec3{1, 1, 0}, 0.7f)), vec3{0.4f, 0.4f, 0.4f}, debug3_style(color_rgba(0.3f, 1, 0.4f), 3.0f, d));
        debug3_sphere(l, point3{x0 + 1.0f, 2.4f, -1.0f}, 0.5f, debug3_style(color_rgba(0.4f, 0.7f, 1), 1.5f, d));
        debug3_capsule(l, point3{x0 + 2.6f, 1.9f, -1.0f}, point3{x0 + 3.6f, 2.9f, -1.0f}, 0.3f, debug3_style(color_rgba(1, 0.5f, 1), 1.5f, d));
        debug3_axes(l, placement3_at(point3{x0 + 3.5f, 0.1f, 0.2f}, quat_axis_angle(vec3_y(), 0.5f)), 0.8f, 3.0f, d);
        debug3_arrow(l, point3{x0, 3.3f, -1.0f}, point3{x0 + 2.0f, 3.3f, -1.0f}, debug3_style(color_white(), 2.0f, d));
    }
    debug3_grid(l, point3{0, 0.02f, 0}, 1.0f, 10, debug3_style(color_rgba(0.5f, 0.8f, 1.0f, 0.6f), 1.0f));
    mat4 small = mat4_perspective(0.6f, 1.5f, 0.3f, 2.5f) * mat4_look_at(point3{3.5f, 1.2f, 2.5f}, point3{4.5f, 0.6f, 0.0f});
    debug3_frustum(l, small, debug3_style(color_rgba(1, 1, 1, 0.8f), 1.0f, Depth3::OnTop));
    g.debug3 = l; // handed again each frame the shot takes
    View3 v = look(point3{0, 4.5f, 7.5f}, point3{0, 1.0f, -1});
    v.fov_y = 0.9f;
    return v;
}
#endif

#if KV_DEV
// Collision shapes (3D slice 3, korvid/math/collide3.h): four meshes with the collider each
// would have drawn over it (a turned box, a sphere, a capsule, and a hull that has no mesh),
// a capsule cast at each from the left (where it starts, dim; where it stops, bright; the
// point it met and the normal there), and a ray down onto each with its hit and normal.
View3 scene_collide3(Gallery& g) {
    put3(g, g.ground, g.grey3, placement3_at(point3{0, 0, 0}));
    Array<DebugLine3> l;
    l.alloc = mem_general();
    const f32 x = 2.0f, z0 = -3.6f, dz = 2.4f; // the targets in a row along z
    Placement3 box_at = placement3_at(point3{x, 0.75f, z0}, quat_axis_angle(vec3{0, 1, 0.3f}, 0.6f), vec3{1.5f, 1.5f, 1.5f});
    put3(g, g.box, g.blue, box_at);
    put3(g, g.sphere, g.red, placement3_at(point3{x, 0.75f, z0 + dz}, quat{}, vec3{1.5f, 1.5f, 1.5f}));
    put3(g, g.capsule, g.green, placement3_at(point3{x, 0.6f, z0 + 2.0f * dz}));
    // The hull of a few points.
    Hull3Storage rock;
    const point3 pts[] = {point3{-0.6f, 0, -0.5f}, point3{0.6f, 0, -0.6f}, point3{0.7f, 0, 0.5f}, point3{-0.5f, 0, 0.6f}, point3{-0.3f, 0.9f, -0.2f},
                          point3{0.4f, 1.1f, 0.0f}, point3{0.1f, 0.8f, 0.5f}, point3{0.0f, 0.4f, 0.0f}, point3{-0.7f, 0.5f, 0.2f}};
    hull3_build(pts, KV_COUNTOF(pts), &rock);
    hull3 rock_view = hull3_of(rock);
    const convex3 targets[4] = {
        convex3_of(obb3{box_at.position, box_at.rotation, vec3{0.75f, 0.75f, 0.75f}}),
        convex3_of(sphere3{point3{x, 0.75f, z0 + dz}, 0.75f}),
        convex3_of(capsule3{point3{x, 0.35f, z0 + 2.0f * dz}, point3{x, 0.85f, z0 + 2.0f * dz}, 0.35f}),
        convex3_of(&rock_view, point3{x, 0.0f, z0 + 3.0f * dz}, quat_axis_angle(vec3_y(), 0.5f)),
    };
    Debug3Style outline = debug3_style(color_rgba(1.0f, 0.9f, 0.2f), 2.0f, Depth3::OnTop);
    Debug3Style dim = debug3_style(color_rgba(0.75f, 0.8f, 0.9f), 1.0f);
    Debug3Style bright = debug3_style(color_rgba(0.3f, 1.0f, 0.5f), 2.0f);
    Debug3Style mark = debug3_style(color_rgba(1.0f, 0.3f, 0.9f), 3.0f, Depth3::OnTop);
    for (u32 i = 0; i < 4; ++i) {
        const convex3& t = targets[i];
        debug3_convex(l, t, outline);
        f32 z = z0 + dz * (f32)i + 0.35f; // a little off the target's middle, so the normal is not the cast's own line
        // The cast: a capsule from the left.
        convex3 mover = convex3_of(capsule3{point3{-2.5f, 0.4f, z}, point3{-2.5f, 1.0f, z}, 0.3f});
        vec3 delta{6.0f, 0.0f, 0.0f};
        Cast3 hit;
        debug3_convex(l, mover, dim);
        if (convex3_cast(mover, delta, t, &hit)) {
            debug3_line(l, point3{-2.5f, 0.7f, z}, point3{-2.5f, 0.7f, z} + delta * hit.t, dim);
            debug3_convex(l, convex3_moved(mover, delta * hit.t), bright);
            debug3_sphere(l, hit.point, 0.05f, mark);
            debug3_arrow(l, hit.point, hit.point + hit.normal * 0.7f, mark);
        }
        // The ray: down onto the target from behind it.
        ray3 ray{point3{x + 0.9f, 3.0f, z - 1.2f}, vec3{-0.6f, -2.4f, 0.7f}};
        f32 rt = 0.0f;
        vec3 rn;
        if (ray3_convex(ray, 2.0f, t, &rt, &rn)) {
            debug3_line(l, ray.origin, ray3_at(ray, rt), debug3_style(color_white(), 1.5f));
            debug3_sphere(l, ray3_at(ray, rt), 0.05f, mark);
            debug3_arrow(l, ray3_at(ray, rt), ray3_at(ray, rt) + rn * 0.7f, mark);
        }
    }
    g.debug3 = l; // handed again each frame the shot takes
    View3 v = look(point3{-2.2f, 6.5f, 8.6f}, point3{0.5f, 0.3f, 0.5f});
    v.fov_y = 0.9f;
    return v;
}
#endif

// Reverse-Z's precision: two boxes through each other near the camera, a box just past the
// near plane, two faces a centimeter apart at 50 meters and at 2 kilometers, and spheres out
// to 100 kilometers, under an infinite far plane.
View3 scene_depth3(Gallery& g) {
    put3(g, g.box, g.red, placement3_at(point3{-1.6f, 0, -6}, quat_axis_angle(vec3_y(), 0.5f), vec3{2, 2, 2}));
    put3(g, g.box, g.green, placement3_at(point3{-1.6f, 0, -6}, quat_axis_angle(vec3{1, 1, 0}, 0.8f), vec3{1.8f, 1.8f, 1.8f}));
    put3(g, g.box, g.yellow, placement3_at(point3{0.09f, -0.05f, -0.12f}, quat_axis_angle(vec3_y(), 0.6f), vec3{0.05f, 0.05f, 0.05f})); // cut by the near plane
    put3(g, g.box, g.white3, placement3_at(point3{1.2f, 0.2f, -50}, quat{}, vec3{6, 6, 0.1f}));
    put3(g, g.box, g.blue, placement3_at(point3{2.2f, 1.2f, -49.94f}, quat{}, vec3{4, 4, 0.1f}));
    put3(g, g.box, g.white3, placement3_at(point3{40, 30, -2000}, quat{}, vec3{240, 240, 2}));
    put3(g, g.box, g.orange, placement3_at(point3{100, 90, -1999.5f}, quat{}, vec3{160, 160, 2}));
    const f32 far[4] = {100.0f, 1000.0f, 10000.0f, 100000.0f};
    for (u32 i = 0; i < 4; ++i)
        put3(g, g.sphere, i & 1 ? g.blue : g.green, placement3_at(point3{(-0.18f + 0.12f * (f32)i) * far[i], -0.18f * far[i], -far[i]}, quat{},
                                                                  vec3{0.1f * far[i], 0.1f * far[i], 0.1f * far[i]}));
    View3 v = look(point3{0, 0, 0}, point3{0, 0, -1});
    v.near_z = 0.1f;
    v.clear = true;
    v.clear_color = color_rgba(0.02f, 0.03f, 0.06f);
    return v;
}

// The tonemaps: four ramps, grey, red, green and blue, of linear values 0 to 16 through the
// view's curve.
View3 scene_tonemap3(Gallery& g, Tonemap3 curve) {
    for (u32 r = 0; r < 4; ++r)
        for (u32 i = 0; i < 24; ++i)
            put3(g, g.plane, g.ramp[r][i],
                 placement3_at(point3{-11.5f + (f32)i, 3.0f - 2.0f * (f32)r, 0}, quat_axis_angle(vec3_x(), KV_PI * 0.5f), vec3{0.95f, 1, 1.8f}));
    View3 v = look(point3{0, 0, 10}, point3{0, 0, 0});
    v.projection = Projection3::Orthographic;
    v.height = 13.5f;
    v.far_z = 20.0f;
    v.clear = true;
    v.clear_color = color_rgba(0, 0, 0);
    v.tonemap = curve;
    return v;
}

// ---- the model scenes (3D slice 2) ----------------------------------------------------------

// A texture with its mip levels, made as the cook makes one (ktex_make, ktex_read): a 256x256
// checker of 16-pixel cells, red and blue, with a white line every 64 pixels.
Handle mip_texture(Gallery& g) {
    const u32 n = 256;
    Array<u8> px, file;
    px.alloc = file.alloc = mem_general();
    u8* p = px.push_n(n * n * 4);
    for (u32 y = 0; y < n; ++y)
        for (u32 x = 0; x < n; ++x) {
            u8* q = p + (y * n + x) * 4;
            bool line = x % 64 == 0 || y % 64 == 0, a = ((x / 16 + y / 16) & 1) != 0;
            q[0] = line ? 255 : a ? 220 : 30; q[1] = line ? 255 : a ? 60 : 60; q[2] = line ? 255 : a ? 40 : 180; q[3] = 255;
        }
    ktex_make(p, n, n, KtexFormat::RGBA8_SRGB, true, file);
    KtexView v;
    const char* why = nullptr;
    Handle t;
    if (ktex_read(file.data, file.len, &v, &why)) {
        TextureDesc d;
        d.name = "gallery.mips";
        t = renderer_texture_create(g.r, d);
        const void* levels[kKtexMaxLevels];
        for (u32 i = 0; i < v.levels; ++i) levels[i] = v.pixels[i];
        renderer_texture_upload_levels(g.r, t, v.width, v.height, v.levels, levels);
    } else {
        KV_ERROR("gallery", "the mip texture: %s", why);
    }
    px.free();
    file.free();
    return t;
}

Handle mip_material(Gallery& g, Handle tex, Filter3 mag, Filter3 min, Wrap3 wrap, vec2 scale, vec2 offset = vec2{0, 0}) {
    Material3Desc d;
    d.name = "mips";
    d.base_color_map = texture_map3(tex, mag);
    d.base_color_map.min = min;
    d.base_color_map.wrap_s = d.base_color_map.wrap_t = wrap;
    d.base_color_map.scale[0] = scale.x; d.base_color_map.scale[1] = scale.y;
    d.base_color_map.offset[0] = offset.x; d.base_color_map.offset[1] = offset.y;
    return renderer3_material_create(g.r, d);
}

// Mip levels and the samplers: three strips of the same texture running away from the camera,
// sampled nearest, linear (level 0 alone, so they shimmer into noise) and trilinear with
// anisotropy (the backend's); above them, a quad its uvs taken past [0, 1] clamped and one
// mirrored.
View3 scene_mips3(Gallery& g) {
    Handle tex = mip_texture(g);
    const Filter3 min[3] = {Filter3::Nearest, Filter3::Linear, Filter3::Trilinear};
    for (u32 i = 0; i < 3; ++i) {
        Handle m = mip_material(g, tex, i ? Filter3::Linear : Filter3::Nearest, min[i], Wrap3::Repeat, vec2{2, 30});
        put3(g, g.plane, m, placement3_at(point3{-4.2f + 4.2f * (f32)i, 0, -28}, quat{}, vec3{4, 1, 60}));
    }
    Handle clamp = mip_material(g, tex, Filter3::Linear, Filter3::Trilinear, Wrap3::Clamp, vec2{3, 3}, vec2{-1, -1});
    Handle mirror = mip_material(g, tex, Filter3::Linear, Filter3::Trilinear, Wrap3::Mirror, vec2{3, 3}, vec2{-1, -1});
    put3(g, g.plane, clamp, placement3_at(point3{-2.2f, 3.4f, -6}, quat_axis_angle(vec3_x(), KV_PI * 0.5f), vec3{3, 1, 3}));
    put3(g, g.plane, mirror, placement3_at(point3{2.2f, 3.4f, -6}, quat_axis_angle(vec3_x(), KV_PI * 0.5f), vec3{3, 1, 3}));
    View3 v = look(point3{0, 1.6f, 3}, point3{0, 1.0f, -8});
    v.clear = true;
    v.clear_color = color_rgba(0.05f, 0.06f, 0.08f);
    return v;
}

// A cooked model's files, read whole from the gallery's asset tree.
struct ModelRead {
    const char* dir;
    IoBytes     bytes; // the last texture read, until the next
};

bool read_cooked(void* user, const char* asset_path, const u8** data, usize* size) {
    ModelRead& mr = *(ModelRead*)user;
    mr.bytes.free();
    char path[1024];
    format(path, sizeof path, "%s/%s", mr.dir, asset_path);
    if (!io_read_file(path, &mr.bytes)) return false;
    *data = mr.bytes.data;
    *size = mr.bytes.size;
    return true;
}

// A neutral light for the sample models and the material scenes: a hemisphere (a pale sky over
// a darker ground) and a sun from above, behind the right shoulder.
void studio(View3& v, f32 lux = 2.5f) {
    v.env.hemisphere = true;
    v.env.ambient = color_rgba(0.42f, 0.45f, 0.5f);
    v.env.ambient_ground = color_rgba(0.16f, 0.15f, 0.14f);
    v.env.sun_count = 1;
    v.env.suns[0].direction = vec3{-0.4f, -0.8f, -0.45f};
    v.env.suns[0].color = color_rgba(1.0f, 0.97f, 0.92f);
    v.env.suns[0].lux = lux;
}

// A sample model (examples/samples3), lit by the studio (3D slice 2), framed by its box: from
// the front (glTF's +Z), or from `yaw` around and `pitch` above.
View3 scene_model3(Gallery& g, const char* name, f32 yaw = 0.0f, f32 pitch = 0.0f) {
    View3 v = look(point3{0, 0, 5}, point3{0, 0, 0});
    v.clear = true;
    v.clear_color = color_rgba(0.18f, 0.19f, 0.21f);
    LocalPath dir;
    if (!platform_assets_dir(dir)) { KV_ERROR("gallery", "no asset tree: the model scenes draw nothing"); ++g.failed; return v; }
    char path[1024];
    format(path, sizeof path, "%s/samples3/%s/%s.mok", dir.c_str(), name, name);
    ModelRead mr{dir.c_str(), IoBytes{}};
    IoBytes mok;
    Model3 model;
    const char* why = "the file would not read";
    if (!io_read_file(path, &mok) || !model3_build(g.r, mok.data, mok.size, read_cooked, &mr, model, &why)) {
        KV_ERROR("gallery", "model '%s': %s", path, why);
        ++g.failed;
        mok.free();
        mr.bytes.free();
        return v;
    }
    mok.free();
    mr.bytes.free();
    Array<Model3Instance> parts;
    parts.alloc = mem_general();
    model3_instances(model, Placement3{}, parts);
    for (const Model3Instance& p : parts) put3(g, p.mesh, p.material, p.placement);
    parts.free();
    g.models.push(model); // freed once its picture is taken
    point3 c = lerp(model.box.min, model.box.max, 0.5f);
    vec3 half = (model.box.max - model.box.min) * 0.5f;
    f32 t = tan(v.fov_y * 0.5f), aspect = (f32)kWidth / (f32)kHeight;
    f32 dist = yaw != 0.0f || pitch != 0.0f ? length(half) / t * 1.05f // turned: its bounding sphere
                                            : (half.y / t > half.x / (t * aspect) ? half.y / t : half.x / (t * aspect)) * 1.1f + half.z;
    vec3 toward{sin(yaw) * cos(pitch), sin(pitch), cos(yaw) * cos(pitch)};
    v = look(c + toward * dist, c);
    v.clear = true;
    v.clear_color = color_rgba(0.18f, 0.19f, 0.21f);
    v.near_z = dist * 0.01f;
    studio(v);
    return v;
}

// A cooked level (3D slice 3): examples/samples3's Cellar, a glTF scene the level cook made a
// .lok and a .mok of. Its pieces drawn where the file has them, each a node of its model, as
// level3 spawns them; its two torches the only light but a little ambient. Nothing here is
// new to a backend: rows of meshes and point lights.
View3 scene_level3(Gallery& g) {
    View3 v = look(point3{-1.5f, 7.0f, 8.5f}, point3{0, 0.6f, -0.4f});
    v.fov_y = 0.8f;
    v.clear = true;
    v.clear_color = color_rgba(0.02f, 0.02f, 0.03f);
    v.env.hemisphere = true;
    v.env.ambient = color_rgba(0.10f, 0.10f, 0.13f);
    v.env.ambient_ground = color_rgba(0.04f, 0.035f, 0.03f);
    LocalPath dir;
    if (!platform_assets_dir(dir)) { KV_ERROR("gallery", "no asset tree: the level scene draws nothing"); ++g.failed; return v; }
    char path[1024];
    format(path, sizeof path, "%s/samples3/Cellar/Cellar.lok", dir.c_str());
    IoBytes file;
    if (!io_read_file(path, &file)) { KV_ERROR("gallery", "level '%s' would not read", path); ++g.failed; return v; }
    u8* bytes = (u8*)alloc_in(mem_general(), file.size + 16, 16); // the reader wants them 16-aligned
    memcpy(bytes, file.data, file.size);
    LokView lok;
    const char* why = "";
    if (!lok_read(bytes, file.size, &lok, &why) || lok.models.len != 1) {
        KV_ERROR("gallery", "level '%s': %s", path, lok.models.len == 1 ? why : "not one model");
        ++g.failed;
    } else {
        format(path, sizeof path, "%s/%s", dir.c_str(), lok.str(lok.models[0]));
        ModelRead mr{dir.c_str(), IoBytes{}};
        IoBytes mok;
        Model3 model;
        why = "the file would not read";
        if (!io_read_file(path, &mok) || !model3_build(g.r, mok.data, mok.size, read_cooked, &mr, model, &why)) {
            KV_ERROR("gallery", "model '%s': %s", path, why);
            ++g.failed;
        } else {
            for (const LokPiece& p : lok.pieces) {
                if (p.node >= model.nodes.len) continue;
                const Model3Node& nd = model.nodes[p.node];
                Placement3 at = placement3_at(point3{p.translation[0], p.translation[1], p.translation[2]}, quat{p.rotation[0], p.rotation[1], p.rotation[2], p.rotation[3]},
                                              vec3{p.scale[0], p.scale[1], p.scale[2]});
                for (u32 k = 0; k < nd.primitive_count; ++k) put3(g, model.primitives[nd.first_primitive + k].mesh, model.primitives[nd.first_primitive + k].material, at);
            }
            for (const LokLight& l : lok.lights) light3(g, point3{l.position[0], l.position[1], l.position[2]}, color_rgba(l.color[0], l.color[1], l.color[2]), l.candela, l.range);
            g.models.push(model); // freed once its picture is taken
        }
        mok.free();
        mr.bytes.free();
    }
    free_in(mem_general(), bytes, file.size + 16);
    file.free();
    return v;
}


// A skinned model (3D slice 4): examples/samples3's Rig, a column on three joints, three times
// side by side under the studio's light. At rest; bent half way (its "bend" clip at 0.5 s:
// mid and tip each an eighth of a turn); and half way through a fade from bend's end to
// twist's (the tip turned half a turn about its length). The poses are anim3's sampling, the
// palettes render3's: each backend skins in its own vertex stage.
View3 scene_skin3(Gallery& g) {
    View3 v = look(point3{0, 1.1f, 5.2f}, point3{0, 1.0f, 0});
    v.clear = true;
    v.clear_color = color_rgba(0.18f, 0.19f, 0.21f);
    studio(v);
    LocalPath dir;
    if (!platform_assets_dir(dir)) { KV_ERROR("gallery", "no asset tree: the skin scene draws nothing"); ++g.failed; return v; }
    char path[1024];
    format(path, sizeof path, "%s/samples3/Rig/Rig.mok", dir.c_str());
    ModelRead mr{dir.c_str(), IoBytes{}};
    IoBytes mok;
    Model3 model;
    const char* why = "the file would not read";
    bool built = io_read_file(path, &mok) && model3_build(g.r, mok.data, mok.size, read_cooked, &mr, model, &why);
    mok.free();
    mr.bytes.free();
    u32 node = built ? model3_node_find(model, name_intern("column")) : 0xFFFFFFFFu;
    u32 bend = built ? model3_clip_find(model, name_intern("bend")) : 0xFFFFFFFFu, twist = built ? model3_clip_find(model, name_intern("twist")) : 0xFFFFFFFFu;
    if (!built || node >= model.nodes.len || !model.nodes[node].primitive_count || bend == kAnim3None || twist == kAnim3None) {
        KV_ERROR("gallery", "model '%s': %s", path, built ? "not the rig: no column, or no bend and twist" : why);
        ++g.failed;
        if (built) g.models.push(model);
        return v;
    }
    renderer3_palette_begin(g.r);
    Placement3 locals[16], scratch[16];
    affine3 joints[16];
    const Model3Primitive& pr = model.primitives[model.nodes[node].first_primitive];
    for (u32 i = 0; i < 3; ++i) {
        Animator3 a = animator3_of(Handle{});
        if (i == 1) { anim3_play(a, bend, 0.0f); a.time = 0.5f; }
        if (i == 2) { anim3_play(a, bend, 0.0f); a.time = 1.0f; anim3_play(a, twist, 1.0f); a.time = 0.5f; a.fade_at = 0.5f; }
        anim3_locals(model, a, locals, scratch);
        u32 n = anim3_palette(model, locals, node, joints);
        Handle owner = Handle::make(0, 1, (u32)g.next_entity++);
        renderer3_palette_set(g.r, owner, node, Span<const affine3>(joints, n));
        Mesh3Delta d{};
        d.kind = Mesh3DeltaKind::Set;
        d.entity = Handle::make(0, 1, (u32)g.next_entity++);
        d.state.mesh = pr.mesh;
        d.state.material = pr.material;
        d.state.placement = placement3_at(point3{-1.3f + 1.3f * (f32)i, 0, 0});
        d.state.skin_owner = owner;
        d.state.skin_node = node;
        g.deltas3.push(d);
        g.live3.push(d.entity);
    }
    g.models.push(model); // freed once its picture is taken
    return v;
}

// ---- light, fog and sky (3D slice 2) ---------------------------------------------------------

Handle lit3(Gallery& g, const char* name, color c, f32 metallic, f32 roughness) {
    Material3Desc d;
    d.name = name;
    d.base_color = c;
    d.unlit = false;
    d.metallic = metallic;
    d.roughness = roughness;
    return renderer3_material_create(g.r, d);
}

// glTF's metal/roughness: spheres of one color over metallic (rows, plastic at the bottom) by
// roughness (columns, smooth at the left), under the studio's light and a gradient sky.
View3 scene_pbr3(Gallery& g) {
    for (u32 row = 0; row < 5; ++row)
        for (u32 col = 0; col < 7; ++col) {
            f32 metallic = (f32)row / 4.0f, roughness = (f32)col / 6.0f;
            Handle m = lit3(g, "pbr", color_rgba(0.9f, 0.55f, 0.25f), metallic, roughness);
            put3(g, g.sphere, m, placement3_at(point3{-3.3f + 1.1f * (f32)col, -2.2f + 1.1f * (f32)row, 0}));
        }
    View3 v = look(point3{0, 0, 9}, point3{0, 0, 0});
    v.fov_y = 0.75f;
    studio(v, 3.0f);
    v.env.sky = Sky3::Gradient;
    return v;
}

// Point lights of each color and range over a tiled floor and boxes. The middle box is reached
// by five: the four brightest light it, and the dim orange one beside it loses (it still lights
// the floor tiles near it, which it is among the four of).
View3 scene_lights3(Gallery& g) {
    Handle floor = lit3(g, "floor", color_rgba(0.6f, 0.6f, 0.6f), 0.0f, 0.7f);
    Handle box = lit3(g, "box", color_rgba(0.8f, 0.8f, 0.8f), 0.0f, 0.45f);
    for (i32 z = 0; z < 6; ++z)
        for (i32 x = 0; x < 8; ++x) put3(g, g.plane, floor, placement3_at(point3{-7.0f + 2.0f * (f32)x, 0, -6.0f + 2.0f * (f32)z}, quat{}, vec3{2, 1, 2}));
    put3(g, g.box, box, placement3_at(point3{0, 0.5f, -1}, quat_axis_angle(vec3_y(), 0.5f)));
    put3(g, g.box, box, placement3_at(point3{-3.5f, 0.75f, -2.5f}, quat_axis_angle(vec3_y(), 0.2f), vec3{1.5f, 1.5f, 1.5f}));
    put3(g, g.box, box, placement3_at(point3{3.5f, 0.4f, -2}, quat{}, vec3{0.8f, 0.8f, 0.8f}));
    struct L { point3 at; color c; f32 cd, range; } lights[] = {
        {point3{-2.0f, 1.2f, -0.5f}, color_rgba(1.0f, 0.2f, 0.15f), 6.0f, 6.0f},
        {point3{1.8f, 1.0f, -0.2f}, color_rgba(0.2f, 1.0f, 0.3f), 5.0f, 5.0f},
        {point3{0.2f, 1.6f, -3.2f}, color_rgba(0.25f, 0.4f, 1.0f), 8.0f, 7.0f},
        {point3{0.5f, 2.2f, 1.0f}, color_rgba(1.0f, 1.0f, 0.95f), 4.0f, 4.0f},
        {point3{-1.6f, 0.3f, 0.4f}, color_rgba(1.0f, 0.55f, 0.1f), 1.0f, 2.5f}, // the fifth: reaches the middle box, and loses
        {point3{-5.0f, 0.8f, -4.5f}, color_rgba(1.0f, 0.3f, 1.0f), 3.0f, 3.0f},
        {point3{5.0f, 0.6f, -4.0f}, color_rgba(0.3f, 1.0f, 1.0f), 3.0f, 2.0f},
    };
    Handle bulb = material3(g, "bulb", color_white());
    for (const L& l : lights) {
        light3(g, l.at, l.c, l.cd, l.range);
        put3(g, g.sphere, bulb, placement3_at(l.at, quat{}, vec3{0.08f, 0.08f, 0.08f}));
    }
    View3 v = look(point3{0, 4.2f, 5.5f}, point3{0, 0.3f, -1.5f});
    v.env.ambient = color_rgba(0.03f, 0.03f, 0.04f);
    v.clear = true;
    v.clear_color = color_rgba(0.01f, 0.01f, 0.015f);
    return v;
}

// A normal map made here: a 4 x 4 grid of domes, tangent space, glTF's convention (green up).
Handle dome_normals(Gallery& g) {
    const u32 n = 128, cell = 32;
    Array<u8> px;
    px.alloc = mem_general();
    u8* p = px.push_n(n * n * 4);
    for (u32 y = 0; y < n; ++y)
        for (u32 x = 0; x < n; ++x) {
            f32 dx = ((f32)(x % cell) + 0.5f) / (f32)cell * 2.0f - 1.0f, dy = ((f32)(y % cell) + 0.5f) / (f32)cell * 2.0f - 1.0f;
            f32 r2 = dx * dx + dy * dy;
            vec3 nn = r2 < 0.64f ? normalize(vec3{dx, -dy, sqrt(0.64f - r2)}) : vec3{0, 0, 1}; // rows run down; green is up
            u8* q = p + (y * n + x) * 4;
            q[0] = (u8)((nn.x * 0.5f + 0.5f) * 255.0f + 0.5f);
            q[1] = (u8)((nn.y * 0.5f + 0.5f) * 255.0f + 0.5f);
            q[2] = (u8)((nn.z * 0.5f + 0.5f) * 255.0f + 0.5f);
            q[3] = 255;
        }
    Handle t = make_texture(g, "gallery.domes", n, n, p, TextureFormat::RGBA8_UNORM);
    px.free();
    return t;
}

// Normal maps at grazing light: the domes on a floor and a box (made in code: no tangents, so
// the frame is the screen derivatives'), and the sample that tests cooked tangents beside them.
View3 scene_normal3(Gallery& g) {
    Handle domes = dome_normals(g);
    Material3Desc d;
    d.name = "domes";
    d.base_color = color_rgba(0.75f, 0.72f, 0.68f);
    d.unlit = false;
    d.metallic = 0.0f;
    d.roughness = 0.5f;
    d.normal_map = texture_map3(domes, Filter3::Linear);
    d.normal_map.min = Filter3::Trilinear;
    d.normal_map.scale[0] = d.normal_map.scale[1] = 2.0f;
    Handle m = renderer3_material_create(g.r, d);
    put3(g, g.plane, m, placement3_at(point3{0, 0, -1}, quat{}, vec3{8, 1, 6}));
    put3(g, g.box, m, placement3_at(point3{-1.6f, 0.75f, -1}, quat_axis_angle(vec3_y(), 0.6f), vec3{1.5f, 1.5f, 1.5f}));
    put3(g, g.sphere, m, placement3_at(point3{1.6f, 0.8f, -1}, quat{}, vec3{1.6f, 1.6f, 1.6f}));
    View3 v = look(point3{0, 3.2f, 4.5f}, point3{0, 0.4f, -1});
    v.env.ambient = color_rgba(0.04f, 0.04f, 0.05f);
    v.env.sun_count = 1;
    v.env.suns[0].direction = vec3{1.0f, -0.18f, -0.25f}; // low, from the left
    v.env.suns[0].lux = 4.0f;
    v.clear = true;
    v.clear_color = color_rgba(0.02f, 0.02f, 0.03f);
    return v;
}

// Fog: a row of pillars to the horizon either side of a road, in one mode, under a gradient sky
// fogged at the horizon.
View3 scene_fog3(Gallery& g, Fog3 mode) {
    Handle stone = lit3(g, "stone", color_rgba(0.6f, 0.58f, 0.55f), 0.0f, 0.8f);
    Handle ground = lit3(g, "ground", color_rgba(0.3f, 0.32f, 0.28f), 0.0f, 0.9f);
    put3(g, g.plane, ground, placement3_at(point3{0, 0, -100}, quat{}, vec3{60, 1, 220}));
    for (u32 i = 0; i < 24; ++i)
        for (i32 side = -1; side <= 1; side += 2)
            put3(g, g.box, stone, placement3_at(point3{3.0f * (f32)side, 1.5f, -4.0f * (f32)i}, quat{}, vec3{0.6f, 3.0f, 0.6f}));
    View3 v = look(point3{0, 1.7f, 4}, point3{0, 1.2f, -20});
    studio(v, 2.5f);
    v.env.fog = mode;
    v.env.fog_color = color_rgba(0.62f, 0.66f, 0.72f);
    v.env.fog_start = 4.0f;
    v.env.fog_end = 70.0f;
    v.env.fog_density = mode == Fog3::Exp ? 0.04f : 0.025f;
    v.env.sky = Sky3::Gradient;
    v.env.sky_fog = true;
    return v;
}

// Decals (3D slice 5) under the studio's light and a linear fog. On the floor at the left, a lit
// red "F" and a brown stain multiplied in; on the wall, a lit cell of the sheet and a dark disc
// multiplied, each box turned to project into it; on the staircase at the right, a yellow "F" and
// a stain over the treads, gone from the risers by the angle fade. In front, three bodies with
// blob shadows: a sphere floating (its shadow faint), a capsule standing that takes no decals (the
// shadow on the floor alone), and one that takes them (its feet darkened too). Far back, under
// the fog, an "F" faded to the fog's color and a stain faded to white.
View3 scene_decals3(Gallery& g) {
    Handle floor = lit3(g, "decals floor", color_rgba(0.62f, 0.6f, 0.56f), 0.0f, 0.9f);
    Handle wall = lit3(g, "decals wall", color_rgba(0.5f, 0.52f, 0.58f), 0.0f, 0.9f);
    Handle stone = lit3(g, "decals stairs", color_rgba(0.55f, 0.5f, 0.45f), 0.0f, 0.9f);
    Handle body = lit3(g, "decals body", color_rgba(0.3f, 0.55f, 0.85f), 0.0f, 0.5f);
    put3(g, g.plane, floor, placement3_at(point3{0, 0, -8}, quat{}, vec3{16, 1, 30}));
    put3(g, g.box, wall, placement3_at(point3{-2.8f, 1.5f, -4.0f}, quat{}, vec3{6.0f, 3.0f, 0.4f}));
    for (u32 i = 0; i < 4; ++i) {
        f32 h = 0.3f * (f32)(i + 1);
        put3(g, g.box, stone, placement3_at(point3{3.0f, h * 0.5f, -0.3f - 0.6f * (f32)i}, quat{}, vec3{2.0f, h, 0.6f}));
    }
    put3(g, g.sphere, body, placement3_at(point3{0.9f, 1.1f, 1.3f}, quat{}, vec3{0.6f, 0.6f, 0.6f}));
    g.put_no_decals = true;
    put3(g, g.capsule, body, placement3_at(point3{-0.5f, 0.6f, 1.6f}));
    g.put_no_decals = false;
    put3(g, g.capsule, body, placement3_at(point3{-1.9f, 0.6f, 1.6f}));
    const Handle glyph = material3(g, "decals glyph", color_white(), g.glyph);
    const Handle disc = material3(g, "decals disc", color_white(), g.disc);
    const Handle sheet = material3(g, "decals sheet", color_white(), g.sheet, Filter3::Nearest);
    const quat into_wall = quat_axis_angle(vec3_x(), KV_PI * 0.5f); // the box's +y toward the camera, projecting into the wall
    auto decal = [](Handle m, point3 at, quat rot, vec3 size, color c, DecalBlend3 blend) {
        RenderDecal3 d;
        d.placement = placement3_at(at, rot, size);
        d.material = m;
        d.color = c;
        d.blend = blend;
        return d;
    };
    RenderDecal3 ds[12];
    u32 n = 0;
    ds[n++] = decal(glyph, point3{-2.6f, 0.0f, 0.2f}, quat_axis_angle(vec3_y(), 0.3f), vec3{1.4f, 0.6f, 1.4f}, color_rgba(0.9f, 0.15f, 0.1f), DecalBlend3::Alpha);
    ds[n++] = decal(disc, point3{-1.1f, 0.0f, -0.6f}, quat{}, vec3{1.6f, 0.6f, 1.6f}, color_rgba(0.45f, 0.3f, 0.15f, 0.9f), DecalBlend3::Multiply);
    ds[n] = decal(sheet, point3{-3.6f, 1.6f, -3.8f}, into_wall, vec3{1.2f, 0.6f, 1.2f}, color_white(), DecalBlend3::Alpha);
    ds[n].uv[0] = 1.0f / 3.0f; ds[n].uv[2] = 1.0f / 3.0f; // the sheet's middle cell
    ++n;
    ds[n++] = decal(disc, point3{-1.5f, 1.4f, -3.8f}, into_wall, vec3{1.4f, 0.6f, 1.4f}, color_rgba(0.1f, 0.1f, 0.2f, 0.8f), DecalBlend3::Multiply);
    ds[n++] = decal(glyph, point3{3.0f, 0.8f, -1.2f}, quat{}, vec3{1.6f, 2.0f, 2.4f}, color_rgba(1.0f, 0.85f, 0.1f), DecalBlend3::Alpha);
    ds[n++] = decal(disc, point3{2.5f, 0.6f, -0.9f}, quat{}, vec3{1.2f, 1.6f, 1.2f}, color_rgba(0.4f, 0.25f, 0.1f, 0.9f), DecalBlend3::Multiply);
    ds[n++] = decal(glyph, point3{2.9f, 0.0f, -9.0f}, quat{}, vec3{2.4f, 0.6f, 2.4f}, color_rgba(0.9f, 0.15f, 0.1f), DecalBlend3::Alpha);
    ds[n++] = decal(disc, point3{0.9f, 0.0f, -8.0f}, quat{}, vec3{2.4f, 0.6f, 2.4f}, color_rgba(0.2f, 0.1f, 0.05f, 1.0f), DecalBlend3::Multiply);
    BlobShadow3 blob;
    blob.radius = 0.45f;
    blob.strength = 0.7f;
    blob.height = 2.0f;
    ds[n++] = decal3_blob(blob, point3{0.9f, 0.8f, 1.3f});
    ds[n++] = decal3_blob(blob, point3{-0.5f, 0.6f, 1.6f}); // from the capsules' middles: their lower halves in the box
    ds[n++] = decal3_blob(blob, point3{-1.9f, 0.6f, 1.6f});
    renderer3_decals(g.r, Span<const RenderDecal3>(ds, n));
    View3 v = look(point3{0, 3.6f, 7.0f}, point3{0, 0.6f, -2.0f});
    v.fov_y = 0.95f;
    studio(v, 2.5f);
    v.clear = true;
    v.clear_color = color{0.62f, 0.66f, 0.72f, 1.0f};
    v.env.fog = Fog3::Linear;
    v.env.fog_color = color_rgba(0.62f, 0.66f, 0.72f);
    v.env.fog_start = 6.0f;
    v.env.fog_end = 24.0f;
    return v;
}

// The sky: the gradient with a sharpened horizon, and a cubemap made here (each face its own
// hue, a grid, a white border) seen across its edges, over a lit floor.
Handle cube_face(Gallery& g, u32 face) {
    const u32 n = 64;
    const color hues[6] = {color_rgba(0.85f, 0.25f, 0.2f), color_rgba(0.2f, 0.7f, 0.7f), color_rgba(0.3f, 0.45f, 0.95f),
                           color_rgba(0.45f, 0.35f, 0.2f), color_rgba(0.3f, 0.8f, 0.3f), color_rgba(0.8f, 0.3f, 0.8f)};
    u8 px[n * n * 4];
    for (u32 y = 0; y < n; ++y)
        for (u32 x = 0; x < n; ++x) {
            bool edge = x == 0 || y == 0 || x == n - 1 || y == n - 1, line = x % 16 == 0 || y % 16 == 0;
            bool mark = x > 24 && x < 40 && y > 4 && y < 12; // the face's top
            f32 k = edge || mark ? 1.0f : line ? 0.6f : 0.35f;
            color c = edge || mark ? color_rgba(1, 1, 1) : hues[face];
            u8* q = px + (y * n + x) * 4;
            q[0] = (u8)(c.r * k * 255.0f); q[1] = (u8)(c.g * k * 255.0f); q[2] = (u8)(c.b * k * 255.0f); q[3] = 255;
        }
    return make_texture(g, "gallery.sky", n, n, px);
}

View3 scene_sky3(Gallery& g, Sky3 kind) {
    Handle floor = lit3(g, "floor", color_rgba(0.5f, 0.5f, 0.5f), 0.0f, 0.6f);
    Handle ball = lit3(g, "ball", color_rgba(0.9f, 0.9f, 0.9f), 1.0f, 0.15f);
    put3(g, g.plane, floor, placement3_at(point3{0, 0, -4}, quat{}, vec3{10, 1, 10}));
    put3(g, g.sphere, ball, placement3_at(point3{0, 0.8f, -3}, quat{}, vec3{1.6f, 1.6f, 1.6f}));
    View3 v = look(point3{0, 1.5f, 3}, point3{0, 1.6f, -3});
    studio(v, 2.0f);
    v.fov_y = 1.3f;
    v.env.sky = kind;
    if (kind == Sky3::Gradient) {
        v.env.sky_sharpness = 0.6f;
        return v;
    }
    for (u32 f = 0; f < 6; ++f) v.env.sky_faces[f] = cube_face(g, f);
    v.rotation = quat_axis_angle(vec3_y(), 0.785f) * quat_axis_angle(vec3_x(), 0.35f); // across the +z, -x edge, looking up
    return v;
}


// MSAA: thin wires at angles, poles to the horizon and a chain-link fence (a mask material, its
// holes cut by alpha) in front of a lit wall, at `samples` a pixel.
Handle fence_texture(Gallery& g) {
    const u32 n = 64;
    u8 px[n * n * 4];
    for (u32 y = 0; y < n; ++y)
        for (u32 x = 0; x < n; ++x) {
            // Two diagonal wires a cell, each a few texels wide with a soft edge in alpha.
            i32 a = (i32)((x + y) % 32), b = (i32)((x + n - y) % 32);
            i32 da = a < 16 ? a : 32 - a, db = b < 16 ? b : 32 - b;
            i32 d = da < db ? da : db;
            u8 alpha = d <= 1 ? 255 : d == 2 ? 160 : d == 3 ? 60 : 0;
            u8* q = px + (y * n + x) * 4;
            q[0] = 200; q[1] = 205; q[2] = 210; q[3] = alpha;
        }
    return make_texture(g, "gallery.fence", n, n, px);
}

View3 scene_msaa3(Gallery& g, u32 samples) {
    Handle wall = lit3(g, "wall", color_rgba(0.35f, 0.4f, 0.5f), 0.0f, 0.8f);
    Handle wire = lit3(g, "wire", color_rgba(0.95f, 0.9f, 0.8f), 1.0f, 0.3f);
    Material3Desc d;
    d.name = "fence";
    d.unlit = false;
    d.metallic = 1.0f;
    d.roughness = 0.4f;
    d.base_color_map = texture_map3(fence_texture(g), Filter3::Linear);
    d.base_color_map.min = Filter3::Trilinear;
    d.base_color_map.scale[0] = 6.0f;
    d.base_color_map.scale[1] = 3.0f;
    d.alpha_mode = AlphaMode3::Mask;
    d.double_sided = true;
    Handle fence = renderer3_material_create(g.r, d);
    put3(g, g.box, wall, placement3_at(point3{0, 1.5f, -6}, quat{}, vec3{14, 5, 0.2f}));
    put3(g, g.plane, fence, placement3_at(point3{1.5f, 1.2f, -3}, quat_axis_angle(vec3_y(), -0.5f) * quat_axis_angle(vec3_x(), KV_PI * 0.5f),
                                          vec3{6, 1, 3}));
    for (u32 i = 0; i < 7; ++i) // wires from near to far, turned a little more each
        put3(g, g.box, wire, placement3_at(point3{-2.5f, 0.4f + 0.45f * (f32)i, -2.0f - 0.3f * (f32)i}, quat_axis_angle(vec3_z(), 0.05f + 0.12f * (f32)i),
                                           vec3{5, 0.02f, 0.02f}));
    for (u32 i = 0; i < 12; ++i) // poles to the horizon
        put3(g, g.box, wire, placement3_at(point3{-6.0f + 0.15f * (f32)i, 1.0f, -5.5f + 0.3f * (f32)i}, quat{}, vec3{0.03f, 2.0f, 0.03f}));
    View3 v = look(point3{0, 1.6f, 3}, point3{0, 1.2f, -4});
    studio(v, 3.0f);
    v.samples = samples;
    v.clear = true;
    v.clear_color = color_rgba(0.045f, 0.045f, 0.06f); // 0.05 encodes to 33.5: on the edge of a level, which backends round either way
    return v;
}

// ---- the run ---------------------------------------------------------------------------------

// A window whose framebuffer is kWidth x kHeight pixels on this display.
HostWindow* open_window(Engine& e) {
    WindowDesc d;
    d.title   = "korvid gallery";
    d.width   = kWidth;
    d.height  = kHeight;
    d.surface = (WindowSurface)renderer_window_surface(); // what the bound backend draws into
    HostWindow* w = platform_open_window(e, d);
    if (!w || (w->width() == kWidth && w->height() == kHeight)) return w;
    f32 scale = w->pixel_scale();
    w->close();
    d.width  = (u32)((f32)kWidth / scale + 0.5f);
    d.height = (u32)((f32)kHeight / scale + 0.5f);
    w = platform_open_window(e, d);
    if (w && (w->width() != kWidth || w->height() != kHeight))
        KV_WARN("gallery", "the framebuffer is %ux%u, not %ux%u: these pictures compare only with ones of their size", w->width(), w->height(), kWidth, kHeight);
    return w;
}

int run(int argc, char** argv) {
    const char* only = nullptr;
    Gallery g;
    RendererBackend backend = RendererBackend::Auto;
    bool headless = false, cpu_shaders = true;
    CpuQuality quality = CpuQuality::Good;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) g.out = argv[++i];
        else if (strcmp(argv[i], "--scene") == 0 && i + 1 < argc) only = argv[++i];
        else if (strcmp(argv[i], "--renderer") == 0 && i + 1 < argc && renderer_backend_parse(argv[i + 1], &backend)) ++i;
        else if (strcmp(argv[i], "--headless") == 0) { headless = true; backend = RendererBackend::Cpu; }
        else if (strcmp(argv[i], "--cpu-quality") == 0 && i + 1 < argc && cpu_quality_parse(argv[i + 1], &quality)) ++i;
        else if (strcmp(argv[i], "--cpu-shaders") == 0 && i + 1 < argc && (!strcmp(argv[i + 1], "all") || !strcmp(argv[i + 1], "none"))) cpu_shaders = !strcmp(argv[++i], "all");
        else { KV_ERROR("gallery", "unknown option '%s' (--out DIR, --scene NAME, --renderer auto|gpu|cpu, --cpu-shaders all|none, --cpu-quality fast|good, --headless)", argv[i]); return 2; }
    }
    Engine e;
    if (!engine_init(e, kv_module_list())) return 1;
    renderer_choose(backend); // after the backends' modules start (their probes read them), before the window
    g.e = &e;
    g.deltas.alloc = g.live.alloc = mem_general();
    g.deltas3.alloc = g.live3.alloc = mem_general();
    g.models.alloc = g.lights3.alloc = g.live_lights.alloc = mem_general();
    int rc = 0;
    // Headless: the CPU renderer draws the frame's kWidth x kHeight pixels with no window.
    g.window = headless ? nullptr : open_window(e);
    if (g.window || headless) {
        RendererDesc rd;
        rd.backend = backend;
        rd.native_window = g.window ? g.window->native_handle() : nullptr;
        rd.width  = g.window ? g.window->width() : kWidth;
        rd.height = g.window ? g.window->height() : kHeight;
        rd.vsync  = false;
        rd.cpu_shaders = cpu_shaders;
        rd.cpu_quality = quality;
        g.r = renderer_create(e, rd);
    }
    if (!g.r) rc = 1;
    if (rc == 0) {
        make_textures(g);
        make_materials(g);
        auto want = [&](const char* name) { return !only || strcmp(only, name) == 0; };
        auto simple = [&](const char* name, void (*build)(Gallery&)) {
            if (!want(name)) return;
            clear(g); tick(g); build(g); flush(g);
            shoot(g, name, view_of(0.0f));
        };
        simple("blends", scene_blends);
        simple("transform", scene_transform);
        simple("filter", scene_filter);
        simple("sort", scene_sort);
        if (want("interpolate")) {
            clear(g); tick(g); scene_interpolate_setup(g); flush(g);
            shoot(g, "interpolate_0", view_of(0.0f));
            shoot(g, "interpolate_50", view_of(0.5f));
            shoot(g, "interpolate_90", view_of(0.9f));
        }
        if (want("camera")) {
            clear(g); tick(g); RenderView v = scene_camera(g); flush(g);
            shoot(g, "camera", v);
        }
        if (want("shaders")) {
            clear(g); tick(g); scene_shaders(g); flush(g);
            shoot(g, "shaders", view_of(0.0f));
            renderer_post_layer(g.r, 0, nullptr);
        }
        // The UI primitive, where the backend draws it (Metal does not yet).
        if (want("ui") && renderer_caps(g.r).ui) {
            UiList l;
            l.init(mem_general());
            clear(g); tick(g); scene_ui(g, l); flush(g);
            shoot(g, "ui", view_of(0.0f));
            renderer_ui_clear(g.r, 0);
            l.free();
        }
        // The 3D scenes, where the backend draws 3D (3D slice 1).
        if (renderer3_supported(g.r)) {
            make_meshes3(g);
            // Slice 1's scenes keep one sample, so their pictures stay what slice 1 made them
            // (and comparable with the CPU's until it antialiases); slice 2's take the default.
            auto scene3 = [&](const char* name, auto build, bool slice1 = false) {
                if (!want(name)) return;
                clear(g); clear3(g); tick(g);
                View3 v = build(g);
                if (slice1) v.samples = 1;
                flush(g); flush3(g);
                renderer3_view(g.r, &v);
                shoot(g, name, view_of(0.0f));
            };
            scene3("cubes3", scene_cubes3, true);
            scene3("ortho3", scene_ortho3, true);
            scene3("depth3", scene_depth3, true);
            scene3("tonemap3_none", [](Gallery& gg) { return scene_tonemap3(gg, Tonemap3::None); }, true);
            scene3("tonemap3_neutral", [](Gallery& gg) { return scene_tonemap3(gg, Tonemap3::Neutral); }, true);
            scene3("tonemap3_filmic", [](Gallery& gg) { return scene_tonemap3(gg, Tonemap3::Filmic); }, true);
#if KV_DEV
            scene3("debug3", scene_debug3, true);
            g.debug3.free();
#endif
            // 3D slice 2: mip levels and samplers; light, fog and sky; the sample models.
            scene3("mips3", scene_mips3);
            scene3("pbr3", scene_pbr3);
            scene3("lights3", scene_lights3);
            scene3("normal3", scene_normal3);
            scene3("fog3_linear", [](Gallery& gg) { return scene_fog3(gg, Fog3::Linear); });
            scene3("fog3_exp", [](Gallery& gg) { return scene_fog3(gg, Fog3::Exp); });
            scene3("fog3_exp2", [](Gallery& gg) { return scene_fog3(gg, Fog3::Exp2); });
            scene3("sky3_gradient", [](Gallery& gg) { return scene_sky3(gg, Sky3::Gradient); });
            scene3("sky3_cube", [](Gallery& gg) { return scene_sky3(gg, Sky3::Cubemap); });
            scene3("msaa3_1x", [](Gallery& gg) { return scene_msaa3(gg, 1); });
            scene3("msaa3_4x", [](Gallery& gg) { return scene_msaa3(gg, 4); });
            const char* const models[][2] = {{"models3_transform", "TextureTransformTest"}, {"models3_settings", "TextureSettingsTest"},
                                             {"models3_coords", "TextureCoordinateTest"}, {"models3_orientation", "OrientationTest"},
                                             {"models3_alpha", "AlphaBlendModeTest"}, {"models3_spheres", "MetalRoughSpheres"},
                                             {"models3_unlit", "UnlitTest"}, {"models3_normals", "NormalTangentTest"},
                                             {"models3_mirror", "NormalTangentMirrorTest"}, {"models3_emissive", "EmissiveStrengthTest"}};
            for (const auto& m : models) {
                bool turned = !strcmp(m[1], "OrientationTest"); // its arrows point along the axes: seen from one, they are edges
                scene3(m[0], [&](Gallery& gg) { return scene_model3(gg, m[1], turned ? 0.6f : 0.0f, turned ? 0.45f : 0.0f); });
            }
            // The debug views (View3::debug), each over a scene that has what it shows.
            auto debug_of = [&](const char* name, Debug3View d, auto build) {
                scene3(name, [&](Gallery& gg) { View3 v = build(gg); v.debug = d; return v; });
            };
            auto spheres = [](Gallery& gg) { return scene_model3(gg, "MetalRoughSpheres", 0.0f, 0.0f); };
            debug_of("debug3_base", Debug3View::BaseColor, spheres);
            debug_of("debug3_roughness", Debug3View::Roughness, spheres);
            debug_of("debug3_metallic", Debug3View::Metallic, spheres);
            debug_of("debug3_normals", Debug3View::Normals, [](Gallery& gg) { return scene_model3(gg, "NormalTangentTest", 0.0f, 0.0f); });
            debug_of("debug3_emissive", Debug3View::Emissive, [](Gallery& gg) { return scene_model3(gg, "EmissiveStrengthTest", 0.0f, 0.0f); });
            debug_of("debug3_lights", Debug3View::Lights, scene_lights3);
            debug_of("debug3_mips", Debug3View::MipLevel, scene_mips3);
            // 3D slice 3: a cooked level, its pieces as rows under its own lights.
            scene3("level3", scene_level3);
            // 3D slice 4: a skinned model at three poses, skinned by each backend.
            scene3("skin3", scene_skin3);
            // 3D slice 5: blended surfaces, sorted far to near; billboards.
            scene3("blend3", scene_blend3);
            scene3("billboard3", scene_billboard3);
            scene3("particles3", scene_particles3);
            scene3("decals3", scene_decals3);
            // 3D slice 5: four views in one frame.
            if (want("views3")) {
                clear(g); clear3(g); tick(g);
                View3 vs[kR3MaxViews];
                u32 n = scene_views3(g, vs);
                for (u32 i = 0; i < n; ++i) vs[i].samples = 1; // slice 1's objects, slice 1's sampling
                flush(g); flush3(g);
                renderer3_views(g.r, Span<const View3>(vs, n));
                shoot(g, "views3", view_of(0.0f));
            }
#if KV_DEV
            // 3D slice 3: collision shapes, a cast and a ray at each, drawn by debug3.
            scene3("collide3", scene_collide3);
            g.debug3.free();
#endif
            clear(g); clear3(g); flush(g);
            for (Model3& m : g.models) model3_free(g.r, m);
        }
        KV_INFO("gallery", "%u pictures written to %s, %u failed", g.written, g.out, g.failed);
        if (g.failed) rc = 1;
    }
    g.deltas.free();
    g.live.free();
    g.deltas3.free();
    g.live3.free();
    g.models.free();
    g.lights3.free();
    g.live_lights.free();
    engine_shutdown(e);
    names_shutdown();
    mem_shutdown();
    return rc;
}

} // namespace

KV_MODULE_DEFINE(gallery_module) = {
    .name = "gallery",
};

} // namespace kv

// Through platform_app_main, so it runs on iOS as well (inside the application there).
int main(int argc, char** argv) {
    return kv::platform_app_main(argc, argv, [](int c, char** v, void*) { return kv::run(c, v); }, nullptr);
}
