// Korvid nav3: the module record. kormake puts it in the list.
//
//   resource  nav3.query   the Detour query objects: a system that calls nav3_nearest,
//                          nav3_path or nav3_ray declares the write
//   system    nav3.load    Frame, main thread, Always: navmeshes whose files are in, made Ready
//             nav3.draw    PostSim, dev and debug builds: `nav3 draw [mesh|path|off]`
#pragma once
#include "korvid/core/module.h"

namespace kv {

KV_MODULE_DECLARE(nav3_module);

} // namespace kv
