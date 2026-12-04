# level3

Levels in 3D: a cooked level (`.lok`) loaded by `level`, its pieces drawn, its colliders in
the way, its lights lit, and its entities handed to the game. A level is laid out in Tiled
from a kit made in Blender, or saved whole as a glTF scene; goldberg cooks either into one
file ([goldberg](../../tools/goldberg/README.md#converters)); this module is what that file
is at runtime ([3D slice 3](../../docs/PRDs/3D-Slice-3-PRD.md)).

## How it works

**Loading.** `level3_load` is a loader for [level](../level/README.md)'s catalog
(`LevelConfig::load`). It loads the `.lok` into the level's scope, and when the file is in
and read (`lok_read`: every bound checked), the models it names, through `model3`. The level
is not Ready until every model is, and `level` waits for all of it behind its fade, the sim
held.

**Building.** In its `LevelBuild` handler the game calls `level3_spawn(ctx, build)`, which:

- makes a root row (`level3.root`, a `Transform3` at the origin) of its own. `level`'s root
  is 2D and cannot parent a 3D row, so this module watches it instead: when `level`'s root
  is gone, so is everything here;
- spawns the pieces as rows of `level3.piece` (`Transform3`, `Mesh3`), a row a primitive of
  the piece's node, where the file has it. The ktable is cosmetic and still: the rows are
  written once, and ten thousand of them cost the extract nothing after their first frame;
- installs the level's static world in [collision3](../collision3/README.md)
  (`collision3_static_add`), read in place from the level's bytes, with the root as its
  owner;
- spawns the lights as rows of `level3.light` (`Transform3`, `Light3`).

**Entities are the game's.** A spawn point, a trigger, a door: each is a name, a class, a
placement, a size and typed properties in the file, and nothing here makes anything of
them. The game lists them (`level3_entities`), finds one by name (`level3_entity_find`),
reads its properties (`level3_property`, then `lok_int`, `lok_string` and the rest), and
spawns what each class means to it. A trigger becomes a `Collider3` sensor because the game
spawns one.

**Live.** In a dev build under `goldberg watch` ([asset_live](../asset_live/README.md)),
when the `.lok` is read again from a changed file, or one of its models is built again, the
module asks for the level again (`level_reload`): the whole transition, with
`LevelBuild::entry` saying `"reload"`, so the game can put the player back where it stood.
Save a map in Tiled, and it is the level in the running game a moment later.

## Using it

**Declare the dependency** (`"level3"`, with `"level"` and `"collision3"`), and give
`level` this module's loader. From `examples/warren`:

```cpp
static constinit const LevelDesc k_levels[] = {{"hall", "warren/maps/hall.lok", 0}};
LevelConfig levels;
levels.levels = k_levels;
levels.load = level3_load;
level_catalog(engine, levels) && level_request(engine, "hall");
```

**Build it** in a `LevelBuild` handler that writes level3's ktables:

```cpp
void on_build(TickContext& ctx, Span<const LevelBuild> builds) {
    for (const LevelBuild& b : builds) {
        if (level3_spawn(ctx, b).is_null()) continue;
        bool again = !strcmp(b.entry, "reload");   // the file changed: keep what the game has
        if (const LokEntity* start = level3_entity_find(e, "start"))
            feet = level3_entity_placement(*start).position;
        ...
    }
}

constinit const HandlerDesc k_handlers[] = {
    {.name = ".build", KV_ON(LevelBuild, on_build), .phase = Phase::Sim,
     .writes = ".player, level3.root, level3.piece, level3.light, camera3.camera"},
};
```

**Read what the level says of itself**: `level3_view(e)` is the file: `agent` (who walks
it: a radius, a height, a step height, a slope limit, from the cook's rules, for the game's
`Character3` and the navmesh), `level_props` (the map's own properties).

**Make a level**: see [warren](../../examples/warren/README.md) for the whole road from
Blender and Tiled to the running game.

## Quick reference

Header `korvid/level3/level3.h`:

| name | kind | what |
|---|---|---|
| `Level3Asset` | record | `state`, `lok` (the checked file, a `LokView`), `generation` |
| `level3_load(e, map, scope)` | function | a `LevelMapLoader`: the `.lok` and its models into the scope |
| `level3_asset(e, level)` | function | the level's record |
| `level3_spawn(ctx, build)` | function | the root, the pieces, the static world, the lights; the root's handle |
| `level3_root(e)` | function | the root `level3_spawn` last made |
| `level3_entities(e)`, `level3_entity_find(e, name)` | functions | the current level's entities; one by name |
| `level3_entity_name(e, entity)`, `level3_entity_class(e, entity)`, `level3_entity_placement(entity)`, `level3_property(e, entity, key)` | functions | an entity's name, class, placement, and one property |
| `level3_view(e)` | function | the current level's file |
| `Level3Stats`, `level3_stats(e)` | record, function | `pieces`, `lights`, `static_id`, `reloads` |

Header `korvid/level3/module.h`: `level3_module`.

What the module registers with the engine:

| name | kind | notes |
|---|---|---|
| `level3.root` | ktable | `Transform3`; the level's 3D root |
| `level3.piece` | ktable | `Transform3`, `Mesh3`; cosmetic, still, 65,536 rows |
| `level3.light` | ktable | `Transform3`, `Light3`; cosmetic, 1,024 rows |
| `level3.levels` | resource | the records, for the load system's write |
| `level3.level` | asset kind | a `.lok` and the models it holds |
| `level3.load` | system, phase Frame | main thread, `Always`: levels whose files are in, made Ready; a changed file asks for the level again |
| `level3.watch` | system, phase PreSim | main thread, `Always`, after `level.run`: `level`'s root gone, this level's rows and static world go |

## Behaviour worth knowing

- **One level at a time**, as `level` has one. A second `level3_spawn` takes the first
  level's rows and static world away.
- **A row a primitive.** A piece whose node has three materials is three rows. A full
  `level3.piece` is said once, by the level's name, and the rest is not drawn
  (`--capacity level3.piece=N`).
- **Pieces are not simulated.** They are cosmetic: no tick may read them, and nothing of
  them is hashed. What a body meets is the static world, which the cook baked from the
  pieces' colliders, not the pieces.
- **The static world is content.** It is read in place from the level's bytes, not hashed
  or saved; it changes on a held tick, the sim standing still.
- **Entities point into the level's bytes.** Use them while the level is loaded; copy what
  must outlive it.
- **A reload is the whole transition.** A saved map is not patched in: `level` leaves the
  level and enters it again, with its fade. The game's own rows live or die by what its
  `LevelBuild` handler does with `entry == "reload"`.
- **Models stay loaded.** `model3` holds a model for the program's life once it is asked
  for, so a level's kit is not read again when the level is left and entered.
- **A model cooked since the level** without a node the level names draws nothing there; the
  level's next cook puts it right.

## Not in this module

The level file's format and its reader ([lok](../lok/README.md)); the cooks that make one
from a glTF scene or a Tiled map and a kit ([goldberg](../../tools/goldberg/README.md#converters));
the kit's tileset ([viewer3](../../tools/viewer3/README.md) `--tileset`); the transition,
the scope and the catalog ([level](../level/README.md)); 2D maps
([tilemap](../tilemap/README.md)); the navmesh baked with the level, which a game loads
itself beside it ([nav3](../nav3/README.md)). Sounds placed in a level file are not built: a game plays them at the level's entities
([audio3](../audio3/README.md)).
Streaming levels are not planned.

## Seen in

- [warren](../../examples/warren/README.md): a hall laid out in Tiled from a Blender kit,
  walked by a character; a save of the map reloads it.
- [gallery](../../examples/gallery/README.md): its `level3` scene draws a cooked level's
  pieces and lights from the file alone.

## See also

- [level](../level/README.md): the transition this module is the loader for.
- [collision3](../collision3/README.md): the static world and the character that walks it.
- [lok](../lok/README.md): the `.lok` and the baked static collision.
- [model3](../model3/README.md): the models a level's pieces are nodes of.
