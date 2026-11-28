// Korvid platform: the holds (power.h) and what each kind wants, kept on the main thread;
// the OS's half asks the OS (power_internal.h).
#include "korvid/platform/power.h"
#include "power_internal.h"
#include "platform_state.h"
#include "korvid/core/engine.h"
#include "korvid/core/phase.h"
#include "wake_watch.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include <new>

namespace kv {

struct PowerState {
    struct Hold { u32 id = 0; KeepAwake what = KeepAwake::System; char why[96] = ""; };
    Hold     holds[KV_AWAKE_HOLDS];
    u32      next_id = 1;
    OsPower* os = nullptr;
    bool     tried = false;          // os_power_start was asked: null then is "not offered"
    char     not_offered[160] = "";
    bool     want_system = false, want_display = false;
    bool     sleeping_sent = false;  // a SystemSleeping went out last pump: the next lets the OS sleep
};

namespace {

PlatformState* power_platform(Engine& e) { return engine_module_state_as<PlatformState>(e, "platform"); }

// Each kind's count and its first hold's reason, given to the OS's half when either changed.
void tell(PowerState& p) {
    const char* sys_why = nullptr;
    const char* disp_why = nullptr;
    for (const PowerState::Hold& h : p.holds) {
        if (!h.id) continue;
        if (h.what == KeepAwake::System && !sys_why) sys_why = h.why;
        if (h.what == KeepAwake::Display && !disp_why) disp_why = h.why;
    }
    bool sys = sys_why != nullptr, disp = disp_why != nullptr;
    if (sys == p.want_system && disp == p.want_display) return;
    p.want_system  = sys;
    p.want_display = disp;
    if (p.os) os_power_want(p.os, sys, sys_why ? sys_why : "", disp, disp_why ? disp_why : "");
}

} // namespace

AwakeHold platform_keep_awake(Engine& e, KeepAwake what, const char* why) {
    PlatformState* s = power_platform(e);
    if (!s) return {};
    if (!s->power) return {};
    PowerState& p = *s->power;
    for (PowerState::Hold& h : p.holds) {
        if (h.id) continue;
        h.id = p.next_id++;
        if (!p.next_id) p.next_id = 1;
        h.what = what;
        format(h.why, sizeof h.why, "%s", why && why[0] ? why : what == KeepAwake::Display ? "Keeping the display on" : "Keeping the machine awake");
        tell(p);
        return AwakeHold{h.id};
    }
    KV_WARN("platform", "keep-awake: all %u holds are taken; this one is not", KV_AWAKE_HOLDS);
    return {};
}

void platform_release_awake(Engine& e, AwakeHold hold) {
    PlatformState* s = power_platform(e);
    if (!s || !s->power || !hold.id) return;
    for (PowerState::Hold& h : s->power->holds) {
        if (h.id != hold.id) continue;
        h = PowerState::Hold{};
        tell(*s->power);
        return;
    }
}

AwakeState platform_awake_state(Engine& e) {
    AwakeState out;
    PlatformState* s = power_platform(e);
    if (!s || !s->power) return out;
    PowerState& p = *s->power;
    for (const PowerState::Hold& h : p.holds) {
        if (!h.id) continue;
        if (h.what == KeepAwake::System) ++out.system_holds;
        else ++out.display_holds;
    }
    if (p.os) os_power_state(p.os, &out);
    else if (p.tried && (out.system_holds || out.display_holds)) format(out.why_not, sizeof out.why_not, "%s", p.not_offered);
    return out;
}

PowerState* power_startup(PlatformState& s) {
    PowerState* p = new (mem_alloc(sizeof(PowerState))) PowerState{};
    p->tried = true;
    p->os = os_power_start([](void* st) { platform_wake_state(*(PlatformState*)st); }, &s, p->not_offered, sizeof p->not_offered);
    if (!p->os) KV_INFO("platform", "the machine's power is not heard here: %s", p->not_offered);
    return p;
}

void power_pump(TickContext& ctx) {
    PlatformState& s = ctx.state_as<PlatformState>();
    PowerState* p = s.power;
    if (!p || !p->os) return;
    // The tick after the one that told the program: it has had its moment.
    if (p->sleeping_sent) {
        os_power_sleep_ok(p->os);
        p->sleeping_sent = false;
    }
    PowerNote notes[8];
    u32 n = os_power_take(p->os, notes, 8);
    for (u32 i = 0; i < n; ++i) {
        if (notes[i].sleeping) {
            KV_INFO("platform", "the machine is going to sleep");
            ctx.emit(SystemSleeping{});
            p->sleeping_sent = true;
        } else {
            KV_INFO("platform", "the machine has woken, after %.1f s asleep", notes[i].asleep);
            ctx.emit(SystemWoke{notes[i].asleep});
        }
    }
    if (p->sleeping_sent) platform_wake_state(s); // a next pass soon, to say it is done
}

void power_shutdown(PowerState* p) {
    if (!p) return;
    if (p->os) os_power_stop(p->os); // lets go of whatever the OS holds
    p->~PowerState();
    mem_free(p);
}

} // namespace kv
