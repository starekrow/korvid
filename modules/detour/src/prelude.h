// What every file of Detour is compiled under (detour's src/*.cc, and its header for those who
// call it): the engine's math in place of the platform's libm, whose last bits differ
// between C libraries, and the engine's sort in place of qsort, whose order among equals
// differs too. Its code is not ours to warn about.
#pragma once
#include <math.h>
#include <stdlib.h>
float kv_dt_sqrtf(float x);
float kv_dt_floorf(float x);
float kv_dt_ceilf(float x);
float kv_dt_roundf(float x);
float kv_dt_fabsf(float x);
float kv_dt_cosf(float x);
float kv_dt_sinf(float x);
float kv_dt_acosf(float x);
float kv_dt_atan2f(float y, float x);
void  kv_dt_qsort(void* base, size_t count, size_t size, int (*compare)(const void*, const void*));
// (Unless the other of Recast and Detour got here first, in a file that uses both: its
// functions are the same engine math.)
#ifndef sqrtf
#define sqrtf kv_dt_sqrtf
#define floorf kv_dt_floorf
#define ceilf kv_dt_ceilf
#define roundf kv_dt_roundf
#define fabsf kv_dt_fabsf
#define cosf kv_dt_cosf
#define sinf kv_dt_sinf
#define acosf kv_dt_acosf
#define atan2f kv_dt_atan2f
#define qsort kv_dt_qsort
#endif
#if defined(_MSC_VER)
#pragma warning(push, 0) // popped by the module's header, for those who include it; a vendored file ends under it
#else
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#if !defined(__clang__)
#pragma GCC diagnostic ignored "-Wclass-memaccess" // gcc's alone; clang errors on a group it does not know
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#elif __has_warning("-Wnontrivial-memcall")
#pragma GCC diagnostic ignored "-Wnontrivial-memcall" // clang's class-memaccess
#endif
#pragma GCC diagnostic ignored "-Wuninitialized"
#endif
