// Korvid platform, macOS: keep-awake as IOKit power assertions (power.h). An assertion is
// made at once, so the main thread asks; `pmset -g assertions` lists them, with the reason.
#include "../power_internal.h"
#include "korvid/core/format.h"
#include "korvid/core/memory.h"
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <new>

namespace kv {

struct OsPower {
    IOPMAssertionID id[2] = {kIOPMNullAssertionID, kIOPMNullAssertionID};
    bool held[2] = {};
    char why_not[160] = "";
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

OsPower* os_power_start(char*, u32) { return new (mem_alloc(sizeof(OsPower))) OsPower{}; }

void os_power_stop(OsPower* p) {
    if (!p) return;
    set(p, (u32)KeepAwake::System, false, "");
    set(p, (u32)KeepAwake::Display, false, "");
    p->~OsPower();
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
