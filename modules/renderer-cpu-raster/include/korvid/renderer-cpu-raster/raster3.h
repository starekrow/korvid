// renderer-cpu-raster: the CPU renderer's 3D pixels (render3; docs/PRDs/3D-Slice-1-PRD.md, "The
// CPU renderer"): triangles set up in the world image's pixels, drawn a 64 x 64 tile at a time
// with fixed-point edge functions (1/256 pixel) and the top-left rule, perspective-correct,
// depth-tested reverse-Z, into float linear light. One build of it on every instruction set,
// so every path draws the same bytes. Its own source, called only from renderer-cpu's 3D half,
// so a program without render3 links none of it.
#pragma once
#include "korvid/renderer-cpu-raster/raster.h"

namespace kv { namespace rb_cpu {

// One triangle, ready to rasterize: wound so its inside is positive.
struct Cpu3Tri {
    i32 x[3], y[3];     // corners in 1/256 pixel of the world image
    i32 x0, y0, x1, y1; // the pixels it may touch, [x0, x1) x [y0, y1)
    f32 z[3];           // depth (reverse-Z: 1 near, 0 far)
    f32 iw[3];          // 1 / w
    f32 a[3][6];        // u, v, r, g, b, a at each corner, times its 1 / w; the color linear, the material's factor in it
    CpuTexture tex;     // pixels null: no texture
    u8  filter;         // 0 nearest, 1 linear
    u8  wrap_s, wrap_t; // 0 repeat, 1 clamp, 2 mirror
    u8  mask;           // discard where alpha < cutoff
    f32 cutoff;
};

// A world image's tiles: its triangles, its color (RGBA, float, linear) and depth.
struct Cpu3Frame {
    const Cpu3Tri* tris = nullptr;
    const CpuLuts* luts = nullptr;
    f32*           color = nullptr;
    f32*           depth = nullptr;
    u32            width = 0, height = 0;
    f32            clear[4] = {};
};

// The tile (tx, ty) tw x th: cleared, then its triangles drawn in order.
void cpu3_raster_tile(const Cpu3Frame& frame, const u32* items, u32 count, u32 tx, u32 ty, u32 tw, u32 th);

} } // namespace kv::rb_cpu
