// Korvid model3: module record. One system:
//
//   model3.load   phase Frame, main thread: builds the models whose .mok and textures are in
//                 (model3_load), and again when a .mok is read again from a changed file
#pragma once
#include "korvid/core/module.h"
#include "korvid/model3/model3.h"

namespace kv {

KV_MODULE_DECLARE(model3_module);

} // namespace kv
