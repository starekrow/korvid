// goldberg: the model cook (docs/PRDs/3D-Slice-2-PRD.md, "The cook"). The built-in converters
// gltf (.gltf, .glb to .mok and its textures as .ktex), ktex (an image to a .ktex with its mip
// levels) and blend (a .blend through Blender's glTF exporter, then as gltf). Deterministic:
// the same bytes in give the same bytes out on every platform.
#pragma once
#include "korvid/core/array.h"

namespace kv {

// What a converter says: a line of its errors or notes (`say`), and the files besides its
// source that it read (`use`: an asset path, "<root>/<path>"), which goldberg makes its inputs.
struct CookOut {
    void (*say)(void* user, const char* text) = nullptr;
    void (*use)(void* user, const char* asset_path) = nullptr;
    void* user = nullptr;
};

// A JPEG as RGBA8 from the engine's general allocator (jpeg.cc). False when it is not one.
bool cook_decode_jpeg(const u8* data, usize size, u8** rgba, u32* width, u32* height);

// The versions in every step's key: bump one when what it writes changes.
constexpr u32 KV_GLTF_COOK_VERSION = 3; // 2: generated tangents' handedness as glTF has it; 3: colliders, .mok version 2
constexpr u32 KV_KTEX_COOK_VERSION = 1;
constexpr u32 KV_BLEND_COOK_VERSION = 1;

// The names a collider's `layer` and `surface` properties may use, from the asset's metadata
// ("layers" and "surfaces" in a .berg): "ground=1, wall=2, prop=4", a name and its bits or
// word each. Null or empty: a property must then be a number.
struct CookNames {
    const char* layers = nullptr;
    const char* surfaces = nullptr;
};

// in: the source's path on disk; asset: its asset path ("<root>/<path>"); out_dir: where to
// write. 0, or 1 when it failed (said why).
//
// Colliders, by convention (docs/PRDs/3D-Slice-3-PRD.md, "Colliders from Blender"): a mesh
// node named `*_col` (Blender's `.001` after it allowed), or with the custom property
// `collider`, is a collider of its parent and is not drawn. The property says the shape:
// "hull" (the default: the convex hull of its vertices), "mesh" (its triangles), "box",
// "sphere" or "capsule" (fitted to its bounds), or "visual" on a drawn node, which keeps it
// drawn and makes its own triangles a mesh collider. `layer` and `surface` are a number, or
// names from `names` (a layer may be several, joined by spaces, commas, + or |).
i32 cook_gltf(const char* in, const char* asset, const char* out_dir, const CookNames& names, const CookOut& o);
// slot: "color" (sRGB, mips in linear light) or "data" (linear); mips: whether to make them.
i32 cook_ktex(const char* in, const char* out_dir, const char* slot, bool mips, const CookOut& o);
// blender: the program (BLENDER, or "blender" on PATH); script: the exporter (converters/
// blend_export.py beside goldberg's lua/). Writes the .glb into out_dir/.blend/, cooks it as
// gltf, and removes it.
i32 cook_blend(const char* in, const char* asset, const char* out_dir, const char* blender, const char* script, const CookNames& names, const CookOut& o);

} // namespace kv
