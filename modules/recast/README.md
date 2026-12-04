# recast

Recast 1.6.0, vendored: a navigation mesh's polygons from a level's triangles. Games do not
call it; the level cook does, through [navbake](../navbake/README.md).

## What it provides

`vendor/` is Recast as it was released
([recastnavigation](https://github.com/recastnavigation/recastnavigation) at `v1.6.0`),
unchanged, under the zlib license (`vendor/License.txt`). Each of its files is compiled
alone (they share static names) under `src/prelude.h`, which gives it the engine's math in
place of the platform's (`cosf`, `sqrtf`, `floorf`, `ceilf` and the rest, to `kv`'s) and the
engine's sort in place of `qsort`, whose order among equals differs between C libraries. So
a bake is the same bytes on every platform
([principle 1](../../docs/principles.md#1-deterministic-behavior)). The built library
references nothing of libm.

Include `korvid/recast/recast.h`, not the vendor's headers: it applies the prelude first.
`recast_use_engine_memory()` routes Recast's allocations through the engine's general
allocator; call it once before the first bake.

## Seen in

- [goldberg](../../tools/goldberg/README.md): its level cooks bake with it.

## See also

- [navbake](../navbake/README.md): the bake that calls it.
- [detour](../detour/README.md): the other half, which a game does link.
