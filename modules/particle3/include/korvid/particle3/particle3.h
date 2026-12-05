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
// hemisphere above its xz plane, a cone about +y (`angle` its half angle), or a box.
enum class EmitterShape3 : u8 { Point, Sphere, Hemisphere, Cone, Box };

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
    f32              radius = 0.0f;            // Sphere, Hemisphere, Cone: meters
    f32              angle = 0.5f;             // Cone: its half angle, radians
    vec3             box{1.0f, 1.0f, 1.0f};    // Box: its size
    bool             surface = false;          // Sphere, Hemisphere: on the surface, not inside
    // A particle at its spawn.
    ParticleRange3   lifetime{1.0f, 1.0f};     // seconds
    ParticleRange3   speed{1.0f, 1.0f};        // m/s, along the shape's way out (+y for a Box)
    ParticleRange3   size{0.2f, 0.2f};         // meters across
    ParticleRange3   rotation{0.0f, 0.0f};     // radians
    ParticleRange3   spin{0.0f, 0.0f};         // radians a second
    kv::color        color_lo{1.0f, 1.0f, 1.0f, 1.0f}, color_hi{1.0f, 1.0f, 1.0f, 1.0f}; // linear, a mix between them
    // Its motion.
    vec3             gravity{0.0f, 0.0f, 0.0f}; // m/s^2
    f32              drag = 0.0f;               // the speed's fraction lost a second
    bool             world_space = true;        // false: its particles move with the emitter
    // Over its life.
    ParticleCurve3   size_over_life;            // one component: times its size
    ParticleCurve3   color_over_life;           // four: times its color
    // Its look.
    Handle           texture;                   // the renderer's (sRGB); null: a white square
    bool             nearest = false;           // its texture sampled nearest
    u8               cols = 1, rows = 1;        // the texture's flipbook cells, row by row
    u32              frames = 1;                // cells it plays
    f32              fps = 0.0f;                // cells a second; 0: the cells over its life
    bool             additive = false;          // added to what is behind, else blended over it
    ParticleFacing3  facing = ParticleFacing3::Camera;
    f32              stretch = 0.0f;            // Velocity: seconds of travel its length adds
    bool             lit = false;               // lit by the view's ambient and suns, else unlit
    f32              soft = 0.0f;               // meters it fades over against the opaque (not drawn yet: milestone 4's end)
    ParticleSort3    sort = ParticleSort3::Auto; // Each, Group, or Auto (Group if additive, else Each)
    u32              view_mask = 0xFFFFFFFFu;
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
};

bool particle3_effect_make(ParticleEffect3& out, Renderer* r, const Effect3Desc& desc, Allocator* alloc);
void particle3_effect_free(ParticleEffect3& e, Renderer* r);

// A particle as the simulation keeps it.
struct Particle3State {
    vec3 position, velocity; // the world's, or the emitter's when it is not in world space
    f32  age = 0.0f, life = 1.0f;
    f32  size = 0.0f, rotation = 0.0f, spin = 0.0f;
    f32  color[4] = {};
};

struct EmitterRun3 {
    f32                   time = 0.0f;  // since the effect began
    f32                   owed = 0.0f;  // the rate's particles not yet spawned
    u32                   cycle = 0, next_burst = 0;
    u32                   spawned = 0;  // the serial of the next particle
    Array<Particle3State> particles;    // in spawn order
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
