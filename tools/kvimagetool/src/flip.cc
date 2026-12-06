// FLIP, the LDR form (Andersson et al., "FLIP: A Difference Evaluator for Alternating Images",
// HPG 2020), written here from the paper: a per-pixel error in [0, 1] between a reference and
// a test picture as seen at `ppd` pixels per degree, from two pipelines.
//
//   color    both pictures, linear, to the opponent space YyCxCz; each channel filtered by its
//            contrast sensitivity function (a sum of Gaussians in degrees of visual angle);
//            back to linear RGB, clamped; to L*a*b*, Hunt-adjusted (a, b scaled by 0.01 L);
//            HyAB distance, raised to 0.7 and remapped through the largest such distance
//            (green against blue) so that 0.95 is reached at 0.4 of it.
//   feature  luminance, filtered by a Gaussian's first and second derivatives (sigma 0.5 x
//            0.082 degrees) for edges and points; the larger difference of their magnitudes,
//            over sqrt 2, raised to 0.5.
//   error    color ^ (1 - feature).
//
// Everything is the engine's math (kv::exp, kv::pow), so the numbers are the same everywhere.
#include "flip.h"
#include "korvid/core/memory.h"
#include "korvid/math/vec2.h" // clampf
#include <string.h>

namespace kv {

namespace {

constexpr f32 kPi = 3.14159265358979f;

f32 srgb_to_linear(f32 c) { return c <= 0.04045f ? c / 12.92f : pow((c + 0.055f) / 1.055f, 2.4f); }

void rgb_to_xyz(const f32 c[3], f32 o[3]) {
    o[0] = 0.4124564f * c[0] + 0.3575761f * c[1] + 0.1804375f * c[2];
    o[1] = 0.2126729f * c[0] + 0.7151522f * c[1] + 0.0721750f * c[2];
    o[2] = 0.0193339f * c[0] + 0.1191920f * c[1] + 0.9503041f * c[2];
}

void xyz_to_rgb(const f32 c[3], f32 o[3]) {
    o[0] = 3.2404542f * c[0] - 1.5371385f * c[1] - 0.4985314f * c[2];
    o[1] = -0.9692660f * c[0] + 1.8760108f * c[1] + 0.0415560f * c[2];
    o[2] = 0.0556434f * c[0] - 0.2040259f * c[1] + 1.0572252f * c[2];
}

// The reference white: linear RGB (1, 1, 1) in XYZ.
void white(f32 w[3]) {
    const f32 one[3] = {1.0f, 1.0f, 1.0f};
    rgb_to_xyz(one, w);
}

void xyz_to_ycxcz(const f32 c[3], const f32 w[3], f32 o[3]) {
    f32 x = c[0] / w[0], y = c[1] / w[1], z = c[2] / w[2];
    o[0] = 116.0f * y - 16.0f;
    o[1] = 500.0f * (x - y);
    o[2] = 200.0f * (y - z);
}

void ycxcz_to_xyz(const f32 c[3], const f32 w[3], f32 o[3]) {
    f32 y = (c[0] + 16.0f) / 116.0f;
    o[1] = y * w[1];
    o[0] = (c[1] / 500.0f + y) * w[0];
    o[2] = (y - c[2] / 200.0f) * w[2];
}

f32 lab_f(f32 t) {
    const f32 d = 6.0f / 29.0f;
    return t > d * d * d ? pow(t, 1.0f / 3.0f) : t / (3.0f * d * d) + 4.0f / 29.0f;
}

void xyz_to_lab(const f32 c[3], const f32 w[3], f32 o[3]) {
    f32 fx = lab_f(c[0] / w[0]), fy = lab_f(c[1] / w[1]), fz = lab_f(c[2] / w[2]);
    o[0] = 116.0f * fy - 16.0f;
    o[1] = 500.0f * (fx - fy);
    o[2] = 200.0f * (fy - fz);
}

// Linear RGB, clamped, to Hunt-adjusted L*a*b*.
void hunt_lab(const f32 rgb[3], const f32 w[3], f32 o[3]) {
    f32 c[3] = {clampf(rgb[0], 0.0f, 1.0f), clampf(rgb[1], 0.0f, 1.0f), clampf(rgb[2], 0.0f, 1.0f)};
    f32 xyz[3];
    rgb_to_xyz(c, xyz);
    xyz_to_lab(xyz, w, o);
    o[1] *= 0.01f * o[0];
    o[2] *= 0.01f * o[0];
}

f32 hyab(const f32 a[3], const f32 b[3]) {
    f32 da = a[1] - b[1], db = a[2] - b[2];
    return fabs(a[0] - b[0]) + sqrt(da * da + db * db);
}

// A 1D kernel, `radius` each side, of exp(-pi^2 x^2 / b), x in degrees.
void gauss_1d(f32* k, i32 radius, f32 ppd, f32 b) {
    for (i32 i = -radius; i <= radius; ++i) {
        f32 x = (f32)i / ppd;
        k[i + radius] = exp(-kPi * kPi * x * x / b);
    }
}

// `src` (one channel) convolved with k (x) k, clamped at the edges, into `dst`.
void separable(const f32* src, f32* dst, f32* tmp, u32 w, u32 h, const f32* k, i32 radius) {
    for (u32 y = 0; y < h; ++y)
        for (u32 x = 0; x < w; ++x) {
            f32 s = 0.0f;
            for (i32 i = -radius; i <= radius; ++i) {
                i32 xx = (i32)x + i;
                xx = xx < 0 ? 0 : xx >= (i32)w ? (i32)w - 1 : xx;
                s += src[(usize)y * w + (usize)xx] * k[i + radius];
            }
            tmp[(usize)y * w + x] = s;
        }
    for (u32 y = 0; y < h; ++y)
        for (u32 x = 0; x < w; ++x) {
            f32 s = 0.0f;
            for (i32 i = -radius; i <= radius; ++i) {
                i32 yy = (i32)y + i;
                yy = yy < 0 ? 0 : yy >= (i32)h ? (i32)h - 1 : yy;
                s += tmp[(usize)yy * w + x] * k[i + radius];
            }
            dst[(usize)y * w + x] = s;
        }
}

// The contrast sensitivity filters: for each of Y, Cx, Cz, two Gaussians (a1, b1), (a2, b2).
struct Csf { f32 a1, b1, a2, b2; };
const Csf k_csf[3] = {{1.0f, 0.0047f, 0.0f, 1e-5f}, {1.0f, 0.0053f, 0.0f, 1e-5f}, {34.1f, 0.04f, 13.5f, 0.025f}};

// A picture's three channels, filtered: YCxCz in, YCxCz out. False when the allocator refuses.
bool csf_filter(Allocator* a, const f32* in[3], f32* out[3], u32 w, u32 h, f32 ppd) {
    usize n = (usize)w * h;
    f32* tmp = (f32*)alloc_in(a, n * 4);
    f32* part = (f32*)alloc_in(a, n * 4);
    bool ok = tmp && part;
    for (u32 c = 0; ok && c < 3; ++c) {
        const Csf& f = k_csf[c];
        f32 bmax = f.b1 > f.b2 ? f.b1 : f.b2;
        i32 radius = (i32)ceil(3.0f * sqrt(bmax / (2.0f * kPi * kPi)) * ppd);
        f32* k1 = (f32*)alloc_in(a, (usize)(2 * radius + 1) * 4);
        f32* k2 = (f32*)alloc_in(a, (usize)(2 * radius + 1) * 4);
        if (!k1 || !k2) {
            free_in(a, k1, (usize)(2 * radius + 1) * 4);
            free_in(a, k2, (usize)(2 * radius + 1) * 4);
            ok = false;
            break;
        }
        gauss_1d(k1, radius, ppd, f.b1);
        gauss_1d(k2, radius, ppd, f.b2);
        f32 s1 = 0.0f, s2 = 0.0f;
        for (i32 i = 0; i <= 2 * radius; ++i) { s1 += k1[i]; s2 += k2[i]; }
        f32 c1 = f.a1 * sqrt(kPi / f.b1), c2 = f.a2 * sqrt(kPi / f.b2);
        f32 total = c1 * s1 * s1 + c2 * s2 * s2; // the 2D kernel's sum: normalized to 1
        separable(in[c], out[c], tmp, w, h, k1, radius);
        for (usize i = 0; i < n; ++i) out[c][i] *= c1 / total;
        if (f.a2 > 0.0f) {
            separable(in[c], part, tmp, w, h, k2, radius);
            for (usize i = 0; i < n; ++i) out[c][i] += part[i] * (c2 / total);
        }
        free_in(a, k1, (usize)(2 * radius + 1) * 4);
        free_in(a, k2, (usize)(2 * radius + 1) * 4);
    }
    free_in(a, tmp, n * 4);
    free_in(a, part, n * 4);
    return ok;
}

// The feature detectors on luminance: edge and point magnitudes per pixel. False when the
// allocator refuses.
bool features(Allocator* a, const f32* lum, f32* edge, f32* point, u32 w, u32 h, f32 ppd) {
    f32 sigma = 0.5f * 0.082f * ppd;
    i32 radius = (i32)ceil(3.0f * sigma);
    u32 side = (u32)(2 * radius + 1);
    usize kn = (usize)side * side;
    f32* ke = (f32*)alloc_in(a, kn * 4); // x-direction edge kernel
    f32* kp = (f32*)alloc_in(a, kn * 4); // x-direction point kernel
    if (!ke || !kp) { free_in(a, ke, kn * 4); free_in(a, kp, kn * 4); return false; }
    f32 pe = 0.0f, ne = 0.0f, pp = 0.0f, np = 0.0f;
    for (i32 y = -radius; y <= radius; ++y)
        for (i32 x = -radius; x <= radius; ++x) {
            f32 g = exp(-(f32)(x * x + y * y) / (2.0f * sigma * sigma));
            f32 e = -(f32)x * g, p = ((f32)(x * x) / (sigma * sigma) - 1.0f) * g;
            usize i = (usize)(y + radius) * side + (usize)(x + radius);
            ke[i] = e;
            kp[i] = p;
            if (e > 0.0f) pe += e; else ne -= e;
            if (p > 0.0f) pp += p; else np -= p;
        }
    // Positive weights sum to 1, negative to -1.
    for (usize i = 0; i < kn; ++i) {
        ke[i] = ke[i] > 0.0f ? ke[i] / pe : ke[i] / ne;
        kp[i] = kp[i] > 0.0f ? kp[i] / pp : kp[i] / np;
    }
    for (u32 y = 0; y < h; ++y)
        for (u32 x = 0; x < w; ++x) {
            f32 ex = 0.0f, ey = 0.0f, px = 0.0f, py = 0.0f;
            for (i32 j = -radius; j <= radius; ++j) {
                i32 yy = (i32)y + j;
                yy = yy < 0 ? 0 : yy >= (i32)h ? (i32)h - 1 : yy;
                for (i32 i = -radius; i <= radius; ++i) {
                    i32 xx = (i32)x + i;
                    xx = xx < 0 ? 0 : xx >= (i32)w ? (i32)w - 1 : xx;
                    f32 v = lum[(usize)yy * w + (usize)xx];
                    usize kx = (usize)(j + radius) * side + (usize)(i + radius); // the kernel along x
                    usize ky = (usize)(i + radius) * side + (usize)(j + radius); // transposed: along y
                    ex += v * ke[kx]; ey += v * ke[ky];
                    px += v * kp[kx]; py += v * kp[ky];
                }
            }
            edge[(usize)y * w + x] = sqrt(ex * ex + ey * ey);
            point[(usize)y * w + x] = sqrt(px * px + py * py);
        }
    free_in(a, ke, kn * 4);
    free_in(a, kp, kn * 4);
    return true;
}

void sort_floats(f32* v, usize n) {
    // A heap sort: no allocation, any n.
    auto sift = [&](usize i, usize end) {
        for (;;) {
            usize c = 2 * i + 1;
            if (c >= end) return;
            if (c + 1 < end && v[c + 1] > v[c]) ++c;
            if (!(v[c] > v[i])) return;
            f32 t = v[i]; v[i] = v[c]; v[c] = t;
            i = c;
        }
    };
    for (usize i = n / 2; i-- > 0;) sift(i, n);
    for (usize end = n; end-- > 1;) {
        f32 t = v[0]; v[0] = v[end]; v[end] = t;
        sift(0, end);
    }
}

} // namespace

bool flip_measure(Allocator* a, const u8* ref, const u8* test, u32 w, u32 h, f32 ppd, FlipResult* out, f32* map) {
    usize n = (usize)w * h;
    f32 wt[3];
    white(wt);
    // Both pictures in YCxCz, and their luminance (Y / Yn) for the features.
    // Every picture-sized buffer had first: one refused, all are given back.
    f32* chan[2][3] = {};
    f32* filt[2][3] = {};
    f32* lum[2] = {};
    f32* edge[2] = {};
    f32* point[2] = {};
    f32* err = nullptr;
    auto free_all = [&] {
        for (u32 p = 0; p < 2; ++p) {
            for (u32 c = 0; c < 3; ++c) { free_in(a, chan[p][c], n * 4); free_in(a, filt[p][c], n * 4); }
            free_in(a, lum[p], n * 4);
            free_in(a, edge[p], n * 4);
            free_in(a, point[p], n * 4);
        }
        free_in(a, err, n * 4);
    };
    bool had = true;
    for (u32 p = 0; p < 2; ++p) {
        for (u32 c = 0; c < 3; ++c) {
            chan[p][c] = (f32*)alloc_in(a, n * 4);
            filt[p][c] = (f32*)alloc_in(a, n * 4);
            had = had && chan[p][c] && filt[p][c];
        }
        lum[p] = (f32*)alloc_in(a, n * 4);
        edge[p] = (f32*)alloc_in(a, n * 4);
        point[p] = (f32*)alloc_in(a, n * 4);
        had = had && lum[p] && edge[p] && point[p];
    }
    err = (f32*)alloc_in(a, n * 4);
    if (!had || !err) { free_all(); return false; }
    for (u32 p = 0; p < 2; ++p) {
        const u8* src = p ? test : ref;
        for (usize i = 0; i < n; ++i) {
            f32 rgb[3] = {srgb_to_linear(src[i * 3] / 255.0f), srgb_to_linear(src[i * 3 + 1] / 255.0f), srgb_to_linear(src[i * 3 + 2] / 255.0f)};
            f32 xyz[3], y[3];
            rgb_to_xyz(rgb, xyz);
            xyz_to_ycxcz(xyz, wt, y);
            chan[p][0][i] = y[0]; chan[p][1][i] = y[1]; chan[p][2][i] = y[2];
            lum[p][i] = (y[0] + 16.0f) / 116.0f;
        }
        const f32* in[3] = {chan[p][0], chan[p][1], chan[p][2]};
        if (!csf_filter(a, in, filt[p], w, h, ppd)) { free_all(); return false; }
    }
    // The largest color distance: green against blue.
    f32 g[3] = {0, 1, 0}, b[3] = {0, 0, 1}, lg[3], lb[3];
    hunt_lab(g, wt, lg);
    hunt_lab(b, wt, lb);
    const f32 qc = 0.7f, pc = 0.4f, pt = 0.95f;
    f32 cmax = pow(hyab(lg, lb), qc);
    for (u32 p = 0; p < 2; ++p)
        if (!features(a, lum[p], edge[p], point[p], w, h, ppd)) { free_all(); return false; }
    f64 sum = 0.0;
    for (usize i = 0; i < n; ++i) {
        f32 lab[2][3];
        for (u32 p = 0; p < 2; ++p) {
            f32 y[3] = {filt[p][0][i], filt[p][1][i], filt[p][2][i]}, xyz[3], rgb[3];
            ycxcz_to_xyz(y, wt, xyz);
            xyz_to_rgb(xyz, rgb);
            hunt_lab(rgb, wt, lab[p]);
        }
        f32 e = pow(hyab(lab[0], lab[1]), qc);
        e = e < pc * cmax ? e * (pt / (pc * cmax)) : pt + (e - pc * cmax) / (cmax - pc * cmax) * (1.0f - pt);
        f32 df = fabs(edge[0][i] - edge[1][i]);
        f32 dp = fabs(point[0][i] - point[1][i]);
        f32 f = pow((df > dp ? df : dp) / sqrt(2.0f), 0.5f);
        f32 v = pow(clampf(e, 0.0f, 1.0f), 1.0f - clampf(f, 0.0f, 1.0f));
        err[i] = v;
        if (map) map[i] = v;
        sum += v;
    }
    out->mean = (f32)(sum / (f64)n);
    sort_floats(err, n);
    usize i99 = (usize)((f64)(n - 1) * 0.99), i999 = (usize)((f64)(n - 1) * 0.999);
    out->p99 = err[i99];
    out->p999 = err[i999];
    out->max = err[n - 1];
    free_all();
    return true;
}

} // namespace kv
