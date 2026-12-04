// Korvid anim3: the module record. kormake puts it in the list.
//
//   components  Animator3, Pose3, Socket3     sim state: hashed and saved
//   event       Anim3Finished                 a clip that does not loop reached its end
//   system      anim3.advance   Sim           every Animator3's times and fades moved by the tick
//               anim3.pose      Sim           every Pose3's joints placed, after the advance
//               anim3.socket    PostSim       every Socket3's Local3 from its Pose3, before scene3.compose
#pragma once
#include "korvid/core/module.h"
#include "korvid/anim3/anim3.h"

namespace kv {

KV_MODULE_DECLARE(anim3_module);

} // namespace kv
