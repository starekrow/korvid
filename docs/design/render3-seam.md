# The 3D seam: keeping 3D out of a 2D program

Dec 2, 2026. 3D slice 1, milestone 1 (`docs/PRDs/3D-Slice-1-PRD.md`, "The seam", TS4). A 2D
game links no 3D module and must get no 3D code and no change in its frame. The backends'
3D halves need each backend's types, so they live in each backend's sources; something has
to keep a 2D program from pulling them in. Measured on the Linux laptop (gcc, linux-dev and
linux-ship), against the tree at the slice's start (76844cc).

**Result: one hook per backend, set by `render3`.** The render core's frame calls
`rc_hook3`, a pointer in each backend's namespace that is null unless the program links
`render3`; `render3`'s startup sets it through the backend's `r3_install`. The 3D half and
`r3_install` are in sources the backend compiles alone, so with no `render3` nothing refers
to them and the linker leaves them out. A 2D program has no 3D symbol in it; what it gains is
the hook's call sites in the frame, about 570 bytes of text per bound backend, and a null
test at five points of each frame.

## What the draft assumed, and what the build does

The PRD offered three mechanisms and guessed the second, binding per program, with the
core's 3D call site "in an object built per program, as `dispatch.cc` is". Two things in the
build made that guess the expensive one:

| The draft's premise | What the build does |
|---|---|
| `dispatch.cc` is built per program | It is one object in `libkv_render.a`, built once per configuration. It is left out of a program that never calls the renderer because it is its own object in an archive, not because it is built per program. |
| A binding can be seen per program | The `KV_BIND_*` defines are the configuration's, on every object of the build. The only code kormake writes per program is the program's `modules.gen.cc`, its module list. |
| A backend's 3D half can sit in its sources | `renderer-vulkan`, `renderer-d3d12` and `renderer-metal` are unity builds: one object each. Anything in their `src/` is in every program that links them, whatever calls it. `math` is a unity build too. |

So the second option needed kormake to write the 3D call site into each program's
generated sources, and both it and the first needed the 3D halves out of the unity files.
The third, always in, would have grown every 2D program by the whole 3D half.

## The mechanism

- **The hook** (`korvid/render/core/core.h`, "the 3D pass"): `Rc3Hook rc_hook3`, defined
  null in `core.inl`, so once per backend namespace. `frame.inl` calls it at `Begin` (does
  a 3D view draw, and at which layer), `Uploads` (inside the uploads, every frame),
  `Compute` (after the sprite sort), `World` (before the sprite passes) and `Composite`
  (inside whichever pass draws the world layer, before its buckets, the sprites' bindings
  made again after). With the hook null, the frame records exactly the calls it did.
- **The 3D halves**: `src/render3.cc` in `renderer-vulkan`, `renderer-cpu` and
  `renderer-d3d12`, `src/render3.mm` in `renderer-metal`. Each defines `r3_install`, which
  sets its backend's hook. For now each draws no 3D view.
- **Out of the unity file**: each toolchain gains a codegen profile `alone` with no
  flags. A backend names its 3D sources under `codegen_sources = { alone = {...} }`, which
  kormake already compiles as objects of their own; `renderer-cpu` is not a unity build and
  needs nothing. `math` does the same for `src/space3.cc`, the 3D math's out-of-line half.
  No change to kormake.
- **`render3`** is an engine module whose startup calls `r3_install` for each backend the
  configuration binds (`KV_BIND_RENDER_*`, as `dispatch.cc` reads them). Its object is
  referenced from the program's module list only when the program links it.

This bends the seam's first rule (no tables of function pointers): `docs/design/renderer.md`
names it as the one exception. The pointer is not a table and not a backend abstraction: it
says whether the 3D half is present, and each backend's points to that backend's own code.

## Measured

A 2D program's text, before the slice and after this milestone, in bytes (`size -A`):

| Program | dev before | dev after | ship before | ship after |
|---|---|---|---|---|
| `rocks` | 1,328,939 | 1,330,091 (+1,152) | 1,276,171 | 1,277,259 (+1,088) |
| `gallery` | 891,051 | 892,203 (+1,152) | 856,075 | 857,163 (+1,088) |
| `stones` | 1,205,547 | 1,206,699 (+1,152) | 1,158,859 | 1,159,947 (+1,088) |

Symbol by symbol (ship `rocks`): `rb_vk::rc::record_frame` +571, `rb_cpu::rc::record_frame`
+566, `rb_cpu::renderer_render` -48 (inlining moved), and the two 8-byte pointers. No
`r3_install`, no `frame3`, no 3D math. Data and bss are unchanged in `size`'s totals.

Before `space3.cc` left `math`'s unity file, the same programs carried the whole 3D math,
about 10.8 KB of text each: the trap the third option would have walked into on a larger
scale.

The frame: `arcfire --bench ring --dial rank=56`, 8 seconds, dev, the pre-slice build and
this one run in turn, three runs each, `render` zone's mean per frame (ms):

| Backend | before | after |
|---|---|---|
| Vulkan | 2.56, 2.70, 2.12 | 2.10, 2.71, 2.83 |
| CPU renderer | 16.6, 23.0, 22.6 | 22.7, 23.0, 16.7 |

The same within the laptop's noise (the CPU renderer's runs fall into two modes, in both
builds alike). The render gate passes on Linux for Vulkan and the CPU renderer: the gallery's
ten pictures within their references, the shaders byte-identical, arcfire's replay matched.
(The Vulkan bench baseline the gate keeps, 0.86 ms, is from an earlier slice's run on a
cooler machine; the pre-slice build measures as this one does today.)

The second and third options were not built. With the 3D halves empty, all three come to
the same 2D program but for the call sites, so building them would have measured nothing;
what decided it is that the first needs no change to kormake and no per-program code.

## Milestone 2: where the 3D path's pieces live

Filling the 3D halves in moved two things the first cut had not met:

- **The backends cannot see `render3`.** A module sees the headers of what it links, and a
  backend links `render3` only through the program, never as a dependency (`render3` depends
  on `render`, which brings the backends: the other way round would be a cycle, and would put
  `render3` in every program). So the types the 3D halves read (`korvid/render/types3.h`) and
  the world they draw from (`korvid/render/world3.h`, `src/world3.cc`) are `render`'s, which
  already holds what the backends share. `render` is not a unity build: `world3.o` is its own
  object in `libkv_render.a`, and nothing in a 2D program calls it. `render3` keeps the
  functions (`renderer3_*`), which find the backend's world through its `r3_world`.
- **The hook is installed on first use too.** `r3_world` sets the hook when it makes the
  world, so a program that calls `render3` without listing its module (a test's own module
  list) still draws; the module's startup remains the usual way.
- **The hook gained a point**, `Destroy`, called first thing in `rc_free_pools`, so the 3D
  half lets go of what it made while the device is still there. `f` became a pointer for it.
- **The Vulkan loader** gained four entry points the 3D half calls (`vkCmdDrawIndexedIndirect`,
  `vkCmdBindVertexBuffers`, `vkCmdBindIndexBuffer`, `vkCmdFillBuffer`): the loader is in the
  unity object, so every Vulkan program loads them.

Measured again (ship, gcc): `rocks` 1,277,835 bytes of text and `stones` 1,160,523, 576 more
than at milestone 1 each (the destroy call in each backend's core, the loader's entries),
still with no `r3_`, `rw3_`, 3D math or `frame3` symbol in either.

## Milestone 4: the CPU renderer

The CPU's 3D half is `renderer-cpu/src/render3.cc` (renderer-cpu is not a unity build) and its
triangle kernel `renderer-cpu-raster/src/raster3.cc` (nor is that one), which only render3.cc
calls. The composite and the debug lines reach the 2D frame as quads whose pixels a function in
render3.cc computes, through the game shaders' existing span path, so the 2D kernel
(`raster.cc`, in every program) gained nothing. `cpu_quality` is a field of `RendererDesc` and
an inline parser in `renderer.h`. Measured again (ship): `rocks` 1,278,283 bytes of text and
`stones` 1,160,971, 448 more than at milestone 2 (the frame loop's `--cpu-quality` and the CPU
renderer's `KV_CPU_QUALITY`), with no `r3_`, `rw3_` or `cpu3_` symbol in either.

## What the later milestones must keep

- A backend's 3D half stays in sources named under `alone` (or in a module that is not a
  unity build), and nothing in the backend's other sources calls into it.
- The 3D math that is not inline stays in `space3.cc` or another `alone` source of `math`;
  2D headers do not include the 3D ones (`math.h` against `math3.h`, `fields.h` against
  `fields3.h`).
- What the backends' 3D halves need to see goes in `render`, in sources that are objects of
  their own; what only a game calls goes in `render3`.
- `nm` on a 2D program finds no `r3_` or `rw3_` symbol: the check to run when the seam is in
  doubt.
