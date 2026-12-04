# detour

Detour 1.6.0, vendored: a navigation mesh's data, and path queries over it. Games do not
call it; [nav3](../nav3/README.md) does at runtime, and the level cook when it bakes
([navbake](../navbake/README.md)).

## What it provides

`vendor/` is Detour as it was released
([recastnavigation](https://github.com/recastnavigation/recastnavigation) at `v1.6.0`),
unchanged, under the zlib license (`vendor/License.txt`): the navmesh, its builder and its
queries, without DetourCrowd or DetourTileCache. Each of its files is compiled alone under
`src/prelude.h`, which gives it the engine's math in place of the platform's and the
engine's sort in place of `qsort`, so a path is the same corners on every platform
([principle 1](../../docs/principles.md#1-deterministic-behavior)). The built library
references nothing of libm.

Include `korvid/detour/detour.h`, not the vendor's headers: it applies the prelude first,
so the inline math in Detour's headers is the engine's in the including file too.
`detour_use_engine_memory()` routes Detour's allocations through the engine's general
allocator; `nav3` calls it at startup.

## Seen in

- [warren](../../examples/warren/README.md), through `nav3`.

## See also

- [nav3](../nav3/README.md): what a game calls.
- [recast](../recast/README.md): the half that makes the polygons, in the cook.
