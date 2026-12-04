// Korvid collision3: the Collider3 component, bodies that move by intent, the character
// controller, and the overlap events.
//
// Give a ktable a Collider3 next to its Transform3 and it takes part. What it does depends
// on its body:
//
//   Sensor     (the default) reports overlaps as events and blocks nothing:
//                Overlap3Begin{a, b}  the pair started overlapping this tick
//                Overlap3End{a, b}    the pair stopped overlapping this tick
//   Solid      blocks kinematic bodies; never moves on its own (its game may move it by
//              writing its Transform3); is pushed one deep by a body with Collider3Pusher
//              when it has Collider3Pushable
//   Kinematic  moves by its intent (Move3), blocked by solids, other kinematic bodies and
//              the static world, and blocks other kinematic bodies. A sphere or a capsule:
//              only round bodies move
//
// A body that may move (kinematic, or a pushable solid) needs Move3 in its ktable; a ktable
// that reads where it went adds MoveResult3. The game writes Move3::delta in Sim; the
// system "collision3.resolve" (Sim, after every writer of Move3) moves every intent in a
// fixed order, carriers first, then ktables by name and then slots, each one swept against
// everything as it stands at that moment and slid along what it meets. Then it writes
// Transform3 (and Local3 by the same delta for a child ktable) and MoveResult3, before any
// system that reads them: intent, resolve, react, in one tick. "collision3.clear" (PostSim)
// zeroes the intents, so an intent lasts one tick.
//
// A ktable with Character3 beside a kinematic capsule is a character: it climbs steps up
// to `step_height`, treats slopes past `slope_limit` as walls, follows the ground down
// within `snap`, and is told what it stands on. The game owns its velocity: it writes the
// intent, gravity included, and reads `grounded` to stop falling.
//
// modules/collision3/README.md has the whole model.
//
// Layers and masks decide who meets whom, as in 2D: each collider is on a set of layers
// (bits in `layer`) and accepts a set of layers (bits in `mask`); two meet only when each
// is on a layer the other accepts: (a.layer & b.mask) && (b.layer & a.mask).
//
// Shapes, in meters, around the transform's position:
//
//   Sphere   `radius` around position + `offset`
//   Capsule  `radius` around a segment through position + `offset`, `half_height` each way
//            along `axis` (1, the world's y, by default: upright)
//   Box      `half` sizes, turned by the transform's rotation, as is its `offset`
//
// Rotation turns a box and nothing else: a sphere has no use for it, and a capsule stays
// along its world axis however its entity faces, which is what a character wants. Scale is
// ignored by every shape.
//
// Overlap pairs are canonical, the handle with the lower bits first. Two round shapes that
// touch do not overlap; a box against a box does when they touch (convex3_overlaps). An
// Overlap3End for an entity destroyed meanwhile is dropped by the bus.
#pragma once
#include "korvid/core/handle.h"
#include "korvid/math/collide3.h"
#include "korvid/scene3/transform3.h"

namespace kv {

enum class Collider3Shape : u8 {
    Sphere,  // `radius`
    Capsule, // `radius`, `half_height`, `axis`
    Box,     // `half`, turned by the transform's rotation
};

enum class Body3 : u8 { Sensor, Solid, Kinematic };

enum Collider3Flags : u8 {
    Collider3Pushable = 1, // a round Solid that a pusher moves out of its way (it needs Move3 in its ktable)
    Collider3Pusher   = 2, // a Kinematic that pushes pushable solids instead of stopping at them
    Collider3Carrier  = 4, // a Solid or Kinematic that takes what stands on it along when it moves
};

// The component. Plain data; set it at spawn or edit the column later.
struct Collider3 {
    vec3 half;                      // Box: half sizes; the box is 2*half across
    f32  radius      = 0.0f;        // Sphere, Capsule: meters
    f32  half_height = 0.0f;        // Capsule: from its middle to the center of each end sphere
    vec3 offset;                    // the shape's center from the position: in the world's axes,
                                    // or for a box in the transform's
    u32  layer       = 1;           // which layers this collider is on; one bit per layer
    u32  mask        = 0xFFFFFFFFu; // which layers it meets; the default is every layer
    f32  pace        = 1.0f;        // a pushable solid: the fraction of a pusher's step it moves at
    u8   shape       = (u8)Collider3Shape::Sphere;
    u8   body        = (u8)Body3::Sensor;
    u8   axis        = 1;           // Capsule: 0 x, 1 y (upright), 2 z, in the world
    u8   flags       = 0;           // Collider3Flags
};

// A sphere of `radius` on `layer` that meets `mask`: a sensor.
inline Collider3 collider3_sphere(f32 radius, u32 layer, u32 mask) {
    Collider3 c;
    c.radius = radius; c.layer = layer; c.mask = mask; c.shape = (u8)Collider3Shape::Sphere;
    return c;
}

// An upright capsule `height` tall in all (its end spheres included; at least 2 * radius)
// on `layer` that meets `mask`: a sensor.
inline Collider3 collider3_capsule(f32 radius, f32 height, u32 layer, u32 mask) {
    Collider3 c;
    c.radius = radius; c.half_height = height * 0.5f > radius ? height * 0.5f - radius : 0.0f;
    c.layer = layer; c.mask = mask; c.shape = (u8)Collider3Shape::Capsule;
    return c;
}

// A box of `half` sizes on `layer` that meets `mask`: a sensor.
inline Collider3 collider3_box(vec3 half, u32 layer, u32 mask) {
    Collider3 c;
    c.half = half; c.layer = layer; c.mask = mask; c.shape = (u8)Collider3Shape::Box;
    return c;
}

// The same collider as `body`, its center `offset` from the position.
inline Collider3 collider3_body(Collider3 c, Body3 body, vec3 offset = vec3{}, u8 flags = 0) {
    c.body = (u8)body; c.offset = offset; c.flags = flags;
    return c;
}

// The intent: how far the body wants to go this tick, meters. Written in Sim, consumed by
// collision3.resolve, zeroed in PostSim.
struct Move3 { vec3 delta; };

// What the resolve did with this tick's intent, on a ktable that has it.
struct MoveResult3 {
    vec3   asked;       // the intent, with what a carrier added to it
    vec3   moved;       // what the body moved, its own and pushed together
    vec3   normal;      // the first surface that stopped or turned it: unit, toward the body
    Handle blocker;     // the body that surface was; null for the static world or nothing
    Handle pushed;      // the body it pushed this tick, if any
    Handle pushed_by;   // the body that pushed it this tick, if any
    u32    surface = 0; // the static world's surface word there
    u8     hit = 0;     // something stopped or turned it (a body or the world)
    u8     world = 0;   // and that was the static world
    u8     displaced = 0; // something else moved it this tick: a pusher, a carrier
    u8     pad = 0;
};

// The character controller, beside a kinematic capsule's Collider3 and a Move3. The first
// three are the game's to set; the rest the resolve writes each tick.
struct Character3 {
    f32    step_height = 0.3f;        // the tallest step it climbs, meters
    f32    slope_limit = 0.7853982f;  // the steepest ground it stands on and walks up, radians from level (45 degrees)
    f32    snap        = 0.2f;        // how far down it follows the ground it was on, meters
    vec3   ground_normal;             // unit, up from the ground; zero in the air
    Handle ground;                    // the body it stands on; null for the static world or the air
    u32    ground_surface = 0;        // the static world's surface word under it
    u8     grounded = 0;              // it stands on ground it can stand on
    u8     ground_world = 0;          // and that is the static world
    u8     pad[2] = {0, 0};
};

// A character of the usual numbers, to spawn with.
inline Character3 character3_of(f32 step_height = 0.3f, f32 slope_limit = 0.7853982f, f32 snap = 0.2f) {
    Character3 c;
    c.step_height = step_height; c.slope_limit = slope_limit; c.snap = snap;
    return c;
}

// The collider of an entity at `t`, as the tests in korvid/math/collide3.h take it: what
// the overlaps and the queries test, and what to hand debug drawing.
convex3 collider3_shape(const Collider3& c, const Transform3& t);

// Emitted by "collision3.broadphase" in phase Sim: a consumer in Sim runs after it, and
// PostSim's see them the same tick.
struct Overlap3Begin { Handle a, b; };
struct Overlap3End   { Handle a, b; };

} // namespace kv
