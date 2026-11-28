// Korvid platform: the power part's two halves (power.h). power.cc keeps the holds and
// what each kind wants; the OS's half (linux/, win32/, macos/, android/, ios/ power_*.cc)
// asks the OS. The OS's half is told what is wanted from the main thread and must not block
// it: where its OS's answer is slow it asks on a thread of its own.
#pragma once
#include "korvid/platform/power.h"

namespace kv {

struct OsPower; // the OS's half

// Started at the platform's startup, for every program; null where nothing is offered (the
// state then says so). `wake` may be called from any thread: the OS's half calls it when it
// has a note for os_power_take, so a loop that waits is woken.
using PowerWakeFn = void (*)(void* user);
OsPower* os_power_start(PowerWakeFn wake, void* user, char* why, u32 cap);
void     os_power_stop(OsPower* p);
// What is wanted now, each kind with the reason its first hold gave. Never blocks.
void     os_power_want(OsPower* p, bool system, const char* system_why, bool display, const char* display_why);
// What the OS holds, and how; why the last asked for is not held.
void     os_power_state(OsPower* p, AwakeState* out);
// The machine's sleep, as heard since the last call, oldest first: at most `cap`.
struct PowerNote { bool sleeping = false; f64 asleep = 0.0; };
u32      os_power_take(OsPower* p, PowerNote* out, u32 cap);
// The program has had its tick since a sleeping note: the OS may sleep now.
void     os_power_sleep_ok(OsPower* p);

struct PowerState;
struct PlatformState;
struct TickContext;
PowerState* power_startup(PlatformState& s);
void        power_shutdown(PowerState* p);
// The Input phase's system: the notes as SystemSleeping and SystemWoke; the OS told the
// program has had its tick.
void        power_pump(TickContext& ctx);

} // namespace kv
