// What every file of Recast is compiled under (recast's src/*.cc, and its header for those who
// call it): the engine's math in place of the platform's libm, whose last bits differ
// between C libraries, and the engine's sort in place of qsort, whose order among equals
// differs too. Its code is not ours to warn about.
#pragma once
#include <math.h>
#include <stdlib.h>
float kv_rc_sqrtf(float x);
float kv_rc_floorf(float x);
float kv_rc_ceilf(float x);
float kv_rc_roundf(float x);
float kv_rc_fabsf(float x);
float kv_rc_cosf(float x);
float kv_rc_sinf(float x);
float kv_rc_acosf(float x);
float kv_rc_atan2f(float y, float x);
void  kv_rc_qsort(void* base, size_t count, size_t size, int (*compare)(const void*, const void*));
// (Unless the other of Recast and Detour got here first, in a file that uses both: its
// functions are the same engine math.)
#ifndef sqrtf
#define sqrtf kv_rc_sqrtf
#define floorf kv_rc_floorf
#define ceilf kv_rc_ceilf
#define roundf kv_rc_roundf
#define fabsf kv_rc_fabsf
#define cosf kv_rc_cosf
#define sinf kv_rc_sinf
#define acosf kv_rc_acosf
#define atan2f kv_rc_atan2f
#define qsort kv_rc_qsort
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
