# orbit

3D slice 1's example: a small Diablo-like scene made in C++. A ground, walls and pillars of
boxes; a player stacked from a capsule, a sphere and a cone, walked by the arrow keys in the
sim; a camera that follows it from a fixed angle above and behind (`camera3`); a moon on a
parented chain circling it (a turning pivot, the moon, a moonlet on the moon, composed by
`scene3`); a sprite backdrop below the world and a sprite HUD above it. At any frame rate the
player and the moon move smoothly, interpolated between ticks.

3D slice 2 lights it as a night: a moonlit directional light, a dim sky-and-ground ambient, fog
in the backdrop's color, the moon a point light, and eight braziers along the walls, each with a
torch light. The brazier is made in Blender: `assets/brazier.blend`, written by
`assets/make_brazier.py`, and committed exported as `assets/brazier.glb`
(`tools/blend-export.sh`), which is what the build cooks, so no build needs Blender. Its empty
"Flame" is where its light goes. The braziers and the lights on them are cosmetic rows, spawned
when the model is in and again when it changes, so no tick depends on when the file arrives.
To change it, open the `.blend` in `tools/viewer3` (live as you save), then export it again.

In a dev build, F7 cycles the debug views (base color, normals, the lights each object
chose, ...), and debug drawing shows the player's bounds and the chain's axes from the sim and
a grid from a Frame system, and F8 flies the free camera (right-drag to look, W A S D and Q E
to move, Shift for speed, the wheel to change it); F8 again puts the view back on the player.

    build/linux-dev/bin/orbit                     # arrows walk
    build/linux-dev/bin/orbit --demo              # the player walks a figure of eight by itself
    build/linux-dev/bin/orbit --bench 10000       # and 10,000 boxes bobbing every tick beyond the north wall
    build/linux-dev/bin/orbit --lights 32         # and 32 point lights wandering the arena
    build/linux-dev/bin/orbit --samples 1         # the world without MSAA (4 samples a pixel by default)
    build/linux-dev/bin/orbit --views 4           # the follow camera from four angles, a quarter of the window each (3D slice 5)
    build/linux-dev/bin/orbit --bench 10000 --blended  # the bench's boxes half transparent, sorted far to near each frame
    build/linux-dev/bin/orbit --particles 10000   # a fountain keeping about 10,000 particles alive; --particle-sort each|group forces the sort
    build/linux-dev/bin/orbit --particles 2000 --soft 0.3  # its particles soft where they near the ground (the world pass split around a read of the depth)
    build/linux-dev/bin/orbit --decals 4          # four faint decals each over the whole floor: the decal pass's cost by coverage

`tools/determinism-check.sh` runs `--demo` on one and sixteen threads, in debug and ship, on
Vulkan and the CPU renderer, and checks its hash at tick 600 against Linux's.

| Where | What |
| --- | --- |
| `src/game.cc` | the meshes and materials, the scene made on the first tick, the night, the braziers, the tick, the frame's grid |
| `assets/` | the brazier: its `.blend`, the script that makes it, its exported `.glb` |
| `src/main.cc` | the frame loop's configuration: `--demo`, `--bench N`, `--lights N`, `--samples N` |

Modules: `scene3`, `mesh3`, `camera3`, `debug3`, `render3`, `light3`, `model3`, `sprite`, `frameloop`.
