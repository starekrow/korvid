// renderer-cpu-raster: the CPU renderer's 3D pixels (render3; docs/PRDs/3D-Slice-1-PRD.md and
// docs/PRDs/3D-Slice-2-PRD.md, "The CPU renderer"): triangles set up in the world image's
// pixels, drawn a 64 x 64 tile at a time with fixed-point edge functions (1/256 pixel) and the
// top-left rule, depth-tested reverse-Z. What it draws is visibility: each sample's depth and
// the triangle there (1 sample a pixel at its centre, or 4 at the standard 4x positions); a
// mask material's alpha is tested once a pixel, at its centre. renderer-cpu shades what is
// visible with the engine's math. One build of it on every instruction set, so every path draws
// the same bytes. Its own source, called only from renderer-cpu's 3D half, so a program without
// render3 links none of it.
#pragma once
#include "korvid/renderer-cpu-raster/raster.h"

namespace kv { namespace rb_cpu {

constexpr u32 kCpu3NoTri = 0xFFFFFFFFu;
constexpr u32 kCpu3MaxSamples = 4;

// A texture as 3D sampling sees it: its levels, largest first (level 0 the CpuTexture's).
struct Cpu3Texture {
    CpuTexture base;               // pixels null: no texture
    const u8*  level[16] = {};     // level 0 is base.pixels
    u32        levels = 0;
};

// How a map is sampled: filters (0 nearest, 1 linear), the min filter's mips (0 level 0 alone,
// 1 trilinear), the wraps (0 repeat, 1 clamp, 2 mirror).
struct Cpu3Sampler {
    u8 mag = 1, min = 1, mips = 0, wrap_s = 0, wrap_t = 0;
};

// One triangle, ready to rasterize: wound so its inside is positive.
struct Cpu3Tri {
    i32 x[3], y[3];     // corners in 1/256 pixel of the world image
    i32 x0, y0, x1, y1; // the pixels it may touch, [x0, x1) x [y0, y1)
    f32 z[3];           // depth (reverse-Z: 1 near, 0 far)
    f32 iw[3];          // 1 / w
    f32 a[3][6];        // u, v (the base map's, transformed), r, g, b, a at each corner, times its 1 / w; the color linear, the material's factor in it
    // A mask material's test: the base map's alpha times the color's against the cutoff.
    const Cpu3Texture* tex = nullptr;
    Cpu3Sampler sampler;
    u8  mask = 0;
    f32 cutoff = 0.5f;
};

// A world image's tiles: its triangles and its visibility, `samples` a pixel.
struct Cpu3Frame {
    const Cpu3Tri* tris = nullptr;
    const CpuLuts* luts = nullptr;
    f32*           depth = nullptr; // width * height * samples
    u32*           tri = nullptr;   // likewise: the triangle at each sample, or kCpu3NoTri
    u32            width = 0, height = 0;
    u32            samples = 1;     // 1 or 4
};

// The tile (tx, ty) tw x th: cleared, then its triangles drawn in order.
void cpu3_raster_tile(const Cpu3Frame& frame, const u32* items, u32 count, u32 tx, u32 ty, u32 tw, u32 th);

// A blended triangle's coverage of pixel (x, y) (3D slice 5): the samples (of frame.samples) it
// covers, by the visibility's edges and positions, whose depth is nearer than the frame's there,
// as a mask; nothing is written. With one sample, the pixel's centre.
u32 cpu3_coverage(const Cpu3Frame& frame, const Cpu3Tri& t, i32 x, i32 y);

// A triangle's weights at the centre of pixel (x, y), exactly as the raster has them (corner k
// by the edge opposite it), and their change a pixel across and a pixel down.
void cpu3_bary(const Cpu3Tri& t, i32 x, i32 y, f32 b[3], f32 dbdx[3], f32 dbdy[3]);

// A texel at (u, v), the uv's change a pixel across (dux, dvx) and down (duy, dvy) giving the
// level of detail: mag below level 0 and min above, as a GPU's sampler; with mips, trilinear,
// and anisotropic up to 8 probes along the footprint's long axis; linear filters decoded
// texels. White without a texture.
void cpu3_sample(const Cpu3Texture& t, const Cpu3Sampler& s, const CpuLuts& lut, f32 u, f32 v, f32 dux, f32 dvx, f32 duy, f32 dvy, f32 out[4]);

// Level 0 alone, nearest (filter 0) or linear (1): slice 1's sampling, kept exact.
void cpu3_sample0(const CpuTexture& t, u8 filter, u8 ws, u8 wt, const CpuLuts& lut, f32 u, f32 v, f32 out[4]);

} } // namespace kv::rb_cpu
