// Korvid collision3: the Collider3 component and the overlap events.
//
// Give a ktable a Collider3 next to its Transform3 and it takes part. What it does depends
// on its body:
//
//   Sensor  (the default) reports overlaps as events and blocks nothing:
//             Overlap3Begin{a, b}  the pair started overlapping this tick
//             Overlap3End{a, b}    the pair stopped overlapping this tick
//   Solid   is in the way: what a ray, a cast or a moving body stops at
//
// Both report overlaps and both answer the queries (korvid/collision3/module.h); the body
// is for the code that asks, and for the bodies that move by intent, which are not built
// yet (docs/PRDs/3D-Slice-3-PRD.md, milestone 3).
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

enum class Body3 : u8 { Sensor, Solid };

// The component. Plain data; set it at spawn or edit the column later.
struct Collider3 {
    vec3 half;                      // Box: half sizes; the box is 2*half across
    f32  radius      = 0.0f;        // Sphere, Capsule: meters
    f32  half_height = 0.0f;        // Capsule: from its middle to the center of each end sphere
    vec3 offset;                    // the shape's center from the position: in the world's axes,
                                    // or for a box in the transform's
    u32  layer       = 1;           // which layers this collider is on; one bit per layer
    u32  mask        = 0xFFFFFFFFu; // which layers it meets; the default is every layer
    u8   shape       = (u8)Collider3Shape::Sphere;
    u8   body        = (u8)Body3::Sensor;
    u8   axis        = 1;           // Capsule: 0 x, 1 y (upright), 2 z, in the world
    u8   pad         = 0;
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
inline Collider3 collider3_body(Collider3 c, Body3 body, vec3 offset = vec3{}) {
    c.body = (u8)body; c.offset = offset;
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
