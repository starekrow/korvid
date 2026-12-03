// The CPU renderer's 3D pixels (korvid/renderer-cpu-raster/raster3.h).
#include "korvid/renderer-cpu-raster/raster3.h"
#include <string.h>

namespace kv { namespace rb_cpu {

namespace {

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

inline void texel(const CpuTexture& t, const CpuLuts& lut, i32 x, i32 y, u8 ws, u8 wt, f32 out[4]) {
    const u8* p = t.pixels + ((usize)wrap(y, (i32)t.height, wt) * t.width + (usize)wrap(x, (i32)t.width, ws)) * 4;
    if (t.srgb) {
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

// Repeat, clamp or mirror addressing; linear filters the decoded texels, as a GPU's sRGB sampler does.
void sample(const CpuTexture& t, u8 filter, u8 ws, u8 wt, const CpuLuts& lut, f32 u, f32 v, f32 out[4]) {
    f32 fx = u * (f32)t.width, fy = v * (f32)t.height;
    if (!filter) { texel(t, lut, floor_i(fx), floor_i(fy), ws, wt, out); return; }
    fx -= 0.5f;
    fy -= 0.5f;
    i32 x0 = floor_i(fx), y0 = floor_i(fy);
    f32 wx = fx - (f32)x0, wy = fy - (f32)y0;
    f32 a[4], b[4], c[4], d[4];
    texel(t, lut, x0, y0, ws, wt, a);
    texel(t, lut, x0 + 1, y0, ws, wt, b);
    texel(t, lut, x0, y0 + 1, ws, wt, c);
    texel(t, lut, x0 + 1, y0 + 1, ws, wt, d);
    for (u32 k = 0; k < 4; ++k) {
        f32 top = a[k] + (b[k] - a[k]) * wx, bottom = c[k] + (d[k] - c[k]) * wx;
        out[k] = top + (bottom - top) * wy;
    }
}

void draw_tri(const Cpu3Frame& f, const Cpu3Tri& t, u32 tx, u32 ty, u32 tw, u32 th) {
    i32 x0 = t.x0 > (i32)tx ? t.x0 : (i32)tx, x1 = t.x1 < (i32)(tx + tw) ? t.x1 : (i32)(tx + tw);
    i32 y0 = t.y0 > (i32)ty ? t.y0 : (i32)ty, y1 = t.y1 < (i32)(ty + th) ? t.y1 : (i32)(ty + th);
    if (x0 >= x1 || y0 >= y1) return;
    // E_k(p) = (b - a) x (p - a) for the edge from corner k to k + 1, positive inside; a pixel
    // centre on an edge is in when the edge is a top or a left one. E_k weighs the corner
    // opposite it, k + 2.
    i64 e_row[3], e_dx[3], e_dy[3];
    for (u32 k = 0; k < 3; ++k) {
        i64 ax = t.x[k], ay = t.y[k], bx = t.x[(k + 1) % 3], by = t.y[(k + 1) % 3];
        i64 dx = bx - ax, dy = by - ay;
        bool top_left = dy < 0 || (dy == 0 && dx > 0);
        i64 px = (i64)x0 * 256 + 128, py = (i64)y0 * 256 + 128;
        e_row[k] = dx * (py - ay) - dy * (px - ax) + (top_left ? 0 : -1);
        e_dx[k] = -dy * 256;
        e_dy[k] = dx * 256;
    }
    f64 area = (f64)((i64)(t.x[1] - t.x[0]) * (t.y[2] - t.y[0]) - (i64)(t.y[1] - t.y[0]) * (t.x[2] - t.x[0]));
    if (!(area > 0.0)) return;
    f32 inv_area = (f32)(1.0 / area);
    const CpuLuts& lut = *f.luts;
    for (i32 y = y0; y < y1; ++y) {
        i64 e0 = e_row[0], e1 = e_row[1], e2 = e_row[2];
        for (i32 x = x0; x < x1; ++x, e0 += e_dx[0], e1 += e_dx[1], e2 += e_dx[2]) {
            if ((e0 | e1 | e2) < 0) continue;
            // The corners' weights: corner 0 by the edge opposite it (1 -> 2), and so on.
            f32 b0 = (f32)e1 * inv_area, b1 = (f32)e2 * inv_area, b2 = (f32)e0 * inv_area;
            f32 z = b0 * t.z[0] + b1 * t.z[1] + b2 * t.z[2];
            usize at = (usize)y * f.width + (usize)x;
            if (!(z > f.depth[at])) continue; // reverse-Z: nearer is greater
            f32 iw = b0 * t.iw[0] + b1 * t.iw[1] + b2 * t.iw[2];
            f32 w = 1.0f / iw;
            f32 v[6];
            for (u32 k = 0; k < 6; ++k) v[k] = (b0 * t.a[0][k] + b1 * t.a[1][k] + b2 * t.a[2][k]) * w;
            f32 c[4] = {v[2], v[3], v[4], v[5]};
            if (t.tex.pixels) {
                f32 s[4];
                sample(t.tex, t.filter, t.wrap_s, t.wrap_t, lut, v[0], v[1], s);
                for (u32 k = 0; k < 4; ++k) c[k] *= s[k];
            }
            if (t.mask && c[3] < t.cutoff) continue;
            f32* d = f.color + at * 4;
            d[0] = c[0]; d[1] = c[1]; d[2] = c[2]; d[3] = 1.0f;
            f.depth[at] = z;
        }
        e_row[0] += e_dy[0]; e_row[1] += e_dy[1]; e_row[2] += e_dy[2];
    }
}

} // namespace

void cpu3_raster_tile(const Cpu3Frame& f, const u32* items, u32 count, u32 tx, u32 ty, u32 tw, u32 th) {
    for (u32 y = ty; y < ty + th; ++y) {
        f32* c = f.color + ((usize)y * f.width + tx) * 4;
        f32* d = f.depth + (usize)y * f.width + tx;
        for (u32 x = 0; x < tw; ++x, c += 4) { c[0] = f.clear[0]; c[1] = f.clear[1]; c[2] = f.clear[2]; c[3] = f.clear[3]; d[x] = 0.0f; }
    }
    for (u32 i = 0; i < count; ++i) draw_tri(f, f.tris[items[i]], tx, ty, tw, th);
}

} } // namespace kv::rb_cpu
