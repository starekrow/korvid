/* MikkTSpace compiled once, its acos and cos the engine's (math.cc), not the platform's libm,
   whose last bits differ between C libraries. */
#include <math.h>
double kv_mikk_acos(double x);
double kv_mikk_cos(double x);
#define acos kv_mikk_acos
#define cos kv_mikk_cos
#include "../vendor/mikktspace.c"
