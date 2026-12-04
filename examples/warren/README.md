# warren

3D slice 3's example: a small dungeon, laid out in Tiled from a kit made in Blender, cooked
by goldberg into a level, and walked. A hall ten cells by eight, walled round, with a
doorway, two pillars and a dais a meter up, reached by stairs and by a ramp. The player is
a capsule with a character controller (`collision3`'s `Character3`). A click on the ground
walks it there by the level's navmesh (`nav3`), round the pillars and up the stairs; a
click on a crate picks it. The arrows, W A S D or a stick walk it directly and drop the
path. It slides along the walls, climbs the stairs a step at a time, walks the ramp, and
follows the ground down again. The camera follows from a fixed angle, the light is the
level's own torches, and each torch crackles from where it hangs (`audio3`), louder and to
one side as the player nears it.

    build/linux-dev/bin/warren              # click to walk; arrows or W A S D walk
    build/linux-dev/bin/warren --demo       # the demo clicks its way round: up the stairs, along the dais, down the ramp, a crate now and then
    build/linux-dev/bin/warren --bench 100  # 100 more walkers, each wandering from place to place by its own paths

In a dev build the CLI shows what is under it: `nav3 draw mesh`, `nav3 draw path`,
`collision3 draw bodies`.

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
the spawn point (`start`, class `spawn`), a trigger, two crates (class `prop`) and the
torches (class `light`). The
first one was written by `make_maps.py`; it is Tiled's from there.

**The cook.** A rule types the map `level3.map` (`assets/goldberg.berg`), and goldberg's
level cook reads it with the kit's `.glb` and writes `hall.lok`: the pieces, the static
collision baked from the pieces' colliders, the entities, the lights; and `hall.nok`
beside it, the navmesh baked from that collision for the agent the rules name (`agent_radius`
and the rest, the player's own numbers). The kit cooks to `kit.mok` on its own.

**The game** (`src/game.cc`) gives `level` the loader `level3_load`, and in its `LevelBuild`
handler calls `level3_spawn`, puts the player at `start` and makes a solid box of each
`prop`; its `LevelLoading` handler loads the navmesh into the level's scope. A click is the
action `click` (bound to `mouse left`) and the ray in `camera3.pointer`, both recorded, so
a replay clicks where the player did: `collision3_ray` along it finds a crate or the
ground, and `nav3_path` the way there.

## The demo and the recording

`--demo` plays as a player would, through the input: it holds the stick still and clicks,
by the `click` action and a pointer ray, at the next place of its round and now and then at
a crate. So a recording of it (`--record FILE`) is a recording of clicks, and
`tests/replays/round.kvr` is one: 2,400 ticks with 20 walkers. `tools/determinism-check.sh`
replays it on 1 and 16 threads, in debug, dev and ship, and on the CPU renderer, and every
replay must match its hashes: the walk, the paths and the picks come out the same.

    build/linux-dev/bin/warren --replay examples/warren/tests/replays/round.kvr

## Live

With `goldberg watch` running on the game's roots, a save in Tiled is the level in the
running game a moment later, the player where it stood:

    build/linux-dev/bin/goldberg watch --roots build/linux-dev/goldberg/warren.roots &
    build/linux-dev/bin/warren

## What it uses

`level` and `level3` (the level), `collision3` (the character, the static world, the ray a
click is), `nav3` (the paths), `lok` (the level file), `model3` and `mesh3` (the kit's
pieces and the player's shapes), `light3` (the torches), `camera3` (the view and the
pointer), `audio3` (the torches' sound; `assets/sounds/make_sounds.py` makes the file), `platform_hid` (the `move` and `click` actions), `asset_live` (the reload).

## Not yet

The rest of 3D slice 3's example: a second map and a door between them, a lift and its
hum, a map from a glTF scene, and the picked prop named on screen.
