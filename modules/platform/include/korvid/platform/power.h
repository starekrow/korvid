// Korvid platform: the machine's power, as a program sees it (engine slice 14). The
// machine's sleep, told to every program (KR46):
//
//   void on_sleeping(TickContext& ctx, Span<const SystemSleeping>) { pause_and_save(ctx); }
//   void on_woke(TickContext& ctx, Span<const SystemWoke> w) { ... w[0].asleep seconds ... }
//
// SystemSleeping comes in the Input phase of a tick before the machine sleeps, where the OS
// says so in advance (Linux holds the sleep back for that tick, a few seconds at most);
// SystemWoke after it wakes. Linux: logind's PrepareForSleep; Windows: the suspend and resume
// notifications; macOS: IOKit's system power messages. Not on the phones: their lifecycle
// (going to the background) is the answer there. Nothing to start: the platform listens
// from startup.
//
// Keeping the machine or its display awake while something wants them (KR47):
//
//   AwakeHold h = platform_keep_awake(e, KeepAwake::System, "Playing music");
//   ... while playing ...
//   platform_release_awake(e, h);
//
// Holds count: the machine idles to sleep, or the display dims, once no hold of that kind
// is left. Only idle is held off: a lid closed or a sleep the user asks for is never stopped.
// Taking a hold never blocks a tick: where the OS's answer is slow (Linux's buses) it is
// asked on a thread of the platform's own, and platform_awake_state says how it went.
//
//            System (the machine)                    Display (and the machine)
//   Linux    the desktop portal's Inhibit (suspend),  the portal's Inhibit (idle), else
//            else logind's idle inhibitor             org.freedesktop.ScreenSaver.Inhibit
//   Windows  PowerSetRequest(SystemRequired)          PowerSetRequest(DisplayRequired)
//   macOS    IOPMAssertion PreventUserIdleSystemSleep  PreventUserIdleDisplaySleep
//   phones   not offered: the state says so
//
// A window does not keep the display on by itself: the frame loop takes a Display hold
// while its window is shown and focused under continuous pacing (a game being played).
#pragma once
#include "korvid/core/types.h"

namespace kv {

struct Engine;

// The machine is about to sleep: this tick is the program's to pause and save in.
struct SystemSleeping { u8 unused = 0; };
// The machine has woken. `asleep`: seconds it slept, where the OS says (Linux, the boot
// clock against the monotonic one); 0 when not known.
struct SystemWoke { f64 asleep = 0.0; };

enum class KeepAwake : u8 { System, Display };

// A hold: 0 is none (the platform module is not up, or every hold is taken).
struct AwakeHold { u32 id = 0; };

// The most holds a process keeps at once; past it platform_keep_awake returns none.
constexpr u32 KV_AWAKE_HOLDS = 64;

// Holds `what` awake until released. `why` is shown by the OS where it shows one (GNOME's
// "an application is preventing suspend", powercfg /requests, pmset -g assertions); the
// first hold's, of each kind, is the one given. Main thread.
AwakeHold platform_keep_awake(Engine& e, KeepAwake what, const char* why);
// Lets a hold go; none, or one already released, is nothing. Main thread.
void      platform_release_awake(Engine& e, AwakeHold hold);

// What the OS has been asked and what it said, as of now.
struct AwakeState {
    u32  system_holds = 0, display_holds = 0; // holds taken and not released
    bool system  = false;                     // the OS holds the machine awake now
    bool display = false;                     // and the display
    char system_how[16]  = "";                // "portal", "logind", "power request", "assertion"
    char display_how[16] = "";                // "portal", "screensaver", "power request", "assertion"
    char why_not[160]    = "";                // why the last that was asked for is not held
};
AwakeState platform_awake_state(Engine& e);

} // namespace kv
