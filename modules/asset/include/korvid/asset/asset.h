// Korvid asset: what every kind of asset shares. A load returns a handle at once and the
// record behind it is Pending; the kind's pump makes it Ready or Failed, for good, and says so
// with an event at the next phase boundary. The kinds are the asset module's (blobs, shapes,
// fonts, sounds, streams), asset_render's (textures, materials: korvid/asset_render/) and any
// other module's that registers one (korvid/asset/scope.h, AssetKindDesc).
#pragma once
#include "korvid/core/handle.h"
#include "korvid/core/map.h"
#include "korvid/core/path.h"

namespace kv {

struct Engine;

// Where a load is. Pending from the call until the pump decides; then one of the others,
// for good.
enum class AssetState : u8 { Pending, Ready, Failed };

// An asset's path: resolved in the tree from /assets (io_tree_path, korvid/platform/io.h), so
// "rocks/rock.png", "./rocks//rock.png", "rocks\rock.png" and "/assets/rocks/rock.png" are
// "/assets/rocks/rock.png". Returns `out`, or `path` itself when it does not resolve (empty,
// above the root, not UTF-8): such a path is its own, and its read fails. Every kind's load
// and find goes through it, and a record keeps what it returns as its `path`. An asset's
// identity is that path without regard to case (AssetPathIndex): "Rocks/ROCK.png" is the
// same asset, kept as the case it was first loaded by.
const char* asset_path_key(const char* path, PathBuf& out);
// A path written in a file of the tree (a material's "texture", a sheet's, a sprite_ui
// document's), read where it is written: against the directory of `file`, the record's own
// path (engine slice 15, P8). `out`, or null when it does not resolve (above the root, not
// UTF-8): the file's mistake, the caller's to say.
const char* asset_path_in(const char* file, const char* text, PathBuf& out);

// A table of assets by path (or by any key a kind makes of one), of any length and never
// interned, without regard to case: keyed by the folded key's 64-bit hash (utf8_fold_hash),
// a hit checked against the key the record keeps (utf8_fold_equal).
// Two keys of one hash each take a slot of their own, the next free one of a few, so a find
// looks at those few however many are in use. `key_of(user, h)` is the key the record for
// `h` keeps, null when there is none.
struct AssetPathIndex {
    static constexpr u32 kProbes = 4;
    Map<u64, Handle> by_hash;
    void   init(Allocator* a) { by_hash.init(a); }
    void   free() { by_hash.free(); }
    Handle find(const char* key, const char* (*key_of)(void* user, Handle h), void* user) const;
    // False (and logged) only when every slot of the key's hash is taken.
    bool   add(const char* key, Handle h);
    // The slot of `key` that holds `h`, emptied; nothing if none does.
    void   remove(const char* key, Handle h);
    u32    len() const { return by_hash.len(); }
};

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
