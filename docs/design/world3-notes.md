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
38.7 KB kit (`kit.glb`, eight pieces). It cooks to a 44.2 KB `.lok` (125 pieces, 136
static shapes under a BVH, 5 entities, 5 lights) and a 4.7 KB `.nok` (29 polygons, 50
vertices); the kit to a 23.8 KB `.mok`. The level's scope, with its sounds, is 430 KB
loaded by `level`'s count (258 KB at milestone 7; the lift's hum is 88 KB of it, and the
rest of the difference is not looked into), and the level is built in the first tick after its files are in. The deep, its
second map (eight cells by ten, two floors of tiles), cooks to a 47.6 KB `.lok` and a 3.7 KB
`.nok`; the crypt, saved from Blender (a 40.0 KB `.glb` of 16 boxes), to a 6.3 KB `.lok`,
a 23.5 KB `.mok` and a 4.5 KB `.nok`.

**The bake.** A test level of 2,960 navmesh bytes bakes in 2.5 ms in a ship build and
11.9 ms in debug (`modules/nav3/tests`). Baked twice it is the same bytes, and the same on
one thread and on all.

**Walkers.** warren `--bench N` in a dev build, by the profiler, per frame drawn
(`collision3.resolve`, the largest zone): 0.27 ms at 100 walkers, 3.8 ms at 1,000, each a
character controller against the hall's 136 shapes and each other, walking paths of its
own. At most eight walkers ask for a path in a tick. Not measured apart: what one path
query costs, a level's cook cold and warm, and the time from a save in Tiled to the level
on screen.

**The recording.** `examples/warren/tests/replays/round.kvr`: 3,600 ticks of a demo's
clicks and pointer rays through all three levels, with 20 walkers, in 2.2 KB (it was
2,400 ticks in the hall alone, 1.6 KB, at milestone 7). It replays to its 61 hashes in debug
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
  milestone 8's to find. (Windows, Dec 4: they do. MSVC's build bakes the sample level's
  navmesh to Linux's bytes.)
- **"No walk" bars by being in the way.** Recast lets walkable ground win over a "no walk"
  triangle within a step's height of it, so a place is barred by something taller than a
  step.
- **audio's one start a tick is wrong for a level's loops.** Four torches asked for
  together would have been one voice; `audio3` starts loops of one asset a tick apart.
- **`audio3.update` belongs in Sim.** Its sets are appends, applied at the boundary before
  `audio.extract`; from PostSim they would reach the mixer a tick late.
- **A hidden window does not tick.** `viewer3 --tileset` shows its window while it works,
  and a check that runs a game needs a display.
- **Blender's lights are photometric.** Its glTF exporter writes a point light's watts as
  candela, at 683 lumens a watt over 4π, and no range: 120 W in Blender is 6,522 cd in
  the file. The crypt's torches are 1.1 W, the Tiled maps' 60 cd.
- **A lift that fills its shaft has nothing under it.** The shaft has no floor, the lift
  is the floor, so the navmesh has a hole there and nobody stands below a lift coming down.
- **The gallery's test compared dev-only scenes in ship builds** (`debug3` since slice 1):
  `kormake test ship` failed there until the test skipped them.

## Not done

- No one has listened to `audio3`: its arithmetic and its bookkeeping are tested, how it
  sounds is not judged.
- A click by a real mouse in warren has not been tried by hand since the demo took the
  input's path; the demo and the replay go through the same code from the action on.
- macOS (milestone 8). Windows is done (Dec 4: `docs/PRDs/3D-Slice-3-PRD.md`, "Milestone 8 on
  Windows").
