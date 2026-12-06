# The Metal renderer: the shader spike

Nov 10, 2026. Slice 7, milestone 2 (docs/PRDs/Engine-Slice-7-PRD.md, R7): before any of
`renderer-metal` is written, does the one set of Slang sources the Vulkan renderer uses
compile for Metal, and how does each thing that Vulkan and Metal do differently map?
Measured on an M3 Max (Apple9, argument buffers tier 2), macOS 26.7, Slang 2026.22, every
file compiled to MSL by `slangc -target metal` and then by the OS's Metal compiler
(`MTLDevice newLibraryWithSource:`), with a compute pipeline built for every kernel.

**Result: go.** Every shader in the engine and in arcfire compiles for Metal from the same
sources: the sprite vertex and fragment shaders, the post vertex shader, the five sort
kernels, and arcfire's dissolve, nebula and shimmer. One header changed, under a define the
Metal shader rule sets; with it unset, Slang's output for every file is byte-identical to
before, so the Vulkan build cannot have moved.

## How each difference maps

| Vulkan (SPIR-V) | Metal, as Slang emits it | What the backend does |
| --- | --- | --- |
| `Texture2D gTextures[]`, variable count, last binding, `NonUniformResourceIndex` | **Not expressible.** Slang makes it a flexible array member, then a by-value parameter; MSL refuses both. | Under `KV_TARGET_METAL`, `sprite_fragment.slangh` declares `ParameterBlock<BindlessSet>` (samplers[2], textures[1024]) and keeps the names `gTextures` and `gSamplers` as macros, so game shaders compile unchanged. Slang lowers it to an argument buffer: `constant BindlessSet*` at one buffer index. Tier 2 layout: one 64-bit `MTLResourceID` an entry, samplers at bytes 0-15, textures at 16-8207. The backend writes `gpuResourceID`s straight into a shared buffer (no argument encoder) and makes every texture resident for the pass (`useResource`, or a residency set). `NonUniformResourceIndex` is dropped, correctly: divergent indexing of an argument-buffer array needs no marker on Apple GPUs. Samplers must be made with `supportArgumentBuffers`. |
| A fixed `Texture2D gTextures[1024]` bound to the stage | Fails: "cannot reserve texture resource locations at index 0". Direct binding holds a few dozen textures a stage, not 1024. | Tried and rejected for the above. |
| `SV_InstanceID` (excludes the base instance) + `SV_StartInstanceLocation` | `[[instance_id]]` includes the base on Metal; Slang compensates and emits `base + (iid - base)`. | Nothing: `gSorted[base + instance]` fetches the right row. Indirect draws use `MTLDrawPrimitivesIndirectArguments`, whose fields are `VkDrawIndirectCommand`'s in the same order, so the buffer the sort's `cs_bucket_scan` writes is drawn from as it is. No multi-draw on Metal: one `drawPrimitives(indirectBuffer:)` per run of buckets, Vulkan's existing fallback. |
| `[[vk::push_constant]] ConstantBuffer<PushData>` (112 bytes), and the post pass's | `constant PushData*` at buffer 0. | `setVertexBytes`/`setFragmentBytes`/`setBytes` at index 0 (under 4 KB, no buffer to manage). |
| `StructuredBuffer`, `RWStructuredBuffer` with `[[vk::binding(n, set)]]` | `device T*` at a buffer index of Slang's choosing (below). | Buffers in shared storage, one `setBuffer` each. |
| `groupshared`, `InterlockedAdd` on it, `GroupMemoryBarrierWithGroupSync` | `threadgroup` arrays, atomics, `threadgroup_barrier`. | Nothing: all five kernels build pipelines (up to 1024 threads a group; the sort uses 256; 32-wide SIMD groups). Their threadgroup memory, at most 16 KB in `cs_key_sort`, is inside the 32 KB limit. |
| A game's post shader over `post_fragment.slangh` (`Texture2D gWorld`, a sampler, the params) | `texture(0)`, `sampler(0)`, the push block at buffer 0, params at buffer 1. | Bound directly; one texture is no trouble. |

## Binding indices

Slang numbers a stage's buffers in the order their globals are declared through the
include chain, whether the entry point uses them or not: in the sprite shaders the push
block is 0, layers 1, materials 2, the bindless set 3, sprites 4, sorted rows 5; every game
fragment shader includes the same headers and gets the same numbers (arcfire's nebula never
reads the layers and still leaves 1 for them). The sort kernels have their own order
(sprites 2, materials 3, sorted 4, ...), a different pipeline and no conflict. `[[vk::binding]]`
does not reach Metal.

That stability is real but implicit: moving one declaration in a header renumbers
everything after it, silently. So the Metal shader rule also writes Slang's reflection
(`-reflection-json`) beside each library: every parameter by name with its kind and index,
the same numbers the MSL holds. The backend keeps fixed constants for its layouts, as the
Vulkan backend does, and a dev build checks them against the reflection when it makes a
pipeline, failing by name if a header has moved one.

## What the build changes (milestone 3)

- The `slang` module's shader rule takes its target from the toolchain instead of fixing
  `spirv`: on the Apple family `-target metal -DKV_TARGET_METAL=1`, writing
  `bin/shaders/<stem>.metal` and `<stem>.refl.json`, then `xcrun metal` and `metallib`
  making `<stem>.metallib`, so a broken shader fails the build, not the game. That needs
  Xcode's Metal Toolchain, which Xcode 26 downloads separately
  (`xcodebuild -downloadComponent MetalToolchain`), as Windows needs the Vulkan SDK for
  `slangc`. Until it is installed, the backend can compile the `.metal` source at load time
  (`newLibraryWithSource:`, what this spike used), with the errors at run time.
- Slang predefines nothing for its Metal target (`__METAL__` and `__TARGET_METAL__` are both
  unset), so the define is the rule's.
- Slang's macOS release has no `libslang-glslang`, so it cannot emit SPIR-V on a Mac. Nothing
  here needs SPIR-V; it only means a Mac cannot check the Vulkan shaders' build.

## The backend (milestone 3)

(Since slice 9 the CPU side described here as ported is shared: `render`'s core, docs/design/renderer.md, "The core
and the backends". What follows is the port as it was made.)

`modules/renderer-metal` is renderer-vulkan's CPU side ported as it is (the render world, the
dirty rows and their runs, the bucket counts, the ring, the materials, the game pipes, the
sort check), with Metal's calls where Vulkan's were:

- **A frame** is a command buffer, retained and waited on when its slot comes round again,
  where Vulkan waits on a fence; its garbage and its span of the ring go then. The drawable
  comes from the layer (`nextDrawable`, three of them, `displaySyncEnabled` for vsync); a
  window with no area has none, and the frame still sends its uploads.
- **Uploads** are a blit: textures from the ring into private textures, dirty rows from the
  ring into the private tables. Metal tracks hazards across encoders and command buffers on
  one queue, so a frame's copies wait for the frame before it to stop reading, as Vulkan's
  barriers made them.
- **The sort** is one serial compute encoder: its dispatches run in order, each one's writes
  seen by the next. Every dispatch names its threadgroup size (256): MSL has no `numthreads`.
- **The draws** set the push block with `setVertexBytes`/`setFragmentBytes`, bind the five
  sprite buffers as one range at the indices above, declare every live texture resident
  (`useResources`), and draw each non-empty bucket from the indirect buffer.
- **Clip space.** `ortho2d` maps onto Vulkan's clip space, y down; Metal's is y up. The
  backend negates the y row of both projections it pushes (`metal_clip`), so the shaders and
  the math library stay as they are. Checked by eye: the overlay's text is upright at the
  window's top left, the balls' highlights where their texture has them.
- **Ownership** is manual (no ARC): records holding Metal objects live in the engine's pools,
  which copy bytes. Every object is made with a +1 reference and released at once or after
  the frame that last used it, like Vulkan's handles.
- **Validation** is the environment's: `MTL_DEBUG_LAYER=1` (and `MTL_SHADER_VALIDATION=1`)
  before the process starts; the renderer logs whether it is on.
- **Screenshots** came forward from milestone 4 (they are a blit from the drawable, which a
  dev or debug build makes readable): without them nothing showed which way up the picture
  was.

The shaders moved: everything in `renderer-vulkan/shaders/` is now `render/shaders/`, since
the interface a game's shaders include (`sprite_fragment.slangh`, `post_fragment.slangh`)
is the render interface's and must be on the include path whichever backend is bound, and
both backends compile the same engine shaders. kormake learned to stage a header-only
module's shaders; the Linux build's Ninja file changed only in where they are read from.

Measured on an M3 Max, `testbed` at 1920x1080 under API validation: 12 to 13 sort
checks a run in debug, dev and ship, all passing (culled rows included); no validation
messages; 96 to 121 fps with vsync on a 120 Hz panel, 350 to 500 without.

## Parity (milestone 4)

- **The full-frame pass** (`mt_post_pass.mm`) is renderer-vulkan's: the layers below the post
  layer draw into a private target of the drawable's size and format, the window's pass opens
  with one triangle through the game's post shader, the layers above draw over it. No layouts
  to move the target between; Metal orders the world's writes before the post pass's read and
  that read before the next frame's writes. `post.slang` makes the triangle's clip-space y for
  Metal under `KV_TARGET_METAL` (uv (0, 0) is the window's top left on both backends; Slang's
  output without the define is byte-identical). The game's post shader's bindings are checked
  against its reflection like the sprite shaders'.
- **Read-only bytes cannot meet a writable argument.** The post parameters went first as
  `setFragmentBytes`; Metal's validation refused them, because Slang emits a `StructuredBuffer`
  as a writable `device` pointer and bytes are read-only. They go in a small shared buffer per
  frame in flight, as Vulkan's do. (The same emission is behind the sprite vertex shader's
  "writable resources" warning: still a Slang matter.)
- **GPU timing** (`mt_gpu_profile.mm`): the frame's start and end are its command buffer's
  (`GPUStartTime`, `GPUEndTime`); inside them, timestamps at the end of the upload blit, the
  sort and the last draw (Apple GPUs sample at stage boundaries only, and the M3 Max has the
  timestamp counter set alone). Two measurements shaped it: an encoder with nothing to do
  writes no samples, and an unwritten sample still holds what an earlier frame wrote there,
  so a sample outside the command buffer's window is not this frame's and its pass is an
  empty span; and the samples, `GPUStartTime` and `sampleTimestamps:gpuTimestamp:` are one
  clock in nanoseconds, put on the engine's by an offset. renderer_gpu_stats and the
  profiler's gpu track get the frame, the sort and the draw; Apple GPUs have no statistics
  counters, so invocations and overdraw stay zero. Orbit at 2560x1440: 1.7 ms a frame, the
  sort 0.25, the draws and the post pass 1.45.
- **The gallery** (`gallery`, compared by the `picture` tool) draws nine fixed scenes at
  960x540 pixels on any display and compares two sets within a tolerance; the Metal set is
  committed as PNGs (`examples/gallery/references/metal/`). Run to run on one GPU the
  pictures are identical; the tolerance waits for the first Vulkan set.
- **Vsync** holds 120 Hz on the ProMotion panel once a run is a second old (rocks, arcanum,
  arcfire, the testbed with and without `--check-sort`). Milestone 3's near-100 fps did not
  come back and was not explained; nothing since touched the frame's pacing.

## 3D (3D slice 1, milestone 5)

`src/render3.mm`, compiled alone as the seam asks (`docs/design/render3-seam.md`), is
renderer-vulkan's `render3.cc` with Metal's calls: the same tables, cull, scan and scatter
(`cull3.metallib`, one serial compute encoder), the world target (RGBA16Float) and its
reverse-Z depth (Depth32Float), the composite and the debug lines. What differs:

- **Clip space.** `rw3_view_block`'s projection is Vulkan's (y down); the backend negates its
  y row before writing the view block, as the sprite pass negates ortho2d. The frustum's
  planes are the same planes either way. The mesh's triangles stay counter-clockwise in
  Metal's window, so the front face is `MTLWindingCounterClockwise`.
- **Indirect draws.** `cs_scan` writes Vulkan's `VkDrawIndexedIndirectCommand`, which is
  `MTLDrawIndexedPrimitivesIndirectArguments` field for field, so the shader is shared. Metal
  has no multi-draw: one `drawIndexedPrimitives` per group in the draw order. Slang's MSL
  takes `[[instance_id]] - [[base_instance]]` for `SV_InstanceID`, as SPIR-V's, so
  `gOrder[base + iid]` reads the same row.
- **Two mesh pipelines, not four.** One- and two-sided are the encoder's cull mode on Metal,
  so the four pipeline slots share two pipeline states.
- **The textures.** `mesh3.slang` declares the sprites' argument buffer (`BindlessSet`) under
  `KV_TARGET_METAL`, as `sprite_fragment.slangh` does: MSL refuses the unbounded array. It is
  buffer 12, after the twelve tables (17 since slice 2's catch-up, below); the vertices are buffer 30, out of Slang's way. The
  frame's argument buffer is bound there and its textures made resident with
  `rb_use_textures`. A dev build checks the indices against the reflection of `cull3`,
  `mesh3`, `composite3` and `debug3`.
- **The depth read.** debug3's lines read the world's depth as a `texture2d<float>`, which
  Metal allows for Depth32Float; clean under `MTL_DEBUG_LAYER` and `MTL_SHADER_VALIDATION`.
- **Include order.** The engine's headers come before Metal's in `render3.mm`:
  `<os/object.h>` defines `os_release` as a macro, which takes `os_memory.h`'s function.

**Against Vulkan.** The gallery's 3D scenes on the M3 Max are run to run identical and
committed as references. `depth3` and `tonemap3_none` match Vulkan's and the CPU's exactly;
the rest differ by one unit in a channel at most, except a handful of edge pixels. The floors
of `cubes3`, `ortho3` and `debug3` are where it shows: their yellow is (192, 165, 19) here
and (192, 166, 18) on Vulkan and the CPU, whose exact value is 165.53 and 18.45. A probe
writing values across every 8-bit step into a `BGRA8Unorm_sRGB` target found Apple's encode
rounding 923 of 4,096 the other way from the exact curve, at most 0.047 of a unit past the
half (18.453 written as 19, 165.516 as 165); its sRGB decode of 8-bit texels is within
0.02% of the curve. So it is the hardware's encode, not this half, and nothing short of
encoding in the shader, which would change every 2D picture, moves it. Since a fifth of
those pictures is that one color, FLIP's mean is 0.015 against Vulkan's (and the CPU's),
over the 0.005 the CPU and Vulkan were held to; the 99th and 99.9th percentiles, 0.054 and
0.10 at worst, are within theirs. The render gate holds a GPU backend other than Vulkan to
a mean of 0.02 and the same percentiles.

**On iOS** the 3D half builds for the device and the Simulator. The Simulator's GPU cannot
run this renderer (above), so there the CPU renderer draws `orbit`, at a third of the
window's pixels.

## 3D slices 2 to 4 (Dec 5)

`render3.mm` brought up to renderer-d3d12's 3D half: models in both vertex formats, the five
maps with their mip levels and the 54 samplers, the frame's point lights and the four the cull
chooses per row, fog, the sky, MSAA with alpha to coverage, the debug views and GPU skinning.
Slice 5 (sorted blending, billboards, particles, decals, a cull per view) is not here: Metal
draws a blended material as a mask (`world3.h`'s `blend_supported` stays false) and its shaders
neither declare nor read the blended list. What differs from D3D12's, besides what slice 1 found:

- **The samplers.** A stage binds at most 16 samplers on Metal, so the materials' 54 are an
  argument buffer of their own (`Samplers3Set` in `render3_common.slangh`, under
  `KV_TARGET_METAL`), made once with the samplers' resource ids. It takes buffer 12, which is
  Vulkan's binding for them, so every table keeps Vulkan's number: lights 13, the chosen lights
  14, the palette 15, the skin stream 16, the sprites' bindless set 17 (now in
  `render3_textures.slangh`, which `mesh3` and `sky3` share; 28 since slice 5, below). The vertices stay at 30. The dev
  check reads all of them from `cull3`, `mesh3` and `sky3`.
- **Mip levels.** The backend keeps them (`KV_RB_MIPS`): a texture is made with its levels and
  each is a blit of its own after level 0. The sprites' samplers are not mipmapped, so they read
  level 0 as before.
- **`[[vertex_id]]` includes the base vertex**, and Slang passes it as it is (it compensates
  `[[instance_id]]`, not this). The skin stream is read at `vid` on Metal and at
  `vertex_offset + vid` elsewhere (`mesh3.slang`).
- **MSAA.** The multisampled color and depth are memoryless (private since slice 5, below) and
  resolve as the world pass stores (`MTLStoreActionMultisampleResolve`), the depth by its
  maximum, the nearest under reverse-Z, for debug3's lines. The sky draws in the same pass
  before it ends.
- **The vertex formats.** Vertex3Q is a vertex descriptor of its own (unorm16 x4, snorm16 x2
  twice, half2 twice, unorm8 x4); the draws bind the vertex buffer by format as D3D12's do.

The shader edits leave the other targets alone: GLSL and HLSL emitted from every 3D entry point
before and after are identical.

**Against Vulkan** (M3 Max, the render gate): the 31 new scenes are within the GPU limits of
Vulkan's; `skin3` at a FLIP mean of 0.0002, the gradients and fog under 0.007, `msaa3_4x` 0.003.
Two are past them for reasons outside this half. `models3_alpha`'s blend panel is Vulkan's
blended picture and Metal's mask (slice 5). `debug3_mips` differs in single pixels on its bands'
edges, where each GPU's quad derivatives round to the next level (mean 0.001, p99.9 0.21): the
gate now holds it to the backend's own references, as it holds the CPU renderer's. The 48
pictures are run to run identical and committed as Metal's references; the five slice 5 scenes
are not, until Metal draws them.

## 3D slice 5 (Dec 5)

`render3.mm` brought up to renderer-vulkan's slice 5: several views, each culled on its own and
drawn into its rectangle; the blended list, its bitonic sort and its one pipeline (meshes of
either format, skinned or not, billboards, particles and ribbons, soft particles and particles lit
by their run's four lights); billboards in the opaque path; decals, with the stencil that keeps
them off what takes none; blob shadows. `blend_supported` is true and the shaders declare the
blended tables on Metal (`KV_R3_BLEND`, in `render3_common.slangh`, is everyone's but D3D12's).
What differs from Vulkan's:

- **Every buffer index a stage has.** The slice's tables take Vulkan's numbers, 17 to 27, so the
  bindless set moves to 28 and the decals take 29, beside the vertex input at 30: the 31 a Metal
  stage binds. blend3's push block is 28 in compute, sky3's clear color 29. The opaque's depth is
  texture 0 (the bindless textures are in their argument buffer). The dev check reads every one.
- **The depth is Depth32Float_Stencil8**, which every Apple GPU draws into and samples, so every
  surface's `NoDecals3` is kept (Vulkan's has a fallback without the stencil; Metal needs none).
  The opaque pipelines write the run's reference into bit 0, its groups that take decals first
  with 0, then the rest with 1, as Vulkan's two ranges; the decals' boxes pass where it is 0.
- **No render area.** A Metal pass clears, keeps or drops a whole attachment. One view over the
  whole target clears as its pass begins, as before; views that share it are cleared whole once
  by a pass with no draws, each pass loads it, and a view with a clear color of its own, or over
  the view before (its depth and stencil only), draws sky3's `fs_clear` under its scissor:
  `vs_sky`'s triangle at the far plane, the depth and stencil always written. Those passes store
  everything, the samples too, since the next view's resolve writes the whole resolved target.
- **MSAA targets are private, not memoryless**: the samples outlive a pass when views share the
  target or the pass is split. A pass that keeps nothing neither loads nor stores them, so one
  view at four samples moves no more memory than before.
- **The split around the depth read.** Under MSAA the first pass stores the samples and resolves
  the depth by its maximum; the second loads them and samples the resolve, a texture apart from
  its attachment. At one sample the second pass tests the depth it samples, writing none.
- **The soft particles' and decals' surfaces** come from the view's inverse, whose second column
  the backend negates with the projection's y (slice 1's rule), so they needed nothing more.
- **`ddx_fine` is HLSL's**: Slang has none for Metal, whose `dfdx` is the only derivative, so the
  decals' pixel step is `ddx`/`ddy` there.
- **The blended pipeline's skinned vertex** passes the stream's index (the mesh's offset added) to
  `mesh_q` on Metal, where `[[vertex_id]]` already carries it in the opaque path.
- **A draw a slot, no multi-draw.** The blended list is one `drawPrimitives` indirect per slot,
  as the groups are one indexed indirect draw each; an indirect command buffer is the way to fewer
  calls if a game's list grows long (orbit's bench holds 65,536).

**Against Vulkan** (M3 Max, the render gate): `billboard3`, `blend3`, `decals3`, `particles3` and
`views3` within the GPU limits of Vulkan's (FLIP means 0.016, 0.013, 0.002, 0.015, 0.008), and
`models3_alpha`'s panel now fades (0.003). Every earlier Metal picture is byte for byte what it
was; the six are committed as Metal's references, 53 in all.

**Under validation** (`MTL_DEBUG_LAYER=1`, `MTL_SHADER_VALIDATION=1`, the debug build): warren
`--demo --two` and orbit with `--samples 1` and `4`, `--views 1` and `2`, `--decals 3 --soft 1
--particles 5000 --blended`, 75 s each, no message. **The bench**: orbit's 65,536 boxes take 2.2 ms
of the GPU's frame opaque and 4.3 ms blended, the sort included; recording the draw a slot costs
about 0.2 ms more of the frame at 120 Hz.

## Open, not blocking

- **Read-only buffers are `device`, not `const device`.** Metal warns "writable resources in
  non-void vertex function" for the sprite vertex shader, because Slang emits
  `StructuredBuffer` as writable. A warning today; it may cost Metal optimizations, and a
  stricter compiler could make it an error. Slang may have a way to mark them read-only for
  Metal; otherwise it is a Slang issue to file.
- **`kMaxTextures` lives twice:** `renderer_internal.h` and the array in
  `sprite_fragment.slangh`. The reflection check above should compare the array's length too.
- **What a frame costs against Vulkan's** on comparable work waits for numbers from the same
  scenes on both; arcfire's performance notes take the macOS ones.
