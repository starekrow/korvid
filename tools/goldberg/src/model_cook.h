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
constexpr u32 KV_GLTF_COOK_VERSION = 2; // 2: generated tangents' handedness as glTF has it
constexpr u32 KV_KTEX_COOK_VERSION = 1;
constexpr u32 KV_BLEND_COOK_VERSION = 1;

// in: the source's path on disk; asset: its asset path ("<root>/<path>"); out_dir: where to
// write. 0, or 1 when it failed (said why).
i32 cook_gltf(const char* in, const char* asset, const char* out_dir, const CookOut& o);
// slot: "color" (sRGB, mips in linear light) or "data" (linear); mips: whether to make them.
i32 cook_ktex(const char* in, const char* out_dir, const char* slot, bool mips, const CookOut& o);
// blender: the program (BLENDER, or "blender" on PATH); script: the exporter (converters/
// blend_export.py beside goldberg's lua/). Writes the .glb into out_dir/.blend/, cooks it as
// gltf, and removes it.
i32 cook_blend(const char* in, const char* asset, const char* out_dir, const char* blender, const char* script, const CookOut& o);

} // namespace kv
