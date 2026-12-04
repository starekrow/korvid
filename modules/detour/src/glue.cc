// What Detour is given in place of the platform's: the engine's math (the same bits on
// every platform), its sort (the same order among equals), and its allocator.
#include "korvid/detour/detour.h"
#include "korvid/core/memory.h"
#include "korvid/core/sort.h"
#include "korvid/math/scalar.h"

#undef sqrtf
#undef floorf
#undef ceilf
#undef roundf
#undef fabsf
#undef cosf
#undef sinf
#undef acosf
#undef atan2f
#undef qsort

float kv_dt_sqrtf(float x) { return kv::sqrt(x); }
float kv_dt_floorf(float x) { return kv::floor(x); }
float kv_dt_ceilf(float x) { return kv::ceil(x); }
float kv_dt_roundf(float x) { return kv::round(x); }
float kv_dt_fabsf(float x) { return kv::fabs(x); }
float kv_dt_cosf(float x) { return kv::cos(x); }
float kv_dt_sinf(float x) { return kv::sin(x); }
float kv_dt_acosf(float x) { return kv::acos(x); }
float kv_dt_atan2f(float y, float x) { return kv::atan2(y, x); }
void kv_dt_qsort(void* base, size_t count, size_t size, int (*compare)(const void*, const void*)) {
    if (count > 1) kv::sort(base, count, size, compare);
}

namespace {

// The library frees without saying how much: the size goes in front of each block.
constexpr kv::usize kHead = 16;

void* take(size_t size, dtAllocHint) {
    kv::u8* p = (kv::u8*)kv::alloc_in(kv::mem_general(), size + kHead, 16);
    if (!p) return nullptr;
    *(kv::u64*)p = (kv::u64)size;
    return p + kHead;
}

void give(void* ptr) {
    if (!ptr) return;
    kv::u8* p = (kv::u8*)ptr - kHead;
    kv::free_in(kv::mem_general(), p, (kv::usize)(*(kv::u64*)p) + kHead);
}

} // namespace

namespace kv {

void detour_use_engine_memory() { dtAllocSetCustom(take, give); }

} // namespace kv
