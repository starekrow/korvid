// goldberg: the efk cook (model_cook.h's cook_efk; 3D slice 5). An Effekseer .efkefc, read by its
// first BIN_ chunk (efk_read.h), as an .eok (korvid/mok/eok.h) that particle3 plays: each node
// the engine draws becomes an emitter, and so does each of its ancestors (hidden when it draws
// nothing), a child emitter spawning from its parent's particles; color textures are .ktex files
// beside the .eok. What the subset leaves out is said once a kind, with the nodes it touched.
//
// The subset (docs/PRDs/3D-Slice-5-PRD.md, "Effekseer"): sprites, ribbons, rings and tracks,
// under any nodes. Generation (count, time between spawns, offset; infinite loops), the parent's count
// times the child's; life; following, turning with and dying with the parent (its binds);
// translation Fixed, PVA, or Easing (as a velocity); spawn at a point, in a sphere, or on a
// circle (its steps or at random; a line as a sphere about it), turned outward when the shape
// turns the particle; rotation Fixed, PVA or Easing, about the view for a sprite facing it and
// in 3D otherwise (an easing at its mean speed); scaling Fixed, PVA, Easing and their single
// forms (a size and curves over life of the width and the length; one from zero against its
// end); color Fixed, Random, Easing, F-curve and gradient, the vertex colors and the fades in and
// out (a color curve over life); a ribbon's color and its edges', a track's sizes and six colors
// (its center middle's color, the rest's alphas as a texture of its own); the color texture with
// its filter, a flipbook (UV animation); blend, add (others as blend); sprites facing the camera,
// along the velocity, about their Y axis, or fixed; a ring's pieces, arc and fades, its edges'
// radii and heights over life (Fixed, PVA, Easing; the scale's z on its heights), its three
// colors and center as a texture of its own (its color texture turned into it), drawn fixed as
// its turn has it; the lighting material as lit. Left out: models, force fields, material files,
// distortion, sounds, collisions, GPU
// particles, UV kinds but the flipbook, F-curve and NURBS motion; Effekseer blends in gamma
// space, render3 in linear light.
//
// Units: Effekseer's frames are 60 a second; a distance unit is a meter (times the effect's
// magnification); angles are radians; colors are gamma-encoded bytes, made linear here.
#include "efk_read.h"
#include "model_cook.h"
#include "korvid/core/format.h"
#include "korvid/core/memory.h"
#include "korvid/core/path.h"
#include "korvid/mok/eok.h"
#include "korvid/mok/ktex.h"
#include "korvid/platform/io.h"
#include "korvid/render/types3.h"
#include <math.h>
#include <stdarg.h>
#include <string.h>

namespace kv {

namespace {

constexpr f32 kFps = 60.0f;

// particle3's EmitterShape3, as the .eok stores it (goldberg does not link particle3).
enum class Shape : u32 { Point = 0, Sphere = 1, Hemisphere = 2, Cone = 3, Box = 4, Circle = 5 };

struct EfkCook {
    const CookOut&  o;
    const char*     in;
    const char*     out_dir;
    LocalPath       asset_dir, stem, in_dir;
    EfkEffect       fx;
    f32             mag = 1.0f;
    EokBuilder      eok;
    Array<i32>      tex_index;   // color textures cooked, by their index in the effect
    Array<u32>      tex_path;    // and their asset paths' string offsets
    bool            failed = false;
    // What was left out or approximated: a kind's text and the nodes it touched, said at the end.
    struct Note { char text[96]; char nodes[160]; u32 count; };
    Array<Note>     notes;

    explicit EfkCook(const CookOut& out) : o(out) {}
};

void efk_say(const CookOut& o, const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vformat(line, sizeof line, fmt, ap);
    va_end(ap);
    if (o.say) o.say(o.user, line);
}

// A node's path from the root, as "0/2/1".
void node_path(const EfkCook& c, u32 i, char* out, usize cap) {
    u32 chain[32];
    u32 n = 0;
    for (u32 at = i; at != ~0u && n < 32; at = c.fx.nodes[at].parent) chain[n++] = at;
    usize len = 0;
    out[0] = 0;
    for (u32 k = n; k-- > 1;) { // from the root's child down: the index among its parent's children
        u32 me = chain[k - 1], parent = chain[k];
        const EfkNode& p = c.fx.nodes[parent];
        u32 index = 0;
        for (u32 j = 0; j < p.child_count; ++j)
            if (c.fx.children[p.first_child + j] == me) index = j;
        i32 w = format(out + len, cap - len, "%s%u", len ? "/" : "", index);
        if (w > 0) len += (usize)w;
        if (len >= cap) break;
    }
    if (!len) format(out, cap, "root");
}

// A note on node `i`: once a kind, the nodes listed (the first few).
void note(EfkCook& c, u32 i, const char* text) {
    char path[64];
    node_path(c, i, path, sizeof path);
    for (EfkCook::Note& n : c.notes) {
        if (strcmp(n.text, text)) continue;
        if (++n.count <= 6) {
            usize l = strlen(n.nodes);
            format(n.nodes + l, sizeof n.nodes - l, ", %s", path);
        }
        return;
    }
    EfkCook::Note n{};
    format(n.text, sizeof n.text, "%s", text);
    format(n.nodes, sizeof n.nodes, "%s", path);
    n.count = 1;
    c.notes.push(n);
}

f32 mid(const EfkRandF& r) { return (r.max + r.min) * 0.5f; }
f32 lin(u8 v) { f32 x = (f32)v / 255.0f; return powf(x, 2.2f); } // gamma bytes to linear light
void rgba_of(const EfkRgba& c, f32 out[4]) { out[0] = lin(c.r); out[1] = lin(c.g); out[2] = lin(c.b); out[3] = (f32)c.a / 255.0f; }
void mid_rgba(const EfkRandColor& c, f32 out[4]) {
    EfkRgba m{(u8)((c.max.r + c.min.r) / 2), (u8)((c.max.g + c.min.g) / 2), (u8)((c.max.b + c.min.b) / 2), (u8)((c.max.a + c.min.a) / 2)};
    rgba_of(m, out);
}

// An easing of Effekseer's start-end-speed kind (and linear) at t in [0, 1]: its cubic a t^3 +
// b t^2 + c t, which runs 0 to 1. Named curves are taken as linear (noted by the caller).
f32 ease(const f32 speed[3], i32 kind, f32 t) {
    if (kind != 0) return t;
    f32 v = speed[0] * t * t * t + speed[1] * t * t + speed[2] * t;
    return v;
}

// An F-curve's value at `frame`, its keys `freq` frames apart from `offset`, its edges held.
f32 fcurve_at(const EfkEffect& fx, const EfkFCurve& f, f32 frame) {
    if (!f.key_count) return mid(EfkRandF{f.offset_max, f.offset_min});
    f32 at = (frame - (f32)f.offset) / (f32)(f.freq > 0 ? f.freq : 1);
    if (at < 0.0f) at = 0.0f;
    u32 k = (u32)at;
    f32 frac = at - (f32)k;
    const f32* keys = fx.keys.data + f.first_key;
    f32 v = k + 1 < f.key_count ? keys[k] + (keys[k + 1] - keys[k]) * frac : keys[f.key_count - 1];
    return v + mid(EfkRandF{f.offset_max, f.offset_min});
}

// A curve of up to eight keys sampled from `f(t, out)` at times that include `must` (fade edges).
template <class F>
void sample_curve(EokCurve& out, u32 comps, const f32* must, u32 nmust, F f) {
    f32 ts[8];
    u32 n = 0;
    ts[n++] = 0.0f;
    for (u32 i = 0; i < nmust && n < 7; ++i)
        if (must[i] > 0.0f && must[i] < 1.0f) ts[n++] = must[i];
    u32 even = 8 - n - 1;
    for (u32 i = 1; i <= even && n < 7; ++i) ts[n++] = (f32)i / (f32)(even + 1);
    ts[n++] = 1.0f;
    for (u32 i = 1; i < n; ++i) // sorted, ascending
        for (u32 j = i; j > 0 && ts[j] < ts[j - 1]; --j) { f32 x = ts[j]; ts[j] = ts[j - 1]; ts[j - 1] = x; }
    out = EokCurve{};
    out.count = n;
    for (u32 i = 0; i < n; ++i) {
        out.t[i] = ts[i];
        f32 v[4] = {1, 1, 1, 1};
        f(ts[i], v);
        for (u32 c = 0; c < comps; ++c) out.v[i][c] = v[c];
    }
}

// The color texture `index` cooked (once) as <stem>/<name>.ktex: its asset path's offset in the
// .eok's strings; kEokNone when it has none or will not cook.
u32 texture(EfkCook& c, i32 index) {
    if (index < 0 || (u32)index >= c.fx.color_textures.len) return kEokNone;
    for (u32 i = 0; i < c.tex_index.len; ++i)
        if (c.tex_index[i] == index) return c.tex_path[i];
    const char* rel = efk_color_texture(c.fx, (u32)index);
    char path[800];
    format(path, sizeof path, "%s%s%s", c.in_dir.c_str(), c.in_dir.empty() ? "" : "/", rel);
    for (char* p = path; *p; ++p) if (*p == '\\') *p = '/';
    IoBytes file;
    u32 out_at = kEokNone;
    if (!io_read_file(path, &file)) {
        efk_say(c.o, "texture '%s': cannot read it; its emitters draw white squares", rel);
    } else {
        // The file beside the .efkefc is an input of the cook.
        if (c.o.use) {
            char use[800];
            format(use, sizeof use, "%s%s%s", c.asset_dir.c_str(), c.asset_dir.empty() ? "" : "/", rel);
            for (char* p = use; *p; ++p) if (*p == '\\') *p = '/';
            c.o.use(c.o.user, use);
        }
        Array<u8> ktex;
        ktex.alloc = mem_general();
        char what[300];
        format(what, sizeof what, "texture '%s'", rel);
        if (cook_image_ktex(file.data, file.size, what, true, ktex, c.o)) {
            // Its name: the file's stem, made safe, and its index if two share one.
            char base[200];
            const char* slash = strrchr(path, '/');
            format(base, sizeof base, "%s", slash ? slash + 1 : path);
            if (char* dot = strrchr(base, '.')) *dot = 0;
            for (char* p = base; *p; ++p)
                if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_')) *p = '_';
            char file_path[900], asset_path[900];
            format(file_path, sizeof file_path, "%s/%s/%s.%d.ktex", c.out_dir, c.stem.c_str(), base, index);
            if (c.asset_dir.empty()) format(asset_path, sizeof asset_path, "%s/%s.%d.ktex", c.stem.c_str(), base, index);
            else format(asset_path, sizeof asset_path, "%s/%s/%s.%d.ktex", c.asset_dir.c_str(), c.stem.c_str(), base, index);
            if (cook_write_file(file_path, ktex)) out_at = c.eok.str(asset_path);
            else { efk_say(c.o, "cannot write %s", file_path); c.failed = true; }
        }
        ktex.free();
        file.free();
    }
    c.tex_index.push(index);
    c.tex_path.push(out_at);
    return out_at;
}

// A color's alpha, 0..1, as its fixed value, or its random's or easing's middle.
f32 alpha_of(const EfkColor& col) {
    switch (col.type) {
    case 0: return (f32)col.fixed.a / 255.0f;
    case 1: return ((f32)col.random.max.a + (f32)col.random.min.a) / 510.0f;
    case 2: return ((f32)col.easing.start.max.a + (f32)col.easing.start.min.a + (f32)col.easing.end.max.a + (f32)col.easing.end.min.a) / 1020.0f;
    default: return 1.0f;
    }
}

// A track's six colors' alphas as a texture its strip samples (u along it, v across): left,
// center and right at its ends and at its middle, over the center middle's, which is its color.
// Its asset path's offset in the .eok's strings; kEokNone when it would not write.
u32 track_texture(EfkCook& c, u32 i) {
    const EfkTrack& t = c.fx.nodes[i].track;
    f32 ends[3] = {alpha_of(t.colors[0]), alpha_of(t.colors[2]), alpha_of(t.colors[4])};
    f32 mids[3] = {alpha_of(t.colors[1]), alpha_of(t.colors[3]), alpha_of(t.colors[5])};
    f32 top = mids[1] > 0.0f ? mids[1] : 1.0f;
    constexpr u32 W = 16, H = 32;
    u8 px[W * H * 4];
    for (u32 y = 0; y < H; ++y)
        for (u32 x = 0; x < W; ++x) {
            f32 u = ((f32)x + 0.5f) / (f32)W, v = ((f32)y + 0.5f) / (f32)H;
            // As a ribbon's uv: u across it, v along it.
            auto across = [&](const f32 a[3]) { return u < 0.5f ? a[0] + (a[1] - a[0]) * u * 2.0f : a[1] + (a[2] - a[1]) * (u - 0.5f) * 2.0f; };
            f32 m = 1.0f - fabsf(v * 2.0f - 1.0f); // 0 at its ends, 1 at its middle
            f32 a = (across(ends) + (across(mids) - across(ends)) * m) / top;
            u8* o = px + (y * W + x) * 4;
            o[0] = o[1] = o[2] = 255;
            o[3] = (u8)(a <= 0.0f ? 0.0f : a >= 1.0f ? 255.0f : a * 255.0f + 0.5f);
        }
    Array<u8> ktex;
    ktex.alloc = mem_general();
    ktex_make(px, W, H, KtexFormat::RGBA8_SRGB, true, ktex);
    char file_path[900], asset_path[900];
    format(file_path, sizeof file_path, "%s/%s/track.%u.ktex", c.out_dir, c.stem.c_str(), i);
    if (c.asset_dir.empty()) format(asset_path, sizeof asset_path, "%s/track.%u.ktex", c.stem.c_str(), i);
    else format(asset_path, sizeof asset_path, "%s/%s/track.%u.ktex", c.asset_dir.c_str(), c.stem.c_str(), i);
    u32 at = kEokNone;
    if (cook_write_file(file_path, ktex)) at = c.eok.str(asset_path);
    else { efk_say(c.o, "cannot write %s", file_path); c.failed = true; }
    ktex.free();
    return at;
}

// A ring color's gamma bytes: fixed, or a random's or an easing's middle; others white (noted).
void ring_color(EfkCook& c, u32 i, const EfkColor& col, f32 out[4]) {
    auto set = [&](const EfkRgba& x) { out[0] = x.r; out[1] = x.g; out[2] = x.b; out[3] = x.a; };
    auto mix = [&](const EfkRgba& a, const EfkRgba& b, f32 f[4]) { f[0] = (a.r + b.r) * 0.5f; f[1] = (a.g + b.g) * 0.5f; f[2] = (a.b + b.b) * 0.5f; f[3] = (a.a + b.a) * 0.5f; };
    switch (col.type) {
    case 0: set(col.fixed); break;
    case 1:
        mix(col.random.max, col.random.min, out);
        note(c, i, "a ring's random colors: their middles");
        break;
    case 2: {
        f32 a[4], b[4];
        mix(col.easing.start.max, col.easing.start.min, a);
        mix(col.easing.end.max, col.easing.end.min, b);
        for (u32 q = 0; q < 4; ++q) out[q] = (a[q] + b[q]) * 0.5f;
        note(c, i, "a ring's eased colors: as at their middle");
        break;
    }
    default:
        out[0] = out[1] = out[2] = out[3] = 255.0f;
        note(c, i, "a ring's F-curve or gradient colors: white");
        break;
    }
}

// A ring's look as the texture of its strip (u across it from its outer edge to its inner, v
// around it): its outer, center and inner colors blended as Effekseer's vertices blend them (in
// gamma, the center at its center ratio), times its color texture turned a quarter (Effekseer's u
// runs around a ring, its v from the outer edge, 0, through the center, 0.5, to the inner, 1).
// Its asset path's offset in the .eok's strings; kEokNone when it would not write.
u32 ring_texture(EfkCook& c, u32 i) {
    const EfkNode& n = c.fx.nodes[i];
    const EfkRing& g = n.ring;
    f32 col[3][4];
    ring_color(c, i, g.outer_color, col[0]);
    ring_color(c, i, g.center_color, col[1]);
    ring_color(c, i, g.inner_color, col[2]);
    f32 ratio = g.center_ratio.type == 0 ? g.center_ratio.fixed
              : g.center_ratio.type == 1 ? mid(g.center_ratio.random)
              : (mid(g.center_ratio.easing.start) + mid(g.center_ratio.easing.end)) * 0.5f;
    if (g.center_ratio.type != 0) note(c, i, "a ring's random or eased center: its middle");
    f32 sc = 1.0f - (ratio < 0.0f ? 0.0f : ratio > 1.0f ? 1.0f : ratio); // the center from the outer edge, 0..1

    // Its color texture, decoded, if it has one.
    Array<u8> src;
    src.alloc = mem_general();
    u32 sw = 0, sh = 0;
    i32 ti = n.renderer.color_texture;
    if (ti >= 0 && (u32)ti < c.fx.color_textures.len) {
        const char* rel = efk_color_texture(c.fx, (u32)ti);
        char path[800], what[300];
        format(path, sizeof path, "%s%s%s", c.in_dir.c_str(), c.in_dir.empty() ? "" : "/", rel);
        for (char* p = path; *p; ++p) if (*p == '\\') *p = '/';
        format(what, sizeof what, "texture '%s'", rel);
        IoBytes file;
        if (!io_read_file(path, &file)) {
            efk_say(c.o, "texture '%s': cannot read it; its ring is drawn without it", rel);
        } else {
            if (c.o.use) {
                char use[800];
                format(use, sizeof use, "%s%s%s", c.asset_dir.c_str(), c.asset_dir.empty() ? "" : "/", rel);
                for (char* p = use; *p; ++p) if (*p == '\\') *p = '/';
                c.o.use(c.o.user, use);
            }
            if (!cook_image_rgba(file.data, file.size, what, &sw, &sh, src, c.o)) sw = sh = 0;
            file.free();
        }
    }
    // Bilinear, wrapping: Effekseer's (u, v) in the texture.
    auto sample = [&](f32 u, f32 v, f32 out[4]) {
        f32 x = u * (f32)sw - 0.5f, y = v * (f32)sh - 0.5f;
        f32 fx = floorf(x), fy = floorf(y);
        f32 ax = x - fx, ay = y - fy;
        i32 x0 = (i32)fx, y0 = (i32)fy;
        auto wrap = [](i32 k, u32 m) { i32 r = k % (i32)m; return (u32)(r < 0 ? r + (i32)m : r); };
        for (u32 q = 0; q < 4; ++q) out[q] = 0.0f;
        for (u32 k = 0; k < 4; ++k) {
            u32 px = wrap(x0 + (i32)(k & 1), sw), py = wrap(y0 + (i32)(k >> 1), sh);
            f32 wgt = ((k & 1) ? ax : 1.0f - ax) * ((k >> 1) ? ay : 1.0f - ay);
            const u8* s = src.data + ((usize)py * sw + px) * 4;
            for (u32 q = 0; q < 4; ++q) out[q] += (f32)s[q] * wgt;
        }
    };
    const u32 W = 256;                                 // across: fine enough for a center near an edge
    const u32 H = sw ? (sw < 16 ? 16 : sw > 1024 ? 1024 : sw) : 4; // around: the texture's width
    Array<u8> px;
    px.alloc = mem_general();
    u8* o = px.push_n((usize)W * H * 4);
    for (u32 y = 0; y < H; ++y)
        for (u32 x = 0; x < W; ++x) {
            f32 s = ((f32)x + 0.5f) / (f32)W;
            f32 f, v;
            const f32 *a, *b;
            if (s < sc) { f = sc > 0.0f ? s / sc : 1.0f; a = col[0]; b = col[1]; v = 0.5f * f; }
            else { f = sc < 1.0f ? (s - sc) / (1.0f - sc) : 0.0f; a = col[1]; b = col[2]; v = 0.5f + 0.5f * f; }
            f32 t[4] = {255.0f, 255.0f, 255.0f, 255.0f};
            if (sw) sample(((f32)y + 0.5f) / (f32)H, v, t);
            for (u32 q = 0; q < 4; ++q) {
                f32 x8 = (a[q] + (b[q] - a[q]) * f) * t[q] / 255.0f;
                o[q] = (u8)(x8 <= 0.0f ? 0.0f : x8 >= 255.0f ? 255.0f : x8 + 0.5f);
            }
            o += 4;
        }
    src.free();
    Array<u8> ktex;
    ktex.alloc = mem_general();
    ktex_make(px.data, W, H, KtexFormat::RGBA8_SRGB, true, ktex);
    px.free();
    char file_path[900], asset_path[900];
    format(file_path, sizeof file_path, "%s/%s/ring.%u.ktex", c.out_dir, c.stem.c_str(), i);
    if (c.asset_dir.empty()) format(asset_path, sizeof asset_path, "%s/ring.%u.ktex", c.stem.c_str(), i);
    else format(asset_path, sizeof asset_path, "%s/%s/ring.%u.ktex", c.asset_dir.c_str(), c.stem.c_str(), i);
    u32 at = kEokNone;
    if (cook_write_file(file_path, ktex)) at = c.eok.str(asset_path);
    else { efk_say(c.o, "cannot write %s", file_path); c.failed = true; }
    ktex.free();
    return at;
}

// A ring's single value (an angle, its center) as one number: fixed, or a random's or an
// easing's middle (noted).
f32 ring_value(EfkCook& c, u32 i, const EfkRingValue& v, const char* what) {
    switch (v.type) {
    case 0: return v.fixed;
    case 1: { char t[96]; format(t, sizeof t, "a ring's random %s: its middle", what); note(c, i, t); return mid(v.random); }
    default: { char t[96]; format(t, sizeof t, "a ring's eased %s: its middle", what); note(c, i, t); return (mid(v.easing.start) + mid(v.easing.end)) * 0.5f; }
    }
}

// A ring edge's radius (k 0) or height (k 1) at t in [0, 1] of a life of `life` frames.
f32 ring_location_at(const EfkRingLocation& l, u32 k, f32 t, f32 life) {
    auto m = [&](const EfkRandV2& r) { return (r.max[k] + r.min[k]) * 0.5f; };
    switch (l.type) {
    case 0: return l.fixed[k];
    case 1: { f32 f = t * life; return m(l.p) + m(l.v) * f + 0.5f * m(l.a) * f * f; }
    default: return m(l.start) + (m(l.end) - m(l.start)) * ease(l.speed, 0, t);
    }
}

// Whether node `i` draws in the subset: a rendered sprite, ribbon, ring or track it can draw. With
// `say`, why not, noted.
bool draws(EfkCook& c, u32 i, bool say) {
    const EfkNode& n = c.fx.nodes[i];
    if (n.type != EfkNodeType::Sprite && n.type != EfkNodeType::Ribbon && n.type != EfkNodeType::Track && n.type != EfkNodeType::Ring) {
        if (say && n.type != EfkNodeType::None)
            note(c, i, n.type == EfkNodeType::Model ? "a model: left out" : "a node of an unknown kind: left out");
        return false;
    }
    if (!n.rendered) return false;
    const char* why = n.renderer.material == 128 ? "a material file (the editor's materials): not drawn"
                    : n.renderer.distortion || n.renderer.material == 6 ? "distortion: not drawn" : nullptr;
    if (why && say) note(c, i, why);
    return !why;
}

// Node `i` as an emitter: drawn (`drawn`), or hidden, running for its children. Its parent the
// emitter `parent` (-1: the effect's own), of at most `parent_max` particles.
void emitter_of(EfkCook& c, u32 i, bool drawn, i32 parent, u32 parent_max, EokEmitter& e) {
    const EfkNode& n = c.fx.nodes[i];
    e = EokEmitter{};
    e.name = c.eok.str("");
    e.view_mask = 0xFFFFFFFFu;
    e.texture = kEokNone;
    e.cols = e.rows = e.frames = 1;
    e.max_particles = 4096;
    e.parent = parent;
    if (!drawn) e.flags |= kEokHidden;
    if (parent >= 0) {
        i32 tb = n.common.translation_bind;
        if (tb == 2 || tb == 4 || tb == 5) e.flags |= kEokFollowParent;
        if (n.common.rotation_bind == 1 || n.common.rotation_bind == 2) e.flags |= kEokTurnWithParent;
        if (n.common.rotation_bind == 2 && n.rotation.type == EfkRotationType::Pva) {} // turned at its spawn, then its own
        if (n.common.remove_when_parent_removed) e.flags |= kEokDieWithParent;
        if (tb == 0 || tb == 3) note(c, i, "a translation not bound to its parent: spawned at its parent");
    }
    if (n.force_fields) note(c, i, "force fields: left out");
    if (n.uses_equations) note(c, i, "dynamic equations: their values taken as stored");
    if (n.sound) note(c, i, "a sound: left out");
    if (n.collisions || n.gpu_particles || n.kill_rule) note(c, i, "collisions, GPU particles or kill rules: left out");

    // Generation and life.
    const EfkCommon& cv = n.common;
    f32 life_lo = (f32)(cv.life.min < cv.life.max ? cv.life.min : cv.life.max) / kFps;
    f32 life_hi = (f32)(cv.life.min < cv.life.max ? cv.life.max : cv.life.min) / kFps;
    if (!(life_hi > 0.0f)) life_lo = life_hi = 1.0f / kFps;
    e.lifetime[0] = life_lo; e.lifetime[1] = life_hi;
    f32 gap = mid(cv.generation_time) / kFps;
    e.delay = mid(cv.generation_offset) / kFps;
    if (cv.infinite) {
        e.loop = 1;
        e.rate = gap > 0.0f ? 1.0f / gap : kFps;
        e.duration = 1.0f;
    } else if (gap > 0.0f) {
        e.loop = 0;
        e.rate = 1.0f / gap;
        e.duration = gap * (f32)cv.max_generation;
    } else { // all at once
        e.loop = 0;
        e.rate = 0.0f;
        e.duration = 1.0f / kFps;
        e.bursts = 1;
        e.burst_count[0] = (u32)cv.max_generation;
        e.burst_at[0] = 0.0f;
    }
    f32 most = cv.infinite ? (gap > 0.0f ? life_hi / gap + 8.0f : 1024.0f) : (f32)cv.max_generation + 1.0f;
    if (parent >= 0) most *= (f32)parent_max; // each of its parent's particles runs it
    e.max_particles = most < 65536.0f ? (u32)most : 65536u;
    e.world_space = cv.translation_bind == 2 || cv.translation_bind >= 4 ? 0u : 1u; // bound always: they move with the effect

    // Where and which way: the spawn shape, then the translation.
    e.shape = (u32)Shape::Point;
    switch (n.spawn.type) {
    case EfkSpawnType::Point:
        for (u32 k = 0; k < 3; ++k) e.offset[k] += (n.spawn.point.max[k] + n.spawn.point.min[k]) * 0.5f * c.mag;
        break;
    case EfkSpawnType::Sphere:
        e.shape = (u32)Shape::Sphere;
        e.radius = n.spawn.sphere.radius.max * c.mag;
        e.surface = n.spawn.sphere.radius.min == n.spawn.sphere.radius.max ? 1u : 0u;
        break;
    case EfkSpawnType::Circle: {
        e.shape = (u32)Shape::Circle;
        e.radius = (n.spawn.circle.radius.max + n.spawn.circle.radius.min) * 0.5f * c.mag;
        if (n.spawn.circle.radius.max != n.spawn.circle.radius.min) note(c, i, "a circle spawn's random radius: its middle taken");
        e.circle_axis = (u32)(n.spawn.circle.axis >= 0 && n.spawn.circle.axis <= 2 ? n.spawn.circle.axis : 2);
        if (n.spawn.circle.order != 0 && n.spawn.circle.division > 0) e.circle_steps = (u32)n.spawn.circle.division;
        if (n.spawn.circle.angle_start.max != 0.0f || n.spawn.circle.angle_start.min != 0.0f ||
            fabsf(n.spawn.circle.angle_end.max - 6.2831853f) > 0.01f) note(c, i, "a circle spawn's arc: the whole circle");
        break;
    }
    case EfkSpawnType::Line: {
        e.shape = (u32)Shape::Box;
        for (u32 k = 0; k < 3; ++k) {
            f32 a = (n.spawn.line.start.max[k] + n.spawn.line.start.min[k]) * 0.5f, b = (n.spawn.line.end.max[k] + n.spawn.line.end.min[k]) * 0.5f;
            e.offset[k] += (a + b) * 0.5f * c.mag;
            e.box[k] = fabsf(b - a) * c.mag;
        }
        note(c, i, "a line spawn: drawn as its box");
        break;
    }
    case EfkSpawnType::Model: note(c, i, "a model spawn: drawn from its point"); break;
    }
    e.speed[0] = e.speed[1] = 0.0f; // the velocity is the translation's
    // A circle that turns what it spawns turns its +y away from the center (its x, z not turned: noted).
    bool turned_out = (n.spawn.type == EfkSpawnType::Circle || n.spawn.type == EfkSpawnType::Sphere) && n.spawn.rotates;
    switch (n.translation.type) {
    case EfkTranslationType::None: break;
    case EfkTranslationType::Fixed:
        for (u32 k = 0; k < 3; ++k) e.offset[k] += n.translation.fixed[k] * c.mag;
        break;
    case EfkTranslationType::Pva: {
        const EfkPva& p = n.translation.pva;
        bool box = false;
        for (u32 k = 0; k < 3; ++k) {
            e.offset[k] += (p.p.max[k] + p.p.min[k]) * 0.5f * c.mag;
            f32 span = (p.p.max[k] - p.p.min[k]) * c.mag;
            if (span != 0.0f) box = true;
            e.box[k] = span < 0 ? -span : span;
            e.velocity_lo[k] = p.v.min[k] * c.mag * kFps;
            e.velocity_hi[k] = p.v.max[k] * c.mag * kFps;
            e.gravity[k] = (p.a.max[k] + p.a.min[k]) * 0.5f * c.mag * kFps * kFps;
            if (p.a.max[k] != p.a.min[k]) note(c, i, "a random acceleration: its middle taken for all");
        }
        if (turned_out && n.spawn.type == EfkSpawnType::Sphere) { // turned every way: its speed along the way out
            f32 lo = 0.0f, hi = 0.0f;
            for (u32 k = 0; k < 3; ++k) { lo += e.velocity_lo[k] * e.velocity_lo[k]; hi += e.velocity_hi[k] * e.velocity_hi[k]; e.velocity_lo[k] = e.velocity_hi[k] = 0.0f; }
            e.speed[0] = sqrtf(lo); e.speed[1] = sqrtf(hi);
        } else if (turned_out) { // its +y turned away from the circle's center: y's speed along the way out
            e.speed[0] = e.velocity_lo[1]; e.speed[1] = e.velocity_hi[1];
            e.velocity_lo[1] = e.velocity_hi[1] = 0.0f;
            if (p.a.max[1] || p.a.min[1]) note(c, i, "an acceleration along a turned spawn's way out: taken as up");
        }
        if (box && e.shape == (u32)Shape::Point) e.shape = (u32)Shape::Box;
        else if (box) note(c, i, "a random start position and a spawn shape: the shape kept");
        break;
    }
    case EfkTranslationType::Easing: {
        const EfkEasingV3& es = n.translation.easing;
        f32 life = (life_lo + life_hi) * 0.5f;
        for (u32 k = 0; k < 3; ++k) {
            f32 a = (es.start.max[k] + es.start.min[k]) * 0.5f, b = (es.end.max[k] + es.end.min[k]) * 0.5f;
            e.offset[k] += a * c.mag;
            f32 v = (b - a) * c.mag / (life > 0 ? life : 1.0f);
            e.velocity_lo[k] = e.velocity_hi[k] = v;
        }
        if (turned_out && n.spawn.type == EfkSpawnType::Sphere) { // turned every way: its speed along the way out
            f32 v = sqrtf(e.velocity_lo[0] * e.velocity_lo[0] + e.velocity_lo[1] * e.velocity_lo[1] + e.velocity_lo[2] * e.velocity_lo[2]);
            e.speed[0] = e.speed[1] = v;
            for (u32 k = 0; k < 3; ++k) e.velocity_lo[k] = e.velocity_hi[k] = 0.0f;
        } else if (turned_out) { e.speed[0] = e.speed[1] = e.velocity_lo[1]; e.velocity_lo[1] = e.velocity_hi[1] = 0.0f; }
        note(c, i, "an eased translation: moved at its mean speed");
        break;
    }
    default: note(c, i, "an F-curve, NURBS or view-offset translation: not moved"); break;
    }

    // Rotation about the view.
    if (n.rotation.type == EfkRotationType::Fixed) {
        e.rotation[0] = e.rotation[1] = n.rotation.fixed[2];
    } else if (n.rotation.type == EfkRotationType::Pva) {
        e.rotation[0] = n.rotation.pva.p.min[2]; e.rotation[1] = n.rotation.pva.p.max[2];
        e.spin[0] = n.rotation.pva.v.min[2] * kFps; e.spin[1] = n.rotation.pva.v.max[2] * kFps;
    } else if (n.rotation.type == EfkRotationType::Easing) {
        const EfkEasingV3& es = n.rotation.easing;
        f32 life_s = (life_lo + life_hi) * 0.5f;
        e.rotation[0] = es.start.min[2]; e.rotation[1] = es.start.max[2];
        e.spin[0] = e.spin[1] = ((es.end.max[2] + es.end.min[2]) - (es.start.max[2] + es.start.min[2])) * 0.5f / (life_s > 0.0f ? life_s : 1.0f);
        note(c, i, "an eased rotation: turned at its mean speed");
    } else if (n.rotation.type != EfkRotationType::None) {
        note(c, i, "a rotation other than fixed, PVA or easing: not turned");
    }
    // Its 3D turn: what its children, a Y-axis sprite's axis and a ribbon's width take.
    if (n.rotation.type == EfkRotationType::Fixed) {
        for (u32 k = 0; k < 3; ++k) e.turn_lo[k] = e.turn_hi[k] = n.rotation.fixed[k];
    } else if (n.rotation.type == EfkRotationType::Pva) {
        const EfkPva& r = n.rotation.pva;
        for (u32 k = 0; k < 3; ++k) {
            e.turn_lo[k] = r.p.min[k]; e.turn_hi[k] = r.p.max[k];
            e.turn_speed[k] = (r.v.max[k] + r.v.min[k]) * 0.5f * kFps;
            if (r.v.max[k] != r.v.min[k]) note(c, i, "a random turning speed: its middle taken for all");
            if (r.a.max[k] || r.a.min[k]) note(c, i, "a turning acceleration: left out");
        }
    } else if (n.rotation.type == EfkRotationType::Easing) { // from its start to its end over its life, at the mean speed
        const EfkEasingV3& es = n.rotation.easing;
        f32 life_s = (life_lo + life_hi) * 0.5f;
        for (u32 k = 0; k < 3; ++k) {
            e.turn_lo[k] = es.start.min[k]; e.turn_hi[k] = es.start.max[k];
            e.turn_speed[k] = ((es.end.max[k] + es.end.min[k]) - (es.start.max[k] + es.start.min[k])) * 0.5f / (life_s > 0.0f ? life_s : 1.0f);
        }
    }

    // Size: the sprite's corners times the scaling, its width from the scale's x and its length
    // from its y, each with a curve over its life when it changes.
    // A ribbon's or a track's width: its edges' span, or its middle size; its length its points'.
    f32 cw = 1.0f, ch = 1.0f;
    if (n.type == EfkNodeType::Sprite) {
        const f32 (*vp)[2] = n.sprite.vertex_positions;
        cw = vp[1][0] - vp[0][0]; ch = vp[2][1] - vp[0][1]; // the corners' width and height
        if (!(cw > 0.0f)) cw = 1.0f;
        if (!(ch > 0.0f)) ch = 1.0f;
        e.pivot[0] = (vp[0][0] + vp[1][0]) * 0.5f / cw;
        e.pivot[1] = (vp[0][1] + vp[2][1]) * 0.5f / ch;
    } else if (n.type == EfkNodeType::Ribbon) {
        cw = n.ribbon.right - n.ribbon.left;
        if (!(cw > 0.0f)) cw = 1.0f;
        e.pivot[0] = (n.ribbon.left + n.ribbon.right) * 0.5f / cw;
        e.flags |= kEokRibbon | (n.ribbon.viewpoint ? kEokRibbonFacing : 0u);
        e.ribbon_taper[0] = e.ribbon_taper[1] = e.ribbon_taper[2] = 1.0f;
    } else if (n.type == EfkNodeType::Track) {
        cw = n.track.sizes[1] > 0.0f ? n.track.sizes[1] : 1.0f;
        e.flags |= kEokRibbon | kEokRibbonFacing;
        for (u32 k = 0; k < 3; ++k) e.ribbon_taper[k] = n.track.sizes[k] / cw;
    }
    f32 life = (life_lo + life_hi) * 0.5f * kFps; // frames
    const EfkScaling& sc = n.scaling;
    // Each axis's start (lo, hi) and its value over life as a fraction of its start's middle.
    struct Axis {
        f32 lo = 1.0f, hi = 1.0f, v = 0.0f, a = 0.0f, end = 1.0f;
    } ax[3]; // x, y, and z (a ring's heights)
    const EfkEasingF* single = nullptr;
    const EfkEasingV3* vec = nullptr;
    switch (sc.type) {
    case EfkScalingType::None: break;
    case EfkScalingType::Fixed:
        for (u32 k = 0; k < 3; ++k) ax[k].lo = ax[k].hi = sc.fixed[k];
        break;
    case EfkScalingType::Pva:
        for (u32 k = 0; k < 3; ++k) {
            ax[k].lo = sc.pva.p.min[k]; ax[k].hi = sc.pva.p.max[k];
            ax[k].v = (sc.pva.v.max[k] + sc.pva.v.min[k]) * 0.5f;
            ax[k].a = (sc.pva.a.max[k] + sc.pva.a.min[k]) * 0.5f;
        }
        break;
    case EfkScalingType::SinglePva:
        for (u32 k = 0; k < 3; ++k) {
            ax[k].lo = sc.single_pva[0].min; ax[k].hi = sc.single_pva[0].max;
            ax[k].v = mid(sc.single_pva[1]); ax[k].a = mid(sc.single_pva[2]);
        }
        break;
    case EfkScalingType::Easing:
        vec = &sc.easing;
        for (u32 k = 0; k < 3; ++k) {
            ax[k].lo = sc.easing.start.min[k]; ax[k].hi = sc.easing.start.max[k];
            ax[k].end = (sc.easing.end.max[k] + sc.easing.end.min[k]) * 0.5f;
        }
        break;
    case EfkScalingType::SingleEasing:
        single = &sc.single_easing;
        for (u32 k = 0; k < 3; ++k) {
            ax[k].lo = sc.single_easing.start.min; ax[k].hi = sc.single_easing.start.max;
            ax[k].end = mid(sc.single_easing.end);
        }
        break;
    default: note(c, i, "an F-curve scaling: its size taken as one"); break;
    }
    if ((single && single->kind > 1) || (vec && vec->kind > 1)) note(c, i, "a named easing curve: eased as its speed terms or linearly");
    // An axis's value at t in [0, 1] over its start's middle.
    // A start of zero (a scaling that grows from nothing) is measured against its end instead.
    auto value = [&](const Axis& x, f32 t) { // its own value
        f32 start = (x.lo + x.hi) * 0.5f;
        f32 v;
        if (single || vec) {
            f32 f = single ? ease(single->speed, single->kind, t) : ease(vec->speed, vec->kind, t);
            v = start + (x.end - start) * f;
        } else {
            f32 fr = t * life;
            v = start + x.v * fr + 0.5f * x.a * fr * fr;
        }
        return v < 0.0f ? 0.0f : v;
    };
    auto at = [&](const Axis& x, f32 t) {
        f32 start = (x.lo + x.hi) * 0.5f;
        f32 ref = start != 0.0f ? start : (single || vec ? x.end : 1.0f);
        f32 v = value(x, t);
        return ref != 0.0f ? v / ref : (v != 0.0f ? 1.0f : 0.0f);
    };
    auto moves = [&](const Axis& x) { return at(x, 1.0f) != 1.0f || at(x, 0.5f) != 1.0f; };
    for (u32 k = 0; k < 3; ++k) {
        if (ax[k].lo > ax[k].hi) { f32 t = ax[k].lo; ax[k].lo = ax[k].hi; ax[k].hi = t; }
    }
    f32 sx = (ax[0].lo + ax[0].hi) * 0.5f, sy = (ax[1].lo + ax[1].hi) * 0.5f;
    if (ax[0].lo == 0.0f && ax[0].hi == 0.0f && (single || vec)) { // grows from nothing: sized by its end (see at)
        e.size[0] = e.size[1] = cw * c.mag * ax[0].end;
        if (sx == 0.0f) sx = ax[0].end;
        if (sy == 0.0f) sy = ax[1].end;
    } else {
        e.size[0] = cw * c.mag * ax[0].lo; e.size[1] = cw * c.mag * ax[0].hi;
    }
    {
        f32 a = ch / cw * (sx != 0.0f ? sy / sx : 1.0f);
        e.aspect = a > 0.0f ? (a < 1000.0f ? a : 1000.0f) : 1.0f;
    }
    if (moves(ax[0])) sample_curve(e.size_over_life, 1, nullptr, 0, [&](f32 t, f32 v[4]) { v[0] = at(ax[0], t); });
    bool same = true; // y follows x
    for (u32 q = 0; q <= 8 && same; ++q) same = fabsf(at(ax[0], (f32)q / 8.0f) - at(ax[1], (f32)q / 8.0f)) < 1e-4f;
    if (!same) sample_curve(e.length_over_life, 1, nullptr, 0, [&](f32 t, f32 v[4]) { v[0] = at(ax[1], t); });
    if (n.type == EfkNodeType::Ring) { // its edges over life: radii in widths, heights in meters (times the scale's z)
        const EfkRing& g = n.ring;
        sample_curve(e.ring_shape, 4, nullptr, 0, [&](f32 t, f32 v[4]) {
            f32 z = value(ax[2], t) * c.mag;
            v[0] = ring_location_at(g.outer, 0, t, life);
            v[1] = ring_location_at(g.outer, 1, t, life) * z;
            v[2] = ring_location_at(g.inner, 0, t, life);
            v[3] = ring_location_at(g.inner, 1, t, life) * z;
        });
        auto mixed = [](const EfkRingLocation& l) {
            for (u32 k = 0; k < 2; ++k)
                if (l.type == 1 ? (l.p.max[k] != l.p.min[k] || l.v.max[k] != l.v.min[k] || l.a.max[k] != l.a.min[k])
                    : l.type == 2 ? (l.start.max[k] != l.start.min[k] || l.end.max[k] != l.end.min[k]) : false) return true;
            return false;
        };
        if (mixed(g.outer) || mixed(g.inner)) note(c, i, "a ring's random edges: their middles");
        e.ring_segments = (u32)(g.vertex_count > 0 ? g.vertex_count : 1);
        f32 a0 = 0.0f, a1 = 360.0f;
        if (g.shape == 1) {
            a0 = ring_value(c, i, g.starting_angle, "starting angle");
            a1 = ring_value(c, i, g.ending_angle, "ending angle");
        }
        e.ring_angles[0] = a0 * 0.017453293f;
        e.ring_angles[1] = a1 * 0.017453293f;
        e.ring_fades[0] = g.shape == 1 ? g.starting_fade * 0.017453293f : 0.0f;
        e.ring_fades[1] = g.shape == 1 ? g.ending_fade * 0.017453293f : 0.0f;
        if (g.billboard != 2) note(c, i, "a ring facing the camera: drawn fixed, as its turn has it");
    }

    // Color: the sprite's all color, its vertex colors, the fades; a curve when it changes.
    static const EfkColor white{};
    const EfkColor& col = n.type == EfkNodeType::Ribbon ? n.ribbon.color : n.type == EfkNodeType::Track ? n.track.colors[3]
                        : n.type == EfkNodeType::Ring ? white : n.sprite.color; // a ring's colors are its texture's
    f32 vert[4] = {1, 1, 1, 1};
    if (n.type == EfkNodeType::Track) note(c, i, "a track's colors: its center middle's color, the six's alphas across and along it");
    if (n.type == EfkNodeType::Ribbon && n.ribbon.color_mode == 1) {
        f32 l[4], r[4];
        rgba_of(n.ribbon.left_color, l);
        rgba_of(n.ribbon.right_color, r);
        for (u32 q = 0; q < 4; ++q) vert[q] = (l[q] + r[q]) * 0.5f;
        note(c, i, "a ribbon's edge colors: their mean taken across it");
    }
    if ((n.type == EfkNodeType::Ribbon && n.ribbon.uv.type != 0) || (n.type == EfkNodeType::Track && n.track.uv.type != 0))
        note(c, i, "a tiled ribbon texture: stretched over its length");
    if (n.type == EfkNodeType::Sprite && n.sprite.vertex_color_mode == 1) {
        f32 sum[4] = {};
        for (u32 k = 0; k < 4; ++k) { f32 x[4]; rgba_of(n.sprite.vertex_colors[k], x); for (u32 q = 0; q < 4; ++q) sum[q] += x[q] * 0.25f; }
        for (u32 q = 0; q < 4; ++q) vert[q] = sum[q];
        note(c, i, "vertex colors: their mean taken for the whole sprite");
    }
    const EfkRenderer& rc = n.renderer;
    f32 fade_in = rc.fade_in_type ? rc.fade_in_frames / (life > 0 ? life : 1.0f) : 0.0f;
    f32 fade_out = rc.fade_out_type == 1 ? rc.fade_out_frames / (life > 0 ? life : 1.0f) : 0.0f;
    if (rc.fade_out_type == 2) note(c, i, "a fade after removal: left out");
    bool changes = col.type >= 2 || fade_in > 0.0f || fade_out > 0.0f;
    auto fade = [&](f32 t) {
        f32 a = 1.0f;
        if (fade_in > 0.0f && t < fade_in) a *= t / fade_in;
        if (fade_out > 0.0f && t > 1.0f - fade_out) a *= (1.0f - t) / fade_out;
        return a < 0.0f ? 0.0f : a;
    };
    auto base = [&](f32 t, f32 out[4]) {
        switch (col.type) {
        case 0: rgba_of(col.fixed, out); break;
        case 1: mid_rgba(col.random, out); break;
        case 2: {
            f32 a[4], b[4];
            mid_rgba(col.easing.start, a);
            mid_rgba(col.easing.end, b);
            f32 f = ease(col.easing.speed, 0, t);
            for (u32 q = 0; q < 4; ++q) out[q] = a[q] + (b[q] - a[q]) * f;
            break;
        }
        case 3: {
            f32 frame = col.fcurve_timeline == 1 ? t * 100.0f : t * life;
            for (u32 q = 0; q < 4; ++q) {
                f32 v = fcurve_at(c.fx, col.fcurve[q], frame) / 255.0f;
                if (v < 0) v = 0;
                out[q] = q < 3 ? powf(v, 2.2f) : v;
            }
            break;
        }
        default: { // a gradient
            const EfkGradient& g = col.gradient;
            out[0] = out[1] = out[2] = out[3] = 1.0f;
            for (u32 q = 0; q < 3; ++q) {
                if (!g.color_count) break;
                u32 k = 0;
                while (k + 1 < (u32)g.color_count && g.colors[k + 1].position <= t) ++k;
                f32 v = g.colors[k].rgb[q] * g.colors[k].intensity;
                if (k + 1 < (u32)g.color_count && g.colors[k + 1].position > g.colors[k].position) {
                    f32 f = (t - g.colors[k].position) / (g.colors[k + 1].position - g.colors[k].position);
                    if (f > 0) v += (g.colors[k + 1].rgb[q] * g.colors[k + 1].intensity - v) * (f < 1 ? f : 1);
                }
                out[q] = v;
            }
            if (g.alpha_count) {
                u32 k = 0;
                while (k + 1 < (u32)g.alpha_count && g.alphas[k + 1].position <= t) ++k;
                f32 v = g.alphas[k].alpha;
                if (k + 1 < (u32)g.alpha_count && g.alphas[k + 1].position > g.alphas[k].position) {
                    f32 f = (t - g.alphas[k].position) / (g.alphas[k + 1].position - g.alphas[k].position);
                    if (f > 0) v += (g.alphas[k + 1].alpha - v) * (f < 1 ? f : 1);
                }
                out[3] = v;
            }
            break;
        }
        }
        for (u32 q = 0; q < 4; ++q) out[q] *= vert[q];
        out[3] *= fade(t);
    };
    if (col.type == 1 && !changes) {
        f32 lo[4], hi[4];
        rgba_of(col.random.min, lo);
        rgba_of(col.random.max, hi);
        if (col.random.mode == 1) note(c, i, "a random color in HSV: its RGB corners taken");
        for (u32 q = 0; q < 4; ++q) { e.color_lo[q] = lo[q] * vert[q]; e.color_hi[q] = hi[q] * vert[q]; }
    } else if (!changes) {
        f32 x[4];
        base(0.0f, x);
        for (u32 q = 0; q < 4; ++q) e.color_lo[q] = e.color_hi[q] = x[q];
    } else {
        if (col.type == 1) note(c, i, "a random color with a fade: its middle taken");
        e.color_absolute = 1;
        for (u32 q = 0; q < 4; ++q) e.color_lo[q] = e.color_hi[q] = 1.0f;
        const f32 must[2] = {fade_in, 1.0f - fade_out};
        sample_curve(e.color_over_life, 4, must, 2, [&](f32 t, f32 v[4]) { base(t, v); });
    }

    if (!drawn) return; // a hidden one has no look
    // Its look.
    e.texture = n.type == EfkNodeType::Ring ? ring_texture(c, i) : texture(c, rc.color_texture);
    if (n.type == EfkNodeType::Track) {
        if (e.texture == kEokNone) e.texture = track_texture(c, i);
        else note(c, i, "a track's texture with its six colors: the texture alone");
    }
    e.nearest = rc.filter == 0 && !(n.type == EfkNodeType::Ring && rc.color_texture < 0) ? 1u : 0u; // a ring's colors alone blend smoothly
    if (rc.alpha_blend == 2) e.additive = 1;
    else if (rc.alpha_blend != 1) note(c, i, rc.alpha_blend == 0 ? "an opaque sprite: blended" : "subtract or multiply: blended");
    if (rc.material == 7) e.lit = 1;
    if (rc.uv0.type == 2) {
        e.cols = (u32)(rc.uv0.frames_x > 0 ? rc.uv0.frames_x : 1);
        e.rows = (u32)(rc.uv0.frames_y > 0 ? rc.uv0.frames_y : 1);
        e.frames = e.cols * e.rows;
        e.fps = rc.uv0.frame_length > 0 ? kFps / (f32)rc.uv0.frame_length : 0.0f;
        if (rc.uv0.loop != 1) note(c, i, "a flipbook played once or in reverse: looped");
        if (rc.uv0.start_frame.max || rc.uv0.start_frame.min) note(c, i, "a flipbook's start frame: from its first");
    } else if (rc.uv0.type != 0) {
        note(c, i, "a UV kind other than the flipbook: the whole texture");
    }
    if (n.renderer.other_uvs) note(c, i, "UVs beyond the color texture's: left out");
    e.axis[1] = 1.0f;
    if (n.type == EfkNodeType::Sprite) switch (n.sprite.billboard) {
    case 0: case 3: e.facing = (u32)ParticleFacing3::Camera; break;
    case 1: // its y axis, turned by its 3D turn, kept; turned about it toward the camera
        if (turned_out) { // its y the way out: along its velocity
            e.facing = (u32)ParticleFacing3::Velocity;
            e.rotation[0] = e.rotation[1] = e.spin[0] = e.spin[1] = 0.0f;
            break;
        }
        e.facing = (u32)ParticleFacing3::Axis;
        e.rotation[0] = e.rotation[1] = e.spin[0] = e.spin[1] = 0.0f;
        break;
    case 2: // fixed: its x and y as its 3D turn has them
        e.facing = (u32)ParticleFacing3::Fixed;
        e.rotation[0] = e.rotation[1] = e.spin[0] = e.spin[1] = 0.0f;
        break;
    case 4: e.facing = (u32)ParticleFacing3::Velocity; break;
    }
    e.soft = n.soft_far * c.mag;
    e.sort = (u32)ParticleSort3::Auto;
}

} // namespace

i32 cook_efk(const char* in, const char* asset, const char* out_dir, const CookOut& o) {
    EfkCook c(o);
    c.in = in;
    c.out_dir = out_dir;
    c.eok.emitters.alloc = c.eok.strings.alloc = mem_general();
    c.tex_index.alloc = c.tex_path.alloc = c.notes.alloc = mem_general();
    // The source's folder (its textures are paths from it), its asset folder, its stem.
    {
        const char* slash = strrchr(in, '/');
        if (slash) c.in_dir.set(in, (usize)(slash - in));
        const char* aslash = strrchr(asset, '/');
        if (aslash) c.asset_dir.set(asset, (usize)(aslash - asset));
        const char* name = aslash ? aslash + 1 : asset;
        const char* dot = strrchr(name, '.');
        c.stem.set(name, dot ? (usize)(dot - name) : strlen(name));
    }
    IoBytes file;
    if (!io_read_file(in, &file)) { efk_say(o, "cannot read %s", in); return 1; }
    const u8* bin = nullptr;
    usize bin_size = 0;
    char err[300];
    if (!efk_find_bin(file.data, file.size, &bin, &bin_size, err, sizeof err) || !efk_read(bin, bin_size, &c.fx, err, sizeof err)) {
        efk_say(o, "%s", err);
        efk_free(&c.fx);
        file.free();
        return 1;
    }
    c.mag = c.fx.magnification;
    if (c.fx.samples_1800_layout) efk_say(o, "binary version 1800 in the layout Effekseer's tool wrote (collisions, no GPU flag), not the runtime's");
    // The emitters: every node that draws, and every node above one (hidden, for its children),
    // in the tree's order, so a parent comes before its children.
    {
        u32 count = c.fx.nodes.len;
        Array<u8> needed;
        needed.alloc = mem_general();
        u8* need = needed.push_n(count);
        for (u32 i = 0; i < count; ++i) need[i] = i > 0 && draws(c, i, true) ? 1 : 0;
        for (u32 i = count; i-- > 1;) // pre-order backwards: children before their parents
            if (need[i] && c.fx.nodes[i].parent != ~0u && c.fx.nodes[i].parent != 0) need[c.fx.nodes[i].parent] = 1;
        Array<i32> emitter;
        emitter.alloc = mem_general();
        i32* em = emitter.push_n(count);
        for (u32 i = 0; i < count; ++i) em[i] = -1;
        for (u32 i = 1; i < count; ++i) {
            if (!need[i]) continue;
            u32 up = c.fx.nodes[i].parent;
            i32 parent = up == ~0u || up == 0 ? -1 : em[up];
            EokEmitter e;
            emitter_of(c, i, draws(c, i, false), parent, parent >= 0 ? c.eok.emitters[(u32)parent].max_particles : 1u, e);
            char path[64];
            node_path(c, i, path, sizeof path);
            char name[96];
            format(name, sizeof name, "node %s", path);
            e.name = c.eok.str(name);
            em[i] = (i32)c.eok.emitters.len;
            c.eok.emitters.push(e);
        }
        bool any = false;
        for (const EokEmitter& e : c.eok.emitters) any = any || !(e.flags & kEokHidden);
        if (!any) c.eok.emitters.clear();
        needed.free();
        emitter.free();
    }
    for (const EfkCook::Note& n : c.notes)
        efk_say(o, "%s (%u: %s%s)", n.text, n.count, n.nodes, n.count > 6 ? ", ..." : "");
    i32 rc = 0;
    if (!c.eok.emitters.len) {
        efk_say(o, "no node the engine draws: nothing written");
        rc = 1;
    } else {
        Array<u8> out;
        out.alloc = mem_general();
        eok_write(c.eok, c.stem.c_str(), out);
        // Read back as particle3 will read it: a writer's mistake fails the cook, not the game.
        EokView v;
        const char* why = nullptr;
        u8* copy = (u8*)alloc_in(mem_general(), out.len ? out.len : 16, 16);
        bool ok = copy != nullptr;
        if (!ok) why = "no memory to read it back";
        else {
            memcpy(copy, out.data, out.len);
            ok = eok_read(copy, out.len, &v, &why);
            free_in(mem_general(), copy, out.len ? out.len : 16);
        }
        char path[900];
        format(path, sizeof path, "%s/%s.eok", out_dir, c.stem.c_str());
        if (!ok) { efk_say(o, "the .eok written does not read: %s", why); rc = 1; }
        else if (!cook_write_file(path, out)) { efk_say(o, "cannot write %s", path); rc = 1; }
        out.free();
    }
    if (c.failed) rc = 1;
    efk_free(&c.fx);
    file.free();
    c.eok.emitters.free();
    c.eok.strings.free();
    c.tex_index.free();
    c.tex_path.free();
    c.notes.free();
    return rc;
}

} // namespace kv
