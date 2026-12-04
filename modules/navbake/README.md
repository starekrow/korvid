# navbake

The navmesh bake: a level's static collision through Recast into one Detour navmesh, as a
`.nok`. Games do not call it; goldberg's level cooks do, and tests that want a navmesh of a
level they made in code.

## What it provides

Header `korvid/navbake/bake.h`: `nav_bake(sw, agent, nowalk, nok, why, cap)`. It takes a
`Static3Writer` ([lok](../lok/README.md): the triangles and hulls a level's colliders were
baked to), the agent (`LokAgent`: a radius, a height, a step height, a slope limit), and
optionally the surface word that means "no walk", and appends a `.nok` file to `nok`. It
runs Recast's solo-mesh pipeline as its sample has it: the triangles (each hull's faces
among them) rasterized into a grid half the agent's radius across and a tenth of a meter
up, walkable by slope, filtered for ledges and low ceilings, eroded by the agent's radius,
split into regions by watershed, traced into contours and polygons of up to six corners,
with a detail mesh for height; then Detour's builder makes the tile. It is false, with why,
when there is nothing to walk on.

The same static world gives the same bytes on every platform: Recast's and Detour's math
and sorting are the engine's ([recast](../recast/README.md), [detour](../detour/README.md)).

## Seen in

- [goldberg](../../tools/goldberg/README.md): its level cooks.
- `modules/nav3/tests`: a level made in code, baked and walked.

## See also

- [nav3](../nav3/README.md): the navmesh at runtime.
- [goldberg](../../tools/goldberg/README.md#converters): the level cooks that call it.
