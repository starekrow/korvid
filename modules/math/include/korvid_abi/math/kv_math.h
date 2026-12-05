/* Korvid math: the plain types, for C. SKETCH (docs/design/c-abi.md).
 *
 * vec2, point2, rect2 and color as C structs of the same bytes (korvid/math/vec2.h,
 * rect2.h, color.h), for the records of other modules' C headers that hold them. The
 * arithmetic stays in C++: a language with its own vector type converts at the edge.
 */
#pragma once
#include "korvid_abi/core/kv_api.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct kv_vec2   { float x, y; } kv_vec2;       /* a direction or a size */
typedef struct kv_point2 { float x, y; } kv_point2;     /* a position */
typedef struct kv_rect2  { float x, y, w, h; } kv_rect2; /* x, y: the min corner */
typedef struct kv_color  { float r, g, b, a; } kv_color; /* linear RGBA */

/* math's table of the above (korvid_abi/core/kv_api.h). */
KV_API const kv_abi_table* kv_abi_math(void);

#ifdef __cplusplus
}
#endif
