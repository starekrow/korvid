// Korvid decal3: the module (3D slice 5). It hands the renderer every decal each frame: each row
// with Decal3 at its Transform3, each spawned decal, and a blob shadow under each row with
// BlobShadow3, all at the frame's alpha. Everything is cosmetic: the columns are never hashed, and
// a sim system that reads them fails engine_init.
//
//   decal3.draw   phase Frame, main thread: reads *.Transform3, *.Decal3 and *.BlobShadow3 of the
//                 ktables that have them; the spawned decals aged by the frame's time; the frame's
//                 decals to the renderer (renderer3_decals)
//
// modules/decal3/README.md has the whole model.
#pragma once
#include "korvid/core/module.h"
#include "korvid/decal3/decal3.h"
#include "korvid/math/affine3.h"

namespace kv {

KV_MODULE_DECLARE(decal3_module);

// A decal put at `at` for `life` seconds (0: until the cap pushes it out), fading over its last
// second: a scorch where a bolt hit. Past the cap the oldest goes. From any Frame system, or
// outside the schedule; the main thread only.
void decal3_spawn(Engine& e, const Decal3& desc, const Placement3& at, f32 life = 0.0f);
// The spawned decals kept at most (256 by default); lowering it lets the oldest go at once.
void decal3_set_cap(Engine& e, u32 cap);
u32  decal3_cap(Engine& e);
// Every spawned decal gone.
void decal3_clear(Engine& e);

// Off: nothing is drawn and nothing spawns (a game's --no-fx).
void decal3_enable(Engine& e, bool on);

// Spawned decals kept now, and decals handed to the renderer the last frame: for tools and tests.
u32 decal3_spawned(Engine& e);
u32 decal3_drawn(Engine& e);

// The decal a blob shadow of `b` is under a row at `at` (decal3.draw's): for tools and tests.
RenderDecal3 decal3_blob(const BlobShadow3& b, point3 at);

} // namespace kv
