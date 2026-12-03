// Korvid debug3: debug drawing in 3D. Call from a system that declares
// `appends = "debug3.shapes"`: from a tick's phases a shape shows on every frame until the
// next tick's shapes are in; from a Frame system, on that frame. Colors are exactly what is
// asked (drawn after the tonemap), widths in pixels; Depth3::Tested hides what the world
// covers, Depth3::OnTop draws over it. Nothing here is hashed or recorded, and in a ship
// build every call compiles to nothing.
//
// Each call has a second form whose first argument is an Array<DebugLine3>: the shape's lines
// appended to it at once, for code outside the schedule (the gallery hands them to
// renderer3_debug_lines itself).
#pragma once
#include "korvid/core/array.h"
#include "korvid/math/math3.h"
#include "korvid/render/types3.h"

namespace kv {

struct TickContext;

enum class Depth3 : u8 { Tested, OnTop };

struct Debug3Style {
    color  c{1.0f, 1.0f, 1.0f, 1.0f};
    f32    width = 2.0f;
    Depth3 depth = Depth3::Tested;
};

inline Debug3Style debug3_style(color c, f32 width = 2.0f, Depth3 depth = Depth3::Tested) {
    Debug3Style s;
    s.c = c;
    s.width = width;
    s.depth = depth;
    return s;
}

#if KV_DEV
void debug3_line(TickContext& ctx, point3 a, point3 b, const Debug3Style& s = Debug3Style{});
void debug3_box(TickContext& ctx, const aabb3& box, const Debug3Style& s = Debug3Style{});
// A box of half extents `half` placed by `p` (its scale multiplies the extents).
void debug3_box(TickContext& ctx, const Placement3& p, vec3 half, const Debug3Style& s = Debug3Style{});
void debug3_sphere(TickContext& ctx, point3 center, f32 radius, const Debug3Style& s = Debug3Style{});
// A capsule between the centers of its two end spheres.
void debug3_capsule(TickContext& ctx, point3 a, point3 b, f32 radius, const Debug3Style& s = Debug3Style{});
// A placement as three lines `length` long: x red, y green, z blue (the style's color is not used).
void debug3_axes(TickContext& ctx, const Placement3& p, f32 length = 1.0f, f32 width = 2.0f, Depth3 depth = Depth3::Tested);
void debug3_arrow(TickContext& ctx, point3 from, point3 to, const Debug3Style& s = Debug3Style{});
// `cells` x `cells` squares of `cell` meters in the xz plane, centered on `center`.
void debug3_grid(TickContext& ctx, point3 center, f32 cell, u32 cells, const Debug3Style& s = Debug3Style{});
// The frustum of a view-projection matrix, near (clip depth 1) to `far_depth` (clip depth:
// a little above 0 for an infinite far plane).
void debug3_frustum(TickContext& ctx, const mat4& view_proj, const Debug3Style& s = Debug3Style{}, f32 far_depth = 0.0f);
// A collision shape (korvid/math/collide3.h) by its core: a point's sphere, a segment's
// capsule, a triangle's or a hull's edges, a box. A box, a triangle or a hull with a
// radius is drawn without it.
void debug3_convex(TickContext& ctx, const convex3& shape, const Debug3Style& s = Debug3Style{});
// The same, into an array.
void debug3_line(Array<DebugLine3>& out, point3 a, point3 b, const Debug3Style& s = Debug3Style{});
void debug3_box(Array<DebugLine3>& out, const aabb3& box, const Debug3Style& s = Debug3Style{});
void debug3_box(Array<DebugLine3>& out, const Placement3& p, vec3 half, const Debug3Style& s = Debug3Style{});
void debug3_sphere(Array<DebugLine3>& out, point3 center, f32 radius, const Debug3Style& s = Debug3Style{});
void debug3_capsule(Array<DebugLine3>& out, point3 a, point3 b, f32 radius, const Debug3Style& s = Debug3Style{});
void debug3_axes(Array<DebugLine3>& out, const Placement3& p, f32 length = 1.0f, f32 width = 2.0f, Depth3 depth = Depth3::Tested);
void debug3_arrow(Array<DebugLine3>& out, point3 from, point3 to, const Debug3Style& s = Debug3Style{});
void debug3_grid(Array<DebugLine3>& out, point3 center, f32 cell, u32 cells, const Debug3Style& s = Debug3Style{});
void debug3_frustum(Array<DebugLine3>& out, const mat4& view_proj, const Debug3Style& s = Debug3Style{}, f32 far_depth = 0.0f);
void debug3_convex(Array<DebugLine3>& out, const convex3& shape, const Debug3Style& s = Debug3Style{});
#else
inline void debug3_line(TickContext&, point3, point3, const Debug3Style& = Debug3Style{}) {}
inline void debug3_box(TickContext&, const aabb3&, const Debug3Style& = Debug3Style{}) {}
inline void debug3_box(TickContext&, const Placement3&, vec3, const Debug3Style& = Debug3Style{}) {}
inline void debug3_sphere(TickContext&, point3, f32, const Debug3Style& = Debug3Style{}) {}
inline void debug3_capsule(TickContext&, point3, point3, f32, const Debug3Style& = Debug3Style{}) {}
inline void debug3_axes(TickContext&, const Placement3&, f32 = 1.0f, f32 = 2.0f, Depth3 = Depth3::Tested) {}
inline void debug3_arrow(TickContext&, point3, point3, const Debug3Style& = Debug3Style{}) {}
inline void debug3_grid(TickContext&, point3, f32, u32, const Debug3Style& = Debug3Style{}) {}
inline void debug3_frustum(TickContext&, const mat4&, const Debug3Style& = Debug3Style{}, f32 = 0.0f) {}
inline void debug3_convex(TickContext&, const convex3&, const Debug3Style& = Debug3Style{}) {}
inline void debug3_line(Array<DebugLine3>&, point3, point3, const Debug3Style& = Debug3Style{}) {}
inline void debug3_box(Array<DebugLine3>&, const aabb3&, const Debug3Style& = Debug3Style{}) {}
inline void debug3_box(Array<DebugLine3>&, const Placement3&, vec3, const Debug3Style& = Debug3Style{}) {}
inline void debug3_sphere(Array<DebugLine3>&, point3, f32, const Debug3Style& = Debug3Style{}) {}
inline void debug3_capsule(Array<DebugLine3>&, point3, point3, f32, const Debug3Style& = Debug3Style{}) {}
inline void debug3_axes(Array<DebugLine3>&, const Placement3&, f32 = 1.0f, f32 = 2.0f, Depth3 = Depth3::Tested) {}
inline void debug3_arrow(Array<DebugLine3>&, point3, point3, const Debug3Style& = Debug3Style{}) {}
inline void debug3_grid(Array<DebugLine3>&, point3, f32, u32, const Debug3Style& = Debug3Style{}) {}
inline void debug3_frustum(Array<DebugLine3>&, const mat4&, const Debug3Style& = Debug3Style{}, f32 = 0.0f) {}
inline void debug3_convex(Array<DebugLine3>&, const convex3&, const Debug3Style& = Debug3Style{}) {}
#endif

} // namespace kv
