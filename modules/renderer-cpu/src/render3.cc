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
//   - the tiles, a job each (raster3.cc), into a float image and a reverse-Z depth.
// The world image is the target's size (Good) or half each way (Fast, nearest), and is drawn
// again only when the world, the view or the target moved: a still 3D frame draws no tile.
// At the Composite point the world goes into the pass's draws as one quad whose pixels a
// function computes (exposure, the tonemap, premultiplied over what is below), and each debug
// line likewise (dev and debug builds), so the tile cache and the draw order are the pass's.
#include "renderer_internal.h"
#include "korvid/core/job.h"
#include "korvid/core/memory.h"
#include "korvid/core/profile.h"
#include "korvid/math/math3.h"
#include "korvid/render/world3.h"
#include "korvid/renderer-cpu-raster/raster3.h"
#include <new>
#include <string.h>

namespace kv { namespace KV_RB_NS {

namespace {

struct Cpu3 {
    RenderWorld3 world;
    bool   drawing = false;
    Buffer color, depth;               // the world image: RGBA and depth, f32
    u32    ww = 0, wh = 0;             // its size
    f32    scale = 1.0f;               // world image pixels per target pixel
    u64    drawn_key = 0;              // what the image holds; 0: nothing
    u64    key = 0;                    // this frame's
    mat4   view_proj;
    Array<Cpu3Tri> tris;
    Array<u32>     bin_counts, bin_items;
    Array<u32>     order, group_start; // the visible rows by group, in the draw order
    Array<affine3> placed;             // each visible row's world transform, by its place in `order`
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
    s.color = s.depth = Buffer{};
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
    const View3& v = s.world.view;
    const f32* img = (const f32*)s.color.data;
    for (u32 i = 0; i < c.count; ++i) {
        const f32* w = img + world_at(s, c.x0 + (f32)i, c.y) * 4;
        f32* out = c.out[i];
        f32 a = clampf(w[3], 0.0f, 1.0f);
        if (!(a > 0.0f)) { out[3] = kCpuShaderDiscard; continue; }
        f32 col[3] = {maxf(w[0] * v.exposure, 0.0f), maxf(w[1] * v.exposure, 0.0f), maxf(w[2] * v.exposure, 0.0f)};
        if (v.tonemap == Tonemap3::Neutral) neutral(col);
        else if (v.tonemap == Tonemap3::Filmic) for (f32& k : col) k = filmic(k);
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

// ---- the world: cull, setup, tiles ---------------------------------------------------------

struct ClipVert {
    f32 c[4];   // clip space
    f32 a[6];   // u, v, r, g, b, a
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
                for (u32 k = 0; k < 6; ++k) v.a[k] = a.a[k] + (b.a[k] - a.a[k]) * t;
                dst[m++] = v;
            }
        }
        n = m;
        ClipVert* t = src; src = dst; dst = t;
    }
    if (src != in) memcpy(in, src, sizeof(ClipVert) * n);
    return n;
}

CpuTexture texture3(const Renderer* r, Handle h) {
    CpuTexture t{};
    if (h.is_null()) return t;
    u32 slot = renderer_texture_slot(r, h);
    if (!slot || !r->textures.is_alive(slot)) return t;
    const Texture& tx = r->textures.items[slot];
    if (!tx.pixels.data || !tx.width || !tx.height) return t;
    t.pixels = tx.pixels.data;
    t.width = tx.width;
    t.height = tx.height;
    t.version = tx.version;
    t.srgb = tx.format == TextureFormat::RGBA8_SRGB;
    return t;
}

// One triangle of an instance, clipped and set up into `s.tris`.
void setup_tri(Cpu3& s, ClipVert v[3], const Material3Desc& m, const CpuTexture& tex, bool fast) {
    ClipVert poly[9] = {v[0], v[1], v[2]}, tmp[9];
    u32 n = clip_poly(poly, 3, tmp);
    if (n < 3) return;
    i32 px[9], py[9];
    f32 z[9], iw[9];
    for (u32 i = 0; i < n; ++i) {
        f32 w = poly[i].c[3];
        iw[i] = 1.0f / w;
        f32 sx = (poly[i].c[0] * iw[i] * 0.5f + 0.5f) * (f32)s.ww;
        f32 sy = (poly[i].c[1] * iw[i] * 0.5f + 0.5f) * (f32)s.wh;
        px[i] = (i32)kv::floor(sx * 256.0f + 0.5f);
        py[i] = (i32)kv::floor(sy * 256.0f + 0.5f);
        z[i] = poly[i].c[2] * iw[i];
    }
    for (u32 k = 1; k + 1 < n; ++k) {
        u32 idx[3] = {0, k, k + 1};
        i64 area = (i64)(px[idx[1]] - px[idx[0]]) * (py[idx[2]] - py[idx[0]]) - (i64)(py[idx[1]] - py[idx[0]]) * (px[idx[2]] - px[idx[0]]);
        if (area == 0) continue;
        // y runs down: a face toward the camera (counter-clockwise in the world's view) has a
        // negative area here. Wound positive; one from behind is culled unless two-sided.
        if (area > 0 && !m.double_sided) continue;
        if (area < 0) { u32 t = idx[1]; idx[1] = idx[2]; idx[2] = t; }
        Cpu3Tri t;
        i32 minx = 0x7FFFFFFF, miny = 0x7FFFFFFF, maxx = -0x7FFFFFFF, maxy = -0x7FFFFFFF;
        for (u32 j = 0; j < 3; ++j) {
            u32 i = idx[j];
            t.x[j] = px[i]; t.y[j] = py[i];
            t.z[j] = z[i];
            t.iw[j] = iw[i];
            for (u32 q = 0; q < 6; ++q) t.a[j][q] = poly[i].a[q] * iw[i];
            minx = px[i] < minx ? px[i] : minx; maxx = px[i] > maxx ? px[i] : maxx;
            miny = py[i] < miny ? py[i] : miny; maxy = py[i] > maxy ? py[i] : maxy;
        }
        t.x0 = minx >> 8; t.y0 = miny >> 8;
        t.x1 = (maxx >> 8) + 1; t.y1 = (maxy >> 8) + 1;
        if (t.x0 < 0) t.x0 = 0;
        if (t.y0 < 0) t.y0 = 0;
        if (t.x1 > (i32)s.ww) t.x1 = (i32)s.ww;
        if (t.y1 > (i32)s.wh) t.y1 = (i32)s.wh;
        if (t.x0 >= t.x1 || t.y0 >= t.y1) continue;
        t.tex = tex;
        const TextureMap3& map = m.base_color_map;
        // Level 0 alone until the CPU picks levels (3D slice 2, milestone 5): trilinear is linear here.
        t.filter = fast ? 0 : (map.mag == Filter3::Nearest && map.min == Filter3::Nearest ? 0 : 1);
        t.wrap_s = (u8)map.wrap_s;
        t.wrap_t = (u8)map.wrap_t;
        t.mask = m.alpha_mode == AlphaMode3::Mask ? 1 : 0;
        t.cutoff = m.alpha_cutoff;
        s.tris.push(t);
    }
}

// The cull: the visible rows by group in the draw order, each with its transform.
void cull(Cpu3& s, f32 alpha) {
    RenderWorld3& w = s.world;
    frustum3 f = frustum3_of(s.view_proj);
    u32 groups = w.groups.len;
    MemScope scope;
    u32* count = arena_push_n<u32>(*scope.arena, groups + 1);
    u32* rank = arena_push_n<u32>(*scope.arena, w.instances.len + 1);
    affine3* m = arena_push_n<affine3>(*scope.arena, w.instances.len + 1);
    memset(count, 0, sizeof(u32) * (groups + 1));
    for (u32 i = 0; i < w.instances.len; ++i) {
        rank[i] = kR3Culled;
        if (!w.instances.is_alive(i)) continue;
        const GpuInstance3& g = w.instances.items[i].gpu;
        if (!(g.view_mask & w.view.view_mask)) continue;
        const Group3& grp = w.groups[g.group];
        if (grp.mesh == kR3Culled || !w.meshes.is_alive(grp.mesh)) continue;
        f32 t = g.stamp == w.tick ? alpha : 1.0f;
        Placement3 a = placement3_at(point3{g.prev_pos[0], g.prev_pos[1], g.prev_pos[2]}, quat{g.prev_rot[0], g.prev_rot[1], g.prev_rot[2], g.prev_rot[3]},
                                     vec3{g.prev_scale[0], g.prev_scale[1], g.prev_scale[2]});
        Placement3 b = placement3_at(point3{g.cur_pos[0], g.cur_pos[1], g.cur_pos[2]}, quat{g.cur_rot[0], g.cur_rot[1], g.cur_rot[2], g.cur_rot[3]},
                                     vec3{g.cur_scale[0], g.cur_scale[1], g.cur_scale[2]});
        affine3 x = affine3_trs(lerp(a, b, t));
        if (!frustum3_sphere(f, sphere3_transform(x, w.meshes.items[grp.mesh].sphere))) continue;
        m[i] = x;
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
    for (u32 i = 0; i < w.instances.len; ++i) {
        if (rank[i] == kR3Culled) continue;
        u32 g = w.instances.items[i].gpu.group;
        if (s.group_start[g] == kR3Culled) continue;
        u32 slot = s.group_start[g] + rank[i];
        s.order[slot] = i;
        s.placed[slot] = m[i];
    }
}

void setup(Renderer* r, Cpu3& s, bool fast) {
    RenderWorld3& w = s.world;
    s.tris.clear();
    for (u32 k = 0; k < s.order.len; ++k) {
        const GpuInstance3& g = w.instances.items[s.order[k]].gpu;
        const Group3& grp = w.groups[g.group];
        const Mesh3Record& mesh = w.meshes.items[grp.mesh];
        const Material3Desc& mat = w.materials.is_alive(g.material) ? w.materials.items[g.material].desc : w.materials.items[0].desc;
        const TextureMap3& map = mat.base_color_map;
        CpuTexture tex = texture3(r, map.texture);
        // The base color map's transform, applied per corner: it is affine, so the interpolated
        // uv is the transform of the interpolated one.
        f32 cs = cos(map.rotation), sn = sin(map.rotation);
        f32 ta = map.scale[0] * cs, tb = map.scale[1] * sn, tc = map.offset[0]; // as world3's map_row
        f32 td = -map.scale[0] * sn, te = map.scale[1] * cs, tf = map.offset[1];
        mat4 mvp = s.view_proj * mat4_of(s.placed[k]);
        const u32* is = &w.indices[mesh.first_index];
        vec3 qlo{mesh.qmin[0], mesh.qmin[1], mesh.qmin[2]};
        vec3 qsz = vec3{mesh.qmax[0], mesh.qmax[1], mesh.qmax[2]} - qlo;
        for (u32 i = 0; i + 2 < mesh.index_count; i += 3) {
            ClipVert v[3];
            for (u32 j = 0; j < 3; ++j) {
                f32 pos[3], uv[2], col[4];
                if (mesh.format) {
                    const Vertex3Q& q = w.qvertices[mesh.first_vertex + is[i + j]];
                    pos[0] = qlo.x + (f32)q.pos[0] / 65535.0f * qsz.x;
                    pos[1] = qlo.y + (f32)q.pos[1] / 65535.0f * qsz.y;
                    pos[2] = qlo.z + (f32)q.pos[2] / 65535.0f * qsz.z;
                    const u16* src_uv = map.uv_set == 1 ? q.uv1 : q.uv0;
                    uv[0] = half_to_f32(src_uv[0]);
                    uv[1] = half_to_f32(src_uv[1]);
                    for (u32 c = 0; c < 4; ++c) col[c] = (f32)q.color[c] / 255.0f;
                } else {
                    const Vertex3& src = w.vertices[mesh.first_vertex + is[i + j]];
                    pos[0] = src.position[0]; pos[1] = src.position[1]; pos[2] = src.position[2];
                    uv[0] = src.uv[0]; uv[1] = src.uv[1];
                    for (u32 c = 0; c < 4; ++c) col[c] = src.color[c];
                }
                vec4 c = mvp * vec4{pos[0], pos[1], pos[2], 1.0f};
                v[j].c[0] = c.x; v[j].c[1] = c.y; v[j].c[2] = c.z; v[j].c[3] = c.w;
                v[j].a[0] = ta * uv[0] + tb * uv[1] + tc;
                v[j].a[1] = td * uv[0] + te * uv[1] + tf;
                v[j].a[2] = col[0] * mat.base_color.r;
                v[j].a[3] = col[1] * mat.base_color.g;
                v[j].a[4] = col[2] * mat.base_color.b;
                v[j].a[5] = col[3] * mat.base_color.a;
            }
            setup_tri(s, v, mat, tex, fast);
        }
    }
}

struct World3Job {
    Cpu3Frame  frame;
    u32        across;
    const u32* starts;
    const u32* items;
};

void world_tiles(u32, u32 begin, u32 end, void* user) {
    const World3Job& j = *(const World3Job*)user;
    for (u32 t = begin; t < end; ++t) {
        u32 tx = (t % j.across) * kTile, ty = (t / j.across) * kTile;
        u32 tw = j.frame.width - tx < kTile ? j.frame.width - tx : kTile;
        u32 th = j.frame.height - ty < kTile ? j.frame.height - ty : kTile;
        cpu3_raster_tile(j.frame, j.items + j.starts[t], j.starts[t + 1] - j.starts[t], tx, ty, tw, th);
    }
}

void raster_world(Cpu3& s) {
    KV_ZONE("cpu.world3");
    u32 across = (s.ww + kTile - 1) / kTile, down = (s.wh + kTile - 1) / kTile, tiles = across * down;
    s.bin_counts.clear();
    s.bin_counts.resize_fill(tiles + 1, 0u);
    for (const Cpu3Tri& t : s.tris)
        for (u32 ty = (u32)t.y0 / kTile; ty <= (u32)(t.y1 - 1) / kTile; ++ty)
            for (u32 tx = (u32)t.x0 / kTile; tx <= (u32)(t.x1 - 1) / kTile; ++tx) ++s.bin_counts[ty * across + tx + 1];
    for (u32 t = 1; t <= tiles; ++t) s.bin_counts[t] += s.bin_counts[t - 1];
    s.bin_items.clear();
    s.bin_items.resize_fill(s.bin_counts[tiles], 0u);
    MemScope scope;
    u32* fill = arena_push_n<u32>(*scope.arena, tiles + 1);
    memcpy(fill, s.bin_counts.data, sizeof(u32) * tiles);
    for (u32 i = 0; i < s.tris.len; ++i) {
        const Cpu3Tri& t = s.tris[i];
        for (u32 ty = (u32)t.y0 / kTile; ty <= (u32)(t.y1 - 1) / kTile; ++ty)
            for (u32 tx = (u32)t.x0 / kTile; tx <= (u32)(t.x1 - 1) / kTile; ++tx) s.bin_items[fill[ty * across + tx]++] = i;
    }
    World3Job j;
    j.frame.tris = s.tris.data;
    j.frame.luts = &cpu_luts();
    j.frame.color = (f32*)s.color.data;
    j.frame.depth = (f32*)s.depth.data;
    j.frame.width = s.ww;
    j.frame.height = s.wh;
    const View3& v = s.world.view;
    if (v.clear) { j.frame.clear[0] = v.clear_color.r; j.frame.clear[1] = v.clear_color.g; j.frame.clear[2] = v.clear_color.b; j.frame.clear[3] = v.clear_color.a; }
    j.across = across;
    j.starts = s.bin_counts.data;
    j.items = s.bin_items.data;
    jobs_run(tiles, 1, world_tiles, &j, "cpu.world3");
    s.tris_drawn = s.tris.len;
    s.tiles_drawn = tiles;
}

// The world image for this frame: made at the target's size (or half), drawn again only when
// the world, the view, the target or the quality moved.
bool world(Renderer* r, Cpu3& s, const RenderView& view) {
    bool fast = r->quality == CpuQuality::Fast;
    u32 ww = fast ? (r->target_width + 1) / 2 : r->target_width;
    u32 wh = fast ? (r->target_height + 1) / 2 : r->target_height;
    if (!ww || !wh) return false;
    if (ww != s.ww || wh != s.wh) {
        free_buffers(r, s);
        if (!cpu_alloc(r, (u64)ww * wh * 16, s.color) || !cpu_alloc(r, (u64)ww * wh * 4, s.depth)) { free_buffers(r, s); s.ww = s.wh = 0; return false; }
        s.ww = ww;
        s.wh = wh;
        s.drawn_key = 0;
    }
    s.scale = (f32)ww / (f32)r->target_width;
    RenderWorld3& w = s.world;
    GpuView3 block;
    rw3_view_block(w, (f32)r->target_width / (f32)r->target_height, view.alpha, 0, block); // lit at milestone 5
    s.view_proj = mat4{vec4{block.view_proj[0], block.view_proj[1], block.view_proj[2], block.view_proj[3]},
                       vec4{block.view_proj[4], block.view_proj[5], block.view_proj[6], block.view_proj[7]},
                       vec4{block.view_proj[8], block.view_proj[9], block.view_proj[10], block.view_proj[11]},
                       vec4{block.view_proj[12], block.view_proj[13], block.view_proj[14], block.view_proj[15]}};
    u64 key = mix(mix(mix(0xC0FFEEull, w.version), ((u64)ww << 32) | wh), (u64)r->texture_version);
    key = hash_bytes(key, &w.view, sizeof w.view);
    key = mix(key, (u64)fast);
    if (w.sets_this_tick) { u32 a; memcpy(&a, &view.alpha, 4); key = mix(mix(key, a), w.tick); }
    key |= 1;
    s.key = key;
    if (key == s.drawn_key) return true; // the picture is what the image holds
    KV_ZONE("cpu.render3");
    cull(s, view.alpha);
    setup(r, s, fast);
    raster_world(s);
    s.drawn_key = key;
    return true;
}

// A quad over the whole target whose pixels `fn` computes, alpha-blended.
CpuQuad span_quad(Renderer* r, CpuShaderFn fn, u64 hash) {
    CpuQuad q{};
    i32 w = (i32)r->target_width * 256, h = (i32)r->target_height * 256;
    q.vx[0] = 0; q.vy[0] = 0; q.vx[1] = w; q.vy[1] = 0; q.vx[2] = w; q.vy[2] = h; q.vx[3] = 0; q.vy[3] = h;
    q.x0 = 0; q.y0 = 0; q.x1 = (i32)r->target_width; q.y1 = (i32)r->target_height;
    q.blend = kCpuAlpha;
    q.shader = fn;
    q.hash = hash;
    return q;
}

void composite(Renderer* r, Cpu3& s) {
    const View3& v = s.world.view;
    u64 h = mix(mix(s.key, (u64)v.tonemap), 0x636F6D70ull);
    u32 e;
    memcpy(&e, &v.exposure, 4);
    CpuQuad q = span_quad(r, composite_span, mix(h, e) | 1);
    r->draws.push(r->quads.len);
    r->quads.push(q);
}

#if KV_DEV
// Each debug line as a quad its width in pixels across, its ends pushed out half a width, as
// debug3.slang makes it; its depth along it for debug_span to test.
void debug_lines(Renderer* r, Cpu3& s) {
    Array<DebugLine3>& lines = s.world.debug_lines;
    f32 W = (f32)r->target_width, H = (f32)r->target_height;
    for (const DebugLine3& l : lines) {
        vec4 ca = s.view_proj * vec4{l.a[0], l.a[1], l.a[2], 1.0f};
        vec4 cb = s.view_proj * vec4{l.b[0], l.b[1], l.b[2], 1.0f};
        const f32 eps = 1e-5f;
        if (ca.w < eps && cb.w < eps) continue;
        if (ca.w < eps) ca = lerp(ca, cb, (eps - ca.w) / (cb.w - ca.w));
        if (cb.w < eps) cb = lerp(cb, ca, (eps - cb.w) / (ca.w - cb.w));
        f32 ax = (ca.x / ca.w * 0.5f + 0.5f) * W, ay = (ca.y / ca.w * 0.5f + 0.5f) * H;
        f32 bx = (cb.x / cb.w * 0.5f + 0.5f) * W, by = (cb.y / cb.w * 0.5f + 0.5f) * H;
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
        if (q.x0 < 0) q.x0 = 0;
        if (q.y0 < 0) q.y0 = 0;
        if (q.x1 > (i32)r->target_width) q.x1 = (i32)r->target_width;
        if (q.y1 > (i32)r->target_height) q.y1 = (i32)r->target_height;
        if (q.x0 >= q.x1 || q.y0 >= q.y1) continue;
        q.blend = kCpuAlpha;
        q.shader = debug_span;
        q.hash = hash_bytes(mix(s.key, 0x6465627567ull), &q, offsetof(CpuQuad, hash)) | 1;
        r->draws.push(r->quads.len);
        r->quads.push(q);
    }
    lines.clear();
}
#endif

bool frame3(Renderer* r, FrameInFlight* f, const RenderView& view, Rc3Point at, i32* layer) {
    Cpu3* s = g_cpu3;
    if (!s) return false;
    switch (at) {
    case Rc3Point::Destroy:
        free_buffers(r, *s);
        s->tris.free(); s->bin_counts.free(); s->bin_items.free(); s->order.free(); s->group_start.free(); s->placed.free();
        rw3_free(s->world);
        s->~Cpu3();
        free_in(r->general, s, sizeof(Cpu3));
        g_cpu3 = nullptr;
        return false;
    case Rc3Point::Begin:
        rw3_frame(s->world);
        s->drawing = s->world.has_view && f->have_image && r->target;
#if KV_DEV
        if (!s->drawing) s->world.debug_lines.clear();
#endif
        if (s->drawing) *layer = s->world.view.layer;
        return s->drawing;
    case Rc3Point::Uploads:
    case Rc3Point::Compute:
        return false; // the CPU reads the world where it is
    case Rc3Point::World:
        if (s->drawing && !world(r, *s, view)) s->drawing = false;
        return false;
    case Rc3Point::Composite:
        if (!s->drawing) return false;
        composite(r, *s);
#if KV_DEV
        debug_lines(r, *s);
#endif
        return false;
    }
    return false;
}

} // namespace

void r3_install() { rc_hook3 = &frame3; }

bool r3_supported() { return true; }

RenderWorld3* r3_world(Renderer* r) {
    if (g_cpu3) return &g_cpu3->world;
    r3_install();
    void* p = alloc_in(r->general, sizeof(Cpu3), alignof(Cpu3));
    if (!p) return nullptr;
    g_cpu3 = new (p) Cpu3();
    if (!rw3_init(g_cpu3->world, r->general)) { KV_ERROR(KV_RB_NAME, "the 3D world could not be made"); return nullptr; }
    Allocator* a = r->general;
    g_cpu3->tris.alloc = a;
    g_cpu3->bin_counts.alloc = g_cpu3->bin_items.alloc = g_cpu3->order.alloc = g_cpu3->group_start.alloc = a;
    g_cpu3->placed.alloc = a;
    g_cpu3->world.frames_in_flight = kFramesInFlight;
    return &g_cpu3->world;
}

} } // namespace kv::KV_RB_NS
