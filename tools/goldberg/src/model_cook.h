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
constexpr u32 KV_GLTF_COOK_VERSION = 4; // 2: generated tangents' handedness as glTF has it; 3: colliders, .mok version 2; 4: skins and clips, .mok version 3
constexpr u32 KV_KTEX_COOK_VERSION = 1;
constexpr u32 KV_LEVEL_COOK_VERSION = 2; // the `level` and `level3` cooks; the gltf cook's version is in their keys too. 2: the navmesh
constexpr u32 KV_BLEND_COOK_VERSION = 2; // 2: armatures and actions
constexpr u32 KV_EFK_COOK_VERSION = 11;   // the efk cook (3D slice 5): an Effekseer .efkefc to an .eok. 2: aspect; 3: axis, pivot, length curve; 4: circles; 5 to 7: children, turns, ribbons, tracks; 8: scalings from zero; 9: tracks u across; 10: fixed sprites; 11: rings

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
// What a level cook is told by the asset's metadata, beside the colliders' names: who walks
// the level ("agent_radius", "agent_height", "agent_step" in meters, "agent_slope" in
// degrees), which goes into the .lok for the navmesh's bake and the game's characters.
struct CookLevel {
    CookNames names;
    f32       agent_radius = 0.3f, agent_height = 1.8f, agent_step = 0.3f, agent_slope = 45.0f;
};

// A glTF scene as a level (docs/PRDs/3D-Slice-3-PRD.md, "The level file and its cook"; a
// file a rule types `level3.scene`): the
// .mok as cook_gltf makes it, and beside it <stem>.lok. Its drawn nodes are the level's
// pieces, each where the scene has it; its colliders (hulls, boxes and meshes; a sphere or
// a capsule is refused, by name) are baked into the static block; a node with a `class`
// property is an entity, with its other scalar properties (a string "#rrggbb" or
// "#aarrggbb" is a color; anything nested is said and dropped) and, if it has a mesh, that
// mesh's bounds as its size; it and what is under it are neither drawn nor static: the
// game makes them. KHR_lights_punctual's point lights are the lights; the scene's own
// scalar properties the level's. 0, or 1 when it failed (said why).
i32 cook_level(const char* in, const char* asset, const char* out_dir, const CookLevel& level, const CookOut& o);

// A Tiled map as a level (a `.tmj` a rule types `level3.map`), placing a kit's pieces on a
// grid: <stem>.lok. Parsed by tilemap's parser, as the 2D runtime reads Tiled.
//
// A kit is a glTF whose top-level nodes are the pieces, each modeled around its cell's
// center on the floor (where the node sits in the kit's own scene is not used; its turn and
// its scale are). Its tileset is a `.tsj` with a tile a piece: the properties `model` (the
// kit's glTF, a path from the tileset's file) and `node` (the piece's name). The cook reads
// each kit's glTF for its nodes and colliders, so a kit saved cooks the level again, and
// names the kit's own cooked <stem>.mok in the .lok.
//
//   the map's `cell`      a tile's size in meters (2). Map x is world +x, map y world +z
//   a tile layer          a floor: its pieces at their cells' centers, at the layer's `y`
//                         (meters, 0). Tiled's rotations are quarter turns; a flip that
//                         mirrors is refused with the layer and the cell
//   an object layer       tile objects are pieces placed freely (any position, any turn
//                         about +y); a point or a rectangle with a class is an entity (a
//                         rectangle a box as tall as its `height` property, 2 by default),
//                         with its properties; one of class `light` is a point light
//                         (`color`, `candela`, `range`, and `y` meters above the layer)
//
// The map's own properties are the level's. 0, or 1 when it failed (said why).
i32 cook_level3(const char* in, const char* asset, const char* out_dir, const CookLevel& level, const CookOut& o);

// An image's bytes (PNG or JPEG) as a .ktex with its mip levels, sRGB (`color`) or linear, into
// `out`; false (and said, naming `what`) when it does not decode. For the cooks beside this one.
bool cook_image_ktex(const u8* data, usize size, const char* what, bool color, Array<u8>& out, const CookOut& o);
// An image's bytes (PNG or JPEG) decoded as RGBA8, width * height * 4 bytes appended to `out`;
// false (and said, naming `what`) when it does not decode.
bool cook_image_rgba(const u8* data, usize size, const char* what, u32* w, u32* h, Array<u8>& out, const CookOut& o);
// `bytes` written to `path`, its folders made. False when it could not be.
bool cook_write_file(const char* path, const Array<u8>& bytes);

// An Effekseer effect (.efkefc, 3D slice 5; efk_cook.cc) as an .eok: the nodes particle3 can
// play become emitters, their textures <stem>/<name>.ktex beside it; what it leaves out is said,
// once a kind, by node. 0, or 1 when it failed (said why).
i32 cook_efk(const char* in, const char* asset, const char* out_dir, const CookOut& o);

// slot: "color" (sRGB, mips in linear light) or "data" (linear); mips: whether to make them.
i32 cook_ktex(const char* in, const char* out_dir, const char* slot, bool mips, const CookOut& o);
// blender: the program (BLENDER, or "blender" on PATH); script: the exporter (converters/
// blend_export.py beside goldberg's lua/). Writes the .glb into out_dir/.blend/, cooks it as
// gltf, and removes it.
i32 cook_blend(const char* in, const char* asset, const char* out_dir, const char* blender, const char* script, const CookNames& names, const CookOut& o);

} // namespace kv
