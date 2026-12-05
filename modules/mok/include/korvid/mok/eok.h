// Korvid mok: the effect format, .eok (docs/PRDs/3D-Slice-5-PRD.md, "Particles"): what goldberg's
// efk converter writes from an Effekseer effect and particle3 reads. A header, then a fixed-size
// record an emitter, then a table of strings (names and texture paths); little-endian, no
// pointers. eok_read checks the header, the version, the sizes and every string's bounds before
// a program trusts the file.
//
// An emitter's record is particle3's Emitter3Desc as plain data: its timing, its spawn shape,
// the ranges a particle spawns with, its motion, its curves over a particle's life (eight keys
// of four components at most), and its look, with its texture as an asset path ("<root>/<path>"
// of a .ktex beside the .eok) or none. Units are the engine's: seconds, meters, radians, linear
// colors.
#pragma once
#include "korvid/core/array.h"

namespace kv {

constexpr u32 kEokMagic   = 0x4B4F454Bu; // "KEOK"
constexpr u32 kEokVersion = 1;
constexpr u32 kEokNone    = 0xFFFFFFFFu;

struct EokHeader {
    u32 magic, version;
    u32 emitters;     // records after the header
    u32 strings;      // the string table's bytes, after the records
    u64 file_size;
    u32 name;         // the effect's name: a string's offset
    u32 pad;
};
static_assert(sizeof(EokHeader) == 32, "the .eok header");

struct EokCurve {
    u32 count;        // keys, at most 8; none: 1 throughout
    f32 t[8];         // times in [0, 1], ascending
    f32 v[8][4];      // values, up to four components
    u32 pad[3];
};
static_assert(sizeof(EokCurve) == 176, "an .eok curve");

struct EokEmitter {
    u32      name, texture;           // string offsets; texture kEokNone: none
    f32      duration, delay, rate;
    u32      loop;
    u32      bursts, burst_count[4];
    f32      burst_at[4];
    u32      max_particles;
    u32      shape;                   // particle3's EmitterShape3
    f32      radius, angle, box[3];
    u32      surface;
    f32      lifetime[2], speed[2], size[2], rotation[2], spin[2]; // lo, hi
    f32      color_lo[4], color_hi[4];
    f32      gravity[3], drag;
    u32      world_space;
    EokCurve size_over_life, color_over_life;
    u32      nearest, cols, rows, frames;
    f32      fps;
    u32      additive, facing;        // facing: render's ParticleFacing3
    f32      stretch;
    u32      lit;
    f32      soft;
    u32      sort;                    // render's ParticleSort3
    u32      view_mask;
    f32      offset[3];               // the shape's center
    f32      velocity_lo[3], velocity_hi[3]; // each axis between them, added to the shape's way out
    u32      color_absolute;          // color_over_life is the color, not a multiplier
    f32      aspect;                  // a particle's height over its width (0 read as 1)
    EokCurve length_over_life;        // times its length alone (the size curve then its width's); none: the size curve's
    f32      axis[3];                 // facing Axis: its length along this, in the emitter's space (0 read as +y)
    f32      pivot[2];                // the quad's center from the particle, in widths and lengths
    u32      circle_steps;            // shape Circle: even angles spawned in turn (0: random)
    u32      circle_axis;             // shape Circle: the axis it goes about, 0 x, 1 y, 2 z
    i32      parent;                  // the emitter earlier in the file whose particles run this one; -1 the effect's own
    u32      flags;                   // kEok* below
    f32      turn_lo[3], turn_hi[3];  // a particle's 3D turn at its spawn (radians about x, y, z: z, then x, then y)
    f32      turn_speed[3];           // radians a second about x, y, z
    f32      ribbon_taper[3];         // a ribbon's width times these at its newest point, its middle, its oldest (0 read as 1)
    u32      ring_segments;           // a ring's pieces around (0: not a ring); see particle3's Emitter3Desc
    f32      ring_angles[2];          // radians from its +y toward -x: where it starts and ends
    f32      ring_fades[2];           // radians its alpha rises over at its start, falls over at its end
    EokCurve ring_shape;              // over life: outer radius, outer height, inner radius, inner height
};
// EokEmitter::flags.
constexpr u32 kEokFollowParent   = 1u << 0; // its particles move as their parent does
constexpr u32 kEokTurnWithParent = 1u << 1; // its particles start turned as their parent is
constexpr u32 kEokDieWithParent  = 1u << 2; // its particles go when their parent does
constexpr u32 kEokHidden         = 1u << 3; // not drawn: it runs for its children
constexpr u32 kEokRibbon         = 1u << 4; // drawn as strips
constexpr u32 kEokRibbonFacing   = 1u << 5; // a ribbon's width across the view (else along each point's x)
static_assert(sizeof(EokEmitter) % 4 == 0, "an .eok emitter record");

struct EokView {
    const EokHeader*  header = nullptr;
    const EokEmitter* emitters = nullptr; // header->emitters of them
    const char*       strings = nullptr;
    u32               strings_size = 0;
    // A string by its offset: "" for kEokNone (eok_read has checked every one the records name).
    const char* str(u32 offset) const { return offset == kEokNone || offset >= strings_size ? "" : strings + offset; }
};

// Checks and points into an .eok's bytes (4-aligned). False with `why` when it is refused: the
// magic, a version past kEokVersion, a size, a count, a string past the table or not ended.
bool eok_read(const u8* data, usize size, EokView* out, const char** why);

// Builds an .eok: strings first (each once), then the file.
struct EokBuilder {
    Array<EokEmitter> emitters;
    Array<char>       strings;
    u32 str(const char* s); // its offset in the table, added if new; kEokNone for null
};
// The name goes into the strings, so `b` grows by it.
void eok_write(EokBuilder& b, const char* name, Array<u8>& out);

} // namespace kv
