# particle3

Particles: smoke, sparks, flames, dust. An effect is one or more emitters; each spawns
particles at a rate and in bursts, moves them under gravity and drag, scales their size and
color over their lives, and draws them as quads of its texture in render3's blended list, sorted
far to near with glass and everything else that blends. Everything here is cosmetic: particles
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
hemisphere, a cone about +y, a box); for each particle, ranges of lifetime, speed, size, rotation,
spin and color; `gravity` and `drag`; world space or the emitter's own (whether live particles
follow it); curves of up to eight keys for size and color over a particle's life; and a look: a
texture and its flipbook cells (played by a rate or over the life), alpha or additive, facing the
camera or stretched along the velocity, lit (by the view's ambient and suns) or not.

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
| `Emitter3Desc` | record | timing (`duration`, `delay`, `loop`, `rate`, `bursts`), the shape, the ranges a particle spawns with, `gravity`, `drag`, `world_space`, the curves over life, the look (`texture`, `cols`, `rows`, `frames`, `fps`, `additive`, `facing`, `stretch`, `lit`), `sort`, `view_mask` |
| `Effect3Desc` | record | `name`, `emitters` |
| `EmitterShape3` | enum | `Point`, `Sphere`, `Hemisphere`, `Cone`, `Box` |
| `ParticleRange3`, `ParticleCurve3` | records | a value spawned between `lo` and `hi`; up to eight keys over a life |
| `ParticleEffect3`, `particle3_effect_make(out, renderer, desc, alloc)`, `particle3_effect_free(effect, renderer)` | record, functions | an effect made for a renderer: its emitters and a material each |
| `Particle3State`, `EmitterRun3`, `ParticleSim3` | records | a particle as the simulation keeps it; an emitter's run; one playing effect |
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
| `particle3_play(engine, effect, at, seed)` | function | a one-shot |
| `particle3_sort_override(engine, sort)`, `particle3_sort_override_of(engine)` | functions | every emitter's sort forced, or each its own (`Auto`) |
| `particle3_enable(engine, on)` | function | off: nothing steps or draws |
| `particle3_alive(engine)` | function | particles drawn the last frame |

The types the renderer takes are render's (`korvid/render/types3.h`): `Particle3`,
`ParticleRun3`, `ParticleFacing3` (`Camera`, `Velocity`), `ParticleSort3` (`Auto`, `Each`, `Group`).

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
- **Lit particles take the view's ambient and suns**, not point lights; soft particles (`soft`)
  are not drawn yet. Both are 3D slice 5's milestone 4's end.
- **The CPU renderer draws particles**, a sample at a time over the opaque, and pays for them: a
  screenful of overlapping smoke is most of its frame.
- **D3D12 and Metal** draw no particles until 3D slice 5's milestones 7 and 8.

## Not in this module

Effects made in Effekseer (goldberg's converter, milestone 4's second part). Particles that
collide with the world, ribbons, trails, mesh particles, GPU simulation.

## Seen in

`examples/gallery` (`particles3`), `examples/orbit` (`--particles N`).

## See also

`modules/render3/README.md` (blending, the blended list), `modules/billboard3/README.md` (sprites
that are rows), `docs/PRDs/3D-Slice-5-PRD.md`.
