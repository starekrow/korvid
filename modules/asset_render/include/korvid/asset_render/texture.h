// Korvid asset_render: textures as assets. asset_load_texture returns a handle at once; the
// texture it names already has a renderer slot showing the placeholder (the default
// checkerboard), so materials can be built from it at once and sprites drawn with it
// before the file has arrived. The file read is submitted to the platform I/O queue, the
// decode and upload happen in "asset_render.pump" (phase PreSim, main thread), and completion
// is an AssetReady or AssetFailed event at the next phase boundary. Paths are asset paths,
// read by the I/O queue from its mounts (korvid/platform/io.h): a module's assets/ is under
// the module's name, in the tree goldberg cooks for the program or in its pack. Loading a
// path twice, however it is spelled (asset_path_key), returns the same handle; the record lives while a scope or another
// asset holds it (korvid/asset/scope.h), and the scope-less load holds it for the run.
//
// The kind is asset_render's, registered with the asset module like any other module's
// (AssetKindDesc): scopes, reload and the CLI's `scope load` reach it there. The asset module
// itself draws nothing; this one needs the renderer up to load.
#pragma once
#include "korvid/asset/asset.h"

namespace kv {

struct Engine;

// A texture asset's record, read through asset_texture. Owned by the module; copy what
// you keep, the pointer is valid until the next load or shutdown.
struct TextureAsset {
    PathBuf    path;               // its identity (asset_path_key)
    AssetState state   = AssetState::Pending;
    AssetError error   = AssetError::None;
    Handle     texture;            // the renderer's texture handle: valid from load on, the placeholder until Ready
    Handle     io;                 // the pending read's request handle while Pending; null otherwise
    u32        width = 0, height = 0; // the image's size once Ready; 0 before
    u32        refs = 0;           // scopes and assets holding it; at 0 it is retired at the next pump
    u64        hash = 0;           // the file's bytes it was made from (hash_bytes)
    u32        generation = 0;     // times made again from a changed file (korvid/asset/reload.h)
    bool       reread = false, again = false; // the module's: a reload's read is out; read once more when it lands
    bool       held = false;       // the module's: asset_texture_set holds it for the run, once
    // A texture a program gives (asset_texture_set), under /pixels: whether it is given now,
    // and its last pixels and indexes when it was given with `keep` (null otherwise), for a hit
    // or a mask that reads them on the CPU.
    bool       given  = false;
    const u8*  pixels = nullptr;   // width * height * 4, RGBA
    const u8*  index  = nullptr;   // width * height, a palette image's indexes
};

// Pixels a program gives as a texture (engine slice 16, KR50): RGBA8, tightly packed, top row
// first; or a palette image, its indexes a byte a pixel and its palette RGBA. Read during the
// call, not kept unless `keep` asks.
struct AssetPixels {
    u32       width = 0, height = 0;
    const u8* rgba = nullptr;           // width * height * 4; or null for a palette image
    const u8* index = nullptr;          // a palette image's indexes, width * height
    const u8* palette = nullptr;        // its colours, RGBA, palette_count of them
    u32       palette_count = 0;
    bool      keep = false;             // keep a copy on the CPU (TextureAsset::pixels and index): a hit by alpha, or a mask
};

// Gives `path`, a place under /pixels ("/pixels/vis"), these pixels as a texture: what a
// program draws itself (a visualizer, a cover it decoded). Drawn by that path wherever a
// texture's path is taken: an image node's, a material's. The first call makes the texture
// Ready (AssetReady) and holds it for the run; each later one replaces its pixels, the same
// handle and slot, and sends AssetReloaded. At the same size that is one upload of its bytes,
// recorded into the next frame, nothing reallocated; at a new size, a new image behind the
// slot. A path loaded before it is given is Failed (NotFound), drawn as nothing, until it is;
// a path given first is made Ready by the give, with no failure and no warning.
// Returns the texture asset's handle; null, said why, for a path not under /pixels, pixels
// that are not a whole image, or asset_render or the renderer not up.
Handle asset_texture_set(Engine& e, const char* path, const AssetPixels& pixels);
// Takes a given texture's pixels away: Failed (NotFound) from now on, drawn as nothing, with
// one log line and AssetFailed; given again, it is Ready again with AssetReady. False when
// `path` was not given.
bool   asset_texture_drop(Engine& e, const char* path);

// Starts loading the asset <path> as an image: PNG, JPEG or BMP, chosen by the file's first
// bytes, never its name (korvid/image/image.h). A path under /pixels is not read: it is what a
// program gives with asset_texture_set, and is Failed (NotFound) until it does. Returns the asset handle at once, or null if the renderer, the platform or
// asset_render is not up, or the tables are full.
// The same path returns the same handle; a second call never starts a second read. The
// scope (asset.scope) takes a reference; without one, the global scope does.
Handle              asset_load_texture(Engine& e, const char* path, Handle scope);
Handle              asset_load_texture(Engine& e, const char* path);
// The record for a handle, or null if the handle is stale or not a texture asset.
const TextureAsset* asset_texture(Engine& e, Handle asset);

} // namespace kv
