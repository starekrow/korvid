# collision3: notes and numbers

Dec 3, 2026 · 3D slice 3, milestones 1 to 3 · defends
[principle 1](../principles.md#1-deterministic-behavior) (the same tick everywhere)

What was measured and found while `collision3`, `math`'s collision shapes and `lok`'s
static world were built. The module pages say how they work now
([collision3](../../modules/collision3/README.md), [lok](../../modules/lok/README.md),
[math](../../modules/math/README.md)); this page is the record.

## Numbers

Linux, a Ryzen 7 7840U, one core, the ship build, `kormake test --heavy collision3 ship`
(`modules/collision3/tests/heavy/main.cc`). The level is made in code: a floor 60 m square
in 2 m pieces, walls every 10 m with doorways, a hull pillar and a ramp to a ledge in the
rooms: 3,540 triangles and 36 hulls, 565 BVH nodes, 217 KB baked.

| what | number |
|---|---|
| 1 character | 0.006 ms a tick, 3 casts |
| 100 characters | 0.27 ms a tick (2.7 us each), 333 casts and 61 slides |
| 1,000 characters | 3.9 ms a tick (3.9 us each), 3,441 casts and 833 slides |
| rays against the static world | 976 a millisecond (up to 30 m, 94% hit) |
| capsule casts against the static world | 549 a millisecond (up to 2.8 m, 89% hit) |

A tick here is everything `collision3` runs: the resolve, the overlap pairs and the
intents' clear. The characters are capsules with `Character3`, each walking at 3 m/s on a
heading it changes every second, so most ticks are a step up, a slide and a step down
(three casts) and one in six or so meets a wall or another character.

Not measured yet, since they wait for levels and the navmesh (milestones 4 and 5): the
level file's size against its sources, the cook cold and warm, the level's load, a path
query and the bake, a save in Tiled to on screen.

## What was decided by them

- **The skin is 1 mm and the cap on slides four.** The corner and corridor tests hold a
  body where the first tick left it for a thousand more, to a tenth of a millimeter, and
  nothing in the levels of the tests wanted a fifth slide.
- **The broadphase for bodies is a hashed grid**, rebuilt a tick, a cell the largest
  body's size, as 2D has it. A thousand capsules is 3.9 ms with it, most of that the casts
  against the static world; a refitted BVH has nothing to win until bodies of very
  different sizes share a level.
- **Rays are not sorted near to far in the BVH's walk.** The walk is in the block's own
  order, which is what keeps a tie the same everywhere; a ray is about a microsecond. If
  picking or line of sight for a crowd wants more, an ordered walk with the same tie rule
  is the place.

## What was found

- **GJK's inside test on a flat tetrahedron.** The textbook test asks, face by face,
  whether the origin is on the fourth corner's side, each from a volume of its own. On a
  flat tetrahedron the four are rounding and can agree with anything: a capsule 0.36 m
  from a box came back as touching, once in a few thousand casts. The side is one volume's
  sign now, a flat tetrahedron is never inside, and every face is tried, not only those the
  origin is in front of. The stepped brute-force cast in `math`'s tests is what caught it.
- **A round foot on a step's lip.** Coming down on a step after a small move forward, the
  capsule's foot meets the lip's edge, not the tread, and the contact's normal is tilted
  by however far off the edge the foot is: at walking speed it never reads as ground, and
  the character stopped at the first riser. The controller asks the surface just past the
  edge instead. The same roundness lets a foot perch on the lip of a step a little too
  high and roll over it, so an edge higher than the step height above where the foot
  started is refused, and the level part of a step treats anything that would lift it as a
  wall.
- **Going up with a lift is not a jump.** A carrier's move added to its rider's intent
  made an intent that goes up, which is what leaves the ground. The carrier's move is a
  move of its own, before the rider's.
- **A lift's move is against the previous copy.** A solid moved outside the tick has its
  previous copy made after the move, and carries nothing: its game moves it in Sim.
- **Two polytopes that touch overlap**, where round shapes that touch do not: distance 0
  is distance 0, whether the boxes share a face or pass through each other.
- **The static block's depth is capped by its build**, since the walk's stack is fixed
  (area cuts for twenty levels, then halves). Every byte of a block flipped in turn is
  refused by the reader or walked clean under the address sanitizer.
