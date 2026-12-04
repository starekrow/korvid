// Korvid navbake: the navmesh bake (docs/PRDs/3D-Slice-3-PRD.md, "Navigation"): Recast over
// a level's static collision, into one Detour navmesh, as a .nok. The level cooks call it
// (goldberg), and tests that want a navmesh without a cook.
#pragma once
#include "korvid/core/array.h"
#include "korvid/lok/level.h"

namespace kv {

// The navmesh of the static world in `sw` for `agent`, appended to `nok` as a .nok file
// (korvid/lok/nav.h). Every triangle and every hull's faces are ground or obstacle by
// their slope; those whose surface word is `*nowalk` (when it is given) are in the way and
// never ground. (Recast lets ground win where a "no walk" surface lies within a step's
// height of it: bar a place with something taller than a step, not a decal.) The grid is
// half the agent's radius across and a tenth of a meter up. Deterministic: Recast's and Detour's math and sorting are the
// engine's, so the same static world gives the same bytes on every platform.
// Returns: false, with why, when there is nothing to walk on or Recast refuses.
bool nav_bake(const Static3Writer& sw, const LokAgent& agent, const u32* nowalk, Array<u8>& nok, char* why, usize cap);

} // namespace kv
