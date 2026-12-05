// Korvid particle3: effects and their simulation (3D slice 5), with no engine: what the module
// runs for each playing effect, and what the gallery and the tests drive directly.
//
// An effect is emitters. An emitter spawns particles at a rate and in bursts, from a shape, each
// with a lifetime, a speed, a size, a rotation and its speed, and a color, each a range; moves
// them under gravity and drag, in the world's space or the emitter's; scales their size and
// color over their life by curves; and draws them as quads of its texture (a flipbook of cells),
// facing the camera or stretched along their velocity, blended or added. Everything here is
// cosmetic (docs/principles.md, 1: deterministic behavior, holds for what the sim reads):
// particles are never hashed and a sim system never reads them. Randomness is a counter-based
// hash of the effect's seed, the emitter and the particle's serial, never a shared generator, so
// the same seed and the same steps make the same particles on any thread.
//
// modules/particle3/README.md has the whole model.
#pragma once
#include "korvid/core/array.h"
#include "korvid/core/handle.h"
#include "korvid/core/name.h"
#include "korvid/math/affine3.h"
#include "korvid/math/color.h"
#include "korvid/render/types3.h"

namespace kv {

struct Renderer;

// A value over a particle's life, piecewise linear between up to eight keys at times in [0, 1]
// (its age over its lifetime), each key up to four components. No keys: 1 throughout.
struct ParticleCurve3 {
    u32 count = 0;
    f32 t[8] = {};
    f32 v[8][4] = {};
};

// Where an emitter spawns, in its own space: its origin; in a sphere (or on its surface), a
// hemisphere above its xz plane, a cone about +y (`angle` its half angle), a box, or on a circle
// about one of its axes (its way out away from the center: a splash, Effekseer's circle spawn).
enum class EmitterShape3 : u8 { Point, Sphere, Hemisphere, Cone, Box, Circle };

struct ParticleRange3 {
    f32 lo = 0.0f, hi = 0.0f; // a value spawned uniformly between them
};

struct Emitter3Desc {
    const char*      name = "";
    // Timing: its emissions run `duration` seconds after `delay`, again and again with `loop`.
    f32              duration = 2.0f, delay = 0.0f;
    bool             loop = true;
    f32              rate = 20.0f;             // particles a second while it emits
    u32              bursts = 0;               // bursts a run: `burst_count[i]` at `burst_at[i]` seconds into it
    u32              burst_count[4] = {};
    f32              burst_at[4] = {};
    u32              max_particles = 1024;     // alive at once; a spawn past it is skipped
    // Where and which way.
    EmitterShape3    shape = EmitterShape3::Point;
    f32              radius = 0.0f;            // Sphere, Hemisphere, Cone, Circle: meters
    f32              angle = 0.5f;             // Cone: its half angle, radians
    vec3             box{1.0f, 1.0f, 1.0f};    // Box: its size
    bool             surface = false;          // Sphere, Hemisphere: on the surface, not inside
    u32              circle_steps = 0;         // Circle: spawns at this many even angles in turn (0: at random angles)
    u8               circle_axis = 2;          // Circle: the axis it goes about, 0 x, 1 y, 2 z
    vec3             offset{0.0f, 0.0f, 0.0f}; // the shape's center in the emitter's space
    // A particle at its spawn.
    ParticleRange3   lifetime{1.0f, 1.0f};     // seconds
    ParticleRange3   speed{1.0f, 1.0f};        // m/s, along the shape's way out (+y for a Box)
    ParticleRange3   size{0.2f, 0.2f};         // meters across
    f32              aspect = 1.0f;            // a particle's height over its width
    ParticleRange3   rotation{0.0f, 0.0f};     // radians
    ParticleRange3   spin{0.0f, 0.0f};         // radians a second
    kv::color        color_lo{1.0f, 1.0f, 1.0f, 1.0f}, color_hi{1.0f, 1.0f, 1.0f, 1.0f}; // linear, a mix between them
    vec3             velocity_lo{0.0f, 0.0f, 0.0f}, velocity_hi{0.0f, 0.0f, 0.0f}; // m/s, each axis between them, added to the shape's way out (Effekseer's PVA)
    // Its motion.
    vec3             gravity{0.0f, 0.0f, 0.0f}; // m/s^2
    f32              drag = 0.0f;               // the speed's fraction lost a second
    bool             world_space = true;        // false: its particles move with the emitter
    // Over its life.
    ParticleCurve3   size_over_life;            // one component: times its size
    ParticleCurve3   length_over_life;          // one component: times its length (height) alone, the size curve then its width's; none: the size curve's
    ParticleCurve3   color_over_life;           // four: times its color, or (color_absolute) its color
    bool             color_absolute = false;    // color_over_life is the color itself, not a multiplier
    // Its look.
    Handle           texture;                   // the renderer's (sRGB); null: a white square
    bool             nearest = false;           // its texture sampled nearest
    u8               cols = 1, rows = 1;        // the texture's flipbook cells, row by row
    u32              frames = 1;                // cells it plays
    f32              fps = 0.0f;                // cells a second; 0: the cells over its life
    bool             additive = false;          // added to what is behind, else blended over it
    ParticleFacing3  facing = ParticleFacing3::Camera; // Axis: along `axis` turned by each particle's 3D turn; Fixed: its local x and y so turned
    f32              stretch = 0.0f;            // Velocity: seconds of travel its length adds
    vec3             axis{0.0f, 1.0f, 0.0f};    // Axis: its length along this, in the emitter's space
    f32              pivot[2] = {0.0f, 0.0f};   // the quad's center from the particle, in widths and lengths (0.5 y: its base at it)
    bool             lit = false;               // lit by the view's ambient and suns, else unlit
    f32              soft = 0.0f;               // meters it fades over where it nears the opaque behind it (0: cut off hard)
    ParticleSort3    sort = ParticleSort3::Auto; // Each, Group, or Auto (Group if additive, else Each)
    u32              view_mask = 0xFFFFFFFFu;
    // Its parent (Effekseer's node tree): an emitter earlier in the effect each of whose particles
    // runs this one, its timing (delay, duration, rate, bursts) from that particle's birth, its
    // particles spawned where it is, in its space (the topmost emitter's world_space rules; this
    // one's own is not read). -1: the effect's own, from the effect's start.
    i32              parent = -1;
    bool             follow_parent = false;     // its particles move as their parent moves, else stay where they spawned
    bool             turn_with_parent = true;   // its particles start turned as their parent is (their offset and way out too)
    bool             die_with_parent = false;   // its particles go when their parent does
    bool             hidden = false;            // drawn not at all: it runs for its children
    vec3             turn_lo{0.0f, 0.0f, 0.0f}, turn_hi{0.0f, 0.0f, 0.0f}; // a particle's 3D turn at its spawn, radians about x, y, z (z first, then x, then y), each between them
    vec3             turn_speed{0.0f, 0.0f, 0.0f}; // radians a second about its x, y, z: its particles' turn in 3D (what children, Axis quads and ribbon widths take)
    // A ribbon: its particles drawn as strips, one through the particles of each of its parent's
    // particles (of the effect's own: one strip), oldest to newest; a particle's size its width.
    bool             ribbon = false;
    bool             ribbon_faces_camera = true; // its width across the view, else along each point's turned x axis
    f32              ribbon_taper[3] = {1.0f, 1.0f, 1.0f}; // its width times these at its newest point, its middle, its oldest
    // A ring (Effekseer's): each particle drawn as a strip of `ring_segments` straight pieces
    // around its local +z, in its xy plane, from ring_angles[0] to ring_angles[1] (radians from
    // its +y toward -x), its alpha rising over the first ring_fades[0] radians and falling over
    // the last ring_fades[1]. Across the strip the texture's u runs from its outer edge (0) to its
    // inner (1), its v around it (0 to 1). ring_shape over life, four components: the outer
    // edge's radius and height, then the inner's; radii in widths (its size; along y times its
    // aspect), heights in meters along its z. Drawn as a ribbon, whole (a Group).
    u32              ring_segments = 0;         // 0: not a ring
    f32              ring_angles[2] = {0.0f, 6.2831853f};
    f32              ring_fades[2] = {0.0f, 0.0f};
    ParticleCurve3   ring_shape;
};

struct Effect3Desc {
    const char*             name = "";
    Span<const Emitter3Desc> emitters;
};

// An effect made for a renderer: its emitters copied, a render3 material each (blended or added,
// two-sided, unlit or lit, its texture). With no renderer the materials are null and the rest is
// made, which is how the tests run.
struct ParticleEffect3 {
    Name                name;
    Array<Emitter3Desc> emitters;   // names cleared
    Array<Handle>       materials;  // one an emitter
    Array<Handle>       textures;   // what an .eok's build made, to destroy (an effect made from a description owns none)
};

bool particle3_effect_make(ParticleEffect3& out, Renderer* r, const Effect3Desc& desc, Allocator* alloc);
void particle3_effect_free(ParticleEffect3& e, Renderer* r);

// Reads a texture's cooked bytes (a .ktex) by its asset path; false when there are none. The
// bytes are the callee's, valid until the next call.
using Particle3ReadFn = bool (*)(void* user, const char* asset_path, const u8** data, usize* size);

// An effect from an .eok's bytes (korvid/mok/eok.h): its emitters as descriptions, each texture
// read through `read` once by path and made a renderer texture. False with `why` when the .eok is
// refused; a texture that will not read is left out (its emitter draws white squares), logged.
bool particle3_effect_from_eok(ParticleEffect3& out, Renderer* r, const u8* eok, usize size, Particle3ReadFn read, void* user,
                               Allocator* alloc, const char** why);

// A particle as the simulation keeps it.
struct Particle3State {
    vec3 position, velocity; // the world's, or the emitter's when it is not in world space
    f32  age = 0.0f, life = 1.0f;
    f32  size = 0.0f, rotation = 0.0f, spin = 0.0f;
    f32  color[4] = {};
    quat turn;               // its 3D turn in the emitter's space
    u32  serial = 0;         // its emitter's count when it spawned
    u32  source = ~0u;       // its parent particle's serial (~0u: the effect's own)
};

// What an emitter spawns from: the effect itself (an emitter's `own`), or a parent particle (a
// child emitter's `sources`, one a live parent, in its serial order). Its clock and spawn state.
struct ParticleSource3 {
    u32  parent = ~0u;       // the parent particle's serial
    f32  time = 0.0f;        // since it began (the effect, or the parent's birth)
    f32  owed = 0.0f;        // the rate's particles not yet spawned
    u32  cycle = 0, next_burst = 0;
    vec3 position, moved;    // the parent's place, and how far it moved this step
    quat turn;               // the parent's turn
    quat turned;             // how far it turned this step (applied before the old turn)
    bool alive = true;       // false: its parent is gone (it spawns this step, then goes)
};

struct EmitterRun3 {
    ParticleSource3        own;          // a top emitter's
    Array<ParticleSource3> sources;      // a child emitter's
    u32                    spawned = 0;  // the serial of the next particle
    Array<Particle3State>  particles;    // in spawn order
};

// One playing effect.
struct ParticleSim3 {
    const ParticleEffect3* effect = nullptr;
    u32                    seed = 0;
    Array<EmitterRun3>     emitters;
};

void particle3_sim_init(ParticleSim3& s, const ParticleEffect3* effect, u32 seed, Allocator* alloc);
void particle3_sim_free(ParticleSim3& s);
// `dt` seconds on, placed at `at` (the emitter's space in the world): live particles age, move
// and die (in spawn order, which is kept), then, while `emitting`, new ones spawn.
void particle3_sim_step(ParticleSim3& s, f32 dt, const affine3& at, bool emitting);
// Whether nothing is alive and nothing more will spawn (every emitter past its run, not looping).
bool particle3_sim_done(const ParticleSim3& s);
u32  particle3_sim_alive(const ParticleSim3& s);
// Its runs and particles for renderer3_particles, appended: a run an emitter with particles.
// `sort`: Auto for each emitter's own choice, Each or Group to force them all.
void particle3_sim_output(const ParticleSim3& s, const affine3& at, ParticleSort3 sort, Array<ParticleRun3>& runs, Array<Particle3>& particles);

// The sort an emitter's particles take: its own, Auto settled by its blend, unless `override`.
ParticleSort3 particle3_sort_of(const Emitter3Desc& e, ParticleSort3 override);

} // namespace kv
