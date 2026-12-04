// The parts of meshoptimizer the cook calls, compiled once. Its code is not ours to warn about.
#if defined(_MSC_VER)
#pragma warning(push, 0)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#endif
#include "../vendor/allocator.cpp"
#include "../vendor/indexgenerator.cpp"
#include "../vendor/vcacheoptimizer.cpp"
#include "../vendor/overdrawoptimizer.cpp"
#include "../vendor/vfetchoptimizer.cpp"
#if defined(_MSC_VER)
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif
