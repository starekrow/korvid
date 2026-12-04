// Korvid nav3: a level's navigation mesh at runtime. The cook bakes one with each level
// (a .nok beside the .lok, for the level's agent: one mesh, one agent size); nav3_load
// makes it an asset, and a Sim system asks it:
//
//   nav3_nearest  the point of the mesh nearest a point
//   nav3_path     a path between two points, as the corners to walk to in turn
//   nav3_ray      how far a straight walk gets before the mesh's edge
//   nav3_follow   a path and a speed into this tick's move
//
// A path is points: what walks it is the game's (a Move3 intent for collision3, in warren).
// The queries share one Detour query object a mesh, with a fixed pool of nodes: nothing is
// allocated by a query. So they are not for two systems at once: a system that asks declares
// `.writes = "nav3.query"`, and the schedule keeps the askers apart. The same mesh and the
// same points give the same answer on every platform: Detour's math is the engine's
// (docs/principles.md, 1: deterministic behavior).
#pragma once
#include "korvid/asset/asset.h"
#include "korvid/core/array.h"
#include "korvid/core/handle.h"
#include "korvid/lok/nav.h"
#include "korvid/math/math3.h"

namespace kv {

struct Engine;
struct TickContext;

struct Nav3Asset {
    AssetState state = AssetState::Pending;
    u32        generation = 0; // times read again from a changed file
    NokHeader  header;         // once Ready: the agent it was baked for, its box, its counts
};

// The navmesh at `path` (an asset path: "warren/maps/hall.nok"), loaded into `scope`; the
// same path is the same handle. A game loads it in its LevelLoading handler, into the
// level's scope, so that `level` waits for it and it goes with the level.
Handle           nav3_load(Engine& e, const char* path, Handle scope);
const Nav3Asset* nav3_asset(Engine& e, Handle nav);

// The most corners a path has; a longer way is cut at this many and goes on from there
// when asked again.
constexpr u32 k_nav3_max_corners = 256;

// The point of the mesh nearest `p`, looked for within `reach` meters each way across and
// twice that up and down.
// Returns: false when the mesh is not ready or has nothing that near.
bool nav3_nearest(TickContext& ctx, Handle nav, point3 p, f32 reach, point3* out);

// The way from `from` to `to` (each taken to the mesh's nearest point within 2 m), appended
// to `out` as the corners to walk to in turn: not `from` itself, and last the point of the
// mesh nearest `to` that can be reached, which is `to` when the way goes all the way.
// Returns: how many corners; 0 when there is no way, an end is off the mesh, or the mesh
// is not ready. `reached`, when given, says whether the last corner is `to`'s own point.
u32 nav3_path(TickContext& ctx, Handle nav, point3 from, point3 to, Array<point3>& out, bool* reached = nullptr);

// A straight walk from `from` toward `to` along the mesh: the fraction of it walked before
// the mesh's edge, 1 when it gets there, and where it stops in *stop when asked.
// Returns: 0, and *stop `from`, when `from` is off the mesh or the mesh is not ready.
f32 nav3_ray(TickContext& ctx, Handle nav, point3 from, point3 to, point3* stop = nullptr);

// This tick's move along a path: from `at` toward corner `*next` of `path` at `speed`
// meters a second, level (the y of the move is 0: the ground is the character controller's).
// A corner is passed when `at` is within `arrive` meters of it across the ground, and
// `*next` moves on; past the last, the move is zero and `*next` is path.len.
vec3 nav3_follow(Span<const point3> path, u32* next, point3 at, f32 speed, f32 dt, f32 arrive = 0.15f);

} // namespace kv
