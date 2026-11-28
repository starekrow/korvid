// Korvid asset: what every kind of asset shares. A load returns a handle at once and the
// record behind it is Pending; the kind's pump makes it Ready or Failed, for good, and says so
// with an event at the next phase boundary. The kinds are the asset module's (blobs, shapes,
// fonts, sounds, streams), asset_render's (textures, materials: korvid/asset_render/) and any
// other module's that registers one (korvid/asset/scope.h, AssetKindDesc).
#pragma once
#include "korvid/core/handle.h"

namespace kv {

struct Engine;

// Where a load is. Pending from the call until the pump decides; then one of the others,
// for good.
enum class AssetState : u8 { Pending, Ready, Failed };

constexpr u32 KV_ASSET_PATH_MAX = 128; // bytes, NUL included, for asset paths

// An asset's identity: its path as the pack module normalizes it, so "a//b.png", "./a/b.png"
// and "a\b.png" are "a/b.png" and one asset, loaded once. Returns `out`, or `path` itself when
// it does not normalize (empty, "..", absolute, too long): such a path is its own identity, and
// its read fails as it did. Every kind's load and find goes through it.
const char* asset_path_key(const char* path, char (&out)[KV_ASSET_PATH_MAX]);

// Why a load failed. NotFound and Read come from the I/O queue (Err::NotFound, anything else);
// Decode is a file's decoder (PNG, TrueType, WAV, Ogg, kshape); Upload the renderer; Parse a
// text file's parser. A failed asset keeps its handle, so nothing downstream has to care.
enum class AssetError : u8 { None, NotFound, Read, Decode, Upload, Parse, Count };

// Whose requests an asset kind's are on the I/O queue (IoRequest::owner): one owner a kind,
// by the kind's handle kind, so each kind's pump sees its own completions and no other's.
// What a module that adds a kind (reload.h) submits its reads under, and asks for them by.
inline const void* asset_io_owner(u16 kind) { return (const void*)(usize)kind; }

// "not found", "decode error", ...; "none" for AssetError::None.
const char* asset_error_name(AssetError err);

// Events, declared by the asset module and emitted by the kinds' pumps, whichever module's.
// `asset` is the handle the load returned; its kind() says which table. Handlers subscribe
// with KV_ON like any event; a system reads the batch with ctx.events->read<AssetReady>().
struct AssetReady  { Handle asset; };
// `reload`: the file was read again (asset_reload) and could not be used; the asset keeps what
// it had and stays Ready.
struct AssetFailed { Handle asset; AssetError error; bool reload = false; };
// The asset was made again from its file, which changed (korvid/asset/reload.h): the same
// handle, new contents. Sent for a record that was Ready; one that failed and now loads sends
// AssetReady.
struct AssetReloaded { Handle asset; };

} // namespace kv
