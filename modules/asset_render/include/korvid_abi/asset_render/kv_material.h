/* Korvid asset_render: material assets, from C. SKETCH (docs/design/c-abi.md).
 *
 * A material file names a texture and how it is drawn (korvid/asset_render/material.h has
 * the format). Loading returns at once: the renderer's material exists from then on,
 * showing the placeholder until the file and its texture arrive, so a sprite can use it
 * immediately.
 *
 *   kv_handle ball = kv_asset_load_material(engine, "hello_c/ball.material.json");
 *   look.material = kv_asset_material(engine, ball);
 */
#pragma once
#include "korvid_abi/core/kv_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Starts loading the asset `path` as a material file, in the global scope. The asset's
 * handle, at once; the same path gives the same handle. A null handle, logged, when the
 * asset module can take no more. */
KV_API kv_handle kv_asset_load_material(kv_engine* engine, const char* path);
/* The renderer's material for a material asset: what goes in a sprite's `material`. Valid
 * from the load on. A null handle for a stale handle or one that is not a material asset. */
KV_API kv_handle kv_asset_material(kv_engine* engine, kv_handle asset);

/* asset_render's table of the above (korvid_abi/core/kv_api.h). */
KV_API const kv_abi_table* kv_abi_asset_render(void);

#ifdef __cplusplus
}
#endif
