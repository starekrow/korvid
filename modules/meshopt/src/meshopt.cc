// The parts of meshoptimizer the cook calls, compiled once. Its code is not ours to warn about.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#include "../vendor/allocator.cpp"
#include "../vendor/indexgenerator.cpp"
#include "../vendor/vcacheoptimizer.cpp"
#include "../vendor/overdrawoptimizer.cpp"
#include "../vendor/vfetchoptimizer.cpp"
#pragma GCC diagnostic pop
