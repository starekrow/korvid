// Korvid light3: the component. A row with Transform3 (scene3) and Light3 is a point light at
// the row's position, seen by views whose mask shares a bit with `view_mask`. Its color is
// linear, its intensity in candela; its light is windowed to zero at `range` (0: none, the
// inverse square alone). Each instance is lit by the four point lights that light it most.
#pragma once
#include "korvid/math/color.h"
#include "korvid/scene3/transform3.h"

namespace kv {

struct Light3 {
    kv::color color{1.0f, 1.0f, 1.0f, 1.0f};
    f32       candela = 0.0f;
    f32       range = 0.0f;
    u32       view_mask = 0xFFFFFFFFu;
};

inline Light3 light3_of(color c, f32 candela, f32 range = 0.0f, u32 view_mask = 0xFFFFFFFFu) {
    Light3 l;
    l.color = c;
    l.candela = candela;
    l.range = range;
    l.view_mask = view_mask;
    return l;
}

} // namespace kv
