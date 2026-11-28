// Korvid platform, Windows: keep-awake as power requests (power.h). PowerSetRequest answers
// at once, so the main thread asks; `powercfg /requests` lists what is held, with the reason.
#include "../power_internal.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "wide.h"
#include <new>
#include <windows.h>

namespace kv {

struct OsPower {
    HANDLE request[2] = {nullptr, nullptr}; // a request each kind, made with its reason when first wanted
    bool   held[2] = {};
    char   why_not[160] = "";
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
    if (out->system) format(out->system_how, sizeof out->system_how, "power request");
    if (out->display) format(out->display_how, sizeof out->display_how, "power request");
    if ((out->system_holds && !out->system) || (out->display_holds && !out->display)) format(out->why_not, sizeof out->why_not, "%s", p->why_not);
}

} // namespace kv
