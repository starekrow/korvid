// Korvid particle3: the module (3D slice 5). It keeps effects made from descriptions, runs one
// simulation for each row with an Effect3 and for each one-shot, at the frame's rate, and hands
// the frame's particles to the renderer (renderer3_particles). Everything is cosmetic: the
// Effect3 column is never hashed, and a sim system that reads it fails engine_init.
//
//   particle3.step   phase Frame, main thread: reads *.Transform3, *.Effect3 of the ktables
//                    that have both; each row's effect stepped by the frame's time at its
//                    placement at the frame's alpha, the one-shots too; the frame's particles
//                    to the renderer
//
// A row whose Effect3 goes (or whose row does) stops emitting where it was, and its particles
// live out their lives. modules/particle3/README.md has the whole model.
#pragma once
#include "korvid/core/module.h"
#include "korvid/math/affine3.h"
#include "korvid/particle3/particle3.h"

namespace kv {

KV_MODULE_DECLARE(particle3_module);

// The component: a placed emitter (a torch's flame), at its row's Transform3. Cosmetic.
struct Effect3 {
    Handle effect;        // particle3_effect_create's; null or stale: nothing
    bool   playing = true; // false: no new particles; those alive live out their lives
    u32    seed = 0;       // its particles' randomness; rows with one seed look alike
};

// An effect made from a description (copied), for every row and one-shot to play: null with
// no room (256 effects). particle3_effect_destroy ends it: what plays it stops at once.
Handle particle3_effect_create(Engine& e, const Effect3Desc& desc);
void   particle3_effect_destroy(Engine& e, Handle effect);
// The effect, or null while a loaded one is not in yet, or for a stale handle.
const ParticleEffect3* particle3_effect(Engine& e, Handle effect);

// The effect at `path`, a cooked .eok (an asset path: "warren/fx/torch.eok", which goldberg's efk
// converter makes from an Effekseer .efkefc); the same path is the same handle. Built on the main
// thread once its bytes and its textures are in, and built again when any of them changes (a
// save in Effekseer): what plays it starts over. Rows and one-shots that name it before it is in
// wait for it. Null when the module is not up or there is no room.
Handle particle3_effect_load(Engine& e, const char* path);
// Whether a loaded effect is built (true for one made from a description), and whether it failed.
bool   particle3_effect_ready(Engine& e, Handle effect);
bool   particle3_effect_failed(Engine& e, Handle effect);

// A one-shot: `effect` played once at `at` (sparks where a bolt hit), with `seed`, until it is
// done. From any Frame system, or outside the schedule; the main thread only.
void particle3_play(Engine& e, Handle effect, const Placement3& at, u32 seed = 0);

// Every emitter's sort forced to Each or Group, or each its own again (Auto, the default): a
// game's "particle quality" setting, or a check of what grouping costs.
void          particle3_sort_override(Engine& e, ParticleSort3 sort);
ParticleSort3 particle3_sort_override_of(Engine& e);

// Off: nothing steps and nothing is drawn (a game's --no-fx); on again, the effects start over.
void particle3_enable(Engine& e, bool on);

// Particles alive now, and runs drawn the last frame: for tools and tests.
u32 particle3_alive(Engine& e);

} // namespace kv
