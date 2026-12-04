// Korvid level3: a cooked level (.lok, korvid/lok/level.h) at runtime. `level` runs the
// transition and the scope; this module is the loader it is given and what the game calls
// when it is told to build:
//
//   level_catalog(e, LevelConfig{levels, level3_load});          // at startup
//
//   void on_build(TickContext& ctx, Span<const LevelBuild> builds) {   // a LevelBuild handler
//       Handle root = level3_spawn(ctx, builds[0]);                    // that writes level3's
//       for (const LokEntity& ent : level3_entities(e)) ...            // ktables
//   }
//
// level3_load loads the .lok into the level's scope and, once it is read, the models it
// names, and is not Ready until all of them are: `level` waits for it. level3_spawn makes
// a root row of its own (a Transform3; the game parents what it likes to it), spawns the
// level's pieces as rows of the still, cosmetic ktable "level3.piece" (a row a primitive,
// written once), installs the static world in collision3 with the root as its owner, and
// spawns the lights as rows of "level3.light". Entities are the game's to make: it reads
// them here and spawns what each class means to it. All of it goes when `level`'s root does.
//
// In a dev build, when the .lok or one of its models is read again from a changed file
// (asset_live), the level is asked for again (level_reload): LevelBuild's `entry` is then
// "reload", so the game can put the player back where it stood.
#pragma once
#include "korvid/asset/asset.h"
#include "korvid/core/handle.h"
#include "korvid/level/level.h"
#include "korvid/lok/level.h"

namespace kv {

struct Engine;
struct TickContext;

// A level as an asset.
struct Level3Asset {
    AssetState state = AssetState::Pending;
    LokView    lok;            // once Ready: the file, in the record's own bytes
    u32        generation = 0; // times read again from a changed file
};

// The level at `map` (an asset path: "warren/maps/cellar.lok"), loaded into `scope`: a
// LevelMapLoader, for LevelConfig::load. Its models are loaded with it.
Handle             level3_load(Engine& e, const char* map, Handle scope);
const Level3Asset* level3_asset(Engine& e, Handle level);

// Builds the level `build` carries (its `map` is level3_load's handle, Ready by then): the
// root, the pieces, the static world, the lights. Call it from a LevelBuild handler that
// declares writes on "level3.root, level3.piece, level3.light". The build is on a held
// tick, the sim standing still: the static world changes under nobody's query.
// Returns: the root row (Transform3, at the origin), or null, logged, when the level is not
// ready or a ktable is full (what fit is there).
Handle level3_spawn(TickContext& ctx, const LevelBuild& build);
// The root level3_spawn last made, null once it is gone.
Handle level3_root(Engine& e);

// The current level's entities (the level `level` has as its map), by the file's order;
// none while there is no level. The records point into the level's bytes: use them while
// the level is loaded.
Span<const LokEntity> level3_entities(Engine& e);
// The entity of that name, or null.
const LokEntity* level3_entity_find(Engine& e, const char* name);
// An entity's name and class, its placement (scale 1) and one of its properties (null when
// it has none of that key: read it with lok_string, lok_int, lok_float, lok_bool, lok_color).
const char*    level3_entity_name(Engine& e, const LokEntity& entity);
const char*    level3_entity_class(Engine& e, const LokEntity& entity);
Placement3     level3_entity_placement(const LokEntity& entity);
const LokProp* level3_property(Engine& e, const LokEntity& entity, const char* key);
// The current level's file, for its own properties (`level_props`), its agent and the rest;
// null while there is no level.
const LokView* level3_view(Engine& e);

// For reports and tests: what the last level3_spawn made.
struct Level3Stats {
    u32 pieces = 0;   // rows in level3.piece
    u32 lights = 0;
    u32 static_id = 0; // collision3's installation, 0 when there is none
    u32 reloads = 0;   // times a changed file asked for the level again
};
const Level3Stats* level3_stats(Engine& e);

} // namespace kv
