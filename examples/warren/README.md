# warren

3D slice 3's example: a small dungeon, laid out in Tiled from a kit made in Blender, cooked
by goldberg into a level, and walked. A hall ten cells by eight, walled round, with a
doorway, two pillars and a dais a meter up, reached by stairs and by a ramp. The player is
a capsule with a character controller (`collision3`'s `Character3`): the arrows, W A S D or
a stick walk it; it slides along the walls, climbs the stairs a step at a time, walks the
ramp, and follows the ground down again. The camera follows from a fixed angle, and the
light is the level's own torches.

    build/linux-dev/bin/warren           # arrows or W A S D walk
    build/linux-dev/bin/warren --demo    # the player walks a round by itself: up the stairs, along the dais, down the ramp

## From Blender and Tiled to the game

**The kit** (`assets/kit`) is a glTF whose top-level nodes are the pieces: `floor`, `wall`,
`corner`, `door`, `stairs`, `ramp`, `pillar`, `dais`. Each is modeled around its cell's
center on the floor (a cell is 2 m), and its colliders are parts named `*_col` with a
`collider` property, or the ramp's own triangles (`collider = "visual"`). It is made by
script (`make_kit.py`, run in Blender) and committed exported as `kit.glb`, so no build
needs Blender:

    blender -b --factory-startup --python examples/warren/assets/kit/make_kit.py
    tools/blend-export.sh examples/warren/assets/kit/kit.blend examples/warren/assets/kit/kit.glb

**The tileset** (`kit.tsj`, `kit.png`) is the kit as Tiled sees it: a tile a piece, with a
picture of each from above. `viewer3` makes it, on the CPU renderer so the bytes are the
same anywhere; make it again when a piece is added:

    build/linux-dev/bin/viewer3 examples/warren/assets/kit/kit.glb --tileset

**The map** (`assets/maps/hall.tmj`) places the tiles: a tile layer is a floor (its `y`
property its height in meters), Tiled's rotations turn a piece, and an object layer holds
the spawn point (`start`, class `spawn`), a trigger and the torches (class `light`). The
first one was written by `make_maps.py`; it is Tiled's from there.

**The cook.** A rule types the map `level3.map` (`assets/goldberg.berg`), and goldberg's
level cook reads it with the kit's `.glb` and writes `hall.lok`: the pieces, the static
collision baked from the pieces' colliders, the entities, the lights. The kit cooks to
`kit.mok` on its own.

**The game** (`src/game.cc`) gives `level` the loader `level3_load`, and in its `LevelBuild`
handler calls `level3_spawn` and puts the player at `start`.

## Live

With `goldberg watch` running on the game's roots, a save in Tiled is the level in the
running game a moment later, the player where it stood:

    build/linux-dev/bin/goldberg watch --roots build/linux-dev/goldberg/warren.roots &
    build/linux-dev/bin/warren

## What it uses

`level` and `level3` (the level), `collision3` (the character, the static world), `lok`
(the level file), `model3` and `mesh3` (the kit's pieces and the player's shapes), `light3`
(the torches), `camera3`, `platform_hid` (the `move` action), `asset_live` (the reload).

## Not yet

The rest of 3D slice 3's example waits for its milestones: a click that walks the player
there by a navmesh and a click that picks a prop, a second map and a door between them, a
lift, sounds on the torches, `--bench N`, and a recording in the determinism check.
