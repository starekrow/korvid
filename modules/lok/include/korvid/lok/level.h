// Korvid lok: the level file (docs/PRDs/3D-Slice-3-PRD.md, "The level file and its cook").
// A `.lok` is what a level is, cooked: a header, a table of sections (each 16-aligned),
// little-endian, no pointers, read in place, as a `.mok` is.
//
//   Models    the `.mok` files it uses, by asset path
//   Pieces    a model, a node of it, a placement in the world: drawn, never simulated
//   Static    every piece's colliders, placed and baked into one block (korvid/lok/static3.h)
//   Entities  a name, a class, a placement, a size (zero: a point), and properties: spawns,
//             triggers, doors, for the game
//   Props     the entities' and the level's properties, as typed values
//   Lights    point lights
//
// and in the header the navmesh's agent and the level's own properties. lok_read checks the
// header, the version and every section's and every reference's bounds, the static block
// with static3_read, before a program trusts the file; LokView then points into the bytes.
// goldberg writes it (its `level` and `level3` cooks); level3 reads it.
#pragma once
#include "korvid/core/array.h"
#include "korvid/lok/static3.h"
#include "korvid/math/math3.h"

namespace kv {

constexpr u32 kLokMagic   = 0x4B4F4C4Bu; // "KLOK"
constexpr u32 kLokVersion = 1;
constexpr u32 kLokNone    = 0xFFFFFFFFu;

enum class LokSection : u32 { Strings = 1, Models, Pieces, Static, Entities, Props, Lights, Count };

struct LokSectionEntry {
    u32 kind;   // LokSection
    u32 count;  // items (bytes for Strings and Static)
    u64 offset; // from the file's start, 16-aligned
    u64 size;   // bytes
    u64 pad;
};

// Who walks the level: what the navmesh is baked for, and a character's own numbers.
struct LokAgent {
    f32 radius = 0.3f, height = 1.8f, step_height = 0.3f;
    f32 slope_limit = 0.7853982f; // radians
};

struct LokHeader {
    u32      magic, version, sections, flags;
    u64      file_size;
    LokAgent agent;
    u32      first_prop, prop_count; // the level's own properties
};
static_assert(sizeof(LokHeader) == 48, "the level file's header");

struct LokPiece {
    u32 model;   // index into the models
    u32 node;    // a node of that model: its primitives are what is drawn
    f32 translation[3], rotation[4], scale[3]; // in the world
};

struct LokEntity {
    u32 name;    // string offset, or kLokNone
    u32 cls;     // string offset of its class
    f32 translation[3], rotation[4];
    f32 size[3]; // a box's whole size along its own axes, centered on the translation; zero: a point
    u32 first_prop, prop_count;
};

enum class LokPropType : u32 { String, Int, Float, Bool, Color };

struct LokProp {
    u32 key;     // string offset
    u32 type;    // LokPropType
    u32 value;   // String: a string offset; Int: the i32's bits; Float: the f32's; Bool: 0 or 1; Color: 0xAARRGGBB
    u32 pad;
};

struct LokLight {
    f32 position[3];
    f32 color[3]; // linear
    f32 candela;
    f32 range;    // meters; 0: as far as it reaches
};

// A checked file, its sections in place.
struct LokView {
    const char*           strings = nullptr;
    u32                   strings_size = 0;
    Span<const u32>       models;   // string offsets of the asset paths
    Span<const LokPiece>  pieces;
    const u8*             static_bytes = nullptr; // the baked block, as collision3_static_add takes it
    u64                   static_size = 0;
    Static3View           statics;                // the same, read
    Span<const LokEntity> entities;
    Span<const LokProp>   props;
    Span<const LokLight>  lights;
    LokAgent              agent;
    Span<const LokProp>   level_props;

    const char* str(u32 at) const { return at == kLokNone || at >= strings_size ? "" : strings + at; }
    Span<const LokProp> props_of(const LokEntity& e) const { return Span<const LokProp>(props.data + e.first_prop, e.prop_count); }
};

// False, with why, unless every bound holds. `data` must be 16-aligned.
bool lok_read(const u8* data, usize size, LokView* out, const char** why);

// The property named `key` among `props`, or null.
const LokProp* lok_prop(const LokView& v, Span<const LokProp> props, const char* key);
// A property as each type, `fallback` when it is absent or of another type. An Int reads as a
// Float and a Float as an Int (truncated); a Bool reads as an Int.
const char* lok_string(const LokView& v, const LokProp* p, const char* fallback = "");
i32         lok_int(const LokProp* p, i32 fallback = 0);
f32         lok_float(const LokProp* p, f32 fallback = 0.0f);
bool        lok_bool(const LokProp* p, bool fallback = false);
u32         lok_color(const LokProp* p, u32 fallback = 0xFFFFFFFFu); // 0xAARRGGBB

// ---- writing (the cook) -----------------------------------------------------------------------

struct LokWriter {
    Array<char>      strings;
    Array<u32>       models;
    Array<LokPiece>  pieces;
    Array<u8>        static_block; // a Static3Writer's write
    Array<LokEntity> entities;
    Array<LokProp>   props;
    Array<LokLight>  lights;
    LokAgent         agent;
    u32              first_prop = 0, prop_count = 0; // the level's own

    void init(Allocator* a);
    void free();
    u32  add_string(const char* s); // its offset; equal strings are not merged
    // The model's index: the same path again is the same model.
    u32  add_model(const char* asset_path);
    // The file, appended to `out`.
    void write(Array<u8>& out) const;
};

} // namespace kv
