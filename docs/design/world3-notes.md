# Levels, navigation and sound in 3D: notes and numbers

Dec 3, 2026 · 3D slice 3, milestones 4 to 7 · defends
[principle 1](../principles.md#1-deterministic-behavior) (the same tick everywhere)

What was measured and found while `level3`, `lok`'s level and navmesh files, `nav3`,
`audio3` and `examples/warren` were built, on Linux. The module pages say how they work
now ([level3](../../modules/level3/README.md), [lok](../../modules/lok/README.md),
[nav3](../../modules/nav3/README.md), [audio3](../../modules/audio3/README.md),
[warren](../../examples/warren/README.md)); collision's own record is
[collision3-notes](collision3-notes.md). This page is the record.

## Numbers

The laptop (Ryzen 7 7840U, Radeon 780M), Linux.

**warren's level.** The map is 6.4 KB of Tiled JSON (ten cells by eight, two layers) over a
38.7 KB kit (`kit.glb`, eight pieces). It cooks to a 44.1 KB `.lok` (125 pieces, 136
static shapes under a BVH, 4 entities, 5 lights) and a 4.7 KB `.nok` (29 polygons, 50
vertices); the kit to a 23.8 KB `.mok`. The level's scope, with its sound, is 258 KB
loaded, and the level is built in the first tick after its files are in.

**The bake.** A test level of 2,960 navmesh bytes bakes in 2.5 ms in a ship build and
11.9 ms in debug (`modules/nav3/tests`). Baked twice it is the same bytes, and the same on
one thread and on all.

**Walkers.** warren `--bench N` in a dev build, by the profiler, per frame drawn
(`collision3.resolve`, the largest zone): 0.27 ms at 100 walkers, 3.8 ms at 1,000, each a
character controller against the hall's 136 shapes and each other, walking paths of its
own. At most eight walkers ask for a path in a tick. Not measured apart: what one path
query costs, a level's cook cold and warm, and the time from a save in Tiled to the level
on screen.

**The recording.** `examples/warren/tests/replays/round.kvr`: 2,400 ticks of a demo's
clicks and pointer rays, with 20 walkers, in 1.6 KB. It replays to its 41 hashes in debug
on 1 and 16 threads, with early reads ordered and from snapshots, in dev, in ship on 1 and
16 threads, and in ship on the CPU renderer (`tools/determinism-check.sh --warren`).

## Found

- **A click is input like any other.** The pointer is a ray in the world, made at the
  frame, recorded as an input value beside the actions; a click is an action bound to the
  mouse's button. warren's demo plays through them, so its recording is a recording of
  clicks, and a replay picks the crates the demo picked.
- **A replay at its file's end goes on.** That is for someone watching. A game with no end
  of its own (warren) sat there until the check's timeout: the check gives the replay the
  recording's length (`--run-ticks`).
- **Recast and Detour take the engine's math without an edit.** A header compiled ahead of
  each of their files renames the C library's math and `qsort` to the engine's; the built
  libraries reference nothing of libm. Whether the bytes agree on Windows and macOS is
  milestone 8's to find.
- **"No walk" bars by being in the way.** Recast lets walkable ground win over a "no walk"
  triangle within a step's height of it, so a place is barred by something taller than a
  step.
- **audio's one start a tick is wrong for a level's loops.** Four torches asked for
  together would have been one voice; `audio3` starts loops of one asset a tick apart.
- **`audio3.update` belongs in Sim.** Its sets are appends, applied at the boundary before
  `audio.extract`; from PostSim they would reach the mixer a tick late.
- **A hidden window does not tick.** `viewer3 --tileset` shows its window while it works,
  and a check that runs a game needs a display.
- **The gallery's test compared dev-only scenes in ship builds** (`debug3` since slice 1):
  `kormake test ship` failed there until the test skipped them.

## Not done

- warren has one map. The second map and the door between them, the lift (and its hum),
  the third map saved from Blender as a glTF scene, and the picked prop named in a HUD are
  not built; the glTF-scene cook is exercised by `examples/samples3`'s Cellar and the
  gallery's `level3` instead.
- No one has listened to `audio3`: its arithmetic and its bookkeeping are tested, how it
  sounds is not judged.
- A click by a real mouse in warren has not been tried by hand since the demo took the
  input's path; the demo and the replay go through the same code from the action on.
- Windows and macOS (milestone 8).
