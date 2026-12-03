# The 3D path: numbers

Dec 2, 2026. 3D slice 1's close (`docs/PRDs/3D-Slice-1-PRD.md`, TS19). Measured on the Linux
laptop (AMD Ryzen, its integrated Radeon, Wayland, a 2x display), dev builds, every core.
`orbit --demo --size 1280x720 --no-vsync --run-seconds 10 --prof-report`, the last whole
report's means per frame; on this display `--size 1280x720` is a 2560 x 1440 pixel window,
which the CPU renderer draws at 1280 x 720 (its render scale, 2) and Vulkan at full size.
`--bench 10000` adds 10,000 boxes that every tick bob and turn.

## Vulkan

| | `--bench 0` | `--bench 10000` |
| --- | --- | --- |
| frames a second (no vsync) | 1,010 | 921 |
| `gpu frame` | 0.922 ms | 0.955 ms |
| `gpu draw` (the cull, scan, scatter, the world pass, the composite and the sprites) | 0.886 ms | 0.917 ms |
| `mesh3.extract` (CPU) | under the report | 0.481 ms |
| `record` (CPU: every upload, 3D rows included) | 0.089 ms | 0.080 ms |
| `render` (CPU, all of it, waits included) | 0.925 ms | 0.995 ms |

With 10,000 moving instances the CPU's share of the 3D frame is the extract (0.48 ms: one
compare of each row against what the renderer was told, and a delta for each that moved)
and the upload of what moved, inside `record`'s 0.08 ms. The GPU's cull over 10,000 rows and
their draws add 0.03 ms. With nothing moving the dirty bitmaps are empty, nothing is
uploaded, and the CPU visits no instance; the draw order is made again only when a group
empties or fills.

Not measured: the GPU's passes one by one. The profiler's GPU marks are the sprite frame's
(upload, sort, draw); `cull3`, `world3` and `composite3` are debug labels a capture tool shows,
not spans of the profiler's yet. They all fall inside `gpu draw` above.

## The CPU renderer

1280 x 720, AVX2 kernels, every tile drawn every frame (the player moves, so the world does).

| | Good | Good, `--bench 10000` | Fast | Fast, `--bench 10000` |
| --- | --- | --- | --- | --- |
| frames a second | 215 | 175 | 292 | 222 |
| `render` (wall) | 4.48 ms | 5.41 ms | 3.34 ms | 4.31 ms |
| `cpu.render3` (wall: the cull, the setup, the world's tiles) | 1.69 ms | 2.24 ms | 0.75 ms | 1.32 ms |
| `cpu.world3` (the world's tiles, summed over threads) | 17.7 ms | 18.5 ms | 4.16 ms | 4.31 ms |
| `cpu.raster` (wall: the 2D pass, the composite and the debug lines in it) | 2.14 ms | 2.07 ms | 2.03 ms | 2.07 ms |
| `cpu.tiles` (the 2D pass's tiles, summed over threads) | 29.3 ms | 28.6 ms | 28.2 ms | 29.3 ms |

- **The composite is most of the 2D pass.** Every pixel of the world goes through a float
  tonemap (Neutral) in a span function: about 29 ms of tile work a frame over 240 tiles,
  the same at either setting, since the composite is at the output's size. Tables per
  channel would serve None and Filmic; Neutral looks at all three channels at once.
- **Fast** cuts the world's tiles to a quarter (17.7 ms of work to 4.2), as it should at a
  quarter of the pixels.
- **10,000 instances** cost the CPU renderer its cull and setup (0.55 ms of wall time at
  Good) beside the extract; most of the bench's boxes are behind the camera's walls and
  culled before setup.
- A still 3D frame draws no tile (renderer-cpu's test): the world image is drawn again only
  when the world, the view, the size, the quality or the alpha of an interpolating row
  moves.

## Against Vulkan

The gallery's 3D scenes, the CPU at Good against Vulkan's references, by FLIP
(`kvimagetool compare --perceptual`, 67 pixels a degree):

| scene | mean | 99th | 99.9th |
| --- | --- | --- | --- |
| `cubes3` | 0.0004 | 0.011 | 0.032 |
| `ortho3` | 0.0005 | 0.013 | 0.046 |
| `depth3` | 0 | 0 | 0 |
| `tonemap3_none` | 0 | 0 | 0 |
| `tonemap3_neutral` | 0.0014 | 0.037 | 0.041 |
| `tonemap3_filmic` | 0.0010 | 0.040 | 0.061 |
| `debug3` | 0.0002 | 0.003 | 0.045 |

The gate's limits: 0.005, 0.08 and 0.15. They are also within the 2D tolerance (8 levels,
0.5%). Fast is a different picture by design (a mean of 0.04 to 0.09 against Vulkan), checked
exactly against its own references. One GPU was at hand: Vulkan on two GPUs is not measured.

## A 2D program

`rocks` and `stones` in ship, text bytes (`size -A`), before the slice and at its close:

| | before | after | |
| --- | --- | --- | --- |
| `rocks` | 1,276,171 | 1,278,283 | +2,112 |
| `stones` | 1,158,859 | 1,160,971 | +2,112 |

The hook's call sites in each backend's frame, its destroy call, four Vulkan entry points in
the loader, and the frame loop's `--cpu-quality`; no 3D symbol (`r3_`, `rw3_`, `cpu3_`, the 3D
math). arcfire's bench at milestone 1 was the same within noise on Vulkan and the CPU renderer
(`docs/design/render3-seam.md`).
