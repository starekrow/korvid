// Korvid anim3: skeletal clips played on a model, and the poses the sim reads (3D slice 4,
// docs/PRDs/3D-Slice-4-PRD.md). A model's clips (model3: its tracks and keys) are sampled at
// a time, two of them blended while a fade runs, and its nodes composed into the model's
// space, all on the engine's math, so the same clips at the same times give the same bits
// everywhere.
//
//   Animator3  sim state beside a model: the clip playing and its time, and while a fade runs
//              the clip it fades from. The clips are the model's own, or another file's
//              (`clips`: a skeleton and clips with no mesh, say), whose tracks are bound to
//              the model's nodes by name: a clip made for one character plays on another
//              whose joints are named alike. anim3.advance moves the times each tick; a clip that
//              does not loop emits Anim3Finished once, at its end.
//   Pose3      the joints the game asked for (at most kPose3Slots), placed in the model's
//              space by anim3.pose each tick after the advance: what the sim reads (a hand,
//              a bone a hitbox hangs on). Hashed, as Animator3 is.
//   Socket3    a row placed at one of a Pose3's joints (by its slot), times an offset: its
//              Local3 written in PostSim before scene3's compose, so a row parented to the
//              model's root (model3_spawn's) is where the joint is: a sword in a hand.
//
//   KTable: ".hero", "Transform3, Animator3, Pose3, ..."; spawn with
//     Animator3 a = animator3_of(model_handle);  anim3_play(a, model3_clip_find(m, name_intern("walk")), 0.0f);
//     Pose3 p = pose3_of(m, {name_intern("hand_r")});
//   and, under the model's root row, ".sword": "Transform3, Local3, Parent, Socket3, Mesh3".
//
// The pose drawn (every skinned row, every frame, at the render's interpolation point) is
// the renderer's side, 3D slice 4's milestone 3; it uses the same functions below.
#pragma once
#include "korvid/core/handle.h"
#include "korvid/core/name.h"
#include "korvid/math/math3.h"

namespace kv {

struct Model3;

constexpr u32 kAnim3None = 0xFFFFFFFFu;
constexpr u32 kPose3Slots = 8;

// The player. Plain data; anim3_play and the advance write it.
struct Animator3 {
    Handle model;                 // model3_load's: the model posed
    Handle clips;                 // model3_load's: whose clips these are; null: the model's own
    u32    clip = kAnim3None;     // playing, a clip index of those clips
    f32    time = 0.0f;           // seconds into it
    f32    rate = 1.0f;           // 1: as authored
    u32    from = kAnim3None;     // fading from, while `fade_at` < `fade`
    f32    from_time = 0.0f, from_rate = 1.0f;
    f32    fade = 0.0f;           // the fade's length, seconds
    f32    fade_at = 0.0f;        // how far it has gone
    u8     loop = 1, from_loop = 1;
    u8     finished = 0;          // a clip that does not loop has reached its end (and said so)
    u8     pad = 0;
};

// The joints the sim reads, in the model's space: slot i is node `node[i]`.
struct Pose3 {
    u16    node[kPose3Slots] = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
    point3 position[kPose3Slots];
    quat   rotation[kPose3Slots];
    vec3   scale[kPose3Slots] = {vec3_one(), vec3_one(), vec3_one(), vec3_one(), vec3_one(), vec3_one(), vec3_one(), vec3_one()};
    u8     count = 0;
    u8     pad[3] = {0, 0, 0};

    Placement3 at(u32 slot) const { return placement3_at(position[slot], rotation[slot], scale[slot]); }
};

// A row at a joint: the entity with the Pose3 (`posed`), which of its slots, and an offset
// in the joint's space.
struct Socket3 {
    Handle posed;
    point3 offset_position;
    quat   offset_rotation;
    vec3   offset_scale = vec3_one();
    u8     slot = 0;
    u8     pad[3] = {0, 0, 0};
};

// Emitted by anim3.advance in Sim when a clip that does not loop reaches its end.
struct Anim3Finished { Handle entity; u32 clip; };

// ---- making and playing ---------------------------------------------------------------------

// An animator of `model`, playing its own clips or, with `clips`, another file's.
inline Animator3 animator3_of(Handle model, Handle clips = Handle{}) { Animator3 a; a.model = model; a.clips = clips; return a; }

// Plays `clip` from its start: at once (fade 0), or fading over `fade` seconds from what was
// playing, at the time it had reached. A clip index none stops it (the rest pose).
void anim3_play(Animator3& a, u32 clip, f32 fade, bool loop = true, f32 rate = 1.0f);

// A Pose3 asking for these nodes by name (at most kPose3Slots); a name the model has not is
// left as none, and its slot keeps the identity.
Pose3 pose3_of(const Model3& m, Span<const Name> nodes);

inline Socket3 socket3_of(Handle posed, u32 slot, const Placement3& offset = Placement3{}) {
    Socket3 s;
    s.posed = posed; s.slot = (u8)slot;
    s.offset_position = offset.position; s.offset_rotation = offset.rotation; s.offset_scale = offset.scale;
    return s;
}

// ---- sampling (no engine: the sim's systems and the render's both use these) ----------------

// Every node's local placement at rest, into `locals` (m.nodes.len of them).
void anim3_rest(const Model3& m, Placement3* locals);
// A clip at `time` (clamped to its length) over `locals`: the nodes it moves get its keys,
// step or linear (rotation by nlerp, the cook having put each key in the hemisphere of the
// one before); the rest keep what they had.
void anim3_sample(const Model3& m, u32 clip, f32 time, Placement3* locals);

// Another file's clips on `m`: `bind` (anim3_bind's) gives each of `clips`' tracks a node of
// `m`, or none (a joint `m` has not, which is skipped).
void anim3_bind(const Model3& m, const Model3& clips, u32* bind); // clips.tracks.len entries
// How many of `clips`' tracks found a node of `m`, of how many: to say when a library and a
// model do not meet.
u32  anim3_bound_count(const u32* bind, u32 tracks);
void anim3_sample_bound(const Model3& m, const Model3& clips, const u32* bind, u32 clip, f32 time, Placement3* locals);
// `a` toward `b` by `w` (0 is a, 1 is b), node by node: translation and scale linearly,
// rotation by nlerp the short way.
void anim3_blend(const Placement3* a, const Placement3* b, f32 w, u32 n, Placement3* out);
// The animator's pose in locals: rest, its clip, and the clip it fades from blended in.
// `scratch` is another m.nodes.len placements, used while a fade runs. `clips` and `bind`:
// another file's clips and their binding, or null for the model's own.
void anim3_locals(const Model3& m, const Animator3& a, Placement3* locals, Placement3* scratch, const Model3* clips = nullptr, const u32* bind = nullptr);
// A node's placement in the model's space: its chain of locals composed from its root.
Placement3 anim3_model_space(const Model3& m, const Placement3* locals, u32 node);
// Every node's, into `out` (m.nodes.len), each composed once from its parent's: the same bits
// as anim3_model_space node by node, for the work of one composition a node.
void anim3_model_spaces(const Model3& m, const Placement3* locals, Placement3* out);

// A skinned node's palette for the renderer (renderer3_palette_set): for each joint of its
// skin, the joint's placement in the model (from `locals`) times its inverse bind. A skinned
// primitive is drawn at the model's root, not at its node (glTF's rule: the node's own
// placement does not move a skinned mesh), so these are in the model's space. `out` holds
// the skin's joint count. Returns: the joint count, 0 when the node has no skin.
u32 anim3_palette(const Model3& m, const Placement3* locals, u32 node, affine3* out);

// A time moved by `dt` in a clip of `duration`: wrapped when it loops, else held at the end.
// `ended` is set when it reached the end this step.
f32 anim3_advance_time(f32 time, f32 dt, f32 duration, bool loop, bool* ended);

} // namespace kv
