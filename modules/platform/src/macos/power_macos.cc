// Korvid platform, macOS: keep-awake as IOKit power assertions (power.h). An assertion is
// made at once, so the main thread asks; `pmset -g assertions` lists them, with the reason.
// The machine's sleep through IORegisterForSystemPower, on a thread with a run loop of its
// own (so not the main thread's, KR48): kIOMessageSystemWillSleep is answered with
// IOAllowPowerChange once the program has had its tick, or after kSleepGrace (the system
// waits 30 s at most); kIOMessageSystemHasPoweredOn is the wake.
#include "../power_internal.h"
#include "korvid/core/format.h"
#include "korvid/core/memory.h"
#include "korvid/core/log.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/time.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <time.h>

namespace kv {

struct OsPower {
    IOPMAssertionID id[2] = {kIOPMNullAssertionID, kIOPMNullAssertionID};
    bool held[2] = {};
    char why_not[160] = "";
    // The sleep's: the thread and its run loop, the notes under the lock.
    OsThread  thread;
    OsMutex   lock;
    OsEvent   started;
    CFRunLoopRef loop = nullptr;
    io_connect_t root = 0;
    IONotificationPortRef port = nullptr;
    io_object_t notifier = 0;
    PowerNote notes[16];
    u32       note_count = 0;
    PowerWakeFn wake = nullptr;
    void*     wake_user = nullptr;
    long      pending = 0;      // the WillSleep's argument, to be allowed; 0: none
    f64       sleep_at = 0.0;
    f64       asleep_from = 0.0;
    CFRunLoopTimerRef grace = nullptr;
};

namespace power_macos {

void set(OsPower* p, u32 kind, bool want, const char* reason) {
    if (want == p->held[kind]) return;
    if (!want) {
        IOPMAssertionRelease(p->id[kind]);
        p->id[kind] = kIOPMNullAssertionID;
        p->held[kind] = false;
        return;
    }
    CFStringRef type = kind == (u32)KeepAwake::Display ? kIOPMAssertPreventUserIdleDisplaySleep : kIOPMAssertPreventUserIdleSystemSleep;
    CFStringRef name = CFStringCreateWithCString(kCFAllocatorDefault, reason, kCFStringEncodingUTF8);
    IOReturn r = IOPMAssertionCreateWithName(type, kIOPMAssertionLevelOn, name ? name : CFSTR("korvid"), &p->id[kind]);
    if (name) CFRelease(name);
    if (r != kIOReturnSuccess) {
        format(p->why_not, sizeof p->why_not, "IOPMAssertionCreateWithName failed (0x%x)", (unsigned)r);
        p->id[kind] = kIOPMNullAssertionID;
        return;
    }
    p->held[kind] = true;
}

} // namespace power_macos

using power_macos::set;

namespace power_macos {

constexpr f64 kSleepGrace = 3.0;

// The boot clock counts a sleep; the uptime clock does not.
f64 asleep_offset() {
    return (f64)clock_gettime_nsec_np(CLOCK_MONOTONIC) * 1e-9 - (f64)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) * 1e-9;
}

void note(OsPower* p, bool sleeping, f64 asleep) {
    os_mutex_lock(&p->lock);
    if (p->note_count < 16) p->notes[p->note_count++] = PowerNote{sleeping, asleep};
    os_mutex_unlock(&p->lock);
    if (p->wake) p->wake(p->wake_user);
}

// On the thread: let a sleep that was held for the program go.
void allow(OsPower* p) {
    os_mutex_lock(&p->lock);
    long arg = p->pending;
    p->pending = 0;
    os_mutex_unlock(&p->lock);
    if (arg) IOAllowPowerChange(p->root, arg);
}

void on_power(void* ctx, io_service_t, natural_t type, void* arg) {
    OsPower* p = (OsPower*)ctx;
    switch (type) {
    case kIOMessageCanSystemSleep: IOAllowPowerChange(p->root, (long)arg); break; // idle sleep: not ours to refuse
    case kIOMessageSystemWillSleep: {
        os_mutex_lock(&p->lock);
        p->pending = (long)arg;
        p->sleep_at = time_now();
        os_mutex_unlock(&p->lock);
        p->asleep_from = asleep_offset();
        note(p, true, 0.0);
        // Allowed after the grace if the program has not said it is done.
        CFRunLoopTimerContext tc{0, p, nullptr, nullptr, nullptr};
        p->grace = CFRunLoopTimerCreate(kCFAllocatorDefault, CFAbsoluteTimeGetCurrent() + kSleepGrace, 0, 0, 0,
                                        [](CFRunLoopTimerRef, void* c) { allow((OsPower*)c); }, &tc);
        CFRunLoopAddTimer(p->loop, p->grace, kCFRunLoopDefaultMode);
        break;
    }
    case kIOMessageSystemHasPoweredOn: {
        if (p->grace) { CFRunLoopTimerInvalidate(p->grace); CFRelease(p->grace); p->grace = nullptr; }
        f64 asleep = asleep_offset() - p->asleep_from;
        note(p, false, asleep > 0.0 ? asleep : 0.0);
        break;
    }
    default: break;
    }
}

void run(void* arg) {
    OsPower* p = (OsPower*)arg;
    p->loop = CFRunLoopGetCurrent();
    p->root = IORegisterForSystemPower(p, &p->port, on_power, &p->notifier);
    if (p->root) CFRunLoopAddSource(p->loop, IONotificationPortGetRunLoopSource(p->port), kCFRunLoopDefaultMode);
    else KV_INFO("platform", "the machine's sleep is not heard: IORegisterForSystemPower failed");
    os_event_set(&p->started);
    if (p->root) CFRunLoopRun(); // till os_power_stop stops it
    if (p->grace) { CFRunLoopTimerInvalidate(p->grace); CFRelease(p->grace); p->grace = nullptr; }
    allow(p);
    if (p->root) {
        IODeregisterForSystemPower(&p->notifier);
        IOServiceClose(p->root);
        IONotificationPortDestroy(p->port);
    }
}

} // namespace power_macos

OsPower* os_power_start(PowerWakeFn wake, void* user, char* why, u32 cap) {
    OsPower* p = mem_push<OsPower>();
    if (!p) { format(why, cap, "no memory for it"); return nullptr; }
    os_mutex_init(&p->lock);
    os_event_init(&p->started);
    p->wake = wake;
    p->wake_user = user;
    if (os_thread_start(&p->thread, power_macos::run, p, "power")) os_event_wait(&p->started, 2.0);
    else KV_INFO("platform", "the machine's sleep is not heard: its thread would not start");
    return p;
}

u32 os_power_take(OsPower* p, PowerNote* out, u32 cap) {
    os_mutex_lock(&p->lock);
    u32 n = p->note_count < cap ? p->note_count : cap;
    for (u32 i = 0; i < n; ++i) out[i] = p->notes[i];
    for (u32 i = n; i < p->note_count; ++i) p->notes[i - n] = p->notes[i];
    p->note_count -= n;
    os_mutex_unlock(&p->lock);
    return n;
}

// The program has had its tick: allowed on the thread, which owns the connection.
void os_power_sleep_ok(OsPower* p) {
    if (!p->loop) return;
    CFRunLoopPerformBlock(p->loop, kCFRunLoopDefaultMode, ^{ power_macos::allow(p); });
    CFRunLoopWakeUp(p->loop);
}

void os_power_stop(OsPower* p) {
    if (!p) return;
    if (p->loop) {
        CFRunLoopStop(p->loop);
        CFRunLoopWakeUp(p->loop);
        os_thread_join(&p->thread);
    }
    os_event_destroy(&p->started);
    os_mutex_destroy(&p->lock);
    set(p, (u32)KeepAwake::System, false, "");
    set(p, (u32)KeepAwake::Display, false, "");
    mem_free(p);
}

void os_power_want(OsPower* p, bool system, const char* system_why, bool display, const char* display_why) {
    set(p, (u32)KeepAwake::System, system, system_why);
    set(p, (u32)KeepAwake::Display, display, display_why);
}

void os_power_state(OsPower* p, AwakeState* out) {
    out->system  = p->held[(u32)KeepAwake::System];
    out->display = p->held[(u32)KeepAwake::Display];
    if (out->system) format(out->system_how, sizeof out->system_how, "assertion");
    if (out->display) format(out->display_how, sizeof out->display_how, "assertion");
    if ((out->system_holds && !out->system) || (out->display_holds && !out->display)) format(out->why_not, sizeof out->why_not, "%s", p->why_not);
}

} // namespace kv
