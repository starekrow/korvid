# orbit

3D slice 1's example: a small Diablo-like scene made in C++. A ground, walls and pillars of
boxes; a player stacked from a capsule, a sphere and a cone, walked by the arrow keys in the
sim; a camera that follows it from a fixed angle above and behind (`camera3`); a moon on a
parented chain circling it (a turning pivot, the moon, a moonlet on the moon, composed by
`scene3`); a sprite backdrop below the world and a sprite HUD above it. At any frame rate the
player and the moon move smoothly, interpolated between ticks.

In a dev build, debug drawing shows the player's bounds and the chain's axes from the sim and
a grid from a Frame system, and F8 flies the free camera (right-drag to look, W A S D and Q E
to move, Shift for speed, the wheel to change it); F8 again puts the view back on the player.

    build/linux-dev/bin/orbit                     # arrows walk
    build/linux-dev/bin/orbit --demo              # the player walks a figure of eight by itself
    build/linux-dev/bin/orbit --bench 10000       # and 10,000 boxes bobbing every tick beyond the north wall

`tools/determinism-check.sh` runs `--demo` on one and sixteen threads, in debug and ship, on
Vulkan and the CPU renderer, and checks its hash at tick 600 against Linux's.

| Where | What |
| --- | --- |
| `src/game.cc` | the meshes and materials, the scene made on the first tick, the tick, the frame's grid |
| `src/main.cc` | the frame loop's configuration: `--demo`, `--bench N` |

Modules: `scene3`, `mesh3`, `camera3`, `debug3`, `render3`, `sprite`, `frameloop`.
