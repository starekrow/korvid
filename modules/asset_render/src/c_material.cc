// Korvid asset_render: kv_material.h. SKETCH (docs/design/c-abi.md).
#include "korvid_abi/asset_render/kv_material.h"
#include "korvid/asset_render/material.h"
#include "korvid/core/abi_table.h"

namespace kv {

extern "C" {

KV_API kv_handle kv_asset_load_material(kv_engine* engine, const char* path) { return asset_load_material(abi_engine(engine), path).bits; }

KV_API kv_handle kv_asset_material(kv_engine* engine, kv_handle asset) {
    const MaterialAsset* m = asset_material(abi_engine(engine), Handle{asset});
    return m ? m->material.bits : 0;
}

} // extern "C"

namespace {

KV_ABI_PARAMS(kv_asset_load_material, engine, path);
KV_ABI_PARAMS(kv_asset_material, engine, asset);
KV_ABI_PARAMS(kv_abi_asset_render);
constinit const kv_abi_fn k_cmat_fns[] = {KV_ABI_FN(kv_asset_load_material), KV_ABI_FN(kv_asset_material), KV_ABI_FN(kv_abi_asset_render)};
constinit const kv_abi_table k_cmat_table = {"asset_render", KV_ABI_VERSION, k_cmat_fns, KV_COUNTOF(k_cmat_fns), nullptr, 0, nullptr, 0};

} // namespace

extern "C" KV_API const kv_abi_table* kv_abi_asset_render(void) { return &k_cmat_table; }

} // namespace kv
