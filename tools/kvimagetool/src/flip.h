// kvimagetool: FLIP, the LDR form (flip.cc): a perceptual error between two pictures.
#pragma once
#include "korvid/core/memory.h"

namespace kv {

struct FlipResult {
    f32 mean = 0.0f, p99 = 0.0f, p999 = 0.0f, max = 0.0f; // the error, each pixel in [0, 1]
};

// `ref` and `test` are RGB8 sRGB, w x h. ppd: pixels per degree of visual angle (67: a 0.7 m
// wide 4K monitor at 0.7 m, FLIP's default). `map`, if not null, gets each pixel's error.
bool flip_measure(Allocator* a, const u8* ref, const u8* test, u32 w, u32 h, f32 ppd, FlipResult* out, f32* map);

} // namespace kv
