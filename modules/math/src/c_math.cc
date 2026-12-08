// Korvid math: kv_math.h. The C structs are the C++ ones byte for byte, and math's table.
#include "korvid/math/abi.h"
#include "korvid/math/color.h"
#include "korvid/math/rect2.h"
#include "korvid/math/vec2.h"

namespace kv {

namespace {

static_assert(sizeof(kv_vec2) == sizeof(vec2) && sizeof(kv_point2) == sizeof(point2) && sizeof(kv_rect2) == sizeof(rect2) && sizeof(kv_color) == sizeof(color));
static_assert(offsetof(kv_vec2, y) == offsetof(vec2, y) && offsetof(kv_point2, y) == offsetof(point2, y));
static_assert(offsetof(kv_rect2, w) == offsetof(rect2, w) && offsetof(kv_rect2, h) == offsetof(rect2, h));
static_assert(offsetof(kv_color, g) == offsetof(color, g) && offsetof(kv_color, a) == offsetof(color, a));

constexpr kv_abi_field k_cm_vec2[]   = {KV_ABI_FIELDS(kv_vec2, x, y)};
constexpr kv_abi_field k_cm_point2[] = {KV_ABI_FIELDS(kv_point2, x, y)};
constexpr kv_abi_field k_cm_rect2[]  = {KV_ABI_FIELDS(kv_rect2, x, y, w, h)};
constexpr kv_abi_field k_cm_color[]  = {KV_ABI_FIELDS(kv_color, r, g, b, a)};
constinit const kv_abi_record k_cm_records[] = {
    KV_ABI_RECORD(kv_vec2, k_cm_vec2), KV_ABI_RECORD(kv_point2, k_cm_point2), KV_ABI_RECORD(kv_rect2, k_cm_rect2), KV_ABI_RECORD(kv_color, k_cm_color),
};
KV_ABI_PARAMS(kv_abi_math);
constinit const kv_abi_fn k_cm_fns[] = {KV_ABI_FN(kv_abi_math)};
constinit const kv_abi_table k_cm_table = {"math", KV_ABI_VERSION, k_cm_fns, KV_COUNTOF(k_cm_fns), k_cm_records, KV_COUNTOF(k_cm_records), nullptr, 0};

} // namespace

extern "C" KV_API const kv_abi_table* kv_abi_math(void) { return &k_cm_table; }

} // namespace kv
