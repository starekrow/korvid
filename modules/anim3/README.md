# anim3

Skeletal clips played on a model, and the poses the sim reads (3D slice 4). A model's clips
(cooked into its `.mok` from glTF or Blender's actions) are sampled at a time, two of them
crossfaded, and its joints placed in the model's space on the engine's math, so the same
clips at the same times give the same bits on every platform, build and thread count. A row
can hang at a joint: a sword in a hand. No renderer: drawing a skin is the renderer's.

## How it works

**`Animator3`** is sim state beside a model: the model (`model3_load`'s handle), the clip
playing and its time, rate and loop, and while a fade runs the clip it fades from, with its
own time. The clips are the model's own, or another file's (`Animator3::clips`, a second
`model3_load` handle: a skeleton and clips with no mesh), whose tracks are bound to the
model's nodes by name (below). `anim3_play(a, clip, fade)` starts a clip from its start, at once or fading over
`fade` seconds from whatever played. `anim3.advance` (Sim) moves every animator's times by
the tick; a looping clip wraps, one that does not holds its last key and emits
`Anim3Finished` once. A fade ends when its time is up, and the clip faded from is dropped.

**Sampling** (`anim3_locals`): every node starts at its rest placement; the clip's tracks set
the nodes they move, step or linear between the keys around the time (rotation by nlerp:
the cook has put each key in the hemisphere of the one before); while a fade runs, the clip
faded from is sampled the same way and the two blended node by node, translation and scale
linearly and rotation by nlerp the short way. A node's placement in the model's space
(`anim3_model_space`) is its chain of locals composed from its root, as `scene3` composes.

**Bound by name.** A clip file's tracks name their nodes; `anim3_bind` finds each in the
model, by name, and a track whose joint the model has not is skipped. The module binds a
pair (model, clip file) once, the first time an animator plays one on the other, and again
when either is built again from a changed file; it says how many tracks found their node,
and warns when none did. So a walk made for one character plays on another whose joints
are named alike (Mixamo's `mixamorig:` names, say), whatever order its skeleton lists them
in. Nothing is retargeted: the clip's translations are the clip's, so a skeleton of other
proportions is moved to the clip's lengths where the clip moves a joint's position.

**`Pose3`** holds the joints the game asked for, at most eight, by node (`pose3_of(model,
names)`): `anim3.pose` (Sim, after the advance) places each in the model's space every tick.
It is what the sim reads, hashed and saved as `Animator3` is. Only the joints asked for are
kept: a whole skeleton of 240 placements a row, hashed every tick, would cost far more than
the hand and a bone or two a game reads.

**The pose drawn.** `anim3.draw` (Frame) samples every animator's clips at the frame's point
between ticks (its times moved back by the part of the tick the frame has not reached) and
hands render3 each skinned node's joint matrices (`anim3_palette`: the joint's placement in
the model times its inverse bind, in the model's space: a skinned primitive is drawn at the
model's root, glTF's rule), keyed by the animator's entity.
`model3_spawn` names the model's root row as the owner of its skinned rows (`Skin3`), so the
`Animator3` goes on the root row. It is not sim state and nothing reads it but the renderer.

**`Socket3`** on a row makes its `Local3` one of a `Pose3`'s joints (by slot) times an
offset, in `anim3.socket` (PostSim, before `scene3`'s compose). Parented to the model's root
row (the one `model3_spawn` made, or the entity that carries the `Animator3`), the row is
where the joint is, and is drawn there, interpolated as any `Transform3`.

## Using it

```cpp
// The ktables: the character, and a sword under it.
{.name = ".hero",  .components = "Transform3, Animator3, Pose3, ..."},
{.name = ".sword", .components = "Transform3, Local3, Parent, Socket3, Mesh3"},

// Once the model is in (model3_asset(e, h)->state == Model3State::Ready):
const Model3& m = model3_asset(e, h)->model;
Animator3 a = animator3_of(h);
anim3_play(a, model3_clip_find(m, name_intern("idle")), 0.0f);
const Name hand[] = {name_intern("mixamorig:RightHand")};
Handle hero = heroes.spawn(transform3_at(at), a, pose3_of(m, hand));
Parent on; on.parent = hero;
swords.spawn(Transform3{}, Local3{}, on, socket3_of(hero, 0, grip), mesh3_of(blade, steel));

// In Sim, from a system that writes the hero's Animator3: a walk faded in over 0.2 s.
anim3_play(*heroes.get<Animator3>(hero), walk, 0.2f);
```

## Quick reference

Header `korvid/anim3/anim3.h` (and `korvid/anim3/module.h` for the module record):

| name | kind | what |
|---|---|---|
| `Animator3` | component | `model`, `clip`, `time`, `rate`, `loop`; `from`, `from_time`, `from_rate`, `from_loop`; `fade`, `fade_at`; `finished` |
| `Pose3` | component | `node[8]`, `position[8]`, `rotation[8]`, `scale[8]`, `count`; `at(slot)` |
| `Socket3` | component | `posed`, `slot`, `offset_position`, `offset_rotation`, `offset_scale` |
| `Anim3Finished` | event | `entity`, `clip`: a clip that does not loop reached its end |
| `animator3_of(model, clips)`, `anim3_play` | functions | make an animator (its own clips, or another file's); play a clip, fading or not |
| `pose3_of`, `socket3_of` | functions | a Pose3 of nodes by name; a Socket3 at a slot with an offset |
| `anim3_rest`, `anim3_sample`, `anim3_blend`, `anim3_locals`, `anim3_model_space`, `anim3_advance_time` | functions | the sampling, with no engine |
| `anim3_bind`, `anim3_bound_count`, `anim3_sample_bound` | functions | another file's clips bound to a model's nodes by name, and sampled by that binding |
| `kAnim3None`, `kPose3Slots` | constants | no clip; eight joints a Pose3 |
| `anim3_palette` | function | a skinned node's joint matrices, for render3 |
| `anim3.advance`, `anim3.pose` (Sim), `anim3.socket` (PostSim), `anim3.draw` (Frame) | systems | the times; the poses; the sockets; the poses drawn |

## Behaviour worth knowing

- **The times are sim state.** A clip's time advances on the tick, so a replay plays it the
  same; what is drawn between ticks is the renderer's business.
- **A clip with no track for a node leaves it at rest**, not where the last clip had it:
  sampling starts from rest every time.
- **A fade blends from where the old clip had reached**, which keeps moving while it fades.
- **nlerp, not slerp.** Between keys a frame apart the difference is far below what shows;
  a clip with keys far apart turns a little faster in the middle of each span than slerp
  would.
- **Composition is `scene3`'s**: under a non-uniform scale the child keeps its parent's
  scale along its own axes, as `placement3_compose` does.
- **A pose costs about 2.4 µs** for a 65-joint skeleton mid-fade (two clips of 130 tracks
  of 30 keys each, a hand placed), on the slice's laptop; **a pose drawn** (every joint,
  and the palette) 8 to 11 µs, on the main thread.
- **A socket is drawn along the chord between ticks**, the skin at the frame's own time: in
  a fast swing the socketed row strays from the drawn joint by a few centimeters for a
  frame or two.

## Not in this module

Skinning itself (render3 and the backends); retargeting between skeletons of other proportions; clips on a joint mask, additive clips,
cubic interpolation, more than two clips at once, events inside clips, state machines.

## Seen in

`anim3`'s tests (`modules/anim3/tests`).

## See also

[model3](../model3/README.md) (the clips' records), [mok](../mok/README.md) (the file),
`docs/PRDs/3D-Slice-4-PRD.md`, [the slice's notes and numbers](../../docs/design/anim3-notes.md).
