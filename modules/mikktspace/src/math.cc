// The transcendentals MikkTSpace calls, from kv's math (src/mikktspace.c renames them).
#include "korvid/math/scalar.h"

extern "C" double kv_mikk_acos(double x) { return kv::acos(x); }
extern "C" double kv_mikk_cos(double x) { return kv::cos(x); }
