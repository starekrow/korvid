# audio3

Sounds at a place: a listener, and sounds at a point or on an entity, each one's distance
from the listener turned into its voice's volume and its direction into the voice's pan.
It adds nothing to the mixer: a sound here is one of [audio](../audio/README.md)'s voices,
set once a tick ([3D slice 3](../../docs/PRDs/3D-Slice-3-PRD.md)). No Doppler, no
occlusion, no reverb.

## How it works

**The listener** is a resource, `audio3.listener` (`Listener3`): a position, a rotation,
and optionally an entity to take the position from each tick. The two are apart on
purpose: in a game seen from above the sounds are heard from where the player stands,
turned as the camera looks.

**A sound** is a row in audio3's table: the asset, a place (or an entity and an offset from
it), `min`, `max` and `rolloff`, and the voice audio gave it. `audio3_play` is a request,
applied at the next phase boundary in unit order, as audio's own are; the voice starts
there, already at the volume and pan of where the sound is.

**Each tick** `audio3.update` (Sim, after everything that writes a `Transform3`) takes each
sound to where it is now, works out its volume and pan from the listener, and hands audio
a set for the voices whose numbers changed. `audio.extract` (PostSim) sends them to the
mixer with the tick's other commands. A sound whose voice has finished, or was taken by a
louder one when audio ran out of voices, leaves the table.

**The volume** is 1 within `min` of the listener, falls as the inverse of the distance from
there, `g(d) = min / (min + rolloff * (d - min))`, and is shifted and scaled so that it is
exactly 0 at `max`: `(g(d) - g(max)) / (1 - g(max))`. **The pan** is the unit direction to
the sound along the listener's right, eased toward the middle inside `min`, so a sound
that passes through the listener does not jump from ear to ear. `audio3_gain` and
`audio3_pan` are the arithmetic on its own.

## Using it

**Declare the dependency** (`"audio3"`), set the listener once, and play. From
`examples/warren`, whose torches crackle from where they hang:

```cpp
// In the LevelBuild handler, which declares `.writes = "audio3.listener"` and
// `.appends = "audio3.sounds"`:
if (Listener3* ear = ctx.resource<Listener3>("audio3.listener")) { ear->follow = g.player; ear->rotation = cam->offset.rotation; }

Sound3Play crackle;
crackle.sound = g.crackle;                 // asset_load_sound, into the level's scope
crackle.at = torch_position;
crackle.min = 1.5f; crackle.max = 14.0f; crackle.loop = true;
g.torches[n] = audio3_play(ctx, crackle);  // keep the handle of a loop: audio3_stop ends it
```

**On an entity**, a sound follows it and stops when it dies:

```cpp
audio3_play(ctx, Sound3Play{.sound = g.hum, .entity = lift, .max = 20.0f, .loop = true});
```

**A one-shot** needs no handle: `audio3_play(ctx, Sound3Play{.sound = g.clank, .at = hit.point});`.

## Quick reference

Header `korvid/audio3/audio3.h`:

| name | kind | what |
|---|---|---|
| `Listener3` | resource record | `position`, `rotation` (its right is the rotation's +x), `follow` |
| `Sound3Play` | record | `sound`, `at`, `entity`, `volume`, `pitch`, `min` (1), `max` (25), `rolloff` (1), `loop`, `stop_with_entity`, `pause_with_sim`, `bus`, `priority` |
| `audio3_listener(e)` | function | the listener, from startup or a handler |
| `audio3_play(ctx, play)` | function | starts a sound; its handle |
| `audio3_stop(ctx, sound)` | function | stops it |
| `audio3_move(ctx, sound, at)` | function | its place, or its offset from its entity |
| `audio3_set(ctx, sound, volume, pitch)` | function | its volume at `min`, and its pitch |
| `audio3_play(e, play)`, `audio3_stop(e, sound)` | functions | the same from outside the schedule, at once |
| `audio3_gain(distance, min, max, rolloff)` | function | the volume's arithmetic |
| `audio3_pan(listener, at, min)` | function | the pan's |
| `audio3_stats(e)`, `audio3_heard(e, sound, volume, pan)` | functions | counts; what a sound's voice was last given |
| `k_audio3_max_sounds` | constant | the table's size (256) |

Header `korvid/audio3/module.h`: `audio3_module`.

What the module registers with the engine:

| name | kind | notes |
|---|---|---|
| `audio3.listener` | resource | a system that moves the listener declares the write |
| `audio3.sounds` | append resource | a caller of `audio3_play`, `_stop`, `_move` or `_set` declares `appends` |
| `audio3.update` | system, phase Sim | after every writer of a `Transform3`; appends `audio.commands` |
| `audio3.tick` | system, phase PostSim | after `audio.extract`, `Always`: the tick's starts forgotten |

## Behaviour worth knowing

- **Sounds are not sim state.** Nothing here is hashed, and with no audio device every
  voice finishes at once: the sim must not wait on a sound.
- **Loops of one asset start a tick apart.** audio makes one start of a sound asked for
  twice in a tick, which is right for a shot and wrong for four torches; so of the loops
  asked for together one starts and the rest wait their ticks, in the order asked.
- **Of one-shots of one asset in a tick, the loudest plays.** The others are dropped
  (`Audio3Stats::merged`), as audio would have made them one voice; the first one's handle
  is the voice's.
- **The handle is audio3's.** It is good for the calls here, not for `audio_set` or
  `audio_fade`.
- **A set a tick.** A voice's volume and pan change once a tick, without a ramp between,
  and only when they moved by more than a thousandth. Whether that is smooth enough for a
  fast source has not been judged by ear.
- **A stereo sound keeps its channels.** audio weights the left by the left gain and the
  right by the right: give positional sounds mono files.
- **Pan is left and right only.** A sound ahead and one behind are the same; one above is
  in the middle.
- **A sound asked on an entity already gone** is dropped, or with `stop_with_entity` false
  plays at its offset as a place.
- **Paused, nothing moves.** `audio3.update` does not run in a paused tick, and voices
  with `pause_with_sim` hold.
- **The table holds 256,** and audio 64 voices: past that audio's priorities decide, and a
  sound whose voice was taken leaves the table.

## Not in this module

Doppler, occlusion by walls, reverb, HRTF, ramps between a tick's sets: not built, and not
planned in this slice. Sounds placed in a level file: not built; a game places them at the
level's entities, as warren does at its lights. The voices, the buses and music:
[audio](../audio/README.md).

## Seen in

- [warren](../../examples/warren/README.md): the torches' crackle, heard from the player.

## See also

- [audio](../audio/README.md): the voices under it, and sounds as assets.
- [camera3](../camera3/README.md): whose rotation the listener usually takes.
