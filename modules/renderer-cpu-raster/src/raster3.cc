// The CPU renderer's 3D pixels (korvid/renderer-cpu-raster/raster3.h): visibility.
#include "korvid/renderer-cpu-raster/raster3.h"
#include <string.h>

namespace kv { namespace rb_cpu {

namespace {

// The standard 4x sample positions, in 1/256 pixel from the pixel's centre (a GPU's).
constexpr i32 kOffsets4[4][2] = {{-32, -96}, {96, -32}, {-96, 32}, {32, 96}};

inline i32 floor_i(f32 v) { i32 i = (i32)v; return (f32)i > v ? i - 1 : i; }
inline i32 wrap(i32 i, i32 n, u8 mode) {
    if (mode == 1) return i < 0 ? 0 : i >= n ? n - 1 : i;           // clamp
    if (mode == 2) {                                                  // mirror: 0..n-1, n-1..0, ...
        i32 p = 2 * n, m = i % p;
        m = m < 0 ? m + p : m;
        return m < n ? m : p - 1 - m;
    }
    i32 m = i % n;
    return m < 0 ? m + n : m;
}

inline void texel(const u8* pixels, u32 width, u32 height, bool srgb, const CpuLuts& lut, i32 x, i32 y, u8 ws, u8 wt, f32 out[4]) {
    const u8* p = pixels + ((usize)wrap(y, (i32)height, wt) * width + (usize)wrap(x, (i32)width, ws)) * 4;
    if (srgb) {
        out[0] = (f32)lut.decode[p[0]] * (1.0f / 65535.0f);
        out[1] = (f32)lut.decode[p[1]] * (1.0f / 65535.0f);
        out[2] = (f32)lut.decode[p[2]] * (1.0f / 65535.0f);
    } else {
        out[0] = (f32)p[0] * (1.0f / 255.0f);
        out[1] = (f32)p[1] * (1.0f / 255.0f);
        out[2] = (f32)p[2] * (1.0f / 255.0f);
    }
    out[3] = (f32)p[3] * (1.0f / 255.0f);
}

// One level, nearest or linear; linear filters the decoded texels, as a GPU's sRGB sampler does.
void sample_level(const u8* pixels, u32 width, u32 height, bool srgb, u8 filter, u8 ws, u8 wt, const CpuLuts& lut, f32 u, f32 v, f32 out[4]) {
    f32 fx = u * (f32)width, fy = v * (f32)height;
    if (!filter) { texel(pixels, width, height, srgb, lut, floor_i(fx), floor_i(fy), ws, wt, out); return; }
    fx -= 0.5f;
    fy -= 0.5f;
    i32 x0 = floor_i(fx), y0 = floor_i(fy);
    f32 wx = fx - (f32)x0, wy = fy - (f32)y0;
    f32 a[4], b[4], c[4], d[4];
    texel(pixels, width, height, srgb, lut, x0, y0, ws, wt, a);
    texel(pixels, width, height, srgb, lut, x0 + 1, y0, ws, wt, b);
    texel(pixels, width, height, srgb, lut, x0, y0 + 1, ws, wt, c);
    texel(pixels, width, height, srgb, lut, x0 + 1, y0 + 1, ws, wt, d);
    for (u32 k = 0; k < 4; ++k) {
        f32 top = a[k] + (b[k] - a[k]) * wx, bottom = c[k] + (d[k] - c[k]) * wx;
        out[k] = top + (bottom - top) * wy;
    }
}

// The edge functions of a triangle at pixel (x, y)'s centre: E_k for the edge from corner k to
// k + 1, positive inside, a top or left edge's centre counted in; and their change a pixel
// across and down.
struct Edges {
    i64 e[3], dx[3], dy[3];
    i64 sx[3], sy[3]; // their change a 1/256 pixel across and down
};

Edges edges_at(const Cpu3Tri& t, i32 x, i32 y) {
    Edges o;
    for (u32 k = 0; k < 3; ++k) {
        i64 ax = t.x[k], ay = t.y[k], bx = t.x[(k + 1) % 3], by = t.y[(k + 1) % 3];
        i64 dx = bx - ax, dy = by - ay;
        bool top_left = dy < 0 || (dy == 0 && dx > 0);
        i64 px = (i64)x * 256 + 128, py = (i64)y * 256 + 128;
        o.e[k] = dx * (py - ay) - dy * (px - ax) + (top_left ? 0 : -1);
        o.dx[k] = -dy * 256;
        o.dy[k] = dx * 256;
        o.sx[k] = -dy;
        o.sy[k] = dx;
    }
    return o;
}

f32 inv_area_of(const Cpu3Tri& t) {
    f64 area = (f64)((i64)(t.x[1] - t.x[0]) * (t.y[2] - t.y[0]) - (i64)(t.y[1] - t.y[0]) * (t.x[2] - t.x[0]));
    return area > 0.0 ? (f32)(1.0 / area) : 0.0f;
}

// log2 for the level of detail: the exponent and a cubic in the mantissa (within 0.01), the
// same bits on every machine.
f32 log2_lod(f32 x) {
    if (!(x > 0.0f)) return -32.0f;
    u32 bits;
    memcpy(&bits, &x, 4);
    i32 e = (i32)((bits >> 23) & 0xFF) - 127;
    bits = (bits & 0x007FFFFFu) | 0x3F800000u;
    f32 m;
    memcpy(&m, &bits, 4); // [1, 2)
    f32 t = m - 1.0f;
    return (f32)e + t * (1.4425449f + t * (-0.7181452f + t * 0.2742420f));
}

// A mask's alpha at a pixel's centre (b): the base map's uv and the color's alpha, the level of
// detail from the uv's change across the pixel.
f32 mask_alpha(const Cpu3Tri& t, const CpuLuts& lut, const f32 b[3], const f32 db_dx[3], const f32 db_dy[3]) {
    f32 iw = b[0] * t.iw[0] + b[1] * t.iw[1] + b[2] * t.iw[2];
    f32 w = 1.0f / iw;
    f32 u = (b[0] * t.a[0][0] + b[1] * t.a[1][0] + b[2] * t.a[2][0]) * w;
    f32 v = (b[0] * t.a[0][1] + b[1] * t.a[1][1] + b[2] * t.a[2][1]) * w;
    f32 alpha = (b[0] * t.a[0][5] + b[1] * t.a[1][5] + b[2] * t.a[2][5]) * w;
    if (!t.tex || !t.tex->base.pixels) return alpha;
    f32 s[4];
    if (!t.sampler.mips) {
        cpu3_sample0(t.tex->base, t.sampler.min, t.sampler.wrap_s, t.sampler.wrap_t, lut, u, v, s);
        return alpha * s[3];
    }
    f32 diw_x = db_dx[0] * t.iw[0] + db_dx[1] * t.iw[1] + db_dx[2] * t.iw[2];
    f32 diw_y = db_dy[0] * t.iw[0] + db_dy[1] * t.iw[1] + db_dy[2] * t.iw[2];
    f32 dux = ((db_dx[0] * t.a[0][0] + db_dx[1] * t.a[1][0] + db_dx[2] * t.a[2][0]) - u * diw_x) * w;
    f32 dvx = ((db_dx[0] * t.a[0][1] + db_dx[1] * t.a[1][1] + db_dx[2] * t.a[2][1]) - v * diw_x) * w;
    f32 duy = ((db_dy[0] * t.a[0][0] + db_dy[1] * t.a[1][0] + db_dy[2] * t.a[2][0]) - u * diw_y) * w;
    f32 dvy = ((db_dy[0] * t.a[0][1] + db_dy[1] * t.a[1][1] + db_dy[2] * t.a[2][1]) - v * diw_y) * w;
    cpu3_sample(*t.tex, t.sampler, lut, u, v, dux, dvx, duy, dvy, s);
    return alpha * s[3];
}

void draw_tri(const Cpu3Frame& f, const Cpu3Tri& t, u32 index, u32 tx, u32 ty, u32 tw, u32 th) {
    i32 x0 = t.x0 > (i32)tx ? t.x0 : (i32)tx, x1 = t.x1 < (i32)(tx + tw) ? t.x1 : (i32)(tx + tw);
    i32 y0 = t.y0 > (i32)ty ? t.y0 : (i32)ty, y1 = t.y1 < (i32)(ty + th) ? t.y1 : (i32)(ty + th);
    if (x0 >= x1 || y0 >= y1) return;
    f32 inv_area = inv_area_of(t);
    if (!(inv_area > 0.0f)) return;
    Edges g = edges_at(t, x0, y0);
    // The weights' change a pixel across and down: E_k weighs the corner opposite it, k + 2.
    f32 db_dx[3] = {(f32)g.dx[1] * inv_area, (f32)g.dx[2] * inv_area, (f32)g.dx[0] * inv_area};
    f32 db_dy[3] = {(f32)g.dy[1] * inv_area, (f32)g.dy[2] * inv_area, (f32)g.dy[0] * inv_area};
    const CpuLuts& lut = *f.luts;
    const u32 n = f.samples;
    i64 e_row[3] = {g.e[0], g.e[1], g.e[2]};
    for (i32 y = y0; y < y1; ++y) {
        i64 e0 = e_row[0], e1 = e_row[1], e2 = e_row[2];
        for (i32 x = x0; x < x1; ++x, e0 += g.dx[0], e1 += g.dx[1], e2 += g.dx[2]) {
            usize at = ((usize)y * f.width + (usize)x) * n;
            if (n == 1) {
                if ((e0 | e1 | e2) < 0) continue;
                // The corners' weights: corner 0 by the edge opposite it (1 -> 2), and so on.
                f32 b0 = (f32)e1 * inv_area, b1 = (f32)e2 * inv_area, b2 = (f32)e0 * inv_area;
                f32 z = b0 * t.z[0] + b1 * t.z[1] + b2 * t.z[2];
                if (!(z > f.depth[at])) continue; // reverse-Z: nearer is greater
                if (t.mask) {
                    f32 b[3] = {b0, b1, b2};
                    if (mask_alpha(t, lut, b, db_dx, db_dy) < t.cutoff) continue;
                }
                f.depth[at] = z;
                f.tri[at] = index;
                continue;
            }
            // Four samples: each its own coverage and depth; the mask tested once, at the centre.
            u32 covered = 0;
            f32 zs[kCpu3MaxSamples];
            for (u32 s = 0; s < n; ++s) {
                i64 ox = kOffsets4[s][0], oy = kOffsets4[s][1];
                i64 s0 = e0 + ox * g.sx[0] + oy * g.sy[0], s1 = e1 + ox * g.sx[1] + oy * g.sy[1], s2 = e2 + ox * g.sx[2] + oy * g.sy[2];
                if ((s0 | s1 | s2) < 0) continue;
                f32 z = ((f32)s1 * inv_area) * t.z[0] + ((f32)s2 * inv_area) * t.z[1] + ((f32)s0 * inv_area) * t.z[2];
                if (!(z > f.depth[at + s])) continue;
                zs[s] = z;
                covered |= 1u << s;
            }
            if (!covered) continue;
            if (t.mask) {
                // Alpha to coverage: the alpha's change across the pixel from its neighbours',
                // as a GPU's fwidth takes it from the quad's.
                f32 b[3] = {(f32)e1 * inv_area, (f32)e2 * inv_area, (f32)e0 * inv_area};
                f32 bx[3] = {b[0] + db_dx[0], b[1] + db_dx[1], b[2] + db_dx[2]};
                f32 by[3] = {b[0] + db_dy[0], b[1] + db_dy[1], b[2] + db_dy[2]};
                f32 a0 = mask_alpha(t, lut, b, db_dx, db_dy);
                f32 ax = mask_alpha(t, lut, bx, db_dx, db_dy), ay = mask_alpha(t, lut, by, db_dx, db_dy);
                f32 fw = (ax > a0 ? ax - a0 : a0 - ax) + (ay > a0 ? ay - a0 : a0 - ay);
                f32 a = (a0 - t.cutoff) / (fw > 1e-4f ? fw : 1e-4f) + 0.5f;
                a = a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a;
                u32 k = (u32)(a * (f32)n + 0.5f);
                if (k == 0) continue;
                covered &= (1u << k) - 1u;
                if (!covered) continue;
            }
            for (u32 s = 0; s < n; ++s)
                if (covered & (1u << s)) { f.depth[at + s] = zs[s]; f.tri[at + s] = index; }
        }
        e_row[0] += g.dy[0]; e_row[1] += g.dy[1]; e_row[2] += g.dy[2];
    }
}

} // namespace

u32 cpu3_coverage(const Cpu3Frame& f, const Cpu3Tri& t, i32 x, i32 y) {
    f32 inv_area = inv_area_of(t);
    if (!(inv_area > 0.0f)) return 0;
    Edges g = edges_at(t, x, y);
    const u32 n = f.samples;
    usize at = ((usize)y * f.width + (usize)x) * n;
    u32 covered = 0;
    for (u32 s = 0; s < n; ++s) {
        i64 ox = n == 1 ? 0 : kOffsets4[s][0], oy = n == 1 ? 0 : kOffsets4[s][1];
        i64 s0 = g.e[0] + ox * g.sx[0] + oy * g.sy[0], s1 = g.e[1] + ox * g.sx[1] + oy * g.sy[1], s2 = g.e[2] + ox * g.sx[2] + oy * g.sy[2];
        if ((s0 | s1 | s2) < 0) continue;
        f32 z = ((f32)s1 * inv_area) * t.z[0] + ((f32)s2 * inv_area) * t.z[1] + ((f32)s0 * inv_area) * t.z[2];
        if (z > f.depth[at + s]) covered |= 1u << s; // reverse-Z: nearer is greater
    }
    return covered;
}

void cpu3_sample0(const CpuTexture& t, u8 filter, u8 ws, u8 wt, const CpuLuts& lut, f32 u, f32 v, f32 out[4]) {
    sample_level(t.pixels, t.width, t.height, t.srgb, filter, ws, wt, lut, u, v, out);
}

namespace {

// Trilinear at `lod`: the two levels about it, each linear, blended; past level 0 only.
void trilinear(const Cpu3Texture& t, const Cpu3Sampler& s, const CpuLuts& lut, f32 u, f32 v, f32 lod, f32 out[4]) {
    const CpuTexture& b = t.base;
    f32 top = (f32)(t.levels - 1);
    f32 l = lod < top ? lod : top;
    i32 l0 = floor_i(l);
    f32 frac = l - (f32)l0;
    i32 l1 = l0 + 1 < (i32)t.levels ? l0 + 1 : l0;
    u32 w0 = b.width >> l0, h0 = b.height >> l0, w1 = b.width >> l1, h1 = b.height >> l1;
    w0 = w0 ? w0 : 1; h0 = h0 ? h0 : 1; w1 = w1 ? w1 : 1; h1 = h1 ? h1 : 1;
    f32 a[4], c[4];
    sample_level(t.level[l0], w0, h0, b.srgb, 1, s.wrap_s, s.wrap_t, lut, u, v, a);
    if (frac == 0.0f || l1 == l0) { for (u32 k = 0; k < 4; ++k) out[k] = a[k]; return; }
    sample_level(t.level[l1], w1, h1, b.srgb, 1, s.wrap_s, s.wrap_t, lut, u, v, c);
    for (u32 k = 0; k < 4; ++k) out[k] = a[k] + (c[k] - a[k]) * frac;
}

f32 sqrt_f(f32 x) { return __builtin_sqrtf(x); } // IEEE, the same bits everywhere

} // namespace

void cpu3_sample(const Cpu3Texture& t, const Cpu3Sampler& s, const CpuLuts& lut, f32 u, f32 v, f32 dux, f32 dvx, f32 duy, f32 dvy, f32 out[4]) {
    const CpuTexture& b = t.base;
    if (!b.pixels) { out[0] = out[1] = out[2] = out[3] = 1.0f; return; }
    f32 W = (f32)b.width, H = (f32)b.height;
    f32 lx2 = dux * dux * W * W + dvx * dvx * H * H, ly2 = duy * duy * W * W + dvy * dvy * H * H;
    f32 major2 = lx2 > ly2 ? lx2 : ly2, minor2 = lx2 > ly2 ? ly2 : lx2;
    f32 lod = 0.5f * log2_lod(major2);
    if (!(lod > 0.0f) || !s.mips || t.levels < 2) {
        u8 filter = lod > 0.0f ? s.min : s.mag;
        sample_level(b.pixels, b.width, b.height, b.srgb, filter, s.wrap_s, s.wrap_t, lut, u, v, out);
        return;
    }
    // Anisotropic: probes along the long axis, as many as it is longer than the short one (at
    // most 8), each trilinear at the level of the long axis over their number.
    f32 major = sqrt_f(major2), minor = sqrt_f(minor2);
    f32 ratio = minor > 0.0f ? major / minor : 8.0f;
    ratio = ratio < 1.0f ? 1.0f : ratio > 8.0f ? 8.0f : ratio;
    u32 n = (u32)ratio;
    n = (f32)n < ratio ? n + 1 : n;
    n = n > 8 ? 8 : n;
    if (n <= 1) { trilinear(t, s, lut, u, v, lod, out); return; }
    f32 alod = 0.5f * log2_lod(major2 / (ratio * ratio));
    f32 au = lx2 > ly2 ? dux : duy, av = lx2 > ly2 ? dvx : dvy;
    f32 sum[4] = {0, 0, 0, 0}, c[4];
    for (u32 i = 0; i < n; ++i) {
        f32 o = ((f32)i + 0.5f) / (f32)n - 0.5f;
        if (alod > 0.0f) trilinear(t, s, lut, u + au * o, v + av * o, alod, c);
        else sample_level(b.pixels, b.width, b.height, b.srgb, 1, s.wrap_s, s.wrap_t, lut, u + au * o, v + av * o, c);
        for (u32 k = 0; k < 4; ++k) sum[k] += c[k];
    }
    for (u32 k = 0; k < 4; ++k) out[k] = sum[k] * (1.0f / (f32)n);
}

void cpu3_bary(const Cpu3Tri& t, i32 x, i32 y, f32 b[3], f32 dbdx[3], f32 dbdy[3]) {
    f32 inv_area = inv_area_of(t);
    Edges g = edges_at(t, x, y);
    b[0] = (f32)g.e[1] * inv_area; b[1] = (f32)g.e[2] * inv_area; b[2] = (f32)g.e[0] * inv_area;
    dbdx[0] = (f32)g.dx[1] * inv_area; dbdx[1] = (f32)g.dx[2] * inv_area; dbdx[2] = (f32)g.dx[0] * inv_area;
    dbdy[0] = (f32)g.dy[1] * inv_area; dbdy[1] = (f32)g.dy[2] * inv_area; dbdy[2] = (f32)g.dy[0] * inv_area;
}

void cpu3_raster_tile(const Cpu3Frame& f, const u32* items, u32 count, u32 tx, u32 ty, u32 tw, u32 th) {
    const u32 n = f.samples;
    for (u32 y = ty; y < ty + th; ++y) {
        usize at = ((usize)y * f.width + tx) * n;
        for (u32 i = 0; i < tw * n; ++i) { f.depth[at + i] = 0.0f; f.tri[at + i] = kCpu3NoTri; }
    }
    for (u32 i = 0; i < count; ++i) draw_tri(f, f.tris[items[i]], items[i], tx, ty, tw, th);
}

} } // namespace kv::rb_cpu
