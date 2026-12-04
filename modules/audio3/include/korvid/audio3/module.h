// Korvid audio3: the module record. kormake puts it in the list.
//
//   resource  audio3.listener  the Listener3: a system that moves it declares the write
//             audio3.sounds    the sounds playing; an append resource: a system that calls
//                              audio3_play, audio3_stop, audio3_move or audio3_set declares
//                              `appends = "audio3.sounds"`
//   system    audio3.update    Sim, after every writer of a Transform3: each sound's volume
//                              and pan from where it and the listener are, to audio
//             audio3.tick      PostSim, after audio.extract, Always: the tick's starts forgotten
#pragma once
#include "korvid/core/module.h"

namespace kv {

KV_MODULE_DECLARE(audio3_module);

} // namespace kv
