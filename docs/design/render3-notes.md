# The 3D path: numbers

Slice 1's (Dec 2, 2026) first, then slice 2's (Dec 3, 2026), which measures slice 1's frame
again beside its own; Windows's; then slice 5's as its milestones land.

## 3D slice 1

Dec 2, 2026. 3D slice 1's close (`docs/PRDs/3D-Slice-1-PRD.md`, TS19). Measured on the Linux
laptop (AMD Ryzen, its integrated Radeon, Wayland, a 2x display), dev builds, every core.
`orbit --demo --size 1280x720 --no-vsync --run-seconds 10 --prof-report`, the last whole
report's means per frame; on this display `--size 1280x720` is a 2560 x 1440 pixel window,
which the CPU renderer draws at 1280 x 720 (its render scale, 2) and Vulkan at full size.
`--bench 10000` adds 10,000 boxes that every tick bob and turn.

### Vulkan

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

### The CPU renderer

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

### Against Vulkan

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

### A 2D program

`rocks` and `stones` in ship, text bytes (`size -A`), before the slice and at its close:

| | before | after | |
| --- | --- | --- | --- |
| `rocks` | 1,276,171 | 1,278,283 | +2,112 |
| `stones` | 1,158,859 | 1,160,971 | +2,112 |

The hook's call sites in each backend's frame, its destroy call, four Vulkan entry points in
the loader, and the frame loop's `--cpu-quality`; no 3D symbol (`r3_`, `rw3_`, `cpu3_`, the 3D
math). arcfire's bench at milestone 1 was the same within noise on Vulkan and the CPU renderer
(`docs/design/render3-seam.md`).

## 3D slice 2

Dec 3, 2026. 3D slice 2's close on Linux (`docs/PRDs/3D-Slice-2-PRD.md`, TM23). The same laptop
(Ryzen 7 7840U, its Radeon 780M, 16 threads, Wayland at 2x), dev builds, the same run of
`orbit` as above. Slice 1's orbit (`3dcore`, built beside this tree) was measured again the
same day, run for run with slice 2's: the machine drew slice 1's frame in 0.27 ms of GPU time
where on Dec 2 it took 0.92 ms, so the two days' numbers are not compared, only each day's
runs with each other. Slice 2's orbit is lit (a hemisphere ambient, a moonlit sun, the moon a
point light, eight braziers each with a torch light, Exp2 fog) with MSAA 4x by default;
`--lights 32` adds 32 point lights that wander the arena, `--samples 1` turns MSAA off.

### Vulkan

No vsync, the last whole report's means per frame:

| | slice 1 | slice 1, `--bench 10000` | slice 2, 1x | slice 2 | slice 2, `--bench 10000` | slice 2, `--bench 10000 --lights 32` | the same, 1x |
| --- | --- | --- | --- | --- | --- | --- | --- |
| frames a second | 3,330 | 2,720 | 1,970 | 940 | 845 | 835 | 1,500 |
| `gpu frame` | 0.272 ms | 0.318 ms | 0.500 ms | 1.055 ms | 1.083 ms | 1.094 ms | 0.558 ms |
| `gpu draw` | 0.234 ms | 0.265 ms | 0.456 ms | 1.015 ms | 1.041 ms | 1.052 ms | 0.510 ms |
| `record` (CPU) | 0.046 ms | 0.033 ms | 0.073 ms | 0.098 ms | 0.100 ms | 0.101 ms | 0.046 ms |

- **MSAA is most of slice 2's GPU frame here.** Light, fog, the sky and the braziers take the
  frame from 0.27 ms to 0.50 ms; four samples a pixel take it to 1.06 ms. The window is 2560 x
  1440 pixels, so the 4x world target (RGBA16F) and its depth are 177 MB of samples written and
  resolved a frame, on a GPU that shares the CPU's memory. A discrete GPU, or the composite's
  resolve folded into the tonemap, would tell how much is bandwidth; `--samples` is View3's
  setting, there for a game to choose by.
- **32 moving point lights cost the GPU 0.01 ms** over 10,000 moving instances: the cull scores
  each against each visible instance's sphere, and each fragment loops over at most four.

### The CPU's share of the frame

The CPU's zones move with the GPU's load on this machine (the CPU and GPU share memory and a
power budget), so they were measured under vsync, where every run draws the same 604 frames
in 10 s, and the two slices' runs alternated twice:

| `--bench 10000`, vsync | slice 1 | slice 2, 1x | slice 2 | slice 2, `--lights 32` |
| --- | --- | --- | --- | --- |
| `mesh3.extract` | 0.81, 0.83 ms | 0.92, 0.96 ms | 1.43, 1.59 ms | 1.32 ms |
| `ticks` | 0.73 ms | | 0.73 ms | 0.69 ms |

The extract is the same code in both slices (`modules/mesh3` is unchanged); what moves it is
the GPU's traffic beside it, by MSAA most. The lights add nothing to it: they are their own
rows (`light3`'s extract, under the report's floor) and their upload is in `record`. So the
exit criterion holds: lighting costs the CPU nothing per instance per frame.

### The CPU renderer

1280 x 720 (the render scale of a 2x display), AVX2, every tile every frame. Slice 2 is lit
and fogged with four samples a pixel at Good; at Fast the world is half size each way, one
sample, nearest. "Before" is the renderer as milestone 5 left it; "after" adds this close's
one change (below).

| | slice 1, Good | slice 2, Good, before | slice 2, Good | slice 2, Good, `--bench 10000 --lights 32` | slice 1, Fast | slice 2, Fast | slice 2, Fast, `--bench 10000 --lights 32` |
| --- | --- | --- | --- | --- | --- | --- | --- |
| frames a second | 224 | 32 | 53 | 48 | 337 | 144 | 121 |
| `render` (wall) | 4.34 ms | 30.4 ms | 19.8 ms | 21.6 ms | 2.92 ms | 7.01 ms | 8.06 ms |
| `cpu.render3` (wall) | 1.58 ms | 27.7 ms | 17.2 ms | 17.9 ms | 0.70 ms | 4.36 ms | 5.04 ms |
| `cpu.world3` (summed over threads) | 16.8 ms | 448 ms | 271 ms | 276 ms | 4.16 ms | 53.4 ms | 57.1 ms |
| `cpu.raster` (wall) | 2.13 ms | 2.13 ms | 2.06 ms | 2.01 ms | 1.91 ms | 1.87 ms | 1.82 ms |

- **The shading is the frame.** Stacks sampled with gdb at Good (582 busy samples, before the
  change): `shade` and what it calls 80%, `brdf` alone 38%, the fog 7%, the rasterizer 8%. It
  is scalar code, the engine's math in `-O2` with `-ffp-contract=off`, about 1,700 cycles a
  pixel before the change and 1,000 after: a sun and up to four point lights through glTF's BRDF, the ambient's split-sum fit,
  five maps, the fog's `exp`. Slice 1 shaded a pixel with a color.
- **The change**: a point light at or past its range is skipped before its BRDF. Its window is
  zero there, so it added exactly nothing (the render gate's CPU pictures are the same bytes);
  orbit's floor and walls are large instances whose four lights each reach a part of them.
  Good went from 30.4 ms to 19.8 ms, Fast from 9.4 ms to 7.0 ms.
- **What is left is a project of its own**: the shading eight pixels at once (AVX2, as
  `renderer-cpu-raster`'s kernels are), with the same bytes on every path. At Good the frame is
  19.8 ms where 60 fps wants 16.7; Fast is well inside it.
- 10,000 instances and 32 lights add 0.7 ms (Good) and 0.8 ms (Fast) of cull and setup.

### Against Vulkan

The gallery's slice 2 scenes, the CPU at Good against Vulkan's references, by FLIP (slice 1's
seven are as above, unchanged). Three sets of limits: the default (mean 0.005, 99th 0.08, 99.9th
0.15); smooth gradients (mean 0.008), where a level's rounding of a backend's transcendental
functions covers a wide area; and filtering (mean 0.025, 99th 0.16, 99.9th 0.25), where texture
filtering's footprints differ at hard texture edges and in the distance. `debug3_mips` is held
to the CPU's own references alone (where each backend's derivatives round decides its bands).

| scene | limits | mean | 99th | 99.9th |
| --- | --- | --- | --- | --- |
| `debug3_base` | default | 0.0004 | 0.006 | 0.011 |
| `debug3_emissive` | default | 0.0000 | 0.000 | 0.000 |
| `debug3_lights` | default | 0.0000 | 0.000 | 0.002 |
| `debug3_metallic` | default | 0.0002 | 0.005 | 0.015 |
| `debug3_normals` | default | 0.0009 | 0.015 | 0.028 |
| `debug3_roughness` | default | 0.0002 | 0.005 | 0.011 |
| `lights3` | default | 0.0022 | 0.011 | 0.016 |
| `models3_coords` | default | 0.0005 | 0.020 | 0.021 |
| `models3_normals` | default | 0.0035 | 0.025 | 0.033 |
| `models3_orientation` | default | 0.0011 | 0.019 | 0.043 |
| `models3_settings` | default | 0.0035 | 0.037 | 0.062 |
| `models3_spheres` | default | 0.0029 | 0.046 | 0.050 |
| `models3_transform` | default | 0.0029 | 0.048 | 0.051 |
| `models3_unlit` | default | 0.0000 | 0.000 | 0.000 |
| `msaa3_1x` | default | 0.0020 | 0.040 | 0.047 |
| `msaa3_4x` | default | 0.0037 | 0.049 | 0.077 |
| `sky3_cube` | default | 0.0032 | 0.020 | 0.022 |
| `fog3_exp` | gradients | 0.0072 | 0.040 | 0.051 |
| `fog3_exp2` | gradients | 0.0052 | 0.032 | 0.046 |
| `fog3_linear` | gradients | 0.0051 | 0.028 | 0.034 |
| `pbr3` | gradients | 0.0056 | 0.026 | 0.031 |
| `sky3_gradient` | gradients | 0.0060 | 0.029 | 0.041 |
| `mips3` | filtering | 0.0216 | 0.156 | 0.205 |
| `models3_alpha` | filtering | 0.0060 | 0.091 | 0.213 |
| `models3_emissive` | filtering | 0.0132 | 0.051 | 0.079 |
| `models3_mirror` | filtering | 0.0046 | 0.029 | 0.178 |
| `normal3` | filtering | 0.0056 | 0.116 | 0.234 |

The CPU at Good and at Fast is exact against its own references (45 and 35 pictures); the
close's change to the CPU's shading left every one the same bytes.

### Models and the cook

The glTF sample models (`examples/samples3/assets`), as glTF and as cooked (`dist/gallery/assets/samples3`):

| model | glTF (all files) | its geometry | its images | `.mok` | `.ktex` (all levels) | worst position step |
| --- | --- | --- | --- | --- | --- | --- |
| AlphaBlendModeTest | 2,979,479 | 6,759 | 2,959,857 | 7,536 | 72,702,576 | 0.13 mm of 8.6 m |
| EmissiveStrengthTest | 11,367 | 5,308 | 618 | 8,640 | 349,792 | 0.24 mm of 16 m |
| MetalRoughSpheres | 11,222,047 | 11,199,904 | 16,720 | 10,177,728 | 11,185,440 | 0.37 mm of 24 m |
| NormalTangentMirrorTest | 1,567,806 | 164,400 | 1,400,391 | 110,000 | 67,109,856 | 0.04 mm of 2.8 m |
| NormalTangentTest | 1,797,708 | 174,100 | 1,620,719 | 159,168 | 67,109,856 | 0.03 mm of 2.2 m |
| OrientationTest | 39,566 | 27,144 | 0 | 34,384 | 0 | 0.15 mm of 10 m |
| SciFiHelmet | 30,287,982 | 3,643,848 | 26,638,670 | 2,241,152 | 89,479,808 | 0.04 mm of 2.9 m |
| TextureCoordinateTest | 14,927 | 638 | 7,284 | 3,152 | 1,398,384 | 0.03 mm of 2.0 m |
| TextureSettingsTest | 43,531 | 4,976 | 27,029 | 9,264 | 3,146,560 | 0.16 mm of 10 m |
| TextureTransformTest | 31,242 | 136 | 21,233 | 5,760 | 700,256 | 0.02 mm of 1.0 m |
| UnlitTest | 4,678 | 2,568 | 0 | 7,040 | 0 | 0.03 mm of 2.0 m |
| all | 48,000,333 | 15,229,781 | 32,692,521 | 12,763,824 | 313,182,528 | |

- **Geometry**: 15.2 MB of glTF buffers cook to 12.8 MB of `.mok` (84%), with materials,
  nodes and bounds in it. The quantized vertex (28 bytes) against glTF's floats is most of the
  saving, given back on the small models by the format's tables. MetalRoughSpheres saves
  least: its 256,000 vertices are a position, a normal and a uv (32 bytes in glTF against the
  quantized 28) and its indices were 16-bit already.
- **Textures**: 32.7 MB of PNG and JPEG cook to 313 MB of uncompressed RGBA8 with every level
  (9.6x): a 2048 x 2048 map is 22 MB. Compression (TM5, BCn and ASTC at a quarter to an eighth
  of that) is the next thing the cook needs.
- **The quantization's error budget** (the PRD's open question): a position is 16 bits per axis
  over its primitive's own box, so it is off by at most half a step: 0.18 mm on
  MetalRoughSpheres' 24 m primitive, under 0.1 mm on the rest. None needs floats; the format's
  flag for them stays unused.
- **The cook's time**, `goldberg cook` of the eleven models (47 files, 48 steps, Blender not
  among them) into a fresh tree, three times: cold 1.51 to 1.58 s wall on every core (7.9 s of
  CPU: SciFiHelmet's four 2048 x 2048 maps and their levels are most of it); warm, nothing
  changed, 6 to 7 ms and no step run.
- **The viewer's loop**: saving orbit's brazier in Blender 5.3 put it on screen again 0.63 s
  after the save ended (Blender's start, the export, the cook, the reload, the build).

### Not measured

- Vulkan on a second GPU, and the 3D passes one by one (the profiler's GPU spans for them are
  slice 1's loose end).
- Metal: slice 2's milestone 7, done Dec 5 (`docs/design/renderer-metal.md`, "3D slices 2 to 4"). (D3D12: below, "On Windows".)
- The box filter's mipmaps against a Kaiser filter's (KTX-Software's) on the sample textures.
- The sample models beside the Khronos sample viewer (TM17's review).

## On Windows: D3D12

Dec 4, 2026. The Windows catch-up of 3D slices 1 to 4 (`docs/design/renderer-d3d12.md`, "3D").
The same laptop under Windows 11 (26200), the Radeon 780M's D3D12 driver (32.0.13074), MSVC,
the Balanced power plan on mains, dev builds. The same run of `orbit`; `--size 1280x720` is a
1920 x 1080 pixel window here (a 1.5x display), so a frame is 56% of the pixels of Linux's
2560 x 1440, and the two are not compared number for number.

| | 1x | 4x (the default) | `--bench 10000` | `--bench 10000 --lights 32` | the same, 1x |
| --- | --- | --- | --- | --- | --- |
| frames a second (no vsync) | 736 | 412 | 392 | 384 | 667 |
| `gpu frame` | 1.20 ms | 2.21 ms | 2.31 ms | 2.35 ms | 1.29 ms |
| `gpu draw` | 1.16 ms | 2.17 ms | 2.26 ms | 2.30 ms | 1.25 ms |
| `record` (CPU) | 0.20 ms | 0.27 ms | 0.35 ms | 0.35 ms | 0.19 ms |
| `mesh3.extract` (CPU) | | | 1.03 ms | 1.12 ms | 0.81 ms |

- **The shape is Linux's**: four samples a pixel are about half the lit frame, 10,000 moving
  instances add 0.1 ms to the GPU and their extract to the CPU, and 32 moving point lights
  add nothing past the runs' noise.
- **The level is D3D12's on this machine, not the 3D half's.** arcfire's 2D bench
  (`--bench ring --dial rank=56`, the render gate's) is 2.13 ms of GPU time here the same
  day, and was 2.17 ms when its baseline was taken on Nov 26, before any of this; Vulkan on
  Linux draws that bench in 0.86 ms. Where D3D12's two milliseconds go was not looked into
  (the flip-model present, the driver, the power plan). Adding the 3D half moved the 2D
  bench by nothing that shows.
- **The CPU renderer**, the same run at the window's 1920 x 1080: 42.5 ms a frame at Good and
  14.6 ms at Fast (`cpu.render3` 37.0 and 8.5 ms). Linux's 19.8 and 7.0 ms were at 1280 x 720.
- **warren with 1,000 skinned walkers** (`--demo --bench 1000`, 32 million triangles a
  frame): 39.5 ms of GPU time, and 33.9 ms with `--unskinned`. The skin is 5.6 ms of it,
  where Vulkan on Linux has 2.1 ms of 21.4.
- **Against Vulkan's pictures**: `renderer-d3d12.md`. The CPU renderer's gallery on Windows is
  `references/cpu` byte for byte, all 48 pictures, and `references/cpu-fast`, all 38: MSVC's
  build of the engine's math and the CPU's shading gives gcc's bytes.

## 3D slice 5

### Several views (milestone 1)

Dec 4, 2026 (`docs/PRDs/3D-Slice-5-PRD.md`, TE1). The Linux laptop as in slice 1, dev builds.
`orbit --demo --size 1280x720 --no-vsync --run-seconds 10 --prof-report --views N`, the last
whole report's means: a 2560 x 1440 pixel window, the follow camera from N angles a quarter turn
apart, two side by side or four in a grid. The views tile the window, so the pixels are the same
whatever N; four quadrants are four times the triangles (each quadrant sees what one view
does), two halves about twice.

| `gpu frame`, Vulkan | 1 view | 2 views | 4 views |
| --- | --- | --- | --- |
| 1 sample a pixel | 1.12 ms | 1.86 ms | 1.79 ms |
| 4 samples (the default) | 3.83 ms | 4.27 ms | 4.52 ms |

- **The numbers move from run to run** on this laptop: measured again later, with another
  program's tests sharing the machine, one view at one sample was 1.56 to 1.77 ms and two
  views 1.83 to 1.88 ms. Read the table for its shape, not its last digit.
- **A view's cost is mostly fixed, not its triangles'.** The third and fourth views add almost
  nothing over the second; the second adds 0.7 ms at one sample. Each view is a cull, a scan
  and a scatter and a pass of its own, one after another, the next waiting on the last's draws
  (they share the cull's tables); orbit's triangles are few. A view of a heavier scene costs
  its triangles too.
- **Clearing part of a target is a write of every pixel.** At first each view cleared its own
  rectangle as its pass began: 2.15 ms and 2.22 ms at one sample for two and four views, 4.84
  and 4.99 ms at four. Clearing the whole target once with a pass of no draws, which the driver
  does by marking it, and having each view load it, took 0.3 to 0.5 ms off. One view over the
  whole window still clears as its pass begins, as before; its frame is unchanged.
- **The CPU renderer** (`--renderer cpu`, 1280 x 720 at its render scale): `cpu.render3` 25.7 ms
  for one view, 29.3 ms for two, 28.0 ms for four. Its frame is its pixels' shading, which the
  views share out; each view adds its cull and the transform of what it sees.
- Not measured: D3D12 and Metal, which draw the first view alone until their milestones.

### Blending (milestone 2)

Dec 4, 2026 (TE3 to TE5). The same laptop and run, `--bench N` with and without `--blended`: N
boxes bobbing every tick behind the north wall, opaque or half transparent. Blended, each is a
slot of the blended list, keyed, sorted by a bitonic sort over the list padded to a power of two
and drawn by a draw of its own, every frame, whether or not it is in view; opaque, the boxes
are one instanced draw. Vulkan, 4 samples, `gpu frame`, with another program's tests sharing the
machine (read the shape):

| boxes | opaque | blended | the blended list's cost |
| --- | --- | --- | --- |
| 0 | 3.78 ms | 3.86 ms | |
| 1,000 | 3.92 ms | 4.11 ms | 0.19 ms |
| 10,000 | 3.94 ms | 4.35 ms | 0.41 ms |
| 65,536 (`kR3MaxBlended`) | 4.32 ms | 6.26 ms | 1.95 ms |

- **The sort is the cost at the top**: 65,536 is 136 dispatches of the bitonic sort a view, each
  over the whole list, with a barrier between. A sort that does its first steps in a group's
  shared memory, as the sprites' does, would take most of them away; nothing here needs it yet.
- **A draw a blended instance** where opaque ones are drawn by group: 65,536 draws, most of them
  empty (culled), in one multi-draw-indirect.
- **The CPU renderer** pays for blended instances only where they are seen: the same run with
  the bench out of view costs it nothing more (17.1 ms against 17.5 ms for `cpu.render3`, noise).
  Where blended surfaces are seen, each covered pixel is shaded once a triangle and blended into
  each sample it covers.
- **The CPU's blending a sample at a time matters.** Blending each fragment once a pixel with
  its alpha scaled by its coverage put `blend3` outside the perceptual limits (FLIP 99th
  percentile 0.13): where a mesh's triangles meet inside a pixel, the candle was blended three
  times at partial strength. Blended into the samples it covers, as a GPU does, the scene is
  within them (mean 0.0012, 99.9th percentile 0.038), as close as at one sample.

### Particles (milestone 4, the runtime)

Dec 4, 2026 (TE7, TE7a). The same laptop and run, `--particles N`: a fountain north of the
player keeping about N particles alive (N / 2 a second for two seconds each), white alpha
squares, and `--particle-sort each|group`. The machine was busy (load average 5 to 8): read the
shape.

| particles | `particle3.step` (CPU) | `gpu frame`, Each | `gpu frame`, Group |
| --- | --- | --- | --- |
| 1,000 | 0.07 ms | 3.52 ms | 3.45 ms |
| 10,000 | 0.70 ms | 4.73 ms | 4.24 ms |
| 100,000 | 11 ms | 13.2 ms (65,536 drawn) | 11.1 ms |

- **The simulation is about 0.1 microseconds a particle a frame**, on the main thread, an emitter
  after another. Spreading emitters over the workers is the step a crowd of effects would want.
- **Grouping is cheaper on the GPU by its sort**: 10,000 alpha particles sorted one by one cost
  0.5 ms more than as one item. At 100,000, `Each` fills the blended list (65,536 items) and the
  rest are not drawn; `Group` draws them all.
- **The CPU renderer** (1280 x 720): `cpu.render3` 16.4 ms with no particles, 17.0 ms with 1,000,
  105 ms with 10,000, a screenful of overlapping quads each shaded once a pixel and blended a
  sample at a time. Particles are its most expensive thing per pixel.


### The depth read (milestone 5, soft particles)

Dec 5, 2026 (TE7's soft particles). The same laptop and run, `--particles 10000` with and
without `--soft 0.3`: the fountain's particles fading where they near the ground. With it each
view's pass is two on Vulkan (the groups; the depth made readable; the sky and the blended list)
and every particle's fragment reads the depth; without it, one pass as before. Vulkan, `gpu
frame` means of two runs each, the machine at a load average of 4:

| samples | one pass | split, soft | the difference |
| --- | --- | --- | --- |
| 1 | 2.37 ms | 2.45 ms | 0.08 ms |
| 4 | 4.77 ms | 4.90 ms | 0.14 ms |

- **Under MSAA the split stores the samples between the passes** (color and depth, which one
  pass leaves unstored) and resolves the depth after the first; that is most of the difference
  at four samples. At one sample the depth is attached read-only to the second pass while its
  fragments sample it.
- **The CPU renderer** (1280 x 720, `--particles 1000`): `cpu.render3` 16.6 ms hard, 16.9 ms
  soft, within the runs' noise. It reads the depth its tile already shaded.

### Decals by coverage (milestone 5)

Dec 5, 2026 (TE10). orbit `--demo --decals N` at 1280 x 720 (a world target of 2560 x 1440 at
four samples, the laptop's scale of 2), on the Radeon 780M: N decals each the whole floor's size,
alternately alpha and multiply, so each is a layer over most of the screen (the floor is about
three quarters of it). `gpu frame`, the median of a run's one-second means:

| decals | gpu frame | over none |
| --- | --- | --- |
| 0 | 4.18 ms | |
| 1 | 5.16 ms | 0.98 ms |
| 4 | 6.82 ms | 2.64 ms |
| 16 | 11.25 ms | 7.07 ms |

- **A layer over the floor costs about 0.4 ms** past the first ((11.25 - 5.16) / 15): about
  0.15 ms a million pixels of the target, each a depth load and four neighbours', a box test, and
  a blend over its four samples where the stencil passes. A decal the size of a scorch mark (a
  few thousand pixels) is nothing to count; what costs is coverage.
- **The first decal costs the split** (the samples stored between the passes and the depth
  resolved, 0.14 ms in "The depth read") and its own layer.
- **The stencil's own cost is not measured apart**: orbit with no decals (4.18 ms above) draws
  into D32F and S8 and writes the stencil in its opaque pass.

### warren's effects (milestone 6)

Dec 5, 2026 (TE15). warren's recording (`round.kvr`: `--demo --bench 20`, the hero and 20
skinned walkers) replayed for its first 1,200 ticks, the hall, `--no-vsync --prof-report`, a
2560 x 1440 window at four samples; the median of each run's one-second means, three runs each,
interleaved. The machine was shared with another program's tests (load average 4 to 7): read the
shape. Effekseer's samples stand in for warren's effects, so the particles are few: about 580 alive
in the hall on average (its five torches and the bolts' sparks), 550 in the deep with peaks of
1,400 where bolts land, 350 in the crypt.

| Vulkan, `gpu frame` | run 1 | run 2 | run 3 |
| --- | --- | --- | --- |
| `--particle-sort each` | 5.63 ms | 5.75 ms | 5.74 ms |
| `--particle-sort group` | 5.60 ms | 5.65 ms | 5.71 ms |
| Auto (each emitter its own) | 5.67 ms | 5.69 ms | 5.65 ms |
| `--no-fx` (no particles, no decals) | 5.30 ms | 5.26 ms | 5.32 ms |

- **At warren's few hundred particles the sort's mode is lost in the noise**: Each, Group and
  Auto are within 0.1 ms of each other and overlap from run to run, as orbit's 1,000 particles
  predicted (0.07 ms, "Particles" above). Auto stays the default; the override is for a game
  whose effects are thousands of alpha particles.
- **All of warren's effects cost about 0.27 ms** of the GPU's frame: 21 blob shadows and the
  scorches (the depth read's split and their small boxes), the particles and their sort.
- **The CPU renderer** (`--renderer cpu`, one run each): `cpu.render3` 221 ms Each, 223 ms Group,
  224 ms Auto, against 221 ms for one view of the same demo: the effects do not move it.

Each extra view, the same laptop: `--demo --bench 20` for 1,200 ticks, alone (one view) and with
`--two` (two halves and the minimap over them, three views, and a second hero), three runs each:

| | one view | `--two` (three views) | the difference |
| --- | --- | --- | --- |
| Vulkan, `gpu frame` | 5.61 to 5.72 ms | 7.85 to 7.96 ms | 2.2 ms |
| CPU renderer, `cpu.render3` | 221 ms | 535 ms | 314 ms |

- **A view of warren costs its triangles**, where orbit's cost was mostly fixed ("Several views"
  above): each half sees most of the hall and its 21 skinned bodies, and the minimap the whole
  level from above, so the second and third views add about 1.1 ms each on Vulkan where orbit's
  added 0.4 ms between them at four samples.
- **The CPU renderer's views share the pixels, not the vertices**: each view transforms and bins
  what it sees, the skinned crowd three times, so its frame more than doubles.
- Not measured: D3D12 and Metal, which draw the first view alone until their milestones.
