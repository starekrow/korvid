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
};

// Starts loading the asset <path> as an image: PNG, JPEG or BMP, chosen by the file's first
// bytes, never its name (korvid/image/image.h). Returns the asset handle at once, or null if the renderer, the platform or
// asset_render is not up, or the tables are full.
// The same path returns the same handle; a second call never starts a second read. The
// scope (asset.scope) takes a reference; without one, the global scope does.
Handle              asset_load_texture(Engine& e, const char* path, Handle scope);
Handle              asset_load_texture(Engine& e, const char* path);
// The record for a handle, or null if the handle is stale or not a texture asset.
const TextureAsset* asset_texture(Engine& e, Handle asset);

} // namespace kv
