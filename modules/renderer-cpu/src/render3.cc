// The CPU renderer's 3D half (render3; docs/design/render3-seam.md; docs/PRDs/3D-Slice-1-PRD.md,
// "The CPU renderer"). Compiled alone (renderer-cpu is not a unity build): nothing in the
// backend refers to it, so a program that does not link render3, which calls r3_world, links
// none of it, nor the triangle kernel it alone calls (renderer-cpu-raster's raster3.cc).
//
// At the core's World point it draws the 3D world, the compute passes' steps in C++:
//   - the cull: each live row interpolated by the view's alpha (lerp, nlerp), its mesh's
//     sphere tested against the frustum, rows gathered by group in the draw order;
//   - the setup: each triangle transformed, clipped in clip space against the frustum's
//     planes, projected into the world image, culled from behind unless two-sided, wound
//     positive, binned into 64-pixel tiles;
//   - the lights: the frame's point lights interpolated, each visible row given the four that
//     light it most, as cull3.slang chooses them;
//   - the tiles, a job each: visibility (raster3.cc: each sample's depth and triangle, 4 samples
//     a pixel at Good where the view asks for MSAA), then shading here with the engine's math
//     (mesh3.slang's: unlit, or glTF's BRDF under the view's light; mip levels from the uvs'
//     change across a pixel; fog; the sky behind), each distinct triangle once a pixel, the
//     samples averaged, into a float image and a reverse-Z depth (the samples' nearest).
// The world image is the target's size (Good) or half each way (Fast, nearest), and is drawn
// again only when the world, the view or the target moved: a still 3D frame draws no tile.
// At the Composite point the world goes into the pass's draws as one quad whose pixels a
// function computes (exposure, the tonemap, premultiplied over what is below), and each debug
// line likewise (dev and debug builds), so the tile cache and the draw order are the pass's.
#include "renderer_internal.h"
#include "korvid/core/atomic.h"
#include "korvid/core/job.h"
#include "korvid/core/memory.h"
#include "korvid/core/profile.h"
#include "korvid/math/math3.h"
#include "korvid/render/world3.h"
#include "korvid/renderer-cpu-raster/raster3.h"
#include <string.h>

namespace kv { namespace KV_RB_NS {

namespace {

// The frame's scratch refused: that piece is skipped, and said the first time only (it would
// be said every frame). The tile jobs say it too, so the flag is taken atomically.
u32 g_scratch_said = 0;
void scratch_refused(const char* what) {
    if (atomic_exchange(&g_scratch_said, 1u, MO_RELAXED) == 0) KV_WARN(KV_RB_NAME, "no scratch memory for %s: skipped while it lasts", what);
}

// A material as the shading reads it: its maps' textures, samplers, uv sets and transforms.
struct Cpu3Mat {
    const Material3Desc* d = nullptr;
    const Cpu3Texture*   tex[kR3Maps] = {};
    Cpu3Sampler          smp[kR3Maps];
    u8                   uv_set[kR3Maps] = {};
    f32                  row[kR3Maps][6] = {}; // the transform: u' = r0 u + r1 v + r2, v' = r3 u + r4 v + r5
};

// A triangle's lit varyings (uv0, uv1, world, normal, tangent, times 1 / w at each corner), its
// material and the visible slot whose point lights light it.
struct Cpu3Lit {
    f32  a[3][14];
    u32  material = 0, slot = 0;
    bool back = false; // seen from behind (two-sided): the normal turned
    f32  soft = 0.0f;  // a soft particle's distance (3D slice 5): it fades where it nears the opaque behind it
    bool no_decals = false; // its group takes no decals (3D slice 5): a GPU's stencil bit
};

struct Cpu3 {
    RenderWorld3 world;
    bool   drawing = false;
    Buffer color, depth;               // the world image: RGBA and depth, f32
    Buffer vis_depth, vis_tri;         // visibility: each sample's depth and triangle
    u32    samples = 1;
    bool   fast = false, told = false;
    Array<Cpu3Lit>     lit;            // by triangle, beside `tris`
    Array<Cpu3Texture> texs;           // this frame's, by texture slot
    Array<u8>          tex_made;
    Array<Cpu3Mat>     mats;           // this frame's, by material row
    Array<u8>          mat_made;
    const Cpu3Texture* sky_faces[6] = {};
    Array<GpuLight3>   lights;         // this frame's point lights
    Array<u32>         inst_lights;    // four a visible slot
    GpuView3           block;
    // The view being drawn (3D slice 5), its rectangle in the world image, and each view's
    // rectangle in the target and matrix, which its composite and debug lines take.
    const View3* v = nullptr;
    ViewPixels3  rect{};
    ViewPixels3  out_rects[kR3MaxViews] = {};
    mat4         vps[kR3MaxViews];
    mat4   inv_view_proj;
    vec3   camera, forward, right, up; // the view's, as its block has them
    bool   ortho = false;
    u32    ww = 0, wh = 0;             // its size
    f32    scale = 1.0f;               // world image pixels per target pixel
    u64    drawn_key = 0;              // what the image holds; 0: nothing
    u64    key = 0;                    // this frame's
    mat4   view_proj;
    Array<Cpu3Tri> tris;
    Array<u32>     bin_counts, bin_items;
    Array<u32>     order, group_start; // the visible rows by group, in the draw order; then the blended, far to near
    u32            opaque_rows = 0;    // the order's rows before the blended ones
    u32            opaque_tris = 0;    // `tris` before the blended ones' (3D slice 5)
    Array<u32>     blend_counts, blend_items; // each tile's blended triangles, in the sorted order
    Array<affine3> placed;             // each visible row's world transform, by its place in `order`
    Array<i32>     decal_rects;        // each decal's pixels in the view, x0 y0 x1 y1 (3D slice 5); empty when it shows none
#if KV_DEV
    Array<DebugLine3> lines;           // this frame's debug lines, taken from the world
#endif
    u32    tris_drawn = 0, tiles_drawn = 0;
};

Cpu3* g_cpu3 = nullptr; // one renderer a process

// A half float's value (the quantized vertices' uvs).
f32 half_to_f32(u16 h) {
    u32 sign = (u32)(h & 0x8000u) << 16, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
    if (e == 0) { f32 v = (f32)m * (1.0f / 16777216.0f); return sign ? -v : v; }
    if (e == 31) return __builtin_bit_cast(f32, sign | 0x7F800000u | (m << 13));
    return __builtin_bit_cast(f32, sign | ((e + 112u) << 23) | (m << 13));
}

u64 mix(u64 h, u64 v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h * 0xFF51AFD7ED558CCDull;
}

u64 hash_bytes(u64 h, const void* p, usize n) {
    const u8* b = (const u8*)p;
    for (usize i = 0; i < n; ++i) h = (h ^ b[i]) * 0x100000001B3ull;
    return h;
}

void free_buffers(Renderer* r, Cpu3& s) {
    free_in(r->general, s.color.data, (usize)s.color.size);
    free_in(r->general, s.depth.data, (usize)s.depth.size);
    free_in(r->general, s.vis_depth.data, (usize)s.vis_depth.size);
    free_in(r->general, s.vis_tri.data, (usize)s.vis_tri.size);
    s.color = s.depth = s.vis_depth = s.vis_tri = Buffer{};
}

// ---- tonemaps (the composite's; composite3.slang has the GPU's) --------------------------

f32 maxf(f32 a, f32 b) { return a > b ? a : b; }
f32 minf(f32 a, f32 b) { return a < b ? a : b; }

void neutral(f32 c[3]) {
    const f32 start = 0.8f - 0.04f, desaturation = 0.15f;
    f32 x = minf(c[0], minf(c[1], c[2]));
    f32 offset = x < 0.08f ? x - 6.25f * x * x : 0.04f;
    for (u32 k = 0; k < 3; ++k) c[k] -= offset;
    f32 peak = maxf(c[0], maxf(c[1], c[2]));
    if (peak < start) return;
    const f32 d = 1.0f - start;
    f32 new_peak = 1.0f - d * d / (peak + d - start);
    for (u32 k = 0; k < 3; ++k) c[k] *= new_peak / peak;
    f32 g = 1.0f - 1.0f / (desaturation * (peak - new_peak) + 1.0f);
    for (u32 k = 0; k < 3; ++k) c[k] = c[k] + (new_peak - c[k]) * g;
}

f32 filmic(f32 x) {
    f32 v = (x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f);
    return clampf(v, 0.0f, 1.0f);
}

// The world image's pixel under a target pixel's centre.
usize world_at(const Cpu3& s, f32 x, f32 y) {
    u32 wx = (u32)(x * s.scale), wy = (u32)(y * s.scale);
    if (wx >= s.ww) wx = s.ww - 1;
    if (wy >= s.wh) wy = s.wh - 1;
    return (usize)wy * s.ww + wx;
}

// The composite as a span of the pass's: each pixel's world light, exposed, tonemapped, as a
// straight color whose alpha blend over what is below is the premultiplied over.
void composite_span(const CpuShaderCall& c) {
    const Cpu3& s = *g_cpu3;
    f32 exposure = c.tint[0];                     // the view's, carried by the quad (composite)
    Tonemap3 tonemap = (Tonemap3)(u32)c.tint[1];
    const f32* img = (const f32*)s.color.data;
    for (u32 i = 0; i < c.count; ++i) {
        const f32* w = img + world_at(s, c.x0 + (f32)i, c.y) * 4;
        f32* out = c.out[i];
        f32 a = clampf(w[3], 0.0f, 1.0f);
        if (!(a > 0.0f)) { out[3] = kCpuShaderDiscard; continue; }
        f32 col[3] = {maxf(w[0] * exposure, 0.0f), maxf(w[1] * exposure, 0.0f), maxf(w[2] * exposure, 0.0f)};
        if (tonemap == Tonemap3::Neutral) neutral(col);
        else if (tonemap == Tonemap3::Filmic) for (f32& k : col) k = filmic(k);
        out[0] = clampf(col[0], 0.0f, 1.0f);
        out[1] = clampf(col[1], 0.0f, 1.0f);
        out[2] = clampf(col[2], 0.0f, 1.0f);
        out[3] = a;
    }
}

#if KV_DEV
// A debug line's pixels: its color, hidden where the world's depth is nearer unless on top.
// The quad carries the line's depth as its world x (at local 0, and its change across), and
// whether it is on top as its world y.
void debug_span(const CpuShaderCall& c) {
    const Cpu3& s = *g_cpu3;
    const f32* depth = (const f32*)s.depth.data;
    bool on_top = c.world0[1] > 0.5f;
    for (u32 i = 0; i < c.count; ++i) {
        f32* out = c.out[i];
        if (!on_top) {
            f32 z = c.world0[0] + (f32)i * c.dworld[0];
            f32 d = depth[world_at(s, c.x0 + (f32)i, c.y)];
            if (z * 1.0001f < d) { out[3] = kCpuShaderDiscard; continue; }
        }
        for (u32 k = 0; k < 4; ++k) out[k] = c.tint[k];
    }
}
#endif

// ---- the world: cull, setup, visibility, shading ---------------------------------------------

constexpr u32 kLit = 14;          // uv0 (2), uv1 (2), world (3), normal (3), tangent (4)
constexpr u32 kAll = 6 + kLit;

struct ClipVert {
    f32 c[4];      // clip space
    f32 a[kAll];   // u, v (the base map's), r, g, b, a; then the lit varyings
};

// Its distance inside one of the frustum's planes in clip space (reverse-Z: depth in [0, w]).
f32 plane_dist(const ClipVert& v, u32 p) {
    switch (p) {
    case 0: return v.c[3] - v.c[2]; // nearer than the near plane: depth past 1
    case 1: return v.c[2];          // past the far plane (none when it is at infinity)
    case 2: return v.c[3] + v.c[0];
    case 3: return v.c[3] - v.c[0];
    case 4: return v.c[3] + v.c[1];
    default: return v.c[3] - v.c[1];
    }
}

// Sutherland-Hodgman against the six planes; at most 9 corners out.
u32 clip_poly(ClipVert* in, u32 n, ClipVert* tmp) {
    ClipVert* src = in;
    ClipVert* dst = tmp;
    for (u32 p = 0; p < 6 && n; ++p) {
        u32 m = 0;
        for (u32 i = 0; i < n; ++i) {
            const ClipVert& a = src[i];
            const ClipVert& b = src[(i + 1) % n];
            f32 da = plane_dist(a, p), db = plane_dist(b, p);
            if (da >= 0.0f) dst[m++] = a;
            if ((da >= 0.0f) != (db >= 0.0f)) {
                f32 t = da / (da - db);
                ClipVert v;
                for (u32 k = 0; k < 4; ++k) v.c[k] = a.c[k] + (b.c[k] - a.c[k]) * t;
                for (u32 k = 0; k < kAll; ++k) v.a[k] = a.a[k] + (b.a[k] - a.a[k]) * t;
                dst[m++] = v;
            }
        }
        n = m;
        ClipVert* t = src; src = dst; dst = t;
    }
    if (src != in) memcpy(in, src, sizeof(ClipVert) * n);
    return n;
}

// A texture's levels, made once a frame by its slot; null for none.
const Cpu3Texture* texture3(const Renderer* r, Cpu3& s, Handle h) {
    if (h.is_null()) return nullptr;
    u32 slot = renderer_texture_slot(r, h);
    if (!slot || slot >= s.texs.len || !r->textures.is_alive(slot)) return nullptr;
    Cpu3Texture& t = s.texs[slot];
    if (s.tex_made[slot]) return t.base.pixels ? &t : nullptr;
    s.tex_made[slot] = 1;
    t = Cpu3Texture{};
    const Texture& tx = r->textures.items[slot];
    if (!tx.pixels.data || !tx.width || !tx.height) return nullptr;
    t.base.pixels = tx.pixels.data;
    t.base.width = tx.width;
    t.base.height = tx.height;
    t.base.version = tx.version;
    t.base.srgb = tx.format == TextureFormat::RGBA8_SRGB;
    t.level[0] = tx.pixels.data;
    t.levels = 1;
    for (u32 i = 1; i < tx.levels && i < 16; ++i) {
        if (!tx.mips[i - 1].data) break;
        t.level[i] = tx.mips[i - 1].data;
        t.levels = i + 1;
    }
    return &t;
}

Cpu3Sampler sampler_of(const TextureMap3& m, bool fast) {
    Cpu3Sampler s;
    s.wrap_s = (u8)m.wrap_s;
    s.wrap_t = (u8)m.wrap_t;
    if (fast) { s.mag = s.min = 0; s.mips = 0; return s; } // Fast: nearest, level 0
    s.mag = m.mag == Filter3::Nearest ? 0 : 1;
    s.min = m.min == Filter3::Nearest ? 0 : 1;
    s.mips = m.min == Filter3::Trilinear ? 1 : 0;
    // Level 0 alone: one filter, linear unless both are nearest (slice 1's sampling, exact).
    if (!s.mips) s.mag = s.min = (m.mag == Filter3::Nearest && m.min == Filter3::Nearest) ? 0 : 1;
    return s;
}

// A material as the shading reads it, made once a frame by its row.
const Cpu3Mat& material3(const Renderer* r, Cpu3& s, u32 row, bool fast) {
    RenderWorld3& w = s.world;
    if (row >= s.mats.len || !w.materials.is_alive(row)) row = 0;
    Cpu3Mat& m = s.mats[row];
    if (s.mat_made[row]) return m;
    s.mat_made[row] = 1;
    m = Cpu3Mat{};
    m.d = &w.materials.items[row].desc;
    const TextureMap3* maps[kR3Maps] = {&m.d->base_color_map, &m.d->metal_rough_map, &m.d->normal_map, &m.d->occlusion_map, &m.d->emissive_map};
    for (u32 i = 0; i < kR3Maps; ++i) {
        const TextureMap3& map = *maps[i];
        m.tex[i] = texture3(r, s, map.texture);
        m.smp[i] = sampler_of(map, fast);
        m.uv_set[i] = map.uv_set == 1 ? 1 : 0;
        f32 c = cos(map.rotation), sn = sin(map.rotation); // as world3's map_row
        m.row[i][0] = map.scale[0] * c;  m.row[i][1] = map.scale[1] * sn; m.row[i][2] = map.offset[0];
        m.row[i][3] = -map.scale[0] * sn; m.row[i][4] = map.scale[1] * c; m.row[i][5] = map.offset[1];
    }
    return m;
}

// One triangle of an instance, clipped and set up into `s.tris` and `s.lit`.
void setup_tri(Cpu3& s, ClipVert v[3], const Cpu3Mat& m, u32 row, u32 slot) {
    ClipVert poly[9] = {v[0], v[1], v[2]}, tmp[9];
    u32 n = clip_poly(poly, 3, tmp);
    if (n < 3) return;
    i32 px[9], py[9];
    f32 z[9], iw[9];
    for (u32 i = 0; i < n; ++i) {
        f32 w = poly[i].c[3];
        iw[i] = 1.0f / w;
        f32 sx = (f32)s.rect.x0 + (poly[i].c[0] * iw[i] * 0.5f + 0.5f) * (f32)(s.rect.x1 - s.rect.x0);
        f32 sy = (f32)s.rect.y0 + (poly[i].c[1] * iw[i] * 0.5f + 0.5f) * (f32)(s.rect.y1 - s.rect.y0);
        px[i] = (i32)kv::floor(sx * 256.0f + 0.5f);
        py[i] = (i32)kv::floor(sy * 256.0f + 0.5f);
        z[i] = poly[i].c[2] * iw[i];
    }
    const Material3Desc& d = *m.d;
    for (u32 k = 1; k + 1 < n; ++k) {
        u32 idx[3] = {0, k, k + 1};
        i64 area = (i64)(px[idx[1]] - px[idx[0]]) * (py[idx[2]] - py[idx[0]]) - (i64)(py[idx[1]] - py[idx[0]]) * (px[idx[2]] - px[idx[0]]);
        if (area == 0) continue;
        // y runs down: a face toward the camera (counter-clockwise in the world's view) has a
        // negative area here. Wound positive; one from behind is culled unless two-sided.
        if (area > 0 && !d.double_sided) continue;
        bool back = area > 0;
        if (area < 0) { u32 t = idx[1]; idx[1] = idx[2]; idx[2] = t; }
        Cpu3Tri t;
        Cpu3Lit l;
        i32 minx = 0x7FFFFFFF, miny = 0x7FFFFFFF, maxx = -0x7FFFFFFF, maxy = -0x7FFFFFFF;
        for (u32 j = 0; j < 3; ++j) {
            u32 i = idx[j];
            t.x[j] = px[i]; t.y[j] = py[i];
            t.z[j] = z[i];
            t.iw[j] = iw[i];
            for (u32 q = 0; q < 6; ++q) t.a[j][q] = poly[i].a[q] * iw[i];
            for (u32 q = 0; q < kLit; ++q) l.a[j][q] = poly[i].a[6 + q] * iw[i];
            minx = px[i] < minx ? px[i] : minx; maxx = px[i] > maxx ? px[i] : maxx;
            miny = py[i] < miny ? py[i] : miny; maxy = py[i] > maxy ? py[i] : maxy;
        }
        t.x0 = minx >> 8; t.y0 = miny >> 8;
        t.x1 = (maxx >> 8) + 1; t.y1 = (maxy >> 8) + 1;
        if (t.x0 < (i32)s.rect.x0) t.x0 = (i32)s.rect.x0;
        if (t.y0 < (i32)s.rect.y0) t.y0 = (i32)s.rect.y0;
        if (t.x1 > (i32)s.rect.x1) t.x1 = (i32)s.rect.x1;
        if (t.y1 > (i32)s.rect.y1) t.y1 = (i32)s.rect.y1;
        if (t.x0 >= t.x1 || t.y0 >= t.y1) continue;
        t.tex = m.tex[0];
        t.sampler = m.smp[0];
        t.mask = d.alpha_mode == AlphaMode3::Mask ? 1 : 0;
        t.cutoff = d.alpha_cutoff;
        l.material = row;
        l.slot = slot;
        l.back = back;
        s.tris.push(t);
        s.lit.push(l);
    }
}

// The four point lights that light a sphere most, as cull3.slang chooses them.
void choose_lights(const Cpu3& s, point3 center, f32 radius, u32 out[kR3LightsEach]) {
    f32 score[kR3LightsEach] = {};
    for (u32 k = 0; k < kR3LightsEach; ++k) out[k] = kR3Culled;
    for (u32 i = 0; i < s.lights.len; ++i) {
        const GpuLight3& l = s.lights[i];
        vec3 to{l.position[0] - center.x, l.position[1] - center.y, l.position[2] - center.z};
        f32 d = maxf(length(to) - radius, 0.0f);
        if (l.position[3] > 0.0f && d >= l.position[3]) continue;
        f32 sc = (l.color[0] * 0.2126f + l.color[1] * 0.7152f + l.color[2] * 0.0722f) / maxf(d * d, 0.01f);
        if (sc <= score[kR3LightsEach - 1]) continue;
        u32 at = kR3LightsEach - 1;
        while (at > 0 && sc > score[at - 1]) { score[at] = score[at - 1]; out[at] = out[at - 1]; --at; }
        score[at] = sc;
        out[at] = i;
    }
}

// The cull: the visible rows by group in the draw order, each with its transform and lights.
void cull(Cpu3& s, f32 alpha) {
    RenderWorld3& w = s.world;
    frustum3 f = frustum3_of(s.view_proj);
    u32 groups = w.groups.len;
    MemScope scope;
    u32* count = arena_push_n<u32>(*scope.arena, groups + 1);
    u32* rank = arena_push_n<u32>(*scope.arena, w.instances.len + 1);
    affine3* m = arena_push_n<affine3>(*scope.arena, w.instances.len + 1);
    sphere3* sph = arena_push_n<sphere3>(*scope.arena, w.instances.len + 1);
    if (!count || !rank || !m || !sph) { // the view draws nothing this frame
        scratch_refused("the 3D cull");
        s.order.clear();
        s.placed.clear();
        s.inst_lights.clear();
        s.opaque_rows = 0;
        return;
    }
    memset(count, 0, sizeof(u32) * (groups + 1));
    for (u32 i = 0; i < w.instances.len; ++i) {
        rank[i] = kR3Culled;
        if (!w.instances.is_alive(i)) continue;
        const GpuInstance3& g = w.instances.items[i].gpu;
        if (!(g.view_mask & s.v->view_mask)) continue;
        const Group3& grp = w.groups[g.group];
        if (grp.mesh == kR3Culled || !w.meshes.is_alive(grp.mesh)) continue;
        f32 t = g.stamp == w.tick ? alpha : 1.0f;
        Placement3 a = placement3_at(point3{g.prev_pos[0], g.prev_pos[1], g.prev_pos[2]}, quat{g.prev_rot[0], g.prev_rot[1], g.prev_rot[2], g.prev_rot[3]},
                                     vec3{g.prev_scale[0], g.prev_scale[1], g.prev_scale[2]});
        Placement3 b = placement3_at(point3{g.cur_pos[0], g.cur_pos[1], g.cur_pos[2]}, quat{g.cur_rot[0], g.cur_rot[1], g.cur_rot[2], g.cur_rot[3]},
                                     vec3{g.cur_scale[0], g.cur_scale[1], g.cur_scale[2]});
        // A billboard turned as the GPU's cull turns it (3D slice 5).
        affine3 x = rw3_billboard_turn(affine3_trs(lerp(a, b, t)), g.flags, s.camera, s.forward, s.right, s.up, s.ortho);
        sphere3 ws = sphere3_transform(x, w.meshes.items[grp.mesh].sphere);
        if (!frustum3_sphere(f, ws)) continue;
        m[i] = x;
        sph[i] = ws;
        rank[i] = count[g.group]++;
    }
    // Starts by the draw order; then each visible row at its group's start plus its rank.
    s.group_start.clear();
    s.group_start.resize_fill(groups + 1, kR3Culled);
    u32 at = 0;
    for (u32 g : w.draw_order) { s.group_start[g] = at; at += count[g]; }
    s.order.clear();
    s.order.resize_fill(at, 0u);
    s.placed.clear();
    s.placed.resize_fill(at, affine3{});
    s.inst_lights.clear();
    s.inst_lights.resize_fill(at * kR3LightsEach, kR3Culled);
    for (u32 i = 0; i < w.instances.len; ++i) {
        if (rank[i] == kR3Culled) continue;
        u32 g = w.instances.items[i].gpu.group;
        if (s.group_start[g] == kR3Culled) continue;
        u32 slot = s.group_start[g] + rank[i];
        s.order[slot] = i;
        s.placed[slot] = m[i];
        if (s.lights.len) choose_lights(s, sph[i].center, sph[i].radius, &s.inst_lights[slot * kR3LightsEach]);
    }
    s.opaque_rows = at;
    // The blended list's visible rows (3D slice 5), far to near by the GPU's keys, ties by their
    // place in the list, after the opaque in the order.
    // The particles' items after the instances' (3D slice 5), each tested against the view's mask
    // and frustum here, as the GPU's keys pass does.
    struct Item { u32 key, b; };
    const u32 total = rw3_blend_items(w), instances = w.blended.len < total ? w.blended.len : total;
    Item* items = arena_push_n<Item>(*scope.arena, total + 1);
    if (!items) { scratch_refused("the blended sort"); return; } // the opaque alone this frame
    u32 nb = 0;
    const f32 cam[3] = {s.camera.x, s.camera.y, s.camera.z}, fwd[3] = {s.forward.x, s.forward.y, s.forward.z};
    for (u32 b = 0; b < instances; ++b) {
        u32 i = w.blended[b];
        if (rank[i] == kR3Culled) continue;
        const f32 c[3] = {sph[i].center.x, sph[i].center.y, sph[i].center.z};
        items[nb++] = Item{rw3_blend_key(cam, fwd, c, w.instances.items[i].gpu.sort_bias), b};
    }
    for (u32 b = instances; b < total; ++b) {
        u32 code = w.particle_items[b - instances];
        const GpuParticleRun3* run;
        sphere3 sp;
        if (code & kR3ItemGroup) {
            run = &w.particle_runs[code & kR3ItemIndex];
            sp = sphere3{point3{run->center[0], run->center[1], run->center[2]}, run->center[3]};
        } else {
            const Particle3& pt = w.particles[code & kR3ItemIndex];
            run = &w.particle_runs[pt.run];
            f32 rad = pt.size * 0.7072f * (pt.aspect > 1.0f ? pt.aspect : 1.0f);
            if (run->flags & 1u) rad += length(vec3{pt.velocity[0], pt.velocity[1], pt.velocity[2]}) * run->stretch * 0.5f;
            rad += (fabs(run->pivot[0]) + fabs(run->pivot[1]) * pt.aspect) * pt.size;
            sp = sphere3{point3{pt.position[0], pt.position[1], pt.position[2]}, rad};
        }
        if (!(run->view_mask & s.v->view_mask) || !frustum3_sphere(f, sp)) continue;
        const f32 c[3] = {sp.center.x, sp.center.y, sp.center.z};
        items[nb++] = Item{rw3_blend_key(cam, fwd, c, 0.0f), b};
    }
    for (u32 a = 1; a < nb; ++a) // insertion sort: the blended are few, and stable as the GPU's ties are
        for (u32 j = a; j > 0 && (items[j].key < items[j - 1].key || (items[j].key == items[j - 1].key && items[j].b < items[j - 1].b)); --j) {
            Item t = items[j]; items[j] = items[j - 1]; items[j - 1] = t;
        }
    // The particle runs' four point lights for this view (3D slice 5), as Vulkan's: kept in the
    // runs' first view's place, which this renderer reads alone, a view at a time.
    if (w.particle_runs.len) rw3_particle_lights(w, 0, s.lights.data, s.lights.len, w.particle_runs.data);
    for (u32 k = 0; k < nb; ++k) {
        if (items[k].b >= instances) { // a particle's item: its code in the order, its run's lights
            u32 code = w.particle_items[items[k].b - instances];
            s.order.push(code);
            s.placed.push(affine3{});
            u32 run = (code & kR3ItemGroup) ? code & kR3ItemIndex : w.particles[code & kR3ItemIndex].run;
            for (u32 q = 0; q < kR3LightsEach; ++q) s.inst_lights.push(w.particle_runs[run].lights[0][q]);
            continue;
        }
        u32 i = w.blended[items[k].b];
        s.order.push(i);
        s.placed.push(m[i]);
        for (u32 q = 0; q < kR3LightsEach; ++q) s.inst_lights.push(kR3Culled);
        if (s.lights.len) choose_lights(s, sph[i].center, sph[i].radius, &s.inst_lights[(s.order.len - 1) * kR3LightsEach]);
    }
}

f32 snorm16(i16 v) { f32 f = (f32)v / 32767.0f; return f < -1.0f ? -1.0f : f; }

vec3 oct_decode(const i16 e[2]) {
    f32 x = snorm16(e[0]), y = snorm16(e[1]);
    vec3 n{x, y, 1.0f - fabs(x) - fabs(y)};
    if (n.z < 0.0f) {
        f32 ox = (1.0f - fabs(n.y)) * (n.x >= 0.0f ? 1.0f : -1.0f), oy = (1.0f - fabs(n.x)) * (n.y >= 0.0f ? 1.0f : -1.0f);
        n.x = ox;
        n.y = oy;
    }
    return normalize(n);
}

// A particle item's quads (3D slice 5), as mesh3.slang's particle_vertex makes them: each in the
// view's plane turned by its rotation, or along its velocity on the screen; its flipbook cell;
// its color; a normal toward the camera. `k` its place in the order (for its lights: its run's, chosen in the cull).
void particle_quads(Renderer* r, Cpu3& s, u32 k, u32 code, bool fast) {
    RenderWorld3& w = s.world;
    u32 first, count;
    if (code & kR3ItemGroup) { const GpuParticleRun3& run = w.particle_runs[code & kR3ItemIndex]; first = run.first; count = run.count; }
    else { first = code & kR3ItemIndex; count = 1; }
    for (u32 n = 0; n < count; ++n) {
        const Particle3& p = w.particles[first + n];
        const GpuParticleRun3& run = w.particle_runs[p.run];
        u32 row = w.materials.is_alive(run.material) ? run.material : 0;
        const Cpu3Mat& cm = material3(r, s, row, fast);
        const Material3Desc& mat = *cm.d;
        f32 ta = cm.row[0][0], tb = cm.row[0][1], tc = cm.row[0][2], td = cm.row[0][3], te = cm.row[0][4], tf = cm.row[0][5];
        if (run.flags & 8u) { // a ribbon: the quad from this point to the next of its strip, as mesh3.slang's ribbon_vertex
            u32 i = first + n;
            if ((p.frame & 1u) || i + 1 >= run.first + run.count) continue;
            ClipVert q[4];
            const u32 at[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}}; // (which point, which edge)
            for (u32 j = 0; j < 4; ++j) {
                u32 pt = i + at[j][0];
                const Particle3& pk = w.particles[pt];
                u32 prev = (pk.frame & 2u) ? pt : pt - 1, next = (pk.frame & 1u) ? pt : pt + 1;
                vec3 pos{pk.position[0], pk.position[1], pk.position[2]};
                vec3 along = vec3{w.particles[next].position[0], w.particles[next].position[1], w.particles[next].position[2]} -
                             vec3{w.particles[prev].position[0], w.particles[prev].position[1], w.particles[prev].position[2]};
                vec3 side{pk.velocity[0], pk.velocity[1], pk.velocity[2]};
                if (dot(side, side) < 1e-12f) {
                    vec3 to_eye = s.ortho ? -s.forward : s.camera - pos;
                    side = cross(along, to_eye);
                    f32 sl = length(side);
                    side = sl > 1e-6f ? side * (1.0f / sl) : s.right;
                }
                f32 edge = (f32)at[j][1] - 0.5f;
                vec3 wp = pos + side * ((edge + run.pivot[0]) * pk.size);
                vec4 c = s.view_proj * vec4{wp.x, wp.y, wp.z, 1.0f};
                q[j].c[0] = c.x; q[j].c[1] = c.y; q[j].c[2] = c.z; q[j].c[3] = c.w;
                f32 u = (f32)at[j][1], v = pk.rotation; // as Effekseer: u across, left to right; v along
                q[j].a[0] = ta * u + tb * v + tc;
                q[j].a[1] = td * u + te * v + tf;
                q[j].a[2] = pk.color[0] * mat.base_color.r;
                q[j].a[3] = pk.color[1] * mat.base_color.g;
                q[j].a[4] = pk.color[2] * mat.base_color.b;
                q[j].a[5] = pk.color[3] * mat.base_color.a;
                f32* a = q[j].a + 6;
                a[0] = u; a[1] = v; a[2] = u; a[3] = v;
                a[4] = wp.x; a[5] = wp.y; a[6] = wp.z;
                a[7] = -s.forward.x; a[8] = -s.forward.y; a[9] = -s.forward.z;
                a[10] = a[11] = a[12] = a[13] = 0.0f;
            }
            ClipVert t0[3] = {q[0], q[1], q[2]}, t1[3] = {q[0], q[2], q[3]};
            u32 made = s.lit.len;
            setup_tri(s, t0, cm, row, k);
            setup_tri(s, t1, cm, row, k);
            for (u32 j = made; j < s.lit.len; ++j) s.lit[j].soft = run.pivot[2];
            continue;
        }
        vec3 ax = s.right, ay = s.up;
        f32 size = p.size, ly = size * p.aspect;
        vec3 vel{p.velocity[0], p.velocity[1], p.velocity[2]};
        if (run.flags & 1u) {
            vec3 seen = vel - s.forward * dot(vel, s.forward);
            f32 sl = length(seen);
            if (sl > 1e-5f) { ay = seen * (1.0f / sl); ax = cross(ay, -s.forward); ly = size * p.aspect + length(vel) * run.stretch; }
        } else if (run.flags & 4u) {
            vec3 axis{run.axis[0], run.axis[1], run.axis[2]};
            if (dot(vel, vel) > 1e-12f) axis = normalize(vel); // its own
            vec3 to_eye = s.ortho ? -s.forward : s.camera - vec3{p.position[0], p.position[1], p.position[2]};
            vec3 side = cross(axis, to_eye);
            f32 sl = length(side);
            if (sl > 1e-6f) { ay = axis; ax = side * (1.0f / sl); }
        } else if (run.flags & 16u) { // fixed in the world
            if (dot(vel, vel) > 1e-12f) { ay = normalize(vel); ax = particle3_fixed_across(ay, p.rotation); }
        } else {
            f32 cs = cos(p.rotation), sn = sin(p.rotation);
            vec3 rx = ax * cs + ay * sn, ry = ay * cs - ax * sn;
            ax = rx; ay = ry;
        }
        u32 cols = run.cols ? run.cols : 1, rows = run.rows ? run.rows : 1;
        u32 cell = p.frame % (cols * rows);
        const f32 corner[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
        ClipVert q[4];
        for (u32 j = 0; j < 4; ++j) {
            f32 cx = corner[j][0], cy = corner[j][1];
            vec3 wp = vec3{p.position[0], p.position[1], p.position[2]} + ax * ((cx + run.pivot[0]) * size) + ay * ((cy + run.pivot[1]) * ly);
            vec4 c = s.view_proj * vec4{wp.x, wp.y, wp.z, 1.0f};
            q[j].c[0] = c.x; q[j].c[1] = c.y; q[j].c[2] = c.z; q[j].c[3] = c.w;
            f32 u = ((f32)(cell % cols) + cx + 0.5f) / (f32)cols, v = ((f32)(cell / cols) + 0.5f - cy) / (f32)rows;
            q[j].a[0] = ta * u + tb * v + tc;
            q[j].a[1] = td * u + te * v + tf;
            q[j].a[2] = p.color[0] * mat.base_color.r;
            q[j].a[3] = p.color[1] * mat.base_color.g;
            q[j].a[4] = p.color[2] * mat.base_color.b;
            q[j].a[5] = p.color[3] * mat.base_color.a;
            f32* a = q[j].a + 6;
            a[0] = u; a[1] = v; a[2] = u; a[3] = v;
            a[4] = wp.x; a[5] = wp.y; a[6] = wp.z;
            a[7] = -s.forward.x; a[8] = -s.forward.y; a[9] = -s.forward.z;
            a[10] = a[11] = a[12] = a[13] = 0.0f;
        }
        ClipVert t0[3] = {q[0], q[1], q[2]}, t1[3] = {q[0], q[2], q[3]};
        u32 made = s.lit.len;
        setup_tri(s, t0, cm, row, k);
        setup_tri(s, t1, cm, row, k);
        for (u32 j = made; j < s.lit.len; ++j) s.lit[j].soft = run.pivot[2];
    }
}

void setup(Renderer* r, Cpu3& s, bool fast) {
    RenderWorld3& w = s.world;
    s.tris.clear();
    s.lit.clear();
    s.opaque_tris = 0;
    for (u32 k = 0; k < s.order.len; ++k) {
        if (k == s.opaque_rows) s.opaque_tris = s.tris.len;
        if (k >= s.opaque_rows && (s.order[k] & kR3ItemParticle)) { particle_quads(r, s, k, s.order[k], fast); continue; }
        const GpuInstance3& g = w.instances.items[s.order[k]].gpu;
        const Group3& grp = w.groups[g.group];
        const Mesh3Record& mesh = w.meshes.items[grp.mesh];
        u32 row = w.materials.is_alive(g.material) ? g.material : 0;
        const Cpu3Mat& cm = material3(r, s, row, fast);
        const Material3Desc& mat = *cm.d;
        const TextureMap3& map = mat.base_color_map;
        // The base color map's transform, applied per corner: it is affine, so the interpolated
        // uv is the transform of the interpolated one.
        f32 ta = cm.row[0][0], tb = cm.row[0][1], tc = cm.row[0][2];
        f32 td = cm.row[0][3], te = cm.row[0][4], tf = cm.row[0][5];
        const affine3& x = s.placed[k];
        mat4 mvp = s.view_proj * mat4_of(x);
        // A normal goes by the inverse transpose (each column over its length squared); a
        // tangent by the matrix; a mirror flips the bitangent.
        vec3 nc[3] = {x.m.x * (1.0f / maxf(dot(x.m.x, x.m.x), 1e-20f)), x.m.y * (1.0f / maxf(dot(x.m.y, x.m.y), 1e-20f)),
                      x.m.z * (1.0f / maxf(dot(x.m.z, x.m.z), 1e-20f))};
        f32 mirror = dot(x.m.x, cross(x.m.y, x.m.z)) < 0.0f ? -1.0f : 1.0f;
        const u32* is = &w.indices[mesh.first_index];
        vec3 qlo{mesh.qmin[0], mesh.qmin[1], mesh.qmin[2]};
        vec3 qsz = vec3{mesh.qmax[0], mesh.qmax[1], mesh.qmax[2]} - qlo;
        // Its palette is the frame's (render/world3.h): a row resolved at the frame's begin
        // whose joints run past the palette is drawn as cooked.
        bool skinned = (g.flags & kR3Skinned) && mesh.skinned && g.palette < w.palette.len && w.qskin.len >= mesh.first_vertex + mesh.vertex_count;
        const u32 first_lit = s.lit.len;
        for (u32 i = 0; i + 2 < mesh.index_count; i += 3) {
            ClipVert v[3];
            for (u32 j = 0; j < 3; ++j) {
                f32 pos[3], uv[2], uv0[2], uv1[2], col[4], tw = 0.0f;
                vec3 nrm, tan{0, 0, 0};
                if (mesh.format) {
                    const Vertex3Q& q = w.qvertices[mesh.first_vertex + is[i + j]];
                    pos[0] = qlo.x + (f32)q.pos[0] / 65535.0f * qsz.x;
                    pos[1] = qlo.y + (f32)q.pos[1] / 65535.0f * qsz.y;
                    pos[2] = qlo.z + (f32)q.pos[2] / 65535.0f * qsz.z;
                    uv0[0] = half_to_f32(q.uv0[0]); uv0[1] = half_to_f32(q.uv0[1]);
                    uv1[0] = half_to_f32(q.uv1[0]); uv1[1] = half_to_f32(q.uv1[1]);
                    uv[0] = map.uv_set == 1 ? uv1[0] : uv0[0];
                    uv[1] = map.uv_set == 1 ? uv1[1] : uv0[1];
                    for (u32 c = 0; c < 4; ++c) col[c] = (f32)q.color[c] / 255.0f;
                    nrm = oct_decode(q.normal);
                    if (q.tangent[0] || q.tangent[1]) { tan = oct_decode(q.tangent); tw = q.handedness < 0 ? -1.0f : 1.0f; }
                    // Skinned (3D slice 4): the four joints' matrices blended by the weights,
                    // before the instance's, as the GPU's vertex stage does.
                    if (skinned) {
                        const SkinVertex3& sv = w.qskin[mesh.first_vertex + is[i + j]];
                        affine3 b{mat3{vec3{}, vec3{}, vec3{}}, vec3{}};
                        for (u32 k4 = 0; k4 < 4; ++k4) {
                            if (!sv.weights[k4] || g.palette + sv.joints[k4] >= w.palette.len) continue;
                            f32 wt = (f32)sv.weights[k4] / 255.0f;
                            const affine3& jm = w.palette[g.palette + sv.joints[k4]];
                            b.m.x = b.m.x + jm.m.x * wt; b.m.y = b.m.y + jm.m.y * wt; b.m.z = b.m.z + jm.m.z * wt; b.t = b.t + jm.t * wt;
                        }
                        point3 sp = transform_point(b, point3{pos[0], pos[1], pos[2]});
                        pos[0] = sp.x; pos[1] = sp.y; pos[2] = sp.z;
                        nrm = normalize(b.m * nrm);
                        if (tw != 0.0f) tan = normalize(b.m * tan);
                    }
                } else {
                    const Vertex3& src = w.vertices[mesh.first_vertex + is[i + j]];
                    pos[0] = src.position[0]; pos[1] = src.position[1]; pos[2] = src.position[2];
                    uv[0] = src.uv[0]; uv[1] = src.uv[1];
                    for (u32 c = 0; c < 4; ++c) col[c] = src.color[c];
                    nrm = vec3{src.normal[0], src.normal[1], src.normal[2]};
                    if (g.flags & kR3Billboard) { // its quad moved by its pivot, its uv into its rect, its tint (mesh3.slang's billboard)
                        const GpuBillboard3& bb = w.instances.items[s.order[k]].billboard;
                        pos[0] -= bb.pivot[0] - 0.5f;
                        pos[1] -= bb.pivot[1] - 0.5f;
                        uv[0] = bb.uv[0] + (pos[0] + bb.pivot[0]) * bb.uv[2];
                        uv[1] = bb.uv[1] + (0.5f - (pos[1] + bb.pivot[1] - 0.5f)) * bb.uv[3];
                        for (u32 c = 0; c < 4; ++c) col[c] *= bb.tint[c];
                    }
                    uv0[0] = uv1[0] = uv[0]; uv0[1] = uv1[1] = uv[1];
                }
                vec4 c = mvp * vec4{pos[0], pos[1], pos[2], 1.0f};
                v[j].c[0] = c.x; v[j].c[1] = c.y; v[j].c[2] = c.z; v[j].c[3] = c.w;
                v[j].a[0] = ta * uv[0] + tb * uv[1] + tc;
                v[j].a[1] = td * uv[0] + te * uv[1] + tf;
                v[j].a[2] = col[0] * mat.base_color.r;
                v[j].a[3] = col[1] * mat.base_color.g;
                v[j].a[4] = col[2] * mat.base_color.b;
                v[j].a[5] = col[3] * mat.base_color.a;
                point3 wp = transform_point(x, point3{pos[0], pos[1], pos[2]});
                vec3 wn = nc[0] * nrm.x + nc[1] * nrm.y + nc[2] * nrm.z;
                vec3 wt = x.m * tan;
                f32* a = v[j].a + 6;
                a[0] = uv0[0]; a[1] = uv0[1]; a[2] = uv1[0]; a[3] = uv1[1];
                a[4] = wp.x; a[5] = wp.y; a[6] = wp.z;
                a[7] = wn.x; a[8] = wn.y; a[9] = wn.z;
                a[10] = wt.x; a[11] = wt.y; a[12] = wt.z; a[13] = tw * mirror;
            }
            setup_tri(s, v, cm, row, k);
        }
        if (grp.no_decals) for (u32 i = first_lit; i < s.lit.len; ++i) s.lit[i].no_decals = true;
    }
    if (s.opaque_rows >= s.order.len) s.opaque_tris = s.tris.len;
}

// ---- shading ---------------------------------------------------------------------------------

// A varying at the pixel: its value, and its change a pixel across and down.
struct Vary { f32 w, dwx, dwy; f32 b[3], bx[3], by[3]; };

inline f32 at_px(const Vary& p, const f32 a[3][kLit], u32 k) {
    return (p.b[0] * a[0][k] + p.b[1] * a[1][k] + p.b[2] * a[2][k]) * p.w;
}
inline void grad(const Vary& p, const f32 a[3][kLit], u32 k, f32 value, f32* dx, f32* dy) {
    *dx = ((p.bx[0] * a[0][k] + p.bx[1] * a[1][k] + p.bx[2] * a[2][k]) - value * p.dwx) * p.w;
    *dy = ((p.by[0] * a[0][k] + p.by[1] * a[1][k] + p.by[2] * a[2][k]) - value * p.dwy) * p.w;
}

// A lit map's texel at the pixel: its uv set, its transform, its level. White without a texture.
void map_texel(const Cpu3Mat& m, u32 i, const Vary& p, const f32 a[3][kLit], f32 out[4]) {
    if (!m.tex[i]) { out[0] = out[1] = out[2] = out[3] = 1.0f; return; }
    u32 k = m.uv_set[i] ? 2 : 0;
    f32 u = at_px(p, a, k), v = at_px(p, a, k + 1), dux, duy, dvx, dvy;
    grad(p, a, k, u, &dux, &duy);
    grad(p, a, k + 1, v, &dvx, &dvy);
    const f32* r = m.row[i];
    f32 tu = r[0] * u + r[1] * v + r[2], tv = r[3] * u + r[4] * v + r[5];
    f32 tux = r[0] * dux + r[1] * dvx, tvx = r[3] * dux + r[4] * dvx;
    f32 tuy = r[0] * duy + r[1] * dvy, tvy = r[3] * duy + r[4] * dvy;
    cpu3_sample(*m.tex[i], m.smp[i], cpu_luts(), tu, tv, tux, tvx, tuy, tvy, out);
}

vec3 fresnel(vec3 f0, f32 vh) {
    f32 k = 1.0f - vh, k2 = k * k, k5 = k2 * k2 * k;
    return f0 + (vec3{1, 1, 1} - f0) * k5;
}

// glTF's BRDF for one light from `l`, times the cosine (mesh3.slang's).
vec3 brdf(vec3 n, vec3 v, vec3 l, vec3 c_diff, vec3 f0, f32 a) {
    f32 nl = clampf(dot(n, l), 0.0f, 1.0f);
    if (nl <= 0.0f) return vec3{0, 0, 0};
    vec3 h = normalize(v + l);
    f32 nv = maxf(dot(n, v), 1e-4f), nh = clampf(dot(n, h), 0.0f, 1.0f), vh = clampf(dot(v, h), 0.0f, 1.0f);
    f32 a2 = a * a;
    f32 dd = nh * nh * (a2 - 1.0f) + 1.0f;
    f32 d = a2 / (KV_PI * dd * dd);
    f32 vis = 0.5f / maxf(nl * sqrt(nv * nv * (1.0f - a2) + a2) + nv * sqrt(nl * nl * (1.0f - a2) + a2), 1e-6f);
    vec3 f = fresnel(f0, vh);
    vec3 diffuse = (vec3{1, 1, 1} - f) * c_diff * (1.0f / KV_PI);
    return (diffuse + f * (d * vis)) * nl;
}

vec3 env_specular(vec3 f0, f32 roughness, f32 nv) {
    f32 r0 = roughness * -1.0f + 1.0f, r1 = roughness * -0.0275f + 0.0425f, r2 = roughness * -0.572f + 1.04f, r3 = roughness * 0.022f + -0.04f;
    f32 a004 = minf(r0 * r0, exp2(-9.28f * nv)) * r0 + r1;
    f32 ax = -1.04f * a004 + r2, ay = 1.04f * a004 + r3;
    return f0 * ax + vec3{ay, ay, ay};
}

vec3 fogged(const Cpu3& s, vec3 c, point3 world) {
    const Environment3& e = s.v->env;
    if (e.fog == Fog3::None) return c;
    vec3 to = as_vec(world) - s.camera;
    f32 d = s.ortho ? fabs(dot(to, s.forward)) : length(to);
    f32 f = e.fog == Fog3::Linear ? clampf((d - e.fog_start) / ((e.fog_end > e.fog_start ? e.fog_end : e.fog_start + 1e-3f) - e.fog_start), 0.0f, 1.0f)
          : e.fog == Fog3::Exp    ? 1.0f - exp(-d * e.fog_density)
                                  : 1.0f - exp(-(d * e.fog_density) * (d * e.fog_density));
    vec3 fc{e.fog_color.r, e.fog_color.g, e.fog_color.b};
    return c + (fc - c) * f;
}

// The debug views' colors for counts and levels (mesh3.slang's debug_heat).
constexpr f32 k_debug_heat[7][3] = {{0.01f, 0.01f, 0.04f}, {0.0f, 0.08f, 0.8f}, {0.0f, 0.5f, 0.06f}, {0.8f, 0.65f, 0.0f},
                                    {0.8f, 0.04f, 0.0f}, {0.6f, 0.0f, 0.65f}, {0.8f, 0.8f, 0.8f}};

void debug_out(f32 out[4], f32 r, f32 g, f32 b) { out[0] = r; out[1] = g; out[2] = b; out[3] = 1.0f; }
void debug_heat(f32 out[4], u32 k) { k = k < 6 ? k : 6; debug_out(out, k_debug_heat[k][0], k_debug_heat[k][1], k_debug_heat[k][2]); }
// A value in [0, 1] as the light that shows it as itself (mesh3.slang's debug_show).
f32 debug_show(f32 x) { return pow(clampf(x, 0.0f, 1.0f), 2.2f); }

// The triangle's color at pixel (x, y)'s centre (mesh3.slang's shade).
void shade(const Renderer*, const Cpu3& s, u32 index, i32 x, i32 y, f32 out[4]) {
    const Cpu3Tri& t = s.tris[index];
    const Cpu3Lit& l = s.lit[index];
    const Cpu3Mat& m = s.mats[l.material];
    const CpuLuts& lut = cpu_luts();
    Vary p;
    cpu3_bary(t, x, y, p.b, p.bx, p.by);
    f32 iw = p.b[0] * t.iw[0] + p.b[1] * t.iw[1] + p.b[2] * t.iw[2];
    p.w = 1.0f / iw;
    p.dwx = p.bx[0] * t.iw[0] + p.bx[1] * t.iw[1] + p.bx[2] * t.iw[2];
    p.dwy = p.by[0] * t.iw[0] + p.by[1] * t.iw[1] + p.by[2] * t.iw[2];
    f32 v[6];
    for (u32 k = 0; k < 6; ++k) v[k] = (p.b[0] * t.a[0][k] + p.b[1] * t.a[1][k] + p.b[2] * t.a[2][k]) * p.w;
    f32 c[4] = {v[2], v[3], v[4], v[5]};
    if (t.tex) {
        f32 smp[4];
        const Cpu3Sampler& ms = t.sampler;
        if (!ms.mips) {
            cpu3_sample0(t.tex->base, ms.min, ms.wrap_s, ms.wrap_t, lut, v[0], v[1], smp);
        } else {
            f32 dux = ((p.bx[0] * t.a[0][0] + p.bx[1] * t.a[1][0] + p.bx[2] * t.a[2][0]) - v[0] * p.dwx) * p.w;
            f32 duy = ((p.by[0] * t.a[0][0] + p.by[1] * t.a[1][0] + p.by[2] * t.a[2][0]) - v[0] * p.dwy) * p.w;
            f32 dvx = ((p.bx[0] * t.a[0][1] + p.bx[1] * t.a[1][1] + p.bx[2] * t.a[2][1]) - v[1] * p.dwx) * p.w;
            f32 dvy = ((p.by[0] * t.a[0][1] + p.by[1] * t.a[1][1] + p.by[2] * t.a[2][1]) - v[1] * p.dwy) * p.w;
            cpu3_sample(*t.tex, ms, lut, v[0], v[1], dux, dvx, duy, dvy, smp);
        }
        for (u32 k = 0; k < 4; ++k) c[k] *= smp[k];
    }
    const Environment3& e = s.v->env;
    const Material3Desc& d = *m.d;
    const f32 alpha = d.alpha_mode == AlphaMode3::Blend ? c[3] : 1.0f; // a blended surface's coverage (3D slice 5)
    point3 world{at_px(p, l.a, 4), at_px(p, l.a, 5), at_px(p, l.a, 6)};
    const Debug3View debug = (Debug3View)s.block.debug;
    if (debug == Debug3View::MipLevel) { // the base map's level, as the sampler finds it, lit or not
        if (!t.tex) { debug_out(out, 0.2f, 0.2f, 0.2f); return; }
        f32 dux = ((p.bx[0] * t.a[0][0] + p.bx[1] * t.a[1][0] + p.bx[2] * t.a[2][0]) - v[0] * p.dwx) * p.w;
        f32 duy = ((p.by[0] * t.a[0][0] + p.by[1] * t.a[1][0] + p.by[2] * t.a[2][0]) - v[0] * p.dwy) * p.w;
        f32 dvx = ((p.bx[0] * t.a[0][1] + p.bx[1] * t.a[1][1] + p.bx[2] * t.a[2][1]) - v[1] * p.dwx) * p.w;
        f32 dvy = ((p.by[0] * t.a[0][1] + p.by[1] * t.a[1][1] + p.by[2] * t.a[2][1]) - v[1] * p.dwy) * p.w;
        f32 tw = (f32)t.tex->base.width, th = (f32)t.tex->base.height;
        f32 xx = dux * tw, xy = dvx * th, yx = duy * tw, yy = dvy * th;
        f32 lod = 0.5f * log2(maxf(maxf(xx * xx + xy * xy, yx * yx + yy * yy), 1e-20f));
        f32 k = clampf(round(lod) + 1.0f, 0.0f, 6.0f);
        debug_heat(out, (u32)k);
        return;
    }
    if (debug != Debug3View::None && d.unlit) {
        if (debug == Debug3View::BaseColor || debug == Debug3View::Emissive) debug_out(out, c[0], c[1], c[2]);
        else debug_out(out, 0.2f, 0.2f, 0.2f);
        return;
    }
    if (debug == Debug3View::BaseColor) { debug_out(out, c[0], c[1], c[2]); return; }
    if (d.unlit) {
        if (e.fog == Fog3::None) { out[0] = c[0]; out[1] = c[1]; out[2] = c[2]; out[3] = alpha; return; }
        vec3 f = fogged(s, vec3{c[0], c[1], c[2]}, world);
        out[0] = f.x; out[1] = f.y; out[2] = f.z; out[3] = alpha;
        return;
    }
    // The normal, bent by the normal map through the tangent or the screen's frame.
    vec3 n = normalize(vec3{at_px(p, l.a, 7), at_px(p, l.a, 8), at_px(p, l.a, 9)});
    f32 side = l.back ? -1.0f : 1.0f;
    if (m.tex[2]) {
        f32 tn4[4];
        map_texel(m, 2, p, l.a, tn4);
        vec3 tn{(tn4[0] * 2.0f - 1.0f) * d.normal_scale, (tn4[1] * 2.0f - 1.0f) * d.normal_scale, tn4[2] * 2.0f - 1.0f};
        vec3 tt, bb;
        f32 hand = at_px(p, l.a, 13);
        if (hand != 0.0f) {
            vec3 tv{at_px(p, l.a, 10), at_px(p, l.a, 11), at_px(p, l.a, 12)};
            tt = normalize(tv - n * dot(n, tv));
            bb = cross(n, tt) * (hand < 0.0f ? -1.0f : 1.0f);
        } else {
            u32 k = m.uv_set[2] ? 2 : 0;
            f32 u = at_px(p, l.a, k), vv = at_px(p, l.a, k + 1), dux, duy, dvx, dvy;
            grad(p, l.a, k, u, &dux, &duy);
            grad(p, l.a, k + 1, vv, &dvx, &dvy);
            const f32* r = m.row[2];
            f32 tux = r[0] * dux + r[1] * dvx, tvx = r[3] * dux + r[4] * dvx, tuy = r[0] * duy + r[1] * dvy, tvy = r[3] * duy + r[4] * dvy;
            vec3 dpx, dpy;
            grad(p, l.a, 4, world.x, &dpx.x, &dpy.x);
            grad(p, l.a, 5, world.y, &dpx.y, &dpy.y);
            grad(p, l.a, 6, world.z, &dpx.z, &dpy.z);
            f32 det = tux * tvy - tuy * tvx;
            vec3 tv = (dpx * tvy - dpy * tvx) * (1.0f / (fabs(det) > 1e-12f ? det : 1e-12f));
            tt = normalize(tv - n * dot(n, tv));
            bb = cross(n, tt);
        }
        n = normalize(tt * tn.x + bb * tn.y + n * tn.z);
    }
    n = n * side;
    vec3 view_dir = s.ortho ? -s.forward : normalize(s.camera - as_vec(world));
    f32 mr[4], ao[4], em[4];
    map_texel(m, 1, p, l.a, mr);
    f32 roughness = clampf(d.roughness * mr[1], 0.03f, 1.0f), metallic = clampf(d.metallic * mr[2], 0.0f, 1.0f);
    if (debug != Debug3View::None) {
        if (debug == Debug3View::Normals) { debug_out(out, debug_show(n.x * 0.5f + 0.5f), debug_show(n.y * 0.5f + 0.5f), debug_show(n.z * 0.5f + 0.5f)); return; }
        if (debug == Debug3View::Roughness) { f32 g = debug_show(roughness); debug_out(out, g, g, g); return; }
        if (debug == Debug3View::Metallic) { f32 g = debug_show(metallic); debug_out(out, g, g, g); return; }
        if (debug == Debug3View::Occlusion) {
            f32 o[4];
            map_texel(m, 3, p, l.a, o);
            f32 g = debug_show(1.0f + d.occlusion_strength * (o[0] - 1.0f));
            debug_out(out, g, g, g);
            return;
        }
        if (debug == Debug3View::Emissive) {
            f32 o[4];
            map_texel(m, 4, p, l.a, o);
            debug_out(out, d.emissive[0] * d.emissive_strength * o[0], d.emissive[1] * d.emissive_strength * o[1], d.emissive[2] * d.emissive_strength * o[2]);
            return;
        }
        u32 count = 0;
        const u32* ch = &s.inst_lights[l.slot * kR3LightsEach];
        for (u32 k = 0; k < kR3LightsEach && s.lights.len && ch[k] != kR3Culled; ++k) ++count;
        debug_heat(out, count);
        return;
    }
    f32 a = roughness * roughness;
    vec3 base{c[0], c[1], c[2]};
    vec3 c_diff = base * (1.0f - metallic);
    vec3 f0 = vec3{0.04f, 0.04f, 0.04f} + (base - vec3{0.04f, 0.04f, 0.04f}) * metallic;
    vec3 light{0, 0, 0};
    const GpuView3& b = s.block;
    for (u32 k = 0; k < b.suns; ++k)
        light += brdf(n, view_dir, vec3{b.sun_dir[k][0], b.sun_dir[k][1], b.sun_dir[k][2]}, c_diff, f0, a) *
                 vec3{b.sun_color[k][0], b.sun_color[k][1], b.sun_color[k][2]};
    const u32* chosen = &s.inst_lights[l.slot * kR3LightsEach];
    for (u32 k = 0; k < kR3LightsEach && s.lights.len; ++k) {
        u32 idx = chosen[k];
        if (idx == kR3Culled) break;
        const GpuLight3& pl = s.lights[idx];
        vec3 to{pl.position[0] - world.x, pl.position[1] - world.y, pl.position[2] - world.z};
        f32 d2 = maxf(dot(to, to), 1e-8f);
        f32 fall = 1.0f / maxf(d2, 1e-4f);
        if (pl.position[3] > 0.0f) {
            f32 q = d2 / (pl.position[3] * pl.position[3]);
            f32 win = clampf(1.0f - q * q, 0.0f, 1.0f);
            if (win <= 0.0f) continue; // at or past its range: it adds nothing
            fall *= win * win;
        }
        light += brdf(n, view_dir, to * (1.0f / sqrt(d2)), c_diff, f0, a) * vec3{pl.color[0], pl.color[1], pl.color[2]} * fall;
    }
    vec3 amb{b.ambient[0], b.ambient[1], b.ambient[2]};
    if (b.ambient_up[3] > 0.5f) {
        f32 h = dot(n, vec3{b.ambient_up[0], b.ambient_up[1], b.ambient_up[2]}) * 0.5f + 0.5f;
        vec3 g{b.ambient_ground[0], b.ambient_ground[1], b.ambient_ground[2]};
        amb = g + (amb - g) * h;
    }
    map_texel(m, 3, p, l.a, ao);
    f32 occlusion = 1.0f + d.occlusion_strength * (ao[0] - 1.0f);
    light += amb * (c_diff + env_specular(f0, roughness, maxf(dot(n, view_dir), 1e-4f))) * occlusion;
    map_texel(m, 4, p, l.a, em);
    light += vec3{d.emissive[0] * d.emissive_strength * em[0], d.emissive[1] * d.emissive_strength * em[1], d.emissive[2] * d.emissive_strength * em[2]};
    vec3 f = fogged(s, light, world);
    out[0] = f.x; out[1] = f.y; out[2] = f.z; out[3] = alpha;
}

// What is behind the world at pixel (x, y): the sky, or the clear (or nothing); over the view
// before, what it drew there.
void background(const Renderer*, const Cpu3& s, i32 x, i32 y, f32 out[4]) {
    const View3& v = *s.v;
    const Environment3& e = v.env;
    if (v.over_previous) {
        const f32* was = (const f32*)s.color.data + ((usize)y * s.ww + (usize)x) * 4;
        for (u32 k = 0; k < 4; ++k) out[k] = was[k];
        return;
    }
    if (e.sky == Sky3::None) {
        if (v.clear) { out[0] = v.clear_color.r; out[1] = v.clear_color.g; out[2] = v.clear_color.b; out[3] = v.clear_color.a; }
        else out[0] = out[1] = out[2] = out[3] = 0.0f;
        return;
    }
    f32 cx = ((f32)x + 0.5f - (f32)s.rect.x0) / (f32)(s.rect.x1 - s.rect.x0) * 2.0f - 1.0f;
    f32 cy = ((f32)y + 0.5f - (f32)s.rect.y0) / (f32)(s.rect.y1 - s.rect.y0) * 2.0f - 1.0f;
    vec4 a = s.inv_view_proj * vec4{cx, cy, 0.5f, 1.0f}, b = s.inv_view_proj * vec4{cx, cy, 1.0f, 1.0f};
    vec3 d = normalize(vec3{a.x / a.w - b.x / b.w, a.y / a.w - b.y / b.w, a.z / a.w - b.z / b.w});
    vec3 c;
    if (e.sky == Sky3::Cubemap) {
        vec3 q{fabs(d.x), fabs(d.y), fabs(d.z)};
        u32 face;
        f32 sc, tc, ma;
        if (q.x >= q.y && q.x >= q.z) { face = d.x > 0.0f ? 0 : 1; ma = q.x; sc = d.x > 0.0f ? -d.z : d.z; tc = -d.y; }
        else if (q.y >= q.z)          { face = d.y > 0.0f ? 2 : 3; ma = q.y; sc = d.x; tc = d.y > 0.0f ? d.z : -d.z; }
        else                          { face = d.z > 0.0f ? 4 : 5; ma = q.z; sc = d.z > 0.0f ? d.x : -d.x; tc = -d.y; }
        const Cpu3Texture* t = s.sky_faces[face];
        c = vec3{0, 0, 0};
        if (t) {
            f32 px[4];
            cpu3_sample0(t->base, s.fast ? 0 : 1, 1, 1, cpu_luts(), sc / ma * 0.5f + 0.5f, tc / ma * 0.5f + 0.5f, px);
            c = vec3{px[0], px[1], px[2]};
        }
    } else {
        vec3 hz{e.sky_horizon.r, e.sky_horizon.g, e.sky_horizon.b};
        f32 sh = e.sky_sharpness > 0.0f ? e.sky_sharpness : 1.0f;
        if (d.y >= 0.0f) c = hz + (vec3{e.sky_zenith.r, e.sky_zenith.g, e.sky_zenith.b} - hz) * pow(d.y, sh);
        else c = hz + (vec3{e.sky_ground.r, e.sky_ground.g, e.sky_ground.b} - hz) * pow(clampf(-d.y * 4.0f, 0.0f, 1.0f), sh);
    }
    if (e.sky_fog) {
        f32 k = 1.0f - clampf(fabs(d.y) * 3.0f, 0.0f, 1.0f);
        vec3 fc{e.fog_color.r, e.fog_color.g, e.fog_color.b};
        c = c + (fc - c) * (k * k);
    }
    out[0] = c.x; out[1] = c.y; out[2] = c.z; out[3] = 1.0f;
}

// A tile's pixels from its visibility: each distinct triangle shaded once, at the pixel's
// centre; the samples averaged with what is behind them; the depth the samples' nearest.
void shade_tile(const Renderer* r, const Cpu3& s, u32 tx, u32 ty, u32 tw, u32 th) {
    const u32 n = s.samples;
    f32* color = (f32*)s.color.data;
    f32* depth = (f32*)s.depth.data;
    const f32* vd = (const f32*)s.vis_depth.data;
    const u32* vt = (const u32*)s.vis_tri.data;
    for (u32 y = ty; y < ty + th; ++y)
        for (u32 x = tx; x < tx + tw; ++x) {
            usize px = (usize)y * s.ww + x, at = px * n;
            f32* out = color + px * 4;
            if (n == 1) {
                if (vt[at] == kCpu3NoTri) background(r, s, (i32)x, (i32)y, out);
                else shade(r, s, vt[at], (i32)x, (i32)y, out);
                depth[px] = vd[at];
                continue;
            }
            u32 seen[kCpu3MaxSamples];
            f32 col[kCpu3MaxSamples][4];
            u32 kinds = 0;
            f32 sum[4] = {0, 0, 0, 0}, bg[4];
            bool have_bg = false;
            f32 nearest = 0.0f;
            for (u32 k = 0; k < n; ++k) {
                u32 tri = vt[at + k];
                nearest = vd[at + k] > nearest ? vd[at + k] : nearest;
                const f32* c;
                if (tri == kCpu3NoTri) {
                    if (!have_bg) { background(r, s, (i32)x, (i32)y, bg); have_bg = true; }
                    c = bg;
                } else {
                    u32 j = 0;
                    while (j < kinds && seen[j] != tri) ++j;
                    if (j == kinds) { seen[j] = tri; shade(r, s, tri, (i32)x, (i32)y, col[j]); ++kinds; }
                    c = col[j];
                }
                for (u32 q = 0; q < 4; ++q) sum[q] += c[q];
            }
            for (u32 q = 0; q < 4; ++q) out[q] = sum[q] * (1.0f / (f32)n);
            depth[px] = nearest;
        }
}

// How much of a soft particle's triangle shows at pixel (x, y)'s centre (mesh3.slang's
// soft_fade): none where it meets the opaque behind it, all from its soft distance in front of
// that, along the view's forward axis; the opaque's depth the pixel's (its samples' nearest, as a
// GPU's resolve has it). 1 where nothing opaque is behind it.
f32 soft_fade(const Cpu3& s, u32 index, i32 x, i32 y) {
    const Cpu3Lit& l = s.lit[index];
    f32 depth = ((const f32*)s.depth.data)[(usize)y * s.ww + (usize)x];
    if (depth <= 0.0f) return 1.0f; // reverse-Z: the far plane, nothing drawn there
    const Cpu3Tri& t = s.tris[index];
    f32 b[3], bx[3], by[3];
    cpu3_bary(t, x, y, b, bx, by);
    f32 w = 1.0f / (b[0] * t.iw[0] + b[1] * t.iw[1] + b[2] * t.iw[2]);
    vec3 world{(b[0] * l.a[0][4] + b[1] * l.a[1][4] + b[2] * l.a[2][4]) * w, (b[0] * l.a[0][5] + b[1] * l.a[1][5] + b[2] * l.a[2][5]) * w,
               (b[0] * l.a[0][6] + b[1] * l.a[1][6] + b[2] * l.a[2][6]) * w};
    vec4 c = s.view_proj * vec4{world.x, world.y, world.z, 1.0f};
    vec4 behind = s.inv_view_proj * vec4{c.x / c.w, c.y / c.w, depth, 1.0f};
    vec3 at{behind.x / behind.w, behind.y / behind.w, behind.z / behind.w};
    return clampf(dot(at - world, s.forward) / l.soft, 0.0f, 1.0f);
}

// The blended triangles over a tile (3D slice 5), in the sorted order, blended a sample at a
// time as a GPU's do: a pixel's samples start as the opaque's resolved color there when a
// blended triangle first covers it; each triangle covers the samples the visibility's edges and
// depths give it (cpu3_coverage), is shaded once at the pixel's centre, and is blended
// premultiplied into each of them; then the touched pixels' samples are averaged back. So a mesh's
// triangles that meet inside a pixel blend each sample once, and layers blend once each. What
// differs from a GPU is only the opaque under a pixel, taken resolved.
void blend_tile(const Renderer* r, const Cpu3& s, const Cpu3Frame& frame, const u32* items, u32 count, u32 tx, u32 ty, u32 tw, u32 th) {
    f32* color = (f32*)s.color.data;
    const u32 ns = frame.samples;
    MemScope scope;
    f32* samples = arena_push_n<f32>(*scope.arena, (usize)tw * th * ns * 4);
    u8* touched = arena_push_n<u8>(*scope.arena, (usize)tw * th);
    if (!samples || !touched) { scratch_refused("a tile's blending"); return; } // the opaque alone there
    memset(touched, 0, (usize)tw * th);
    for (u32 n = 0; n < count; ++n) {
        u32 index = items[n];
        const Cpu3Tri& t = s.tris[index];
        i32 x0 = t.x0 > (i32)tx ? t.x0 : (i32)tx, x1 = t.x1 < (i32)(tx + tw) ? t.x1 : (i32)(tx + tw);
        i32 y0 = t.y0 > (i32)ty ? t.y0 : (i32)ty, y1 = t.y1 < (i32)(ty + th) ? t.y1 : (i32)(ty + th);
        for (i32 y = y0; y < y1; ++y)
            for (i32 x = x0; x < x1; ++x) {
                u32 covered = cpu3_coverage(frame, t, x, y);
                if (!covered) continue;
                usize local = (usize)(y - (i32)ty) * tw + (usize)(x - (i32)tx);
                f32* sm = samples + local * ns * 4;
                if (!touched[local]) {
                    const f32* src = color + ((usize)y * s.ww + (usize)x) * 4;
                    for (u32 k = 0; k < ns; ++k) memcpy(sm + k * 4, src, 16);
                    touched[local] = 1;
                }
                f32 c[4];
                shade(r, s, index, x, y, c);
                f32 a = clampf(c[3], 0.0f, 1.0f);
                if (s.lit[index].soft > 0.0f) a *= soft_fade(s, index, x, y);
                // Additive: its light added, nothing of what is behind taken away.
                const bool add = s.mats[s.lit[index].material].d->additive;
                for (u32 k = 0; k < ns; ++k) {
                    if (!(covered & (1u << k))) continue;
                    f32* d = sm + k * 4;
                    if (add) { for (u32 q = 0; q < 3; ++q) d[q] = c[q] * a + d[q]; continue; }
                    for (u32 q = 0; q < 3; ++q) d[q] = c[q] * a + d[q] * (1.0f - a);
                    d[3] = a + d[3] * (1.0f - a);
                }
            }
    }
    const f32 per = 1.0f / (f32)ns;
    for (u32 y = 0; y < th; ++y)
        for (u32 x = 0; x < tw; ++x) {
            usize local = (usize)y * tw + x;
            if (!touched[local]) continue;
            const f32* sm = samples + local * ns * 4;
            f32* dst = color + ((usize)(ty + y) * s.ww + (tx + x)) * 4;
            for (u32 q = 0; q < 4; ++q) {
                f32 sum = 0.0f;
                for (u32 k = 0; k < ns; ++k) sum += sm[k * 4 + q];
                dst[q] = sum * per;
            }
        }
}

// The view's fog over a surface at `p` (mesh3.slang's fog_amount).
f32 fog_amount(const Cpu3& s, vec3 p) {
    const GpuView3& b = s.block;
    u32 mode = (u32)b.fog[3];
    if (mode == 0) return 0.0f;
    vec3 to = p - s.camera;
    f32 d = s.ortho ? fabs(dot(to, s.forward)) : length(to);
    return mode == 1 ? clampf((d - b.fog[0]) / (b.fog[1] - b.fog[0]), 0.0f, 1.0f)
         : mode == 2 ? 1.0f - exp(-d * b.fog[2])
                     : 1.0f - exp(-(d * b.fog[2]) * (d * b.fog[2]));
}

// Each decal's pixels in the view (3D slice 5): its box's corners projected, the whole view
// where one is behind the camera; and its material made, for the tiles to read.
void decal_rects(const Renderer* r, Cpu3& s) {
    const RenderWorld3& w = s.world;
    s.decal_rects.clear();
    s.decal_rects.resize_fill(w.decals.len * 4, 0);
    const f32 vw = (f32)(s.rect.x1 - s.rect.x0), vh = (f32)(s.rect.y1 - s.rect.y0);
    for (u32 i = 0; i < w.decals.len; ++i) {
        const GpuDecal3& d = w.decals[i];
        if (!(d.view_mask & s.v->view_mask)) continue;
        material3(r, s, d.material, s.fast);
        f32 lo[2] = {1e30f, 1e30f}, hi[2] = {-1e30f, -1e30f};
        bool whole = false;
        for (u32 c = 0; c < 8 && !whole; ++c) {
            vec3 l{(c & 1) ? 0.5f : -0.5f, (c & 2) ? 0.5f : -0.5f, (c & 4) ? 0.5f : -0.5f};
            const f32* m = d.to_world;
            vec4 p{m[0] * l.x + m[1] * l.y + m[2] * l.z + m[3], m[4] * l.x + m[5] * l.y + m[6] * l.z + m[7], m[8] * l.x + m[9] * l.y + m[10] * l.z + m[11], 1.0f};
            vec4 cp = s.view_proj * p;
            if (cp.w <= 1e-6f) { whole = true; break; }
            f32 sx = (f32)s.rect.x0 + (cp.x / cp.w * 0.5f + 0.5f) * vw, sy = (f32)s.rect.y0 + (cp.y / cp.w * 0.5f + 0.5f) * vh;
            lo[0] = minf(lo[0], sx); lo[1] = minf(lo[1], sy);
            hi[0] = maxf(hi[0], sx); hi[1] = maxf(hi[1], sy);
        }
        i32* o = &s.decal_rects[i * 4];
        o[0] = whole ? (i32)s.rect.x0 : (i32)kv::floor(lo[0]) - 1;
        o[1] = whole ? (i32)s.rect.y0 : (i32)kv::floor(lo[1]) - 1;
        o[2] = whole ? (i32)s.rect.x1 : (i32)kv::floor(hi[0]) + 2;
        o[3] = whole ? (i32)s.rect.y1 : (i32)kv::floor(hi[1]) + 2;
        o[0] = o[0] > (i32)s.rect.x0 ? o[0] : (i32)s.rect.x0;
        o[1] = o[1] > (i32)s.rect.y0 ? o[1] : (i32)s.rect.y0;
        o[2] = o[2] < (i32)s.rect.x1 ? o[2] : (i32)s.rect.x1;
        o[3] = o[3] < (i32)s.rect.y1 ? o[3] : (i32)s.rect.y1;
    }
}

// The decals over a tile's opaque (3D slice 5), as mesh3.slang's fs_decal and its two blends:
// the multiplied first, then the alpha ones, in the world's order. A pixel's surface is made from
// its depth (the samples' nearest, as a GPU's resolve); its normal is the face of the triangle at
// that sample (a GPU's change across the pixel, without the quad's seams). Under samples, the
// decal reaches the share of them whose surface takes decals.
void decal_tile(const Renderer*, const Cpu3& s, u32 tx, u32 ty, u32 tw, u32 th) {
    const RenderWorld3& w = s.world;
    const GpuView3& b = s.block;
    const u32 ns = s.samples;
    f32* color = (f32*)s.color.data;
    const f32* depth = (const f32*)s.depth.data;
    const f32* vd = (const f32*)s.vis_depth.data;
    const u32* vt = (const u32*)s.vis_tri.data;
    const CpuLuts& lut = cpu_luts();
    const f32 vw = (f32)(s.rect.x1 - s.rect.x0), vh = (f32)(s.rect.y1 - s.rect.y0);
    for (u32 i = 0; i < w.decals.len; ++i) {
        const GpuDecal3& d = w.decals[i];
        const i32* rc = &s.decal_rects[i * 4];
        i32 x0 = rc[0] > (i32)tx ? rc[0] : (i32)tx, x1 = rc[2] < (i32)(tx + tw) ? rc[2] : (i32)(tx + tw);
        i32 y0 = rc[1] > (i32)ty ? rc[1] : (i32)ty, y1 = rc[3] < (i32)(ty + th) ? rc[3] : (i32)(ty + th);
        if (x0 >= x1 || y0 >= y1) continue;
        const Cpu3Mat& m = s.mats[d.material < s.mats.len ? d.material : 0];
        const f32* tl = d.to_local;
        vec3 up = normalize(vec3{d.to_world[1], d.to_world[5], d.to_world[9]});
        const bool multiply = d.flags & 1u, lit = d.flags & 2u, round = d.flags & 4u, height = d.flags & 8u;
        for (i32 y = y0; y < y1; ++y)
            for (i32 x = x0; x < x1; ++x) {
                usize px = (usize)y * s.ww + (usize)x;
                f32 z = depth[px];
                if (z <= 0.0f) continue; // reverse-Z: nothing drawn there
                vec4 h = s.inv_view_proj * vec4{((f32)x + 0.5f - (f32)s.rect.x0) / vw * 2.0f - 1.0f, ((f32)y + 0.5f - (f32)s.rect.y0) / vh * 2.0f - 1.0f, z, 1.0f};
                vec3 p{h.x / h.w, h.y / h.w, h.z / h.w};
                vec3 local{tl[0] * p.x + tl[1] * p.y + tl[2] * p.z + tl[3], tl[4] * p.x + tl[5] * p.y + tl[6] * p.z + tl[7],
                           tl[8] * p.x + tl[9] * p.y + tl[10] * p.z + tl[11]};
                if (fabs(local.x) > 0.5f || fabs(local.y) > 0.5f || fabs(local.z) > 0.5f) continue;
                // The samples that take it, and the nearest one's triangle.
                u32 takes = 0, tri = kCpu3NoTri;
                f32 near = -1.0f;
                for (u32 k = 0; k < ns; ++k) {
                    u32 t = vt[px * ns + k];
                    if (t == kCpu3NoTri || !s.lit[t].no_decals) ++takes;
                    if (vd[px * ns + k] > near) { near = vd[px * ns + k]; tri = t; }
                }
                if (!takes) continue;
                vec3 n = -s.forward;
                if (tri != kCpu3NoTri) {
                    const Cpu3Tri& t = s.tris[tri];
                    const Cpu3Lit& l = s.lit[tri];
                    vec3 c[3];
                    for (u32 j = 0; j < 3; ++j) c[j] = vec3{l.a[j][4], l.a[j][5], l.a[j][6]} * (1.0f / t.iw[j]);
                    vec3 f = cross(c[1] - c[0], c[2] - c[0]);
                    f32 fl = length(f);
                    if (fl > 1e-20f) n = f * (1.0f / fl);
                }
                vec3 to_eye = s.ortho ? -s.forward : s.camera - p;
                if (dot(n, to_eye) < 0.0f) n = -n;
                f32 fade = clampf((dot(n, up) - d.fade[1]) / (d.fade[0] - d.fade[1]), 0.0f, 1.0f);
                f32 texel[4] = {1, 1, 1, 1};
                if (round) {
                    f32 t = clampf(1.0f - sqrt(local.x * local.x + local.z * local.z) * 2.0f, 0.0f, 1.0f);
                    texel[3] = t * t * (3.0f - 2.0f * t);
                } else if (m.tex[0]) {
                    cpu3_sample0(m.tex[0]->base, m.smp[0].mag, m.smp[0].wrap_s, m.smp[0].wrap_t, lut, d.uv[0] + (local.x + 0.5f) * d.uv[2],
                                 d.uv[1] + (local.z + 0.5f) * d.uv[3], texel);
                }
                const kv::color& bc = m.d->base_color;
                f32 col[4] = {texel[0] * bc.r * d.color[0], texel[1] * bc.g * d.color[1], texel[2] * bc.b * d.color[2], texel[3] * bc.a * d.color[3]};
                f32 a = clampf(col[3] * fade, 0.0f, 1.0f);
                if (height) a *= clampf(local.y + 0.5f, 0.0f, 1.0f);
                f32* out = color + px * 4;
                const f32 share = (f32)takes / (f32)ns;
                f32 fog = fog_amount(s, p);
                if (multiply) {
                    for (u32 q = 0; q < 3; ++q) {
                        f32 mul = 1.0f + (col[q] - 1.0f) * a;
                        mul = mul + (1.0f - mul) * fog;
                        out[q] = out[q] + (out[q] * mul - out[q]) * share;
                    }
                    continue;
                }
                vec3 cc{col[0], col[1], col[2]}, light = cc;
                if (lit) {
                    vec3 amb{b.ambient[0], b.ambient[1], b.ambient[2]};
                    if (b.ambient_up[3] > 0.5f) {
                        vec3 g{b.ambient_ground[0], b.ambient_ground[1], b.ambient_ground[2]};
                        f32 k = dot(n, vec3{b.ambient_up[0], b.ambient_up[1], b.ambient_up[2]}) * 0.5f + 0.5f;
                        amb = g + (amb - g) * k;
                    }
                    light = vec3{amb.x * cc.x, amb.y * cc.y, amb.z * cc.z};
                    for (u32 k = 0; k < b.suns; ++k) {
                        f32 nl = clampf(dot(n, vec3{b.sun_dir[k][0], b.sun_dir[k][1], b.sun_dir[k][2]}), 0.0f, 1.0f) / KV_PI;
                        light = light + vec3{cc.x * b.sun_color[k][0], cc.y * b.sun_color[k][1], cc.z * b.sun_color[k][2]} * nl;
                    }
                }
                light = light + (vec3{b.fog_color[0], b.fog_color[1], b.fog_color[2]} - light) * fog;
                f32 src[3] = {light.x * a, light.y * a, light.z * a};
                for (u32 q = 0; q < 3; ++q) out[q] = out[q] + (src[q] + out[q] * (1.0f - a) - out[q]) * share;
            }
    }
}

struct World3Job {
    const Renderer* r;
    const Cpu3*     s;
    ViewPixels3     rect; // the view's: tiles are drawn only where they meet it
    const u32*      blend_starts; // each tile's blended triangles (3D slice 5)
    const u32*      blend_items;
    Cpu3Frame       frame;
    u32             across;
    const u32*      starts;
    const u32*      items;
};

void world_tiles(u32, u32 begin, u32 end, void* user) {
    const World3Job& j = *(const World3Job*)user;
    for (u32 t = begin; t < end; ++t) {
        u32 tx = (t % j.across) * kTile, ty = (t / j.across) * kTile;
        u32 tx1 = tx + kTile < j.rect.x1 ? tx + kTile : j.rect.x1, ty1 = ty + kTile < j.rect.y1 ? ty + kTile : j.rect.y1;
        tx = tx > j.rect.x0 ? tx : j.rect.x0;
        ty = ty > j.rect.y0 ? ty : j.rect.y0;
        if (tx >= tx1 || ty >= ty1) continue; // outside the view: another view's pixels
        u32 tw = tx1 - tx, th = ty1 - ty;
        cpu3_raster_tile(j.frame, j.items + j.starts[t], j.starts[t + 1] - j.starts[t], tx, ty, tw, th);
        shade_tile(j.r, *j.s, tx, ty, tw, th);
        if (j.s->world.decals.len) decal_tile(j.r, *j.s, tx, ty, tw, th);
        if (j.blend_starts[t + 1] > j.blend_starts[t])
            blend_tile(j.r, *j.s, j.frame, j.blend_items + j.blend_starts[t], j.blend_starts[t + 1] - j.blend_starts[t], tx, ty, tw, th);
    }
}

void raster_world(const Renderer* r, Cpu3& s) {
    KV_ZONE("cpu.world3");
    u32 across = (s.ww + kTile - 1) / kTile, down = (s.wh + kTile - 1) / kTile, tiles = across * down;
    // The opaque triangles go to the visibility raster, the blended ones (after them, 3D slice
    // 5) to each tile's list in their order: two binnings of the same kind.
    auto bin = [&](u32 first, u32 last, Array<u32>& counts, Array<u32>& out) {
        counts.clear();
        counts.resize_fill(tiles + 1, 0u);
        for (u32 i = first; i < last; ++i) {
            const Cpu3Tri& t = s.tris[i];
            for (u32 ty = (u32)t.y0 / kTile; ty <= (u32)(t.y1 - 1) / kTile; ++ty)
                for (u32 tx = (u32)t.x0 / kTile; tx <= (u32)(t.x1 - 1) / kTile; ++tx) ++counts[ty * across + tx + 1];
        }
        for (u32 t = 1; t <= tiles; ++t) counts[t] += counts[t - 1];
        out.clear();
        out.resize_fill(counts[tiles], 0u);
        MemScope scope;
        u32* fill = arena_push_n<u32>(*scope.arena, tiles + 1);
        if (!fill) { scratch_refused("the 3D tiles"); out.clear(); counts.clear(); counts.resize_fill(tiles + 1, 0u); return; } // none drawn
        memcpy(fill, counts.data, sizeof(u32) * tiles);
        for (u32 i = first; i < last; ++i) {
            const Cpu3Tri& t = s.tris[i];
            for (u32 ty = (u32)t.y0 / kTile; ty <= (u32)(t.y1 - 1) / kTile; ++ty)
                for (u32 tx = (u32)t.x0 / kTile; tx <= (u32)(t.x1 - 1) / kTile; ++tx) out[fill[ty * across + tx]++] = i;
        }
    };
    bin(0, s.opaque_tris, s.bin_counts, s.bin_items);
    bin(s.opaque_tris, s.tris.len, s.blend_counts, s.blend_items);
    World3Job j;
    j.r = r;
    j.s = &s;
    j.rect = s.rect;
    j.frame.tris = s.tris.data;
    j.frame.luts = &cpu_luts();
    j.frame.depth = (f32*)s.vis_depth.data;
    j.frame.tri = (u32*)s.vis_tri.data;
    j.frame.width = s.ww;
    j.frame.height = s.wh;
    j.frame.samples = s.samples;
    j.across = across;
    j.starts = s.bin_counts.data;
    j.items = s.bin_items.data;
    j.blend_starts = s.blend_counts.data;
    j.blend_items = s.blend_items.data;
    jobs_run(tiles, 1, world_tiles, &j, "cpu.world3");
    s.tris_drawn += s.tris.len;
    s.tiles_drawn += tiles;
}

// The block, matrices and lights of view `vi`, into `s` for its cull and shading.
void view_state(Cpu3& s, u32 vi, f32 alpha) {
    RenderWorld3& w = s.world;
    const View3& v = w.views[vi];
    s.v = &v;
    s.rect = view3_pixels(v, s.ww, s.wh);
    const ViewPixels3& out = s.out_rects[vi];
    s.lights.clear();
    s.lights.resize_fill(w.lights.live, GpuLight3{});
    u32 lights = w.lights.live ? rw3_light_table(w, v, alpha, s.lights.data, w.lights.live) : 0;
    s.lights.len = lights;
    rw3_view_block(w, v, (f32)(out.x1 - out.x0) / (f32)(out.y1 - out.y0), alpha, lights, s.block);
    const GpuView3& block = s.block;
    s.view_proj = mat4{vec4{block.view_proj[0], block.view_proj[1], block.view_proj[2], block.view_proj[3]},
                       vec4{block.view_proj[4], block.view_proj[5], block.view_proj[6], block.view_proj[7]},
                       vec4{block.view_proj[8], block.view_proj[9], block.view_proj[10], block.view_proj[11]},
                       vec4{block.view_proj[12], block.view_proj[13], block.view_proj[14], block.view_proj[15]}};
    s.inv_view_proj = mat4{vec4{block.inv_view_proj[0], block.inv_view_proj[1], block.inv_view_proj[2], block.inv_view_proj[3]},
                           vec4{block.inv_view_proj[4], block.inv_view_proj[5], block.inv_view_proj[6], block.inv_view_proj[7]},
                           vec4{block.inv_view_proj[8], block.inv_view_proj[9], block.inv_view_proj[10], block.inv_view_proj[11]},
                           vec4{block.inv_view_proj[12], block.inv_view_proj[13], block.inv_view_proj[14], block.inv_view_proj[15]}};
    s.vps[vi] = s.view_proj;
    s.camera = vec3{block.camera[0], block.camera[1], block.camera[2]};
    s.forward = vec3{block.forward[0], block.forward[1], block.forward[2]};
    s.right = vec3{block.right[0], block.right[1], block.right[2]};
    s.up = vec3{block.up[0], block.up[1], block.up[2]};
    s.ortho = block.camera[3] > 0.5f;
}

bool empty(const ViewPixels3& p) { return p.x1 <= p.x0 || p.y1 <= p.y0; }

// The world image for this frame: made at the target's size (or half), each view drawn into
// its rectangle in order, again only when the world, the views, the target or the quality
// moved.
bool world(Renderer* r, Cpu3& s, const RenderView& view) {
    bool fast = r->quality == CpuQuality::Fast;
    u32 ww = fast ? (r->target_width + 1) / 2 : r->target_width;
    u32 wh = fast ? (r->target_height + 1) / 2 : r->target_height;
    RenderWorld3& w = s.world;
    // Antialiasing at Good: four samples where the first view asks for more than one (at most
    // four); Fast takes one. One image serves every view.
    u32 samples = !fast && w.views[0].samples > 1 ? 4 : 1;
    if (!ww || !wh) return false;
    if (ww != s.ww || wh != s.wh || samples != s.samples) {
        free_buffers(r, s);
        if (!cpu_alloc(r, (u64)ww * wh * 16, s.color) || !cpu_alloc(r, (u64)ww * wh * 4, s.depth) ||
            !cpu_alloc(r, (u64)ww * wh * 4 * samples, s.vis_depth) || !cpu_alloc(r, (u64)ww * wh * 4 * samples, s.vis_tri)) {
            free_buffers(r, s);
            s.ww = s.wh = 0;
            return false;
        }
        s.ww = ww;
        s.wh = wh;
        s.samples = samples;
        s.drawn_key = 0;
    }
    s.scale = (f32)ww / (f32)r->target_width;
    s.fast = fast;
    bool lit;
    for (u32 i = 0; i < w.view_count; ++i) {
        s.out_rects[i] = view3_pixels(w.views[i], r->target_width, r->target_height);
        // Each view's matrix for its debug lines, whether or not the image is drawn again.
        if (!empty(s.out_rects[i])) {
            const ViewPixels3& o = s.out_rects[i];
            s.vps[i] = view3_projection(w.views[i], (f32)(o.x1 - o.x0) / (f32)(o.y1 - o.y0)) * view3_view(w.views[i]);
        }
    }
    lit = w.lights.live > 0;
    u64 key = mix(mix(mix(0xC0FFEEull, w.version), ((u64)ww << 32) | wh), (u64)r->texture_version);
    key = mix(key, w.view_count);
    key = hash_bytes(key, w.views, sizeof(View3) * w.view_count);
    key = mix(key, (u64)fast);
    if (w.sets_this_tick || lit) { u32 a; memcpy(&a, &view.alpha, 4); key = mix(mix(key, a), w.tick); }
    key |= 1;
    s.key = key;
    if (key == s.drawn_key) return true; // the picture is what the image holds
    KV_ZONE("cpu.render3");
    if (!s.told && (w.views[0].samples > 4 || w.lights.live)) {
        s.told = true;
        KV_INFO(KV_RB_NAME, "3D on the CPU: at most 4 samples a pixel (1 at Fast); anisotropy by up to 8 probes along a footprint");
    }
    // This frame's textures and materials, made as they are first named.
    s.texs.clear();
    s.texs.resize_fill(r->textures.len + 1, Cpu3Texture{});
    s.tex_made.clear();
    s.tex_made.resize_fill(r->textures.len + 1, (u8)0);
    s.mats.clear();
    s.mats.resize_fill(w.materials.len + 1, Cpu3Mat{});
    s.mat_made.clear();
    s.mat_made.resize_fill(w.materials.len + 1, (u8)0);
    s.tris_drawn = s.tiles_drawn = 0;
    for (u32 i = 0; i < w.view_count; ++i) {
        if (empty(s.out_rects[i])) continue;
        view_state(s, i, view.alpha);
        if (empty(s.rect)) continue;
        for (u32 f = 0; f < 6; ++f) s.sky_faces[f] = s.v->env.sky == Sky3::Cubemap ? texture3(r, s, s.v->env.sky_faces[f]) : nullptr;
        cull(s, view.alpha);
        setup(r, s, fast);
        decal_rects(r, s);
        raster_world(r, s);
    }
    s.drawn_key = key;
    return true;
}

// A quad over a rectangle of the target whose pixels `fn` computes, alpha-blended.
CpuQuad span_quad(CpuShaderFn fn, u64 hash, const ViewPixels3& p) {
    CpuQuad q{};
    i32 x0 = (i32)p.x0 * 256, y0 = (i32)p.y0 * 256, x1 = (i32)p.x1 * 256, y1 = (i32)p.y1 * 256;
    q.vx[0] = x0; q.vy[0] = y0; q.vx[1] = x1; q.vy[1] = y0; q.vx[2] = x1; q.vy[2] = y1; q.vx[3] = x0; q.vy[3] = y1;
    q.x0 = (i32)p.x0; q.y0 = (i32)p.y0; q.x1 = (i32)p.x1; q.y1 = (i32)p.y1;
    q.blend = kCpuAlpha;
    q.shader = fn;
    q.hash = hash;
    return q;
}

// View `vi`'s rectangle of the world image, exposed and tonemapped, over what is below.
void composite(Renderer* r, Cpu3& s, u32 vi) {
    const View3& v = s.world.views[vi];
    u64 h = mix(mix(mix(s.key, (u64)v.tonemap), 0x636F6D70ull), vi);
    u32 e;
    memcpy(&e, &v.exposure, 4);
    CpuQuad q = span_quad(composite_span, mix(h, e) | 1, s.out_rects[vi]);
    q.tintf[0] = v.exposure;
    q.tintf[1] = (f32)(u32)v.tonemap;
    q.tintf[2] = q.tintf[3] = 1.0f;
    r->draws.push(r->quads.len);
    r->quads.push(q);
}

#if KV_DEV
// Each debug line as a quad its width in pixels across, its ends pushed out half a width, as
// debug3.slang makes it, in view `vi`'s rectangle; its depth along it for debug_span to test.
void debug_lines(Renderer* r, Cpu3& s, u32 vi) {
    Array<DebugLine3>& lines = s.world.debug_lines;
    const ViewPixels3& rc = s.out_rects[vi];
    f32 X = (f32)rc.x0, Y = (f32)rc.y0, W = (f32)(rc.x1 - rc.x0), H = (f32)(rc.y1 - rc.y0);
    const mat4& vp = s.vps[vi];
    for (const DebugLine3& l : lines) {
        vec4 ca = vp * vec4{l.a[0], l.a[1], l.a[2], 1.0f};
        vec4 cb = vp * vec4{l.b[0], l.b[1], l.b[2], 1.0f};
        const f32 eps = 1e-5f;
        if (ca.w < eps && cb.w < eps) continue;
        if (ca.w < eps) ca = lerp(ca, cb, (eps - ca.w) / (cb.w - ca.w));
        if (cb.w < eps) cb = lerp(cb, ca, (eps - cb.w) / (ca.w - cb.w));
        f32 ax = X + (ca.x / ca.w * 0.5f + 0.5f) * W, ay = Y + (ca.y / ca.w * 0.5f + 0.5f) * H;
        f32 bx = X + (cb.x / cb.w * 0.5f + 0.5f) * W, by = Y + (cb.y / cb.w * 0.5f + 0.5f) * H;
        f32 da = ca.z / ca.w, db = cb.z / cb.w;
        f32 dx = bx - ax, dy = by - ay, len = sqrt(dx * dx + dy * dy);
        if (len > 1e5f) continue; // a line that runs off to infinity on screen: not drawn here
        f32 ux = len > 1e-6f ? dx / len : 1.0f, uy = len > 1e-6f ? dy / len : 0.0f;
        f32 hw = l.width * 0.5f;
        f32 nx = -uy * hw, ny = ux * hw, ex = ux * hw, ey = uy * hw;
        // Corners: the start's right, the end's right, the end's left, the start's left.
        f32 cx[4] = {ax - nx - ex, bx - nx + ex, bx + nx + ex, ax + nx - ex};
        f32 cy[4] = {ay - ny - ey, by - ny + ey, by + ny + ey, ay + ny - ey};
        CpuQuad q{};
        // Local coordinates: along from corner 0 to 1, across from corner 0 to 3.
        f32 Ux = cx[1] - cx[0], Uy = cy[1] - cy[0], Vx = cx[3] - cx[0], Vy = cy[3] - cy[0];
        f32 det = Ux * Vy - Uy * Vx;
        if (det == 0.0f) continue;
        f32 id = 1.0f / det;
        q.ldx_x = Vy * id;  q.ldx_y = -Uy * id;
        q.ldy_x = -Vx * id; q.ldy_y = Ux * id;
        f32 ox = 0.5f - cx[0], oy = 0.5f - cy[0];
        q.l0x = (Vy * ox - Vx * oy) * id;
        q.l0y = (-Uy * ox + Ux * oy) * id;
        // The depth along it: da at the start (the ends are half a width out), db at the end.
        f32 full = len + l.width, t0 = full > 0.0f ? hw / full : 0.0f, t1 = 1.0f - t0;
        f32 k = t1 > t0 ? (db - da) / (t1 - t0) : 0.0f;
        q.w0x = da - t0 * k; q.wlx_x = k;
        q.w0y = l.on_top;
        for (u32 i = 0; i < 4; ++i) q.tintf[i] = l.color[i];
        // Wound so the inside is positive (y down), the corners in 1/256 pixel.
        bool flip = det < 0.0f;
        f32 minx = cx[0], maxx = cx[0], miny = cy[0], maxy = cy[0];
        for (u32 i = 0; i < 4; ++i) {
            u32 c = flip ? (4 - i) % 4 : i;
            q.vx[i] = (i32)kv::floor(cx[c] * 256.0f + 0.5f);
            q.vy[i] = (i32)kv::floor(cy[c] * 256.0f + 0.5f);
            minx = minf(minx, cx[i]); maxx = maxf(maxx, cx[i]); miny = minf(miny, cy[i]); maxy = maxf(maxy, cy[i]);
        }
        q.x0 = (i32)kv::floor(minx); q.y0 = (i32)kv::floor(miny);
        q.x1 = (i32)kv::ceil(maxx) + 1; q.y1 = (i32)kv::ceil(maxy) + 1;
        if (q.x0 < (i32)rc.x0) q.x0 = (i32)rc.x0;
        if (q.y0 < (i32)rc.y0) q.y0 = (i32)rc.y0;
        if (q.x1 > (i32)rc.x1) q.x1 = (i32)rc.x1;
        if (q.y1 > (i32)rc.y1) q.y1 = (i32)rc.y1;
        if (q.x0 >= q.x1 || q.y0 >= q.y1) continue;
        q.blend = kCpuAlpha;
        q.shader = debug_span;
        q.hash = hash_bytes(mix(s.key, 0x6465627567ull), &q, offsetof(CpuQuad, hash)) | 1;
        r->draws.push(r->quads.len);
        r->quads.push(q);
    }
}
#endif

bool frame3(Renderer* r, FrameInFlight* f, const RenderView& view, Rc3Point at, i32* layer) {
    Cpu3* s = g_cpu3;
    if (!s) return false;
    switch (at) {
    case Rc3Point::Destroy:
        free_buffers(r, *s);
        s->tris.free(); s->bin_counts.free(); s->bin_items.free(); s->blend_counts.free(); s->blend_items.free(); s->order.free(); s->group_start.free(); s->placed.free(); s->decal_rects.free();
        s->lit.free(); s->texs.free(); s->tex_made.free(); s->mats.free(); s->mat_made.free(); s->lights.free(); s->inst_lights.free();
        rw3_free(s->world);
        free_in(r->general, s, sizeof(Cpu3));
        g_cpu3 = nullptr;
        return false;
    case Rc3Point::Begin:
        rw3_frame(s->world);
        s->drawing = s->world.has_view && f->have_image && r->target;
#if KV_DEV
        if (!s->drawing) s->world.debug_lines.clear();
#endif
        if (s->drawing && !rw3_first_layer(s->world, layer)) s->drawing = false;
        return s->drawing;
    case Rc3Point::Uploads:
    case Rc3Point::Compute:
        return false; // the CPU reads the world where it is
    case Rc3Point::World:
        if (s->drawing && !world(r, *s, view)) s->drawing = false;
        return false;
    case Rc3Point::Composite: {
        if (!s->drawing) return false;
        i32 here = *layer;
        // The views at this layer; one over another is in its rectangle already.
        for (u32 v = 0; v < s->world.view_count; ++v) {
            const View3& vw = s->world.views[v];
            if (vw.layer != here || vw.over_previous || empty(s->out_rects[v])) continue;
            composite(r, *s, v);
#if KV_DEV
            debug_lines(r, *s, v);
#endif
        }
        if (!rw3_next_layer(s->world, here, layer)) {
#if KV_DEV
            s->world.debug_lines.clear(); // drawn in every view: forgotten after the last
#endif
        }
        return false;
    }
    }
    return false;
}

} // namespace

void r3_install() { rc_hook3 = &frame3; }

bool r3_supported() { return true; }

RenderWorld3* r3_world(Renderer* r) {
    if (g_cpu3) return &g_cpu3->world;
    r3_install();
    g_cpu3 = mem_place<Cpu3>(alloc_in(r->general, sizeof(Cpu3), alignof(Cpu3)));
    if (!g_cpu3) return nullptr;
    if (!rw3_init(g_cpu3->world, r->general)) { KV_ERROR(KV_RB_NAME, "the 3D world could not be made"); return nullptr; }
    Allocator* a = r->general;
    g_cpu3->tris.alloc = a;
    g_cpu3->bin_counts.alloc = g_cpu3->bin_items.alloc = g_cpu3->order.alloc = g_cpu3->group_start.alloc = a;
    g_cpu3->blend_counts.alloc = g_cpu3->blend_items.alloc = a;
    g_cpu3->placed.alloc = a;
    g_cpu3->decal_rects.alloc = a;
    g_cpu3->lit.alloc = g_cpu3->texs.alloc = g_cpu3->tex_made.alloc = g_cpu3->mats.alloc = g_cpu3->mat_made.alloc = a;
    g_cpu3->lights.alloc = g_cpu3->inst_lights.alloc = a;
    g_cpu3->world.frames_in_flight = kFramesInFlight;
    g_cpu3->world.blend_supported = true; // 3D slice 5: sorted blending
    return &g_cpu3->world;
}

} } // namespace kv::KV_RB_NS
