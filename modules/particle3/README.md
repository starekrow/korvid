# particle3

Particles: smoke, sparks, flames, dust. An effect is one or more emitters; each spawns
particles at a rate and in bursts, moves them under gravity and drag, scales their size and
color over their lives, and draws them as quads, ribbons or rings of its texture in render3's
blended list, sorted far to near with glass and everything else that blends. Effects are made in
code or in Effekseer, whose files goldberg's `efk` converter cooks to `.eok`s this module loads. Everything here is cosmetic: particles
are stepped at the frame's rate, never hashed, never read by the sim. A particle that hurts
someone is a game entity.

## How it works

**Two halves.** `particle3.h` is a library with no engine: an effect made from a description
(`particle3_effect_make`), a simulation of one playing effect (`ParticleSim3`: init, step, output,
free). The gallery and the tests drive it directly. `module.h` is the engine's side: effects by
handle, an `Effect3` component for placed emitters, one-shots, and one system that steps them all
and hands the frame's particles to the renderer.

**An emitter** (`Emitter3Desc`) has a run of `duration` seconds after a `delay`, looping or not;
a `rate` a second and up to four bursts a run; a shape it spawns from (a point, a sphere, a
hemisphere, a cone about +y, a box, a circle about an axis, at random angles or in steps); for
each particle, ranges of lifetime, speed, size, rotation, spin, color, a velocity added to the
shape's way out, and a 3D turn and its speed; `gravity` and `drag`; world space or the emitter's
own (whether live particles follow it); curves of up to eight keys for size, length and color over
a particle's life; and a look: a texture and its flipbook cells (played by a rate or over the
life), alpha or additive, an aspect and a pivot, a facing (`Camera`; `Velocity`, stretched along
it; `Axis`, along an axis turned by the particle's 3D turn and toward the camera about it;
`Fixed`, its quad turned in 3D), lit (by the view's ambient, its suns and the four point lights
that light its bounds most) or not.

**Children** (Effekseer's node tree): an emitter may name an earlier one as its `parent`; then
each of the parent's particles runs it, its timing from that particle's birth, its particles
spawned where the parent is and turned as it is. `follow_parent` moves them as their parent
moves (and turns), `die_with_parent` ends them with it, and a `hidden` parent draws nothing and
runs only for its children.

**Ribbons** (`ribbon`): an emitter's particles drawn as strips instead of quads, one through the
particles of each of its parent's particles, oldest to newest, a particle's size its width there,
across the view or along each point's turned x, tapered at its newest, middle and oldest points
(Effekseer's ribbons and tracks). **Rings** (`ring_segments`): each particle drawn as a closed
strip of that many straight pieces around its local z, from its outer edge to its inner (each a
radius and a height over life, so a ring may be a cone, a cylinder or a polygon), over an arc,
faded in and out at its ends. Both are drawn whole, as a `Group`; their textures' u runs across
the strip and v along it.

**`.eok` effects** (korvid/mok's `eok.h`): `particle3_effect_from_eok` makes an effect from a
cooked file, its textures read by path; the module's `particle3_effect_load` keeps one by asset
path and builds it again when the file or a texture changes.

**The simulation** steps by the frame's time: live particles age, move and die, in spawn order,
which is kept; then the rate's share of the step spawns, and the bursts whose times it passed.
Randomness is a counter-based hash of the effect's seed, the emitter and the particle's serial,
never a shared generator: the same seed and the same steps make the same particles, on any
thread. The output is a `ParticleRun3` an emitter with particles and a `Particle3` a particle,
appended to the frame's lists.

**The module.** `particle3.step` runs in the Frame cycle on the main thread. Each row with a
`Transform3` and an `Effect3` has a simulation, stepped at its placement at the frame's alpha (as
the renderer draws it), emitting while `playing`. A row that goes, or whose `Effect3` goes or
names another effect, stops emitting where it was and its particles live out their lives. A
one-shot (`particle3_play`) plays until its effect is done. Then the frame's runs and particles
go to `renderer3_particles`, replacing the last frame's.

**Sorting: one by one or as a group.** Each emitter says how its particles join the blended
list (`Emitter3Desc::sort`): `Each`, every particle an item with its own distance, so smoke sorts
against a glass pane a puff at a time; `Group`, the emitter's particles one item at the center of
their bounds, drawn in spawn order, so the sort sees one item however many sparks there are;
`Auto` (the default), `Group` for additive emitters (whose order among themselves does not
show) and `Each` for the rest. `particle3_sort_override` forces every emitter to `Each` or
`Group`: a game's "particle quality" setting, or a check of what grouping costs.

**Drawing** is render3's (its README, "Blending"): each particle item, or each group, is a slot of
the view's blended list after the blended instances, keyed, sorted and drawn by the same passes;
the blended pipeline's vertex stage makes the quads. Each emitter has a render3 material of its
own, made with the effect (`ParticleEffect3::materials`): blended or added, two-sided, its texture.

## Using it

```cpp
// An effect, made once.
Emitter3Desc smoke;
smoke.rate = 12.0f;
smoke.shape = EmitterShape3::Cone;
smoke.angle = 0.25f;
smoke.lifetime = ParticleRange3{1.5f, 2.0f};
smoke.speed = ParticleRange3{0.8f, 1.2f};
smoke.size = ParticleRange3{0.4f, 0.6f};
smoke.texture = puff_texture;
Effect3Desc d;
d.name = "torch.smoke";
d.emitters = Span<const Emitter3Desc>(&smoke, 1);
Handle fx = particle3_effect_create(engine, d);

// Placed: a torch's row, with a Transform3, gets an Effect3.
torches->spawn(transform3_at(point3{2, 1.8f, -3}), Effect3{fx});

// A one-shot: sparks where a bolt hit.
particle3_play(engine, sparks_fx, placement3_at(hit_point), hit_seed);
```

Add `"particle3"` to the module's `deps`.

## Quick reference

Header `korvid/particle3/particle3.h`:

| name | kind | what |
|---|---|---|
| `Emitter3Desc` | record | timing (`duration`, `delay`, `loop`, `rate`, `bursts`), the shape, the ranges a particle spawns with (`velocity_lo`/`hi`, `turn_lo`/`hi`, `turn_speed`), `gravity`, `drag`, `world_space`, the curves over life (`size`, `length`, `color`), the look (`texture`, `cols`, `rows`, `frames`, `fps`, `additive`, `facing`, `stretch`, `axis`, `aspect`, `pivot`, `lit`), `sort`, `view_mask`; its parent (`parent`, `follow_parent`, `turn_with_parent`, `die_with_parent`, `hidden`); a ribbon (`ribbon`, `ribbon_faces_camera`, `ribbon_taper`); a ring (`ring_segments`, `ring_angles`, `ring_fades`, `ring_shape`) |
| `Effect3Desc` | record | `name`, `emitters` |
| `EmitterShape3` | enum | `Point`, `Sphere`, `Hemisphere`, `Cone`, `Box`, `Circle` |
| `ParticleRange3`, `ParticleCurve3` | records | a value spawned between `lo` and `hi`; up to eight keys over a life |
| `ParticleEffect3`, `particle3_effect_make(out, renderer, desc, alloc)`, `particle3_effect_free(effect, renderer)` | record, functions | an effect made for a renderer: its emitters and a material each |
| `particle3_effect_from_eok(out, renderer, bytes, size, read, user, alloc, &why)`, `Particle3ReadFn` | function, callback | an effect from an `.eok`'s bytes, its textures read through `read` by asset path |
| `Particle3State`, `ParticleSource3`, `EmitterRun3`, `ParticleSim3` | records | a particle as the simulation keeps it; what an emitter spawns from (the effect, or a parent particle: its clock, place and turn); an emitter's run; one playing effect |
| `particle3_sim_init(sim, effect, seed, alloc)`, `particle3_sim_free(sim)` | functions | a simulation begun and ended |
| `particle3_sim_step(sim, dt, at, emitting)` | function | `dt` seconds on, placed at `at` |
| `particle3_sim_done(sim)`, `particle3_sim_alive(sim)` | functions | whether it is over; its particles alive |
| `particle3_sim_output(sim, at, sort, runs, particles)` | function | its runs and particles for the renderer, appended |
| `particle3_sort_of(emitter, override)` | function | the sort an emitter's particles take |

Header `korvid/particle3/module.h`:

| name | kind | what |
|---|---|---|
| `particle3_module` | record | the module |
| `Effect3` | component | `effect`, `playing`, `seed`: a placed emitter; cosmetic |
| `particle3_effect_create(engine, desc)`, `particle3_effect_destroy(engine, effect)`, `particle3_effect(engine, effect)` | functions | effects by handle (256 at most) |
| `particle3_effect_load(engine, path)`, `particle3_effect_ready(engine, effect)`, `particle3_effect_failed(engine, effect)` | functions | an `.eok` by asset path, built when its bytes and textures are in and again when they change |
| `particle3_play(engine, effect, at, seed)` | function | a one-shot |
| `particle3_sort_override(engine, sort)`, `particle3_sort_override_of(engine)` | functions | every emitter's sort forced, or each its own (`Auto`) |
| `particle3_enable(engine, on)` | function | off: nothing steps or draws |
| `particle3_alive(engine)` | function | particles drawn the last frame |

The types the renderer takes are render's (`korvid/render/types3.h`): `Particle3`,
`ParticleRun3`, `ParticleFacing3` (`Camera`, `Velocity`, `Axis`, `Fixed`), `ParticleSort3` (`Auto`,
`Each`, `Group`), and `particle3_fixed_basis`, `particle3_fixed_across`, `particle3_fixed_angle`
(how a `Fixed` particle's turn is packed into its velocity and rotation).

What the module registers with the engine: component `Effect3` (cosmetic); system
`particle3.step` (Frame, main thread; reads `*[Effect3].Transform3`, `*[Effect3].Effect3`).

## Behaviour worth knowing

- **Cosmetic, and at the frame's rate.** A sim system that reads `Effect3` fails `engine_init`.
  Particles step by the frame's time, so a different frame rate makes different particles; the
  same frame times make the same ones.
- **An alpha group sorts as one**: a `Group` of alpha particles goes in front of or behind a
  glass pane all at once (the gallery's `particles3`, at its right). Additive ones do not show it.
- **At most 65,536 blended items a view** (render3's `kR3MaxBlended`), the blended instances
  first: an `Each` emitter past it draws as many of its particles as fit, a `Group` takes one;
  and 262,144 particles a frame (`kR3MaxParticles`). What is left out is logged, once a second.
- **The simulation is on the main thread**, an emitter after another: 10,000 particles take
  about 0.7 ms a frame, 100,000 about 11 ms (`docs/design/render3-notes.md`, "Particles").
- **Lit particles take the view's ambient, its suns and four point lights a run**: those that
  light the run's bounds most, chosen each frame for each view as an instance's are, so a whole
  emitter's particles share them (smoke near a torch is lit by the torch; a long trail far from
  its emitter's bounds' center takes the center's). **Soft particles** (`soft`, meters) fade out where they near the opaque behind
  them; a frame with one reads the opaque's depth, which splits the world pass in two on Vulkan
  (about 0.1 ms, render3's "The depth read").
- **An Effekseer effect looks softer here.** Effekseer blends colors as they are encoded, render3
  in linear light: overlapping glows stay colored where Effekseer's reach white, and soft edges
  read broader. Tune effects for the engine in Effekseer with viewer3 playing the saved file
  beside it.
- **A ribbon's points go out sorted by their parent**, a strip a parent; a ring is a strip of its
  own, `ring_segments + 1` of the frame's particles.
- **The CPU renderer draws particles**, a sample at a time over the opaque, and pays for them: a
  screenful of overlapping smoke is most of its frame.
- **D3D12 and Metal** draw no particles until 3D slice 5's milestones 7 and 8.

## Not in this module

Cooking Effekseer's files (goldberg's `efk` converter; the format is mok's `eok.h`). Particles
that collide with the world, mesh particles, force fields, GPU simulation.

## Seen in

`examples/gallery` (`particles3`), `examples/orbit` (`--particles N`), `tools/viewer3` (an
`.efkefc` or `.eok`, played live), `examples/warren` (torches, the firebolt and its sparks, cooked
from `.efkefc`s; `--no-fx`, `--particle-sort`).

## See also

`modules/render3/README.md` (blending, the blended list), `modules/billboard3/README.md` (sprites
that are rows), `docs/PRDs/3D-Slice-5-PRD.md`.
