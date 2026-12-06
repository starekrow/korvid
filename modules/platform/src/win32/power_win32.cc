// Korvid platform, Windows: keep-awake as power requests (power.h). PowerSetRequest answers
// at once, so the main thread asks; `powercfg /requests` lists what is held, with the reason.
// The machine's sleep through PowerRegisterSuspendResumeNotification with a callback, which
// needs no window and no user32 (powrprof, delay-loaded as the toolchain's others are): PBT_APMSUSPEND before, PBT_APMRESUMEAUTOMATIC after, on a thread of the
// system's. Windows gives no delay to ask for: the note is the program's next tick, if the
// machine has not slept by then.
#include "../power_internal.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "wide.h"
#include "korvid/core/os_thread.h"
#include <windows.h>
#include <powrprof.h>
#pragma comment(lib, "powrprof.lib")

namespace kv {

struct OsPower {
    HANDLE request[2] = {nullptr, nullptr}; // a request each kind, made with its reason when first wanted
    bool   held[2] = {};
    char   why_not[160] = "";
    // The sleep's: the notes under the lock, from the system's thread.
    OsMutex    lock;
    PowerNote  notes[16];
    u32        note_count = 0;
    PowerWakeFn wake = nullptr;
    void*      wake_user = nullptr;
    HPOWERNOTIFY notify = nullptr;
    u64        asleep_from = 0; // 100 ns: the interrupt time less the unbiased one, before sleeping
};

namespace power_win32 {

// One kind brought to what is wanted. A request carries its reason for good, so a new
// reason is a new request.
void set(OsPower* p, u32 kind, bool want, const char* reason) {
    POWER_REQUEST_TYPE type = kind == (u32)KeepAwake::Display ? PowerRequestDisplayRequired : PowerRequestSystemRequired;
    if (want == p->held[kind]) return;
    if (!want) {
        PowerClearRequest(p->request[kind], type);
        CloseHandle(p->request[kind]);
        p->request[kind] = nullptr;
        p->held[kind] = false;
        return;
    }
    wchar_t wide[128];
    if (!widen(reason, wide, 128)) wide[0] = 0;
    REASON_CONTEXT ctx{};
    ctx.Version = POWER_REQUEST_CONTEXT_VERSION;
    ctx.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
    ctx.Reason.SimpleReasonString = wide;
    HANDLE h = PowerCreateRequest(&ctx);
    if (h == INVALID_HANDLE_VALUE || !h) {
        format(p->why_not, sizeof p->why_not, "PowerCreateRequest failed (error %lu)", (unsigned long)GetLastError());
        return;
    }
    // A display that stays on keeps the machine on too, as on the other platforms.
    bool ok = PowerSetRequest(h, type) && (type != PowerRequestDisplayRequired || PowerSetRequest(h, PowerRequestSystemRequired));
    if (!ok) {
        format(p->why_not, sizeof p->why_not, "PowerSetRequest failed (error %lu)", (unsigned long)GetLastError());
        CloseHandle(h);
        return;
    }
    p->request[kind] = h;
    p->held[kind] = true;
}

} // namespace power_win32

using power_win32::set;

namespace power_win32 {

// The time asleep: GetTickCount64 counts a sleep, the unbiased interrupt time does not.
u64 asleep_offset() {
    ULONGLONG unbiased = 0;
    QueryUnbiasedInterruptTime(&unbiased);
    return GetTickCount64() * 10000ull - unbiased;
}

ULONG CALLBACK on_power(PVOID ctx, ULONG type, PVOID) {
    OsPower* p = (OsPower*)ctx;
    if (type != PBT_APMSUSPEND && type != PBT_APMRESUMEAUTOMATIC) return 0;
    bool sleeping = type == PBT_APMSUSPEND;
    os_mutex_lock(&p->lock);
    f64 asleep = 0.0;
    if (sleeping) p->asleep_from = asleep_offset();
    else if (p->asleep_from) asleep = (f64)(asleep_offset() - p->asleep_from) * 1e-7;
    if (p->note_count < 16) p->notes[p->note_count++] = PowerNote{sleeping, asleep > 0.0 ? asleep : 0.0};
    os_mutex_unlock(&p->lock);
    if (p->wake) p->wake(p->wake_user);
    return 0;
}

} // namespace power_win32

OsPower* os_power_start(PowerWakeFn wake, void* user, char* why, u32 cap) {
    OsPower* p = mem_push<OsPower>();
    if (!p) { format(why, cap, "no memory for it"); return nullptr; }
    os_mutex_init(&p->lock);
    p->wake = wake;
    p->wake_user = user;
    DEVICE_NOTIFY_SUBSCRIBE_PARAMETERS params{};
    params.Callback = power_win32::on_power;
    params.Context  = p;
    DWORD r = PowerRegisterSuspendResumeNotification(DEVICE_NOTIFY_CALLBACK, &params, &p->notify);
    if (r != ERROR_SUCCESS) {
        p->notify = nullptr;
        KV_INFO("platform", "the machine's sleep is not heard: PowerRegisterSuspendResumeNotification failed (error %lu)", (unsigned long)r);
    }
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

void os_power_sleep_ok(OsPower*) {} // nothing was held back

void os_power_stop(OsPower* p) {
    if (!p) return;
    if (p->notify) PowerUnregisterSuspendResumeNotification(p->notify);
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
    if (out->system) format(out->system_how, sizeof out->system_how, "power request");
    if (out->display) format(out->display_how, sizeof out->display_how, "power request");
    if ((out->system_holds && !out->system) || (out->display_holds && !out->display)) format(out->why_not, sizeof out->why_not, "%s", p->why_not);
}

} // namespace kv
