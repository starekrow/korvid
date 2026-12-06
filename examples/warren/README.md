# warren

3D slice 3's example: a small dungeon of three levels, two laid out in Tiled from a kit
made in Blender and one saved whole from Blender as a glTF scene, cooked by goldberg and
walked, with doors between them. Since 3D slice 4 the player is a skinned character with a
sword.

- **The hall**: ten cells by eight, walled round, with two pillars, two crates and a dais a
  meter up, reached by stairs and by a ramp. Its doorway, north, leads to the deep.
- **The deep**: eight cells by ten, a gallery 2 m up along its north wall reached by two
  flights of stairs and by a lift, and a room of crates. Doorways lead back to the hall
  (south) and on to the crypt (west).
- **The crypt**: a room 12 m by 10 with a tomb, four pillars, and an altar on a platform
  up a step; its doorway leads back to the deep.

The player is a capsule with a character controller (`collision3`'s `Character3`). A click
on the ground walks it there by the level's navmesh (`nav3`), round the pillars and up the
stairs; a click on a crate or an urn picks it, and the HUD names it; a click on the lift
walks onto it. The arrows, W A S D or a stick walk it directly and drop the path. It slides
along the walls, climbs the stairs a step at a time, walks the ramp, rides the lift, and
follows the ground down again. Walking into a doorway is the next level. The camera follows
from a fixed angle, the light is the level's own torches, each torch crackles from where it
hangs and the lift hums, louder and higher while it moves (`audio3`).

**The player is drawn as a Mixamo character** (3D slice 4, `assets/hero`), skinned. It idles
at rest and walks or runs by its speed, crossfading at each change, each at the rate that
keeps its feet on the ground; it turns to its way; Space or the right button swings. A
sword hangs from its right hand by a socket and follows the hand through every clip and
fade. The capsule still walks: the skin is only drawn. The bench's walkers are the same
character, each with its own clip times.

    build/linux-dev/bin/warren              # click to walk; arrows or W A S D walk; Space swings
    build/linux-dev/bin/warren --demo       # the demo clicks its way round each level and through the doors, swinging and throwing at the crates
    build/linux-dev/bin/warren --bench 100  # 100 more walkers, each wandering from place to place by its own paths
    build/linux-dev/bin/warren --bench 100 --unskinned  # the walkers' meshes drawn as cooked: the cost of skinning, by difference
    build/linux-dev/bin/warren --two        # split screen: a second hero on a pad, or I J K L, U and O
    build/linux-dev/bin/warren --no-fx      # no decals (the blob shadows) and no particles
    build/linux-dev/bin/warren --particle-sort group  # every emitter sorted as one item (each: particle by particle)

From `examples/warren`, `kormake run -- --demo` builds warren for dev and runs it with those
arguments (`kormake run ship -- --demo` for ship).

**Effects** (3D slice 5, its milestone 6). The hero, the second hero and every
walker stand on a blob shadow (`decal3`'s `BlobShadow3`, on a row of its own at the feet),
which their meshes do not take (`NoDecals3`). Each torch burns (`particle3`: an `Effect3` on a
row at each of the level's lights). **The firebolt**: Q, or a pad's West button, throws a bolt
from the hand toward what is under the pointer (or the way the hero faces, when the pointer is
not over its view), and the hero turns to it. A bolt is sim, in the hash: a row of
`warren.bolt` flying straight, a sphere cast a tick against the level, the bodies, the props
and the lift. Where it lands, sparks (a one-shot) and a scorch mark (a spawned decal across the
surface, for half a minute); in flight it glows (an effect on a row under it). None of that is
read by the sim. `--no-fx` turns decals and particles off; the hash does not notice.
`--particle-sort each|group` sorts every emitter one way, for the cost of each
(`docs/design/render3-notes.md`, "warren's effects").

**Glass and foliage** (`assets/props`). Lanterns of glass hang round the deep's torches, and a
glass case stands on the crypt's altar with a candle in it, its flame blended too: a small
blended thing inside a large one, `render3`'s documented failure. The case's middle is nearer
the camera than the flame's, so the case would draw last and its far panes over the flame; the
flame's `SortBias3` (0.6 m toward the camera) draws it after the case. The deep has ferns at
the foot of its walls and roots hanging from the gallery's edge, both cards cut out at half
their texture's alpha (glTF's `MASK`), and grass tufts about the ferns and along its south
wall: cylindrical billboards (`billboard3`, `Axis`) of an `Opaque` sprite material, so cut
out too, with alpha to coverage under MSAA and no sort. All of it is cosmetic scenery, placed
by the game at each level's build (`warren.scenery`, `warren.grass`).

**The effects are stand-ins for now**: Effekseer's own samples (CC0), copied unchanged into
`assets/fx` as `torch.efkefc`, `bolt.efkefc` and `impact.efkefc`, until effects made for warren
in Effekseer take their places (`assets/fx/SAMPLES.md` says which sample is which, and their
terms). The samples play once and are sized for Effekseer's view, so the game plays copies of
them fitted (`fitted` in `game.cc`): smaller, and the torch and the bolt looping. Effects made
for warren would need neither.

**`--two`** is split screen: the player in the left half, a second hero in the right, each
followed by a camera of its own (`camera3`'s second). The second hero walks by a pad's stick
or I J K L, swings by its South button or U and throws by its West button or O; the player keeps the keyboard and the mouse,
and a click walks the hero whose half it is in (`Pointer3::view`). **The minimap** (Tab; on
from the start with `--two`) is a third camera in the top right corner: the level from
straight above, orthographic, without fog, over both halves. It alone sees a view mask bit on
which each hero is an icon, a billboard (`billboard3`) high over it; a click in it walks the
player. Alone, a pad still walks the player.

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

**The Tiled maps** (`assets/maps/hall.tmj`, `deep.tmj`) place the tiles: a tile layer is a
floor (its `y` property its height in meters; the deep's gallery is a dais on a dais),
Tiled's rotations turn a piece, and an object layer (with a `y` of its own) holds the
entities: spawn points (class `spawn`), doors (class `trigger`: `to` the level, `entry` the
spawn point there, `height` its height), crates (class `prop`), the lift (class `lift`: its
box is the lift when it is up; `rest` and `travel` in seconds) and the torches (class
`light`). They were first written by `make_maps.py`; they are Tiled's from there.

**The props** (`assets/props`: `lantern`, `case`, `candle`, `flame`, `fern`, `roots`) are
made by script in Blender (`make_props.py`, which paints the fern's and the roots' textures
too) and committed exported as `props.glb`, as the kit is; the game places each by its node's
name:

    blender -b --factory-startup --python examples/warren/assets/props/make_props.py
    tools/blend-export.sh examples/warren/assets/props/props.blend examples/warren/assets/props/props.glb

**The glTF-scene map** (`assets/maps/crypt.glb`) is a scene made in Blender by script
(`make_crypt.py`) and committed exported beside its `.blend`, as the kit is. Its drawn
objects are the level's pieces, their `*_col` children the colliders, the objects with a
`class` property the entities (an object's mesh bounds are its size, as the trigger's
are), and the point lights the torches (1.1 W in Blender is the Tiled maps' 60 cd):

    blender -b --factory-startup --python examples/warren/assets/maps/make_crypt.py
    tools/blend-export.sh examples/warren/assets/maps/crypt.blend examples/warren/assets/maps/crypt.glb

**The cook.** Rules type a Tiled map `level3.map` and a `.glb` under `maps/`
`level3.scene` (`assets/goldberg.berg`); goldberg's level cooks write `<map>.lok` (the
pieces, the static collision baked from the colliders, the entities, the lights) and
`<map>.nok` beside it, the navmesh baked from that collision for the agent the rules name
(`agent_radius` and the rest, the player's own numbers). The kit cooks to `kit.mok` on its
own, and the crypt to `crypt.mok` with its level.

**The game** (`src/game.cc`) gives `level` its catalog (`hall`, `deep`, `crypt`) and the
loader `level3_load`. Its `LevelLoading` handler loads the level's own navmesh into the
level's scope; its `LevelBuild` handler calls `level3_spawn`, makes each `prop` a solid box,
each `trigger` a sensor, and the `lift` a solid carrier, and puts the player at the spawn
point the door named (the transition's `entry`), or `start`. An `Overlap3Begin` of the
player and a door asks for that door's level. The lift is moved by a Sim system writing its
`Transform3`, so `collision3` carries what stands on it. A click is the action `click`
(bound to `mouse left`) and the ray in `camera3.pointer`, both recorded, so a replay clicks
where the player did: `collision3_ray` along it finds a prop, the lift or the ground, and
`nav3_path` the way there. The HUD is a `sprite_text` label in screen space: the level and
the prop last picked.

**The hero** (`assets/hero`) is Mixamo's "Ch39" and four of its clips (idle, walk, run, a
sword swing), made one `.glb` by `make_hero.sh` through `tools/mixamo-import.py` in Blender
(the textures to 1,024 pixels, the material plain, the root motion out); `LICENSE-Mixamo.txt`
says where they came from and on what terms. The sword is `make_sword.py`'s. Both models
are loaded once and held by every level's scope too, so a level is not built before them.
The player's row carries an `Animator3` (anim3) and a `Pose3` of its right hand; a cosmetic
row under it draws the skinned mesh (its `Skin3` naming the player), and the sword's rows
under that carry a `Socket3` on the hand, its grip worked out from the bind pose. The walk
system picks the clip after the walk, before `anim3.advance`; the swing is the action
`swing`, recorded with the others.

## The demo and the recording

`--demo` plays as a player would, through the input: it holds the stick still and clicks,
by the `click` action and a pointer ray, at the next place of its round of the level, at a
crate now and then, at the lift (and stays on until the lift has carried it to its other
end), and at last at a doorway. So a recording of it (`--record FILE`) is a recording of
clicks, and `tests/replays/round.kvr` is one: 3,600 ticks with 20 walkers, through the
hall, the deep (up the lift) and the crypt, swinging at each crate and urn it picks and
throwing a bolt at it (made again for 3D slice 5, whose bolts are in the hash).
`tools/determinism-check.sh` replays it on 1 and 16 threads, in debug, dev and ship, and on
the CPU renderer (its first 1,200 ticks: the CPU renderer draws the skinned crowd slowly), and
with `--no-fx` (3D slice 5),
and every replay must match its hashes: the walk, the lift, the paths,
the picks and the doors come out the same.

    build/linux-dev/bin/warren --replay examples/warren/tests/replays/round.kvr --run-ticks 3600

## Live

With `goldberg watch` running on the game's roots, a save in Tiled is the
level in the running game a moment later, the player where it stood:

    build/linux-dev/bin/goldberg watch --roots build/linux-dev/goldberg/warren.roots &
    build/linux-dev/bin/warren

## What it uses

`level` and `level3` (the levels and the doors' transitions), `collision3` (the character,
the static world, the ray a click is, the doors' sensors, the lift's carrying), `nav3` (the
paths), `lok` (the level file), `model3` and `mesh3` (the pieces and the player's shapes),
`light3` (the torches), `camera3` (the view and the pointer), `audio3` (the torches' sound
and the lift's hum; `assets/sounds/make_sounds.py` makes the files), `sprite_text` and
`dejavu` (the HUD), `platform_hid` (the `move` and `click` actions), `asset_live` (the
reload); since 3D slice 5, `decal3` (the blob shadows and the scorches), `billboard3` (the
minimap's icons) and `particle3` (the fire, the bolts' glow and their sparks).

## Not yet

- No one has listened to the torches or the hum: every run so far was silent.
- A click by a real mouse has not been tried by hand since the demo took the input's path.
- Windows and macOS (3D slice 3's milestone 8).
