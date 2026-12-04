# Skins, clips and poses: notes and numbers

Dec 4, 2026 · 3D slice 4, milestones 1 to 6 · defends
[principle 1](../principles.md#1-deterministic-behavior) (the same tick everywhere)

What was measured and found while `.mok` 3's skins and clips, goldberg's skinned cook,
`anim3`, skinning in render3, the Vulkan and CPU renderers, `viewer3`'s clips and warren's
hero were built, on Linux. The module pages say how they work now
([anim3](../../modules/anim3/README.md), [model3](../../modules/model3/README.md),
[mok](../../modules/mok/README.md), [goldberg](../../tools/goldberg/README.md),
[viewer3](../../tools/viewer3/README.md), [warren](../../examples/warren/README.md)); the
slice's own record of what turned is its PRD's "Open" section
([3D-Slice-4-PRD.md](../PRDs/3D-Slice-4-PRD.md)). This page is the record.

## Numbers

The laptop (Ryzen 7 7840U, Radeon 780M), Linux.

**The hero.** Mixamo's "Ch39": 16,211 vertices (18,153 once split by their normals and
UVs), 32,098 triangles, two 1,024-pixel textures, and 52 joints (the bones that deform, of
the 65 Mixamo exports). Its four clips (idle 3.83 s, walk 1.03 s, run 0.70 s, swing
1.50 s) are 156 tracks each: every joint's translation, rotation and scale, sampled at
every frame at 30 a second. `hero.glb` is 4.8 MB: 2.8 MB the
textures, 1.6 MB the mesh and skin, 0.43 MB the clips. It cooks to a 1.47 MB `.mok` and
11.2 MB of textures (the two `.ktex`, RGBA with their mips, uncompressed).

| the `.mok`'s parts | bytes |
|---|---|
| vertices (28 bytes each) | 508,284 |
| the skin stream (8 bytes a vertex) | 145,224 |
| indices | 192,588 |
| the clips (records, tracks, key times, key values) | 604,096 |
| the skin (joints, inverse binds) | 2,704 |
| the rest (strings, nodes, the material, the header) | 21,824 |

**A clip's bytes against its glTF.** The clips are larger in the `.mok` (604 KB) than in
the `.glb` (450 KB): glTF shares one list of key times among a clip's tracks, and the cook
writes each track's own (135 KB of the 604). Keys are kept as authored (the PRD's decision
10), and Blender writes every channel of every joint: 272 of the 624 tracks never move (all
208 scale tracks, 64 rotations), and 204 of the 208 translation tracks move less than a
tenth of a millimetre. Folding the still tracks to one key and sharing the times would make
the clips 288 KB; folding the translations that only tremble too, less again. Nothing is
built for it: the hero's clips are not what is large.

**The cook**, the hero's folder (the `.glb`, the sword's `.gltf`): 0.31 s cold, 3 ms warm
with nothing changed, in a dev build. The import before it, Mixamo's FBX files to the
`.glb` through Blender (`make_hero.sh`), takes 3.1 s, and makes the same `.glb` twice.

**A pose in the sim** (`anim3.pose`'s work for a row: two clips sampled and blended
mid-fade, a hand's chain composed), 65 joints, 130 tracks of 30 keys a clip: 1,000 take
2.4 to 3.5 ms in dev and in ship and 19 to 21 ms in debug (`modules/anim3/tests`), about
3 µs a character. 1 and 100 were not timed apart: the work is per row, and nothing is
shared between rows. In warren only the player has a `Pose3`; the walkers' clips advance
in the sim (`anim3.advance`, a few floats a row) and are never posed there.

**The poses drawn** (`anim3.draw`, Frame, the main thread: each animator's clips sampled at
the frame's time and its palette made), warren `--bench N`, dev, by the profiler, per
frame: 1.14 ms at 100 walkers, 8.3 ms at 1,000, about 8 to 11 µs a character. It was 25 µs
before the palette placed each node once (below).

**The frame** (warren `--bench N` in the hall, dev; `--unskinned` draws the walkers' meshes
as cooked, their clips still running):

| walkers | Vulkan GPU, skinned | unskinned | CPU renderer, skinned | unskinned |
|---|---|---|---|---|
| 100 | 3.56 ms | 3.39 ms | 0.94 s | 0.81 s |
| 1,000 | 21.4 ms | 19.3 ms | about 5 s | about 5 s |

On Vulkan the skin costs the GPU about 0.17 ms at 100 characters and 2.1 ms at 1,000; the
rest of the frame is 3.2 and 32 million triangles. The CPU renderer is the triangles' too:
at 1,000 it draws a frame in five seconds and the skin's share is lost in it (the PRD's
decision 12: measured, not chased). At 1,000 walkers the CPU's own frame is
`collision3.resolve` (12 ms) and `anim3.draw` (8 ms).

**nlerp, not slerp, between keys.** Over every span of every rotation track of the hero's
four clips, at twenty points across each, nlerp and slerp differ by at most 0.13°: a toe
turning 47° in one frame of the run. On a 10 cm bone that is 0.2 mm. Keys a frame apart do
not need slerp.

**The sword against the drawn hand.** The sword's row is placed by the sim's pose each tick
and drawn between ticks as any `Transform3` is, along the chord; the skin is posed at the
frame's own time, along the clip's curve. The difference is the curve's bow over a tick, at
60 a second: in the swing (the hand at up to 16 m/s) the grip is off the drawn hand by up
to 25 mm and its turn by up to 4° (64 mm at the tip of the 0.9 m blade); in the run 8 mm
and 2°; in the walk 4 mm and 0.5°. At warren's camera a pixel is about 15 mm, so the
swing's worst is two pixels at the grip and four at the tip, for a frame or two at the
swing's fastest. Not built: a cosmetic socket, posed at the frame's time, for what the sim
never reads (the PRD's decision 8).

**The palette** holds 65,536 joint matrices a frame, 3 MB a frame in flight: 1,260 of the
hero. Past that, a pose is drawn as cooked, in the bind pose.

**The recording.** `examples/warren/tests/replays/round.kvr`: 3,600 ticks of the demo with
20 walkers, its clicks, pointer rays and swings, through the hall, the deep and the crypt,
in 2.0 KB. It replays to its 61 hashes in debug on 1 and 16 threads, with early reads
ordered and from snapshots, in dev, and in ship on 1 and 16 threads; on the CPU renderer,
which draws the skinned crowd at under a frame a second, its first 1,200 ticks
(`tools/determinism-check.sh --warren`).

## Found

- **glTF's rule for a skinned mesh's node.** The node a skinned mesh hangs from does not move
  it: its vertices, and the palette that poses them, are in the model's space. Drawn at its
  node, with the node's rest taken back out of the palette, the picture is the same and
  the bounds are not: under Mixamo's armature (a hundredth, turned a quarter) the culling
  sphere was a hundredth of the character. The test rig's node is at the origin, so only
  the hero showed it, in `viewer3`, framed on a box two centimeters across.
- **Slang's `SV_VertexID` is the index within the draw**, without the draw's vertex offset,
  on Vulkan as on D3D. The skin stream is read at the mesh's offset plus it. The gallery's
  `skin3` drew nothing in a full run and was right alone, where its mesh was the only one
  cooked and its offset 0.
- **Uploading the skin stream for every mesh moved another scene** by 21 pixels in the
  gallery's full run (`models3_mirror`); uploading it only for skinned meshes put it back
  exactly. Not pinned: an upload landing a frame later is the guess.
- **A joint's chain composed from the root, joint by joint,** composes a hand's dozen
  ancestors again for each of 52 joints. Placing every node once from its parent's gives
  the same bits for a fifth of the work (`anim3_model_spaces`).
- **A model's clips must be in before the level's first tick.** The hero's `Animator3` is
  sim state; were it given its clips on the tick the model happened to finish loading,
  that tick would differ from run to run. Every level's scope holds the hero
  (`asset_scope_add`), so the level waits for it.
- **Mixamo's non-PBR material reads as metal.** Its specular and glossiness maps reach the
  glTF exporter as half metal, the gloss as roughness: a tin figure. The import keeps the
  colour and normal maps on a plain material.
- **Mixamo's walk walks**: the hips travel 175 cm a cycle. The import takes the travel out
  along the level axes and keeps the sway; the clip's pace (1.70 m/s; the run's 4.51) sets
  the rate it plays at, so the feet keep to the ground at the speed the game moves it.
- **A check that matches "matched" passes a replay that stopped.** warren's CPU-renderer
  replay hit its time limit two thirds of the way through and the check passed it on
  "matched so far". warren's replays must now say they ended, but for one asked to stop
  sooner.
- **A full palette logged an error a pose a frame**: 800 lines a frame at `--bench 2048`.
  It is said once, with the count, when the count changes.

## Not done

- Metal draws skinned meshes as cooked, and macOS has not built, cooked or replayed the
  slice (milestone 7). D3D12 skins and Windows has done all three (Dec 4:
  `docs/PRDs/3D-Slice-4-PRD.md`, "Milestone 7 on Windows").
- The cook does not grow a skinned mesh's bounds by its clips (the PRD's decision 11);
  culling doubles its sphere instead.
- A cosmetic socket, and clip compression: measured above, not built.
- Blender's exporter's bytes for armatures and actions from one Blender version to the next:
  only Blender 5.3 has made them.
- The arrows and a real mouse have not walked the hero by hand; the demo and the replay go
  through the same code from the action on.
- arcfire's replays are matched by "matched", as warren's were.
