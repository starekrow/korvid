// Korvid platform: the power part's two halves (power.h). power.cc keeps the holds and
// what each kind wants; the OS's half (linux/, win32/, macos/, android/, ios/ power_*.cc)
// asks the OS. The OS's half is told what is wanted from the main thread and must not block
// it: where its OS's answer is slow it asks on a thread of its own.
#pragma once
#include "korvid/platform/power.h"

namespace kv {

struct OsPower; // the OS's half

// Started on the first hold; null where nothing is offered (the state then says so).
OsPower* os_power_start(char* why, u32 cap);
void     os_power_stop(OsPower* p);
// What is wanted now, each kind with the reason its first hold gave. Never blocks.
void     os_power_want(OsPower* p, bool system, const char* system_why, bool display, const char* display_why);
// What the OS holds, and how; why the last asked for is not held.
void     os_power_state(OsPower* p, AwakeState* out);

struct PowerState;
void power_shutdown(PowerState* p);

} // namespace kv
