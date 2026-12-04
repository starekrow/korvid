// Korvid level3: the module record. kormake puts it in the list.
//
//   ktables   level3.root   Transform3; the level's 3D root
//             level3.piece  Transform3, Mesh3; cosmetic and still: the level's drawn pieces
//             level3.light  Transform3, Light3; cosmetic
//   systems   level3.load   Frame, main thread, Always: levels whose files are in, made Ready;
//                           a changed file asks for the level again
//             level3.watch  PreSim, main thread, Always, after level.run: when `level`'s
//                           root is gone, the level's rows and its static world go
#pragma once
#include "korvid/core/module.h"

namespace kv {

KV_MODULE_DECLARE(level3_module);

} // namespace kv
