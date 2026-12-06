# 3D Slice 4 — Skins

Dec 3, 2026 · @starekrow · closed on Linux, D3D12 and Windows Dec 4; Metal and macOS Dec 5 (see Open)

## Goal and exit criteria

Slice 4 makes things in the 3D world move like bodies, not like boxes. Skins (joints, their
inverse binds, up to four weights a vertex) and clips (glTF's translation, rotation and scale
tracks) come through goldberg from Blender into the model file; a player samples clips and
crossfades between them; a pose is evaluated on the render side for looks, and in the sim,
with the engine's math, when the game reads it; the GPU backends skin in the vertex shader
and the CPU renderer skins as it transforms; a socket hangs one entity from another's
joint. The roadmap (`3D-Roadmap.md`, "Skeletal animation") says what each piece grows into;
slices 1 to 3 (`3D-Slice-1-PRD.md` to `3D-Slice-3-PRD.md`) are what this stands on.

**It is developed on Linux, on Vulkan and the CPU renderer, and the ports catch up.** Unlike
slice 3, this slice cannot keep out of the backends' 3D halves: skinning is a vertex stage
and a buffer of joint matrices. So it adds to what D3D12 and Metal owe, on top of slice 2's
milestone 7, and says so in its last milestone rather than pretending otherwise.

The slice proves that a character made elsewhere can be the player. If a rig from Blender
(or from Mixamo through Blender) cannot reach a running game without a hand step, if a pose
evaluated in float cannot come out the same on every thread count and build, if a hundred
skinned characters cost the frame more than their triangles do, or if a sword cannot stay in
a hand through a crossfade, this is where it shows, before effects put noise on top.

It is done when:

- A character rigged and animated in Blender, saved as a `.blend` with its actions, is a
  skinned model in `viewer3` and in a game with no step between but the cook: it stands in
  its bind pose, plays each of its clips, and crossfades between any two.
- warren's player is a Mixamo character, through Blender (the roadmap's test): it idles,
  walks and runs by its speed with crossfades, turns to face its way, and carries a sword in
  its right hand by a socket, the sword following the hand through every clip and fade. Its
  files are committed beside a note of where they came from and on what terms.
- A recording of warren with the skinned player and `--bench N` skinned walkers replays to
  the same hash every tick: on 1 and 16 threads, in debug and ship, with early reads ordered
  and from snapshots, on Vulkan and the CPU renderer (`tools/determinism-check.sh`). The
  poses the sim reads (the socket's hand) are part of that hash; the poses drawn are not.
- The gallery gains `skin3` (a skinned model at fixed poses: the bind pose, a clip's frame,
  a crossfade's midpoint), with references on Vulkan and the CPU at both settings, inside the
  perceptual measure of each other.
- A second `goldberg cook` of the character runs no step, and two cooks give the same bytes,
  on one thread and on every core; a model with no skin cooks to the same bytes as before
  but for the version.
- Every earlier gallery scene is what it was, byte for byte where it was exact; orbit's hash
  at tick 600 is unchanged.
- Numbers, in the notes: the pose's cost in the sim for 1, 100 and 1,000 characters; the
  frame's cost for 100 and 1,000 skinned characters on Vulkan and on the CPU renderer, against
  the same meshes unskinned; a clip's bytes against its glTF; the cook cold and warm.

## Before the slice

Slice 2 is closed on Linux and open elsewhere (its milestone 7: D3D12 and Metal). Slice 3 is
closed on Linux; its milestone 8 (Windows and macOS: the build, the cook's bytes, the replay's
hash) is open. Both stay theirs. This slice's GPU work is written for Vulkan first, in Slang,
so the other backends get the same shader source; what they owe is their side of the new
buffer and pipeline.

Two things are taken here because skins need them, and nothing else is:

- **The `.mok` grows a version** (3), and with it every model cooks again once. A model
  with no skin writes the same sections it does today.
- **The Blender converter exports skins and actions.** Its fixed settings change, which
  cooks every `.blend` again; the kit, the crate, the brazier and the crypt have no
  armature and should come out the same but for the version. A test holds that.

## What the code has

- **`.mok`** (`modules/mok`) is sections with a version (2: colliders): strings, meshes,
  primitives, vertices, indices, materials, nodes, roots, colliders. Its vertex is 28
  bytes, quantized, the GPU's own format (`MokVertex`, `Vertex3Q`): position as fractions of
  the mesh's box, normal and tangent octahedral, two uv sets as halves, a color. It has no
  room for joints or weights, and no skin or clip section: slice 2 called them reserved,
  and reserved nothing.
- **The `gltf` cook** keeps a skinned mesh unskinned, with a message ("a skin, left out
  until 3D slice 4"); it never reads `JOINTS_0` or `WEIGHTS_0`, and ignores animations
  without a word. The Blender converter (`converters/blend_export.py`) exports with
  `export_skins=False` and `export_animations=False`, "clips are 3D slice 4's".
- **`model3`** keeps the nodes, their names, parents and local placements at runtime, and
  spawns a model as rows: a root, a row a node, a row a primitive under its node
  (`Transform3`, `Local3`, `Parent`, `Mesh3`). It returns only the root; there is no way to
  a node's row by name.
- **`scene3`** composes `Transform3` from `Local3` and `Parent` in PostSim, depth by depth,
  as sim state. A child points at an entity, never at a joint.
- **`render3` and the backends** keep instances as persistent rows (`GpuInstance3`, with
  spare words), turn them into matrices in a compute pass, and draw by multi-draw-indirect,
  a pipeline for each of four material variants and two vertex formats (`kR3Pipelines` 8).
  The CPU renderer transforms each instance's vertices in `setup()` before it rasterizes:
  that loop is where CPU skinning goes. Nothing anywhere mentions a joint.
- **`anim`** plays 2D clips (uv, tint, position, rotation as an angle, scale as x and y,
  events) on sprites, with `AnimPlayer` as sim state and `AnimEvent` and `AnimFinished`.
  Its README leaves out blending, a target per track and skinning; its channel list "has
  room". A 2D game links it.
- **`math`** has `quat`, `quat_slerp` (out of line) and `quat_nlerp`, `affine3` and its
  inverse, `Placement3`, on the engine's transcendentals: what a pose is made of.
- **Hashing**: a ktable or a component is sim (hashed and saved) or cosmetic (never hashed,
  and a sim system that reads it fails `engine_init`). The engine requirements say a pose
  is sampled at the render's interpolation point while the clip's time advances on the tick.
- **No skinned or animated glTF is in the repository.** The Khronos samples were chosen for
  materials (slice 2); none has a skin.

## The shape

### Where things are

| Module | Holds | Depends on |
|---|---|---|
| `mok` | version 3: skins (joints as nodes, inverse binds), the skinned vertex stream, clips | as now |
| `anim3` (new) | `Pose3`, `Animator3`, `Socket3`; a clip sampled, two blended; the pose in the sim when asked and for the render every frame | `core`, `math`, `scene3`, `model3` |
| `model3` | a skinned model spawned as rows with its skeleton; a node's row by name | as now |
| `render` (`types3.h`, `world3.h`) | a skinned mesh's second vertex stream; the joint palette, per frame; a palette offset in the instance | as now |
| `render3` and its shaders | skinning in the vertex stage, from the palette | as now |
| `renderer-vulkan` | the palette buffer, the skinned pipelines | as now |
| `renderer-cpu` | skinning in the vertex transform | as now |
| goldberg | skins, weights and clips in the `gltf` cook; the Blender converter's skins and actions | `mok` |
| `tools/viewer3` | a model's clips: play, step, crossfade; the skeleton drawn | as now, `anim3` |
| `examples/warren` | the player as a skinned character with a sword; skinned walkers | as now, `anim3` |

`anim3` is new, not `anim` grown (see "For review"): `anim` is 2D and a 2D game links it,
and its clip is a list of channels on one target, where a 3D clip is a target a track. They
share words (a clip, a player, loop modes, `Finished`) and no code. `anim3` needs no
renderer: it writes joint matrices into a component, and the render reads them as it reads
`Mesh3`.

### The model file

`.mok` version 3 adds three sections, all absent from a model with no skin:

- **Skins**: a skin is its joints (node indices, at most 240) and an inverse bind matrix
  each (`affine3`, 48 bytes), and the node it is bound under. A primitive names its skin.
- **The skin stream**: for each skinned primitive, beside its 28-byte vertices, a second
  stream of 8 bytes a vertex: four joint indices (u8, into the skin's joints) and four
  weights (u8, unorm, summing to exactly 255, with the remainder put on the heaviest by the
  cook in a fixed rule). A vertex with more than four weights keeps its heaviest four,
  renormalized; the cook counts them and says so once a file. The 28-byte vertex does not
  change, so an unskinned mesh, and a skinned one drawn unskinned, cost what they cost now.
- **Clips**: a clip is a name, a length in seconds, and tracks; a track is a node (by
  index, and by name for clips bound to another model), a channel (translation, rotation,
  scale), an interpolation (step or linear; cubic is refused by name until it is built) and
  its keys (times as f32 seconds, values as f32: three or four a key). Rotation keys are
  stored with their sign made continuous by the cook (each the same hemisphere as the one
  before), so slerp and nlerp take the short way without a test at runtime.

Clips belong to a model, and may stand alone: a `.mok` with a skeleton and clips and no
mesh is a clip library, bound to a model at load by joint names. Mixamo's walk and run are
two such files, or one model's actions.

### The cook

- **`gltf`**: reads `skins`, `JOINTS_0`/`WEIGHTS_0` (u8, u16 or float; any accessor glTF
  allows), and `animations`. A channel whose target is not a node of a skin and not a node at
  all is reported and dropped; a morph-target channel is reported once (morphs are a
  non-goal). Weights are quantized after the four are chosen; joints are remapped from the
  glTF skin's order to the file's (the same order: no reordering yet). Deterministic, as
  the rest: the same bytes in, the same bytes out, on every platform.
- **Keys are kept as authored**, not resampled: Blender's exporter samples actions at the
  scene's frame rate already. A clip with many keys of the same value is not thinned yet;
  the notes measure what thinning would save.
- **The Blender converter** turns on skins and actions with fixed settings: every action
  exported as a clip by its name, sampled (`export_force_sampling`) at the scene's rate, no
  NLA merge, deformation bones only (`export_def_bones`), the armature's rest pose as the
  bind pose. Whether those settings give the same bytes from one Blender to the next is
  measured (the one at hand now, and the next installed) and written down.
- **Mixamo** reaches the cook as Blender's: its FBX files (a character, and clips "without
  skin") imported into Blender by script, the clips made actions of the character's
  armature, saved as one `.blend`, then the converter. The script is a tool of its own
  (`tools/mixamo-import.py`, run in Blender), not a converter: an FBX is not a source
  goldberg cooks (FBX stays out of the engine, as the roadmap has it). The FBX files are
  committed beside the `.blend` and the `.glb`, so the `.blend` can be made again.

### Poses

A pose is a skeleton's local placements, one a joint, and the joint matrices made from them
(each joint's world matrix in the model, times its inverse bind). In `anim3`:

- **`Animator3`** beside a skinned model's root row: up to two clips playing (the current
  and, while a fade runs, the one it fades from), each with its time, rate and loop mode
  (once, loop); the fade's length and how far it has gone. `anim3_play(ctx, entity, clip,
  fade_seconds)` starts a clip, fading from whatever plays. Times advance on the tick, as
  `anim`'s do; a clip that ends emits `Anim3Finished{entity, clip}`.
- **Sampling**: for each joint, the clips' tracks at their times: step, or linear with
  `nlerp` for rotation, or `slerp` (see "For review"). A joint with no track keeps its rest
  placement. Two clips are blended per joint by the fade's weight, translation and scale
  linearly, rotation by nlerp. Then the joints are composed root to leaf in the skin's
  order, and the inverse binds applied.
- **Where it is evaluated.** For the render, in Frame, at the interpolation point (the
  clips' times between this tick's and the last, as `Transform3` is interpolated), into a
  cosmetic palette the extract hands to the renderer. Every skinned row, every frame.
- **In the sim, when asked.** A model spawned with `Pose3` (or given one later) also has
  its pose evaluated in Sim, after `anim3`'s times advance and before what reads it,
  with the engine's math, into `Pose3`: the joints' placements in the model, hashed and
  saved. What reads it: sockets, a hitbox on a bone, an aim from a hand. A model without
  `Pose3` costs the sim only its clips' times.
- **Deterministic**: the sim's pose uses only `math`'s functions (no libm), sums in a fixed
  order, and is tested to the bit against Linux's numbers in every build. The render's pose
  may use the same code; it is not hashed.

### Sockets

`Socket3{ Handle model; u16 joint; Placement3 offset; }` on a row makes its `Local3` the
joint's placement in the model times the offset, so `scene3`'s compose puts it in the world
under the model's root (which it must be parented to). `anim3_joint(e, model, "hand_r")`
finds a joint by name. The socket is written in Sim from `Pose3`, so a model with sockets
needs `Pose3`; the sword then follows the hand in the sim's poses, and is drawn there,
interpolated as any `Transform3`. (The render's pose and the sim's are the same clips at
nearly the same time; a socket drawn from the sim's pose lags the hand by at most the
interpolation, which the slice looks at and says.)

### Rows

`model3_spawn` of a skinned model spawns, as now, a root, a row a node and a row a primitive.
The joints are nodes, so their rows exist; they are not moved by the pose (the pose lives in
`Pose3` and the palette, not in a row a joint), so a skinned model of 60 joints writes no
60 rows a tick. `model3_node(e, model_row, "name")` gives a node's row, for what a game
parents to a node that is not a joint. A skinned primitive's `Mesh3` names its skin root,
from which the extract finds the palette.

### Drawing

- **The palette**: per frame, the joint matrices of every skinned row drawn, as 3x4
  matrices, packed into one buffer the renderer uploads once a frame; each skinned instance
  carries its offset into it (a spare word of `GpuInstance3`). At most 240 a skin.
- **GPU**: a skinned primitive binds its second stream; the vertex stage blends the four
  joint matrices by their weights and transforms position, normal and tangent by the blend
  before the instance's matrix. Pipelines gain a skinned variant of each, quantized only
  (`kR3Pipelines` 8 to 12): a skinned mesh is always the cook's. Culling uses the mesh's
  bounds grown by the cook to cover its clips (the clips' poses' bounds over the bind box),
  so a character's raised arm is not culled; a clip bound later from a library uses the
  bind box grown by a margin the game sets.
- **The CPU renderer** blends the same four matrices in `setup()` before the instance's
  transform, at both quality settings, in float, matching the GPU within the perceptual
  measure. It is the slowest new thing here; the notes say how slow.
- **D3D12 and Metal** get the palette buffer and the skinned pipelines in the last
  milestone, from the same Slang source.

### viewer3

A model with clips lists them; a key plays the next, another crossfades to it over a set
time, another steps a frame; `debug3` draws the skeleton (a line a bone, the joints as
points). A model that is only clips is shown on the last model viewed, if their joint names
meet.

### The example

warren's player becomes a Mixamo character (`examples/warren/assets/hero`): one of
Mixamo's characters and four of its clips (idle, walk, run, a swing), imported by
`tools/mixamo-import.py` into `hero.blend` and committed exported as `hero.glb`, as the kit
is, with the FBX files and `LICENSE-Mixamo.txt` (where they came from and on what terms;
attribution is not required, and the note says so). It idles at rest and walks or runs by
its speed (a crossfade at each change), turns to its way, and swings on a key. A sword (a
model of its own, made by script) hangs from the right hand by a socket.

The cook's and `anim3`'s tests use a rig of their own, made in Blender by script
(`tools/goldberg/tests/skin/make_rig.py`: a few boxes on a chain of joints, with two short
actions), small enough to check by hand. `--bench N` walkers are the same
character, each with its own clip times. The recording is made again; orbit stays as it is.

The capsule stays the character's collider: the skin is drawn, the capsule walks.

### The gallery

`skin3`: the hero at three fixed poses side by side (bind, a frame of walk, the midpoint of
a walk-to-run fade), lit as `level3` is, from a fixed camera; Vulkan and CPU references at
both settings.

## Out of scope

Morph targets, IK, root motion, ragdolls (the roadmap's non-goals); clips on a joint mask
and additive clips (TD32, P2); cubic interpolation; more than two clips at once; a state
machine or a blend tree (the game calls `anim3_play`); events inside 3D clips (a key that
emits); compression of clips; LOD for skins; skinning in a compute pass, and the skinned
vertices kept for a second pass (shadows are later); a joint's row moved by the pose; a
glTF with several skins on one mesh; retargeting between skeletons of different names or
proportions; anything in D3D12's or Metal's 3D half
before the last milestone.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| TA1 | `.mok` version 3: skins of up to 240 joints with inverse binds; a second vertex stream of four joints and four weights; clips of translation, rotation and scale tracks, step and linear; checked by its reader | P0 |
| TA2 | The `gltf` cook reads skins, weights and animations; at most four weights a vertex, reported when more; deterministic | P0 |
| TA3 | The Blender converter exports armatures and actions with fixed settings; a model with no armature cooks as before | P0 |
| TA4 | Clips that stand alone, bound to a model's skeleton by joint names | P1 |
| TA5 | `anim3`: `Animator3`, clips sampled step or linear, a crossfade of two, `Anim3Finished`; times on the tick | P0 |
| TA6 | The render's pose every frame at the interpolation point, as a palette; cosmetic | P0 |
| TA7 | The sim's pose when asked (`Pose3`): the engine's math, a fixed order, hashed and saved; the same bits on every thread count and build | P0 |
| TA8 | `Socket3`: a row placed at a joint of a model, by name, in the sim | P0 |
| TA9 | GPU skinning in the vertex stage on Vulkan: the palette buffer, the skinned pipelines, bounds that cover the clips | P0 |
| TA10 | CPU skinning in the CPU renderer at both settings, within the perceptual measure of Vulkan | P0 |
| TA11 | `model3_node`: a node's row by name | P1 |
| TA12 | `viewer3`: a model's clips played, stepped and crossfaded; its skeleton drawn | P1 |
| TA13 | warren's player and `--bench` walkers as a skinned character with crossfades and a sword by a socket; its recording in `tools/determinism-check.sh` | P0 |
| TA14 | The gallery's `skin3`; every earlier scene and orbit's hash unchanged | P0 |
| TA15 | A Mixamo character and its clips through Blender, by the import script, committed with a note of their source and terms | P0 |
| TA16 | D3D12 and Metal: the palette buffer and the skinned pipelines; Windows and macOS: the build, the cook's bytes, the replay's hash | P0 |
| TA17 | READMEs for `anim3` and what changed; numbers in a notes page; the task index; the roadmap corrected where this slice proved it wrong | P1 |

## Milestones

Each leaves the tree building and every example running. All but the last are done on Linux.

1. **The file and the cook** (TA1 to TA4). `.mok` 3 and its reader's tests; skins, weights
   and clips in the `gltf` cook from a test glTF made by script; the Blender converter's
   settings and the test that the old `.blend`s cook the same; the test rig made in
   Blender.
2. **Poses** (TA5, TA7, TA8). `anim3` in the sim: clips, the player, the fade, `Pose3`,
   sockets; a test of a pose's bits against Linux's, and of a socket through a fade; the
   numbers for 1, 100 and 1,000 characters.
3. **Drawing** (TA6, TA9, TA10, TA14). The render's pose and the palette; Vulkan's skinned
   pipelines; the CPU renderer's skinning; the gallery's `skin3`; the frame's numbers.
4. **Tools** (TA11, TA12, TA15). `viewer3`'s clips and skeleton; `model3_node`; the Mixamo
   import script and the hero through it.
5. **The example** (TA13). warren's hero, its sword, its walkers; the recording and its
   place in the determinism check.
6. **Close, on Linux** (TA17). The numbers; the docs; the roadmap.
7. **D3D12, Metal, Windows and macOS** (TA16). With or after slice 2's milestone 7 and
   slice 3's milestone 8, on their machines.

## For review

Choices the draft made that the slice can still turn:

1. **Names**: `anim3`, `Animator3`, `Pose3`, `Socket3`, `Anim3Finished`;
   `examples/warren/assets/hero`; the gallery's `skin3`; the requirement prefix TA.
2. **A new module, not `anim` grown.** `anim` is 2D, a 2D game links it, and TD1 says it
   pays nothing for 3D. The roadmap left this open ("`anim` or new").
3. **Clips live in `.mok`**, not a file type of their own: a clip library is a `.mok` with
   a skeleton and no mesh. One reader, one cook, and a model's own actions need no second
   file. The cost: a `.mok` that is only clips reads oddly, and `model3` must load one
   without drawing it.
4. **A second vertex stream, 8 bytes**, not a wider vertex: unskinned meshes keep their 28
   bytes and their pipelines, and a skinned mesh's stream can be dropped for an unskinned
   draw. u8 joints cap a primitive at 256 of its skin's joints, which 240 fits.
5. **Rotation by nlerp in the blend; slerp or nlerp between keys is open.** Keys from
   Blender are a frame apart, where nlerp's error should be far below a pixel, at a
   fraction of slerp's cost. The draft samples with nlerp and measures the difference against
   slerp on the hero's clips; if a clip with sparse keys shows it, linear tracks get slerp.
6. **The sim's pose only when asked** (`Pose3`), and the render's always: the roadmap's
   split. A game with a hundred background characters pays the sim nothing for their
   bones. The cost: a socket needs `Pose3`, so warren's player is posed in the sim each tick
   and again for the render each frame.
7. **Joints are not moved as rows.** A pose is a component and a palette, not 60 rows of
   `Transform3` a character: `scene3`'s compose would otherwise walk every bone of every
   walker every tick. Something parented to a joint goes through `Socket3`.
8. **Sockets in the sim**, from `Pose3`: the sword is where the sim says, and a hitbox on it
   would be. It may lag the drawn hand by the interpolation; if that shows, a cosmetic
   socket (from the render's pose) is the fix, for things the sim never reads.
9. **The hero is a Mixamo character, committed** (decided Dec 3: Mixamo's terms allow it,
   and ask no attribution), with a note of its source and terms beside it. Its FBX files
   are committed too, so the `.blend` can be made again by the import script. The tests'
   rig is the slice's own, made by script.
10. **Keys as authored, not resampled or thinned**, and no clip compression: the notes
    measure what it would save before anything is built for it.
11. **Bounds grown by the cook to cover the model's own clips**, so culling needs nothing
    at runtime; a library's clips use a margin.
12. **The CPU renderer skins in float, per vertex, per instance, each frame.** It will be
    slow for 1,000 walkers; the slice measures it and does not chase it, as slice 3 did
    the lit shading.
13. **This slice adds to the ports' debt.** Skinning is a vertex stage; there is no way to
    draw a skin on D3D12 or Metal without their part. The draft puts it last, after slice
    2's milestone 7, and does not block the Linux close on it.

## Open

Turned while it was built (milestone 1), where the text above still has the draft's words:

- `MokNode` gains `skin` (and a pad, 64 bytes a node), so a model with no skin cooks to the
  same bytes as version 2 but for the version and each node's `skin` (none), not to the
  same bytes outright. Held for every model the repository cooks (the samples, the kit, the
  crypt, the brazier): every other section is byte for byte what it was.
- A skinned primitive's stream is named by a word that was padding (`first_skin_vertex`);
  the skin and clip sections are written only when there are any.
- The weights are chosen and quantized by the cook from every set the vertex has, and the
  Blender converter exports every influence for it to choose from (`export_all_influences`):
  one rule, wherever the model came from. A vertex with no weight is its first joint's.
- The cook's test rig is a glTF made by script (`tools/goldberg/tests/skin`), not by
  Blender; the Blender rig (`tools/goldberg/tests/blend/make_rig.py`) is in the blend
  converter's test folder, which `tools/model-cook-check.sh` cooks twice.
- Blender 5.3's exporter, with keys sampled (`export_force_sampling`), writes every bone's
  translation, rotation and scale at every frame of an action, whether keyed or not: the
  rig's two actions of five and three keys are 18 tracks of 342 keys. Thinning is for the
  notes to measure (above, 10).
- The brazier, a `.blend` with a bevel modifier, exports a few bytes apart (a unit in the
  last place) depending on what Blender exported before in the same process: the bytes are
  not a function of the settings alone. Builds cook its committed `.glb`, so nothing built
  changed; the kit and the crypt, with no modifier, export the same bytes as before.

Turned while it was built (milestone 2):

- **`Pose3` holds the joints asked for, at most eight, not the whole skeleton**: 240
  placements a row is 9.6 KB hashed every tick, and the sim reads a hand or a bone or two.
  `pose3_of(model, names)` asks; only those joints' chains are composed (the locals are
  sampled whole).
- **A socket names a `Pose3`'s slot**, not a joint: `Socket3{posed, slot, offset}`. The
  joint is the slot's node.
- **The sim's composition is `scene3`'s** (`placement3_compose`), not matrices: a socket's
  `Local3` is a placement, and under non-uniform scale both keep the parent's scale along
  the child's axes. The joint matrices the renderer skins by are milestone 3's.
- **Clips bound by name to another model (TA4)** came after the milestone's commit, asked
  for: `Animator3::clips` names another file, and anim3 binds its tracks to the model's
  nodes by name once a pair (and again when either is rebuilt), caching the binding in its
  state, which is content, not sim state. A track whose joint the model lacks is skipped;
  a pair that shares no name is warned of.
- **The numbers**: 1,000 poses of a 65-joint skeleton mid-fade (two clips of 130 tracks of
  30 keys, a hand's chain composed) take 2.4 ms in dev and in ship, about 2.4 µs a
  character (`modules/anim3/tests`). 1 and 100 were not measured apart: the work is per
  row, so they should be that fraction of it.

Turned while it was built (milestone 3):

- **No new pipelines.** A skinned instance is the quantized pipeline's with a flag
  (`kR3Skinned`) and its palette's place in a spare word of `GpuInstance3`; the vertex stage
  branches on the flag. `kR3Pipelines` stays 8, which D3D12 and Metal share.
- **The palette is a host-visible buffer a frame in flight** (`kR3MaxPalette`, 65,536 joint
  matrices, about 3 MB each), written whole each frame; each skinned instance is given its
  place as the frame begins (`rw3_frame`), and one with no palette that frame is drawn as
  cooked. The skin stream is a storage table beside the quantized vertices, uploaded only
  for skinned meshes' runs.
- **`SV_VertexID` is the index within the draw, without its vertex offset**, on Vulkan as on
  D3D: Slang keeps D3D's meaning. The skin stream is read at the mesh's offset plus it.
  Found when the gallery's full run drew `skin3` empty: alone, the rig was the only cooked
  mesh and its offset 0.
- **Uploading the skin stream for every cooked mesh moved another scene**: in the gallery's
  full run `models3_mirror` came out 21 pixels apart from its reference (a texture's hard
  edges), though the scene alone was the same with the old shader and the new. Uploading
  only skinned meshes' runs put it back exactly. The cause was not pinned; the upload ring
  filling sooner, and some upload landing a frame later, is the guess.
- **Culling grows a skinned mesh's sphere to twice its cooked one**, not the cook growing its
  bounds by its clips (above, 11): simpler, and a clip bound later from another file is
  covered too. The cook's bounds wait for a model that needs them.
- **`Skin3 { owner, node }` is mesh3's** (its extract hands it to render3), and
  `model3_spawn` writes it naming the model's root row, so the `Animator3` goes on the root
  row. `anim3.draw` (Frame) hands render3 each skinned node's palette, its clips' times
  moved back from the tick's by the part of the tick the frame has not reached.
- **D3D12 and Metal compile the skinning out** (`KV_R3_SKIN` in `render3_common.slangh`):
  their shaders neither declare nor read the palette and the skin stream, so they draw
  skinned meshes as cooked until their milestone, and nothing of theirs changed. (D3D12
  skins since Dec 4: "Milestone 7 on Windows", below.)
- **The gallery's `skin3` draws a rig made by script** (`examples/samples3/assets/Rig`), not
  the Mixamo hero, which is milestone 4's: three columns at rest, half bent, and half way
  through a fade. Vulkan's and the CPU's pictures are exact against their references and
  within the perceptual measure of each other.
- **Not measured yet**: the frame's cost for 100 and 1,000 skinned characters, on Vulkan and
  the CPU renderer. It wants warren's walkers skinned (milestone 5).

Turned while it was built (milestone 4):

- **A skinned primitive is drawn at the model's root, not its node** (glTF's rule: a skinned
  mesh's node does not move it). Milestone 3 placed it at its node and took the node's rest
  back out of the palette: the same picture, but the bounds and the culling sphere were the
  node's, which under Mixamo's armature (a hundredth, turned a quarter) is a hundredth of
  the character. The rig's node is at the origin, so neither the gallery nor a test showed
  it; the hero did, in `viewer3`, framed on a box of two centimeters. `model3_spawn` hangs a
  skinned primitive's row from the root, its box is in the model's space, and
  `anim3_palette` lost its `rest`.
- **`model3_node(m, nodes, name)`, not `(e, row, name)`**: a spawned row does not know its
  node, so `model3_spawn` fills an array of a row a node when given one, and the lookup is
  by name into it. A search of the table by parent links would have had to tell siblings
  apart by the order they were spawned in.
- **The hero is Mixamo's "Ch39"** with "Idle", "Walking" and "Running" from its "Action
  Adventure Pack" and "Sword And Shield Slash", each its own FBX (the pack is a zip of a
  file a clip). The character's FBX is not committed: 42 MB, four 4096-pixel textures.
  `make_hero.sh` makes a `.blend` from it and the clips' FBX files, which are, and exports
  it as `hero.glb`, 4.8 MB (2.8 of it the two textures, 0.4 the four clips), which the
  build cooks. The `.blend` is not kept, unlike the kit's: it is the same mesh and textures
  again (4.5 MB that git cannot compress), differs on every save by the time Blender writes
  in it, and the script makes it again. The same files make the same `.glb` twice.
- **The import script changes three things**: the textures to 1,024 pixels; the material
  plain (Mixamo's non-PBR material brings specular and glossiness maps, which the exporter
  read as half metal with gloss as roughness: a tin figure), keeping the colour and normal
  maps; and the root motion out (the hips' travel from the first key to the last,
  subtracted along the two level axes, the sway kept: the walk went 175 cm a cycle and now
  sways 2 cm, and loops where it starts). The game moves the character.
- **A clip made for another character is refused** by the script (a bone of the character's
  missing), not bent to fit; at run time `anim3` binds by name and skips what is missing.

Turned while it was built (milestone 5):

- **The hero is held by every level's scope** (`asset_scope_add` in the `LevelLoading`
  handler): a level is built only once the hero and its sword are, so the first tick of a
  level always has its clips, whatever the load took. Loaded once, at startup; the global
  scope keeps it between levels.
- **A row a character, not a row a node.** `model3_spawn` would make 56 rows a character
  (54 nodes, the root, the primitive), which nothing moves; warren spawns the one skinned
  primitive's row under the body (at its feet, turned to face the body's way: Mixamo's
  characters face +z) with its `Skin3` naming the body, which carries the `Animator3`. The
  sword's two rows hang under that row by `Socket3`.
- **The grip is found from the bind pose, not typed in**: in the T-pose, the grip's middle
  a little short of the middle finger's root and toward the palm, the blade forward and
  its edges up and down; that, brought into the hand joint's space (its scale a hundredth,
  so the offset's is a hundred).
- **The clip by speed, after the walk, before `anim3.advance`**: idle below 0.25 m/s (0.5 to
  leave it), run above 2.6 m/s (2.2 to leave it), walk between, crossfading over 0.25 s at
  each change; walk and run at the rate that keeps the feet on the ground (the clips' paces,
  1.70 and 4.51 m/s, from the hips' travel the import took out). The swing plays once,
  through, faded in over 0.1 s, then the gait again. The bench walks at the walk's pace
  (1.7 m/s, from 2.8).
- **`anim3_palette` composed each joint's chain from the root**, so a hand's dozen joints
  were composed again for each of 52: 25 µs a character in `anim3.draw` at 100 walkers.
  `anim3_model_spaces` places every node once from its parent's (the same bits, checked
  against `anim3_model_space` in the tests): 8 to 11 µs.
- **The numbers** (warren `--bench N` in the hall, a dev build, the profiler, per frame;
  `--unskinned` draws the walkers' meshes as cooked, their clips still run). The hero is
  32,098 triangles, so 1,000 are 32 million:

  | walkers | Vulkan GPU, skinned | unskinned | `anim3.draw` (CPU) | CPU renderer, skinned | unskinned |
  |---|---|---|---|---|---|
  | 100 | 3.56 ms | 3.39 ms | 1.14 ms | 0.94 s | 0.81 s |
  | 1,000 | 21.4 ms | 19.3 ms | 8.3 ms | about 5 s | about 5 s |

  Skinning costs the GPU about 0.17 ms at 100 and 2.1 ms at 1,000; the GPU's frame is the
  triangles'. `anim3.draw` runs on the main thread, one character after another: at 1,000
  it is the frame's largest piece of the CPU's after `collision3.resolve`. The CPU renderer
  is the triangles' too (decision 12: measured, not chased); at 1,000 it draws a frame in
  five seconds, and the skin's share is lost in that. The pose in the sim is the player's
  alone (the walkers have no `Pose3`) and does not reach the profiler's top zones; 1,000
  poses take 2.4 ms in the tests (above, milestone 2).
- **The palette holds 65,536 joints a frame**: 1,260 of the hero. `--bench` goes to 2,048;
  past 1,260 a walker is drawn as cooked, in its bind pose.
- **The recording is made again** (`round.kvr`, 3,600 ticks, 20 walkers, 2.0 KB): the
  demo swings at each crate and urn it picks, so the swing is in it. With the walkers
  slower it now goes through the hall, the deep and the crypt, not back to the hall.
- **The CPU renderer's replay outran its time limit, and the check passed it anyway.** With
  the skinned hero and 20 walkers the CPU renderer replays about 20 ticks a second at
  `--rate 4`; at 90 s it stopped at tick 1,830, "matched so far", and the check's pattern
  (`*matched*`) took that for a pass. warren's replays must now say they ended, but for the
  CPU one, which is asked for the first 1,200 ticks (the hall's round, its crates and
  swings) and must match those. (arcfire's replays are matched the old way: whether they say they ended
  was not looked at.)

At the close on Linux (milestone 6; the numbers are in `docs/design/anim3-notes.md`):

- **The clips are larger in the `.mok` than in the glTF** (604 KB against 450 KB for the
  hero's four): each track keeps its own key times, where glTF shares a clip's, and Blender
  writes every channel of every joint, 272 of the 624 tracks never moving. Folding those
  and sharing the times would make 288 KB. Measured, not built (decision 10).
- **nlerp between keys is enough** (decision 5): over every span of the hero's clips it is
  within 0.13° of slerp.
- **The socket is not a tick behind; it cuts the curve.** The sword is drawn between the
  sim's poses along the chord, the hand on the clip's curve at the frame's time: in the
  swing the grip strays up to 25 mm and the blade's tip 64 mm, two and four pixels at
  warren's camera, for a frame or two. A cosmetic socket (decision 8) waits for a game
  where it shows.
- **A pose in the sim is about 3 µs** (65 joints, mid-fade, a hand placed; 1,000 in 2.4 to
  3.5 ms, dev and ship); **a pose drawn about 8 to 11 µs** (every joint, and the palette).
- **The hero cooks in 0.31 s cold and 3 ms warm**; its import from Mixamo's FBX files
  through Blender takes 3.1 s and makes the same `.glb` twice.

Milestone 7 on Windows (Dec 4; `3D-Slice-1-PRD.md`, "On Windows", has the whole account): D3D12
skins. `KV_R3_SKIN` is on for it, the palette at `t15` and the skin stream at `t16`, and the
gallery's `skin3` is Vulkan's picture to the pixel (FLIP 0). warren draws the hero, its sword and
20 walkers under the debug layer with no message; the skin is 5.6 ms of a 39.5 ms GPU frame
at 1,000 walkers (`docs/design/render3-notes.md`, "On Windows"). The rig cooks to Linux's bytes, and
warren's recording, hero and walkers in it, matches. Metal and macOS remain.

Milestone 7 on macOS (Dec 5; `docs/design/renderer-metal.md`, "3D slices 2 to 4"): Metal skins.
`KV_R3_SKIN` is on for every backend, the palette at buffer 15 and the skin stream at 16.
Metal's `[[vertex_id]]` includes the draw's base vertex (Slang passes it as it is), so the
stream is read at it unchanged there. The gallery's `skin3` is at a FLIP mean of 0.0002 against
Vulkan's; warren draws the hero and its walkers under Metal's validation with no message, the
rig cooks to Linux's bytes, and warren's recording matches.

- [ ] Blender's exporter's bytes for armatures and actions from one Blender version to the
      next: measured in milestone 1 and again at the next Blender; if they differ, the committed
      `.glb` (as the kit's) is what the build cooks, and the `.blend` is the source by hand.
- [x] Mixamo's files committed (Dec 3): yes, with a license note beside them; attribution
      not required.
- [x] Whether nlerp between keys is enough (above, 5): yes, within 0.13° of slerp on the
      hero's clips (Dec 4, milestone 6).
- [x] How far the socket lags the drawn hand at 60 Hz (above, 8): it does not lag; it cuts
      the curve, by up to 25 mm at the grip in the swing. No cosmetic socket yet (Dec 4,
      milestone 6).
- [x] The gallery's measure for skinned triangles: `skin3` is within it, Vulkan's and the
      CPU's pictures of the rig, and the hero's on both by eye and by the pixel (Dec 4,
      milestones 3 and 4).
