// Korvid math: a 2D placement as the sim stores it, interpolated per field and then built
// into an affine2 (affine2_trs). Transform2 is this; it lives in math beside Placement3 so
// a tool that wants placements needs no renderer.
#pragma once
#include "korvid/math/vec2.h"

namespace kv {

struct Placement2 {
    point2 position;
    f32    rotation = 0.0f; // radians, counter-clockwise
    vec2   scale{1.0f, 1.0f};
};

inline Placement2 lerp(const Placement2& a, const Placement2& b, f32 t) {
    Placement2 r;
    r.position = lerp(a.position, b.position, t);
    r.rotation = lerp(a.rotation, b.rotation, t);
    r.scale    = lerp(a.scale, b.scale, t);
    return r;
}

inline bool operator==(const Placement2& a, const Placement2& b) {
    return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale;
}
inline bool operator!=(const Placement2& a, const Placement2& b) { return !(a == b); }

} // namespace kv
