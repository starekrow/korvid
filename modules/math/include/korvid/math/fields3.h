// Korvid math: how the 3D math types appear in component schemas. Include this where a
// component with vec3, point3, vec4 or quat fields (Placement3's included) is declared.
#pragma once
#include "korvid/math/fields.h"
#include "korvid/math/quat.h"

namespace kv {

static_assert(sizeof(vec3) == 12 && sizeof(point3) == 12 && sizeof(vec4) == 16 && sizeof(quat) == 16,
              "the 3D types are packed f32 too");
KV_FIELD_TRAITS(vec3,   F32, 3);
KV_FIELD_TRAITS(point3, F32, 3);
KV_FIELD_TRAITS(vec4,   F32, 4);
KV_FIELD_TRAITS(quat,   F32, 4);

} // namespace kv
