# math

2D and 3D math as plain structs and free functions: vectors and points that are different
types, rectangles, linear RGBA colors, 2x3 and 3x4 affine transforms, 3x3 and 4x4
matrices, quaternions, the placements the sim stores (`Placement2`, `Placement3`), the
shapes a 3D cull and a pick need, the collision shapes and the tests between them, the
field traits that let all of them appear in
component schemas, and the scalar functions (`sin`, `atan2`,
`pow`, `floor`, ...) that the whole engine calls instead of the platform's libm. No SIMD,
no templates.

The scalar functions give the same bits on every platform. The platform's libm does not:
glibc, Apple's libm and Microsoft's CRT each round `sinf` their own way in the last bit
for some inputs, and a game that steps the same simulation on two of them drifts apart.
Here the exact functions (`floor`, `fmod`, `sqrt`, ...) are computed by their bits or by
the instruction, and the transcendentals in double with `+ - * /` alone and rounded once,
which every IEEE 754 machine does alike as long as no multiply is fused into an add (the
toolchains see to that).

Each f32 transcendental comes in two kinds. The default (`sin`) is built for speed: as
fast as glibc's or near it (`sinf` and `cosf` faster), within an ulp, and correctly
rounded on all but a few dozen of the 2^32 inputs, where glibc's `sinf` misses about one
in a hundred. The `_hp` one (`sin_hp`) is correctly rounded on all but a handful, at
about twice the default's time. Both give the same bits on every platform, so a game can
mix them freely; `_hp` is for a value that must be the right one to the last bit, a
reference to compare against or a result checked against another library's.
`check/README.md` has the counts and the times.

## How it works

`vec2` is a direction or a displacement; `point2` is a position. Point minus point is a
vector, point plus vector is a point, and point plus point does not compile. That is the
whole reason they are two types. Everything is `f32`.

`rect2` is an origin and a size, used for UV rectangles and for the view. `color` is four
linear floats; tints multiply, and there are no 8-bit sRGB constants on purpose because
the renderer encodes to sRGB in hardware on the way out.

`affine2` is a 2x3 column-major transform: `a, b` the x axis, `c, d` the y axis, `tx, ty`
the translation. `affine2_trs(position, radians, scale)` builds the sprite transform
(scale, then rotate, then move); `ortho2d(view)` maps a world rectangle onto Vulkan clip
space with world +y up; `operator*` composes (right applied first); `inverse` undoes a
non-singular one.

`fields.h` tells the schema system what the types look like: `vec2` and `point2` are two
`F32`, `rect2` and `color` are four. Include it where a component with such fields is
declared, and `KV_FIELDS(Transform2, position, rotation, scale)` just works, as do the
hash, the describe and the trace for every row.

## Using it

```cpp
#include "korvid/math/math.h"    // everything
#include "korvid/math/fields.h"  // where a component is declared

point2 at{100.0f, 50.0f};
vec2   v = heading * speed * dt;
at += v;                                     // point + vec
f32 d = distance(at, other);                 // point - point, then length
vec2 n = normalize(perp(dir));
affine2 m = affine2_trs(at, rotation, vec2{2.0f, 2.0f});
point2 corner = m * point2{-0.5f, -0.5f};    // points get the translation
vec2   axis   = m * vec2{1.0f, 0.0f};        // vectors do not
rect2  uv = rect2{0.0f, 0.0f, w / 128.0f, h / 128.0f};   // outside [0, 1] tiles
color  c  = color_rgba(0.3f, 0.8f, 1.0f) * tint;
```

Interpolate placements per field and rebuild with `affine2_trs` where rotation matters;
`lerp(affine2, affine2)` is component-wise and shrinks a rotation through the middle.

## 3D

`korvid/math/math3.h` is the 3D umbrella; `math.h` stays 2D, so a 2D program's files never
read the 3D headers. The conventions are glTF's (`docs/PRDs/3D-Roadmap.md`): right-handed,
Y up, meters, and a camera looks down -z.

`vec3`, `point3` and `vec4` work as the 2D ones do. `mat3` and `mat4` are column-major,
one vector per column, as the shaders read them; `(m * n)` applies `n` first. `affine3` is a
`mat3` and a translation. `quat` is a unit quaternion, `(q * r)` rotating by `r` first;
`euler3` names yaw (about y), pitch (about x) and roll (about z), applied roll first.

`Placement3` is position, rotation and scale: `Transform3` in `scene3`, an instance's
placement in `render3`. `lerp` of two placements nlerps the rotation (the renderer's
interpolation); `placement3_compose(parent, local)` is glTF's node composition, and under a
rotated parent with a non-uniform scale it keeps the parent's scale along the child's own
axes, since the true product shears and a placement cannot hold a shear.

The projections map to the clip space `ortho2d` does: x right, y **down**, and depth 0 to 1
**reversed**, 1 at the near plane and 0 at the far one. `mat4_perspective` with no far plane
puts it at infinity (depth = near / distance). Metal and D3D12 flip y as they flip `ortho2d`.

```cpp
#include "korvid/math/math3.h"

Placement3 p = placement3_at(point3{0, 1, 5}, quat_from_euler(euler3{.yaw = 0.5f}));
mat4 view = mat4_look_at(point3{0, 8, 10}, p.position);
mat4 proj = mat4_perspective(KV_PI / 3, 16.0f / 9.0f, 0.1f);      // infinite far plane
frustum3 f = frustum3_of(proj * view);
bool seen = frustum3_sphere(f, sphere3_transform(affine3_trs(p), bounds));
```

## Quick reference

Header `korvid/math/scalar.h` (in `kv`, each for `f32` and `f64`, by argument type):

| name | kind | what |
|---|---|---|
| `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2` | functions | radians |
| `exp`, `exp2`, `log`, `log2`, `log10`, `pow` | functions | `log2` of a power of two is exact; `pow` is exact when the result is |
| `sin_hp`, ..., `pow_hp` | functions | the same thirteen, correctly rounded nearly always and slower (for `f64` the same functions under a second name) |
| `math_raw::sin`, ... | functions | the f32 defaults' double results before their rounding; the tests hash these |
| `sqrt`, `fabs`, `floor`, `ceil`, `trunc`, `round`, `lround`, `fmod`, `copysign`, `ldexp`, `frexp` | functions | exact; `lround` returns `i64` |
| `isnan`, `isinf`, `isfinite`, `signbit` | functions | by the bits |
| `KV_PI`, `KV_INF`, `KV_NAN` | constants | `f32`; every NaN the functions return is `KV_NAN` (0x7fc00000), or its f64 form |

Mixing the types in one call (`pow(x, 2.0)` with `x` an `f32`) is ambiguous on purpose:
say which.

Header `korvid/math/vec2.h`:

| name | kind | what |
|---|---|---|
| `vec2{x, y}`, `point2{x, y}` | records | a displacement; a position |
| `+ - * /`, `+= -= *=`, `==` | operators | vec with vec, vec with scalar, `*` component-wise; point with vec; point minus point |
| `dot`, `cross`, `length`, `length_sq`, `normalize`, `perp`, `distance` | functions | `cross` is the z of the 3D cross; `perp` rotates +90 degrees; `normalize` of zero is zero |
| `lerp(a, b, t)` | function | for vec2, point2, f32 |
| `as_vec(p)`, `as_point(v)` | functions | the explicit conversions |
| `clampf`, `nearly(a, b, eps)` | functions | scalars |

Header `korvid/math/rect2.h`:

| name | kind | what |
|---|---|---|
| `rect2{x, y, w, h}` | record | min corner and size |
| `rect2_from_center(c, size)`, `rect2_unit()` | functions | from a center; the full-texture UV rect |
| `rect_min`, `rect_max`, `rect_center`, `rect_size`, `rect_contains(r, p)`, `rect_overlaps(a, b)` | functions | queries; `contains` is inclusive, `overlaps` strict |

Header `korvid/math/color.h`:

| name | kind | what |
|---|---|---|
| `color{r, g, b, a}` | record | linear, defaults to opaque white |
| `*` (color, scalar), `==`, `lerp` | operators, function | tints multiply |
| `color_white`, `color_black`, `color_red`, `color_green`, `color_blue`, `color_clear`, `color_rgba(r, g, b, a)` | functions | constants and a constructor |

Header `korvid/math/affine2.h`:

| name | kind | what |
|---|---|---|
| `affine2{a, b, c, d, tx, ty}` | record | column-major 2x3; identity by default |
| `affine2_identity`, `affine2_translate(t)`, `affine2_scale(s)`, `affine2_rotate(radians)`, `affine2_trs(p, radians, s)` | functions | constructors |
| `transform_point(m, p)`, `transform_vec(m, v)`, `m * p`, `m * v` | functions, operators | points translate, vectors do not |
| `m * n` | operator | compose: `n` first, then `m` |
| `determinant`, `inverse` | functions | singular inverts to the identity |
| `lerp`, `nearly` | functions | component-wise |
| `ortho2d(view)` | function | a world rect onto clip space, +y up on screen |

Header `korvid/math/fields.h`: `KV_FIELD_TRAITS` for `vec2`, `point2`, `rect2`, `color`
(`F32` x 2, 2, 4, 4), with a static assert that the types are packed floats.

Header `korvid/math/placement2.h`: `Placement2{position, rotation, scale}`, its `lerp` (per
field) and `==`. `Transform2` is this; `korvid/render/sprite.h` includes it.

Header `korvid/math/vec3.h`: `vec3`, `point3`, `vec4`, with the 2D types' operators and
`dot`, `cross`, `length`, `normalize`, `distance`, `lerp`, `vmin`, `vmax`, `vabs`, `pmin`,
`pmax`, `as_vec`, `as_point`, `vec4_of`, `xyz`, `nearly`; `vec3_x`, `vec3_y` (up), `vec3_z`,
`vec3_one`.

Header `korvid/math/mat.h`:

| name | kind | what |
|---|---|---|
| `mat3{x, y, z}`, `mat4{x, y, z, w}` | records | columns; identity by default |
| `*`, `transpose`, `determinant`, `inverse`, `nearly` | operators, functions | a singular inverse is the identity |
| `mat3_identity`, `mat4_identity`, `mat3_scale`, `mat4_translate`, `mat4_from_mat3(r, t)`, `mat3_of(m4)` | functions | constructors and the upper 3x3 |
| `transform_point(m4, p)`, `transform_vec(m4, v)` | functions | affine, no divide by w |
| `mat4_perspective(fov_y, aspect, near, far = infinite)`, `mat4_ortho(height, aspect, near, far)` | functions | reverse-Z, clip y down |
| `mat4_look_at(eye, target, up = +y)` | function | the view matrix |

Header `korvid/math/quat.h`:

| name | kind | what |
|---|---|---|
| `quat{x, y, z, w}`, `euler3{yaw, pitch, roll}` | records | identity and zero by default |
| `*`, `conjugate`, `normalize`, `dot`, `rotate(q, v)`, `nearly` | operators, functions | `nearly` treats q and -q as one |
| `quat_identity`, `quat_axis_angle`, `quat_from_euler`, `quat_to_euler`, `quat_to_mat3`, `quat_from_mat3` | functions | conversions |
| `quat_slerp`, `quat_nlerp` | functions | the shorter way round |
| `quat_look_rotation(forward, up = +y)` | function | turns -z toward forward |

Header `korvid/math/affine3.h`: `affine3{m, t}` with `*`, `inverse`, `transform_point`,
`transform_vec`, `mat4_of`, `affine3_of`; `Placement3{position, rotation, scale}` with
`placement3_at`, `affine3_trs`, `mat4_trs`, `lerp`, `==`, `nearly`, `placement3_compose`,
`placement3_decompose(m4)`.

Header `korvid/math/shapes3.h`: `plane3{n, d}`, `ray3{origin, dir}`, `aabb3{min, max}`,
`sphere3{center, radius}`, `frustum3{planes[6]}`; `plane3_from_point`, `plane3_distance`,
`ray3_at`, `ray3_plane`, `ray3_aabb`, `aabb3_empty`, `aabb3_grow`, `aabb3_center`,
`aabb3_extents`, `aabb3_valid`, `aabb3_contains`, `aabb3_overlaps`, `aabb3_transform`,
`sphere3_of`, `sphere3_transform`, `frustum3_of(view_proj)`, `frustum3_sphere`,
`frustum3_aabb` (both conservative).

Header `korvid/math/collide3.h` (the collision shapes; `collision3` builds on them):

| name | kind | what |
|---|---|---|
| `segment3{a, b}`, `triangle3{a, b, c}`, `capsule3{a, b, radius}`, `obb3{center, rotation, half}` | records | the shapes beside `sphere3` and `aabb3` |
| `hull3`, `Hull3Storage`, `hull3_of(storage)`, `hull3_build(points, count, out)` | records, functions | a convex hull (corners, planes, edges) and the builder from points; at most `k_hull3_max_points` (64) corners |
| `k_hull3_max_points`, `k_hull3_max_planes`, `k_hull3_max_edges` | constants | a hull's limits |
| `convex3`, `Convex3Kind`, `convex3_of(shape)` | record, enum, functions | any of the shapes as a core (`Point`, `Segment`, `Triangle`, `Box`, `Hull`) and a `radius` around it |
| `convex3_moved(s, v)`, `convex3_placed(s, position, rotation)`, `convex3_bounds(s)`, `convex3_support(s, dir)` | functions | the shape moved; turned and moved; its box; its core's farthest point along a direction |
| `closest_on_segment(s, p, t)`, `closest_on_triangle(t, p)`, `closest_on_obb(b, p)` | functions | the nearest point of a shape to a point |
| `closest_segments(a, b, on_a, on_b)`, `closest_segment_triangle(s, t, on_s, on_t)` | functions | the nearest points of two shapes; return the distance squared |
| `convex3_distance(a, b, on_a, on_b)` | function | the distance between two cores (radii not counted), and the points; 0 when they touch or cross |
| `convex3_overlaps(a, b)` | function | whether two shapes share a point |
| `ray3_sphere`, `ray3_capsule`, `ray3_obb`, `ray3_triangle`, `ray3_hull`, `ray3_convex(r, max_t, s, t, normal)` | functions | where a ray enters, with the normal there |
| `Cast3{t, point, normal, hit}`, `convex3_cast(mover, delta, target, out)` | record, function | a shape moved along a delta against another: how far before they meet |
| `k_cast3_tolerance`, `k_cast3_max_steps` | constants | how far short of the surface a cast stops (0.1 mm); the cap on its steps |

Header `korvid/math/fields3.h`: `KV_FIELD_TRAITS` for `vec3`, `point3` (`F32` x 3), `vec4`
and `quat` (x 4).

Header `korvid/math/math.h`: the 2D umbrella. `korvid/math/math3.h`: the 3D one, which
includes it.

The module registers nothing with the engine; it has no `ModuleDesc`.

## Behaviour worth knowing

- **Angles are radians, counter-clockwise, +y up.** `affine2_rotate(KV_PI / 2)` turns
  the x axis into +y.
- **Rotation lerps linearly.** `lerp(0, 2 * KV_PI, 0.5)` is a half turn; the sprite
  module interpolates rotation as a scalar, so a sprite that spins past a full turn
  should keep its angle unwrapped if it wants smooth interpolation.
- **Compare with `nearly`**, not `==`, after any arithmetic; `==` is exact and is there
  for the schema's change detection, where exact is right.
- **3D composes the same everywhere.** The 3D functions go through the scalar functions
  above and are compiled as the rest of the module is; the tests hash a long chain of
  compositions, projections and inverses against a constant that every platform must
  match.
- **The collision tests take one path everywhere.** `convex3_distance` is a closed form
  where a core is a point or a segment against a point, a segment or a triangle, and a
  point against a box; every other pair is GJK with a cap of 32 iterations and a fixed
  order over the simplex. A cast is conservative advancement over that distance: it stops
  `k_cast3_tolerance` short of the surface (or up to half of that nearer), never past it,
  and one that runs out of its 32 steps reports a hit where it got to. The tests hold
  each against a brute-force answer, and hash a few thousand answers against a constant
  every platform must match.
- **Two polytopes that touch overlap.** `convex3_overlaps` wants the cores nearer than
  the radii's sum, or at distance 0: two boxes sharing a face are at 0, as two boxes
  through each other are.
- **Doubles only in the scalar functions.** `f64` appears in the engine for
  time, and in `scalar.h` for the vendored decoders (stb_vorbis, stb_truetype), whose
  math is routed here too.
- **Never `<math.h>`.** Nothing in the engine includes it except `asset`'s stb_vorbis
  file, which needs it before its own include and calls kv's functions anyway; the built
  objects reference no libm function at all. Its C++ form also costs every file that
  includes it about 25,000 lines of libstdc++.

## Not in this module

SIMD, integer vectors, random numbers (`core/random.h`), noise, splines, easing. The
collision module owns its 2D circle and box tests. Colliders, overlaps as events and
queries over them in 3D are [collision3](../collision3/README.md)'s; the shapes' tests it
uses are here (`collide3.h`).
