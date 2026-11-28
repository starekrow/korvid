// Korvid platform, Linux: the machine's sleep and keep-awake over the desktop's buses
// (power.h), on a thread of its own, since a call to a bus may take its two seconds and the
// main thread is never kept.
//
//   Sleep:   logind's PrepareForSleep on the system bus, with a delay inhibitor held so the
//            program has its tick: let go once the main thread says it has had it
//            (os_power_sleep_ok), or after kSleepGrace, and taken again on waking.
//
//   System:  the desktop portal's Inhibit with "suspend" (GNOME, KDE: the session's own
//            inhibitor, which its idle suspend honours), else logind's "idle" inhibitor in
//            block mode, a descriptor held until closed.
//   Display: the portal's Inhibit with "idle", else org.freedesktop.ScreenSaver.Inhibit on the
//            session bus, a cookie given back with UnInhibit.
//
// The buses are opened on the thread when first wanted; one that cannot be reached is tried
// again after kRetry, with the reason in the state.
#include "../power_internal.h"
#include "korvid/core/format.h"
#include "korvid/core/log.h"
#include "korvid/core/memory.h"
#include "korvid/core/os_thread.h"
#include "korvid/core/time.h"
#include "korvid/platform/dbus.h"
#include "korvid/platform/net.h"
#include "korvid/platform/os_handle.h"
#include <new>
#include <string.h>
#include <time.h>
#include <unistd.h>

namespace kv {

namespace power_linux {

constexpr const char* kPortal = "org.freedesktop.portal.Desktop";
constexpr const char* kLogin  = "org.freedesktop.login1";
constexpr f64 kRetry = 30.0;
constexpr f64 kCall  = 2.0;
constexpr f64 kSleepGrace = 3.0; // logind waits InhibitDelayMaxSec (5 s by default) at most anyway
constexpr const char* kSleepMatch = "type='signal',sender='org.freedesktop.login1',interface='org.freedesktop.login1.Manager',member='PrepareForSleep'";

enum class How : u8 { None, Portal, Logind, ScreenSaver };

const char* how_name(How h) {
    switch (h) {
    case How::Portal:      return "portal";
    case How::Logind:      return "logind";
    case How::ScreenSaver: return "screensaver";
    default:               return "";
    }
}

// One kind's hold as the OS has it: how, and what lets it go.
struct Held {
    How    how = How::None;
    char   portal_handle[128] = ""; // the portal's request object, closed to let go
    Handle logind_fd;               // logind's descriptor, closed to let go
    u32    cookie = 0;              // the screen saver's, given back
    f64    retry_at = 0.0;          // not held and wanted: when to ask again
};

} // namespace power_linux

using power_linux::How;
using power_linux::Held;

struct OsPower {
    OsThread thread;
    OsMutex  lock;
    OsEvent  event;
    // Under the lock: what the main thread wants, what the thread holds, and why not.
    bool  stop = false;
    bool  want[2] = {};
    char  why[2][96] = {};
    bool  held[2] = {};
    How   how[2] = {};
    char  why_not[160] = "";
    PowerNote notes[16];
    u32   note_count = 0;
    bool  sleep_ok = false;      // the main thread has had its tick since a sleeping note
    PowerWakeFn wake = nullptr;  // the main thread's loop, woken for a note
    void* wake_user = nullptr;
    // The thread's own.
    DbusConnection* session = nullptr;
    DbusConnection* system  = nullptr;
    f64   session_retry = 0.0, system_retry = 0.0;
    char  app[64] = "korvid";
    Held  hold[2];
    Handle delay_fd;             // logind's delay inhibitor, while held
    bool   sleeping = false;     // PrepareForSleep(true) heard, the delay not yet let go
    f64    sleep_at = 0.0;
    f64    asleep_from = 0.0;    // the boot clock less the monotonic one, before sleeping
    bool   sleep_heard = false;  // the match is in: PrepareForSleep reaches the thread
};

namespace power_linux {

// The program's name for the OS's list of who holds what: its executable's.
void app_name(char* out, u32 cap) {
    char path[512];
    ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
    if (n <= 0) return;
    path[n] = 0;
    const char* base = strrchr(path, '/');
    format(out, cap, "%s", base ? base + 1 : path);
}

DbusConnection* bus(OsPower* p, bool system, char* why, u32 cap) {
    DbusConnection*& c = system ? p->system : p->session;
    f64& retry = system ? p->system_retry : p->session_retry;
    if (c && dbus_is_open(c)) return c;
    if (c) { dbus_close(c); c = nullptr; }
    if (time_now() < retry) { format(why, cap, "no %s bus", system ? "system" : "session"); return nullptr; }
    c = dbus_open(system ? DbusBus::System : DbusBus::Session, kCall, why, cap);
    if (!c) retry = time_now() + kRetry;
    return c;
}

// The portal's Inhibit: flags 4 (suspend) or 8 (idle). A request object, closed to let go.
bool portal_take(OsPower* p, u32 flags, const char* reason, Held& h, char* why, u32 cap) {
    DbusConnection* c = bus(p, false, why, cap);
    if (!c) return false;
    DbusHeader hd;
    hd.destination = kPortal;
    hd.path = "/org/freedesktop/portal/desktop";
    hd.interface = "org.freedesktop.portal.Inhibit";
    hd.member = "Inhibit";
    DbusWriter w;
    w.begin("sua{sv}");
    w.str("");
    w.u32(flags);
    w.array_begin();
    w.entry_begin(); w.str("reason"); w.variant_begin("s"); w.str(reason); w.variant_end(); w.entry_end();
    w.array_end();
    DbusMessage reply;
    bool ok = dbus_call(c, hd, &w, kCall, &reply, why, cap);
    w.free();
    if (!ok) return false;
    const char* handle = "";
    DbusReader r = reply.reader();
    ok = reply.kind == DbusKind::Return && r.path(&handle);
    if (ok) format(h.portal_handle, sizeof h.portal_handle, "%s", handle);
    else format(why, cap, "the portal said %s: %s", reply.error_name, reply.error_text());
    dbus_message_free(&reply);
    return ok;
}

void portal_release(OsPower* p, Held& h) {
    if (!p->session || !h.portal_handle[0]) return;
    DbusHeader hd;
    hd.destination = kPortal;
    hd.path = h.portal_handle;
    hd.interface = "org.freedesktop.portal.Request";
    hd.member = "Close";
    DbusMessage reply;
    if (dbus_call(p->session, hd, nullptr, kCall, &reply)) dbus_message_free(&reply);
    h.portal_handle[0] = 0;
}

// logind's Inhibit: a descriptor that holds it until closed.
bool logind_take(OsPower* p, const char* what, const char* reason, const char* mode, Handle* out, char* why, u32 cap) {
    DbusConnection* c = bus(p, true, why, cap);
    if (!c) return false;
    DbusHeader hd;
    hd.destination = kLogin;
    hd.path = "/org/freedesktop/login1";
    hd.interface = "org.freedesktop.login1.Manager";
    hd.member = "Inhibit";
    DbusWriter w;
    w.begin("ssss");
    w.str(what); w.str(p->app); w.str(reason); w.str(mode);
    DbusMessage reply;
    bool ok = dbus_call(c, hd, &w, kCall, &reply, why, cap);
    w.free();
    if (!ok) return false;
    u32 idx = 0;
    DbusReader r = reply.reader();
    ok = reply.kind == DbusKind::Return && r.fd(&idx);
    if (ok) *out = dbus_message_take_fd(&reply, idx);
    else format(why, cap, "logind said %s: %s", reply.error_name, reply.error_text());
    dbus_message_free(&reply);
    return ok;
}

// The screen saver's Inhibit: a cookie, given back with UnInhibit.
bool screensaver_take(OsPower* p, const char* reason, Held& h, char* why, u32 cap) {
    DbusConnection* c = bus(p, false, why, cap);
    if (!c) return false;
    DbusHeader hd;
    hd.destination = "org.freedesktop.ScreenSaver";
    hd.path = "/org/freedesktop/ScreenSaver";
    hd.interface = "org.freedesktop.ScreenSaver";
    hd.member = "Inhibit";
    DbusWriter w;
    w.begin("ss");
    w.str(p->app); w.str(reason);
    DbusMessage reply;
    bool ok = dbus_call(c, hd, &w, kCall, &reply, why, cap);
    w.free();
    if (!ok) return false;
    DbusReader r = reply.reader();
    ok = reply.kind == DbusKind::Return && r.u32(&h.cookie);
    if (!ok) format(why, cap, "the screen saver said %s: %s", reply.error_name, reply.error_text());
    dbus_message_free(&reply);
    return ok;
}

void screensaver_release(OsPower* p, Held& h) {
    if (!p->session) return;
    DbusHeader hd;
    hd.destination = "org.freedesktop.ScreenSaver";
    hd.path = "/org/freedesktop/ScreenSaver";
    hd.interface = "org.freedesktop.ScreenSaver";
    hd.member = "UnInhibit";
    DbusWriter w;
    w.begin("u");
    w.u32(h.cookie);
    DbusMessage reply;
    if (dbus_call(p->session, hd, &w, kCall, &reply)) dbus_message_free(&reply);
    w.free();
    h.cookie = 0;
}

void release(OsPower* p, Held& h) {
    if (h.how == How::Portal) portal_release(p, h);
    if (h.how == How::Logind && os_handle_open(h.logind_fd)) { net_close(h.logind_fd); h.logind_fd = Handle{}; }
    if (h.how == How::ScreenSaver) screensaver_release(p, h);
    h.how = How::None;
}

// One kind brought to what is wanted. On the thread; the calls may take their seconds.
void reconcile(OsPower* p, u32 kind) {
    os_mutex_lock(&p->lock);
    bool want = p->want[kind];
    char reason[96];
    format(reason, sizeof reason, "%s", p->why[kind]);
    os_mutex_unlock(&p->lock);
    Held& h = p->hold[kind];
    bool have = h.how != How::None;
    if (want == have) return;
    char why[160] = "", other[160] = "";
    if (want) {
        if (time_now() < h.retry_at) return;
        bool display = kind == (u32)KeepAwake::Display;
        if (portal_take(p, display ? 8u : 4u, reason, h, why, sizeof why)) h.how = How::Portal;
        else if (!display && logind_take(p, "idle", reason, "block", &h.logind_fd, other, sizeof other)) h.how = How::Logind;
        else if (display && screensaver_take(p, reason, h, other, sizeof other)) h.how = How::ScreenSaver;
        else h.retry_at = time_now() + kRetry;
        os_mutex_lock(&p->lock);
        p->held[kind] = h.how != How::None;
        p->how[kind]  = h.how;
        if (h.how == How::None)
            format(p->why_not, sizeof p->why_not, "%s: no portal (%.60s), no %s (%.60s)", display ? "display" : "system", why,
                   display ? "screen saver" : "logind", other);
        os_mutex_unlock(&p->lock);
        if (h.how != How::None) KV_INFO("platform", "keep-awake: the %s held, through %s", display ? "display" : "machine", how_name(h.how));
        else KV_INFO("platform", "keep-awake: %s", p->why_not);
    } else {
        release(p, h);
        h.retry_at = 0.0;
        os_mutex_lock(&p->lock);
        p->held[kind] = false;
        p->how[kind]  = How::None;
        os_mutex_unlock(&p->lock);
    }
}

// The boot clock (which counts a sleep) less the monotonic one (which does not): grows by the
// time asleep.
f64 asleep_offset() {
    timespec b{}, m{};
    clock_gettime(CLOCK_BOOTTIME, &b);
    clock_gettime(CLOCK_MONOTONIC, &m);
    return (f64)(b.tv_sec - m.tv_sec) + (f64)(b.tv_nsec - m.tv_nsec) * 1e-9;
}

void note(OsPower* p, bool sleeping, f64 asleep) {
    os_mutex_lock(&p->lock);
    if (p->note_count < 16) p->notes[p->note_count++] = PowerNote{sleeping, asleep};
    if (sleeping) p->sleep_ok = false;
    os_mutex_unlock(&p->lock);
    if (p->wake) p->wake(p->wake_user);
}

void take_delay(OsPower* p) {
    char why[160] = "";
    if (os_handle_open(p->delay_fd)) return;
    if (!logind_take(p, "sleep", "Told the program before the machine sleeps", "delay", &p->delay_fd, why, sizeof why))
        KV_INFO("platform", "no delay before sleep: %s", why);
}

void let_sleep(OsPower* p) {
    if (os_handle_open(p->delay_fd)) { net_close(p->delay_fd); p->delay_fd = Handle{}; }
}

// The system bus, its match for PrepareForSleep, and the delay: what sleep needs, once.
void hear_sleep(OsPower* p) {
    if (p->sleep_heard) return;
    char why[160] = "";
    DbusConnection* c = bus(p, true, why, sizeof why);
    if (!c) {
        KV_INFO("platform", "the machine's sleep is not heard: %s", why);
        return;
    }
    if (!dbus_add_match(c, kSleepMatch, kCall)) {
        KV_INFO("platform", "the machine's sleep is not heard: logind's signal could not be matched");
        return;
    }
    dbus_set_notify(c, [](void* user) { os_event_set(&((OsPower*)user)->event); }, p);
    p->sleep_heard = true;
    take_delay(p);
}

void answer_system(OsPower* p, DbusMessage& m) {
    if (m.kind != DbusKind::Signal || !m.member || strcmp(m.member, "PrepareForSleep") != 0 || !m.interface ||
        strcmp(m.interface, "org.freedesktop.login1.Manager") != 0)
        return;
    bool going = false;
    DbusReader r = m.reader();
    if (!r.boolean(&going)) return;
    if (going) {
        p->sleeping = true;
        p->sleep_at = time_now();
        p->asleep_from = asleep_offset();
        note(p, true, 0.0);
    } else {
        let_sleep(p); // if it was still held: the sleep came before the grace ran out
        p->sleeping = false;
        f64 asleep = asleep_offset() - p->asleep_from;
        note(p, false, asleep > 0.0 ? asleep : 0.0);
        take_delay(p); // for the next one
    }
}

void run(void* arg) {
    OsPower* p = (OsPower*)arg;
    hear_sleep(p);
    for (;;) {
        // Asleep until the main thread changes what it wants, the bus speaks, a retry is due,
        // or a sleep held for the program is to be let go.
        f64 wait = 3600.0;
        if (p->sleeping && os_handle_open(p->delay_fd)) wait = 0.05;
        f64 now = time_now();
        os_mutex_lock(&p->lock);
        bool stop = p->stop;
        for (u32 k = 0; k < 2; ++k)
            if (p->want[k] != (p->hold[k].how != How::None) && p->hold[k].retry_at > now && p->hold[k].retry_at - now < wait)
                wait = p->hold[k].retry_at - now;
        os_mutex_unlock(&p->lock);
        if (stop) break;
        os_event_wait(&p->event, wait);
        os_mutex_lock(&p->lock);
        stop = p->stop;
        os_mutex_unlock(&p->lock);
        if (stop) break;
        if (p->system) {
            DbusMessage m;
            while (dbus_next(p->system, &m)) { answer_system(p, m); dbus_message_free(&m); }
        }
        if (p->sleeping && os_handle_open(p->delay_fd)) {
            os_mutex_lock(&p->lock);
            bool ok = p->sleep_ok;
            os_mutex_unlock(&p->lock);
            if (ok || time_now() - p->sleep_at > kSleepGrace) let_sleep(p); // the machine may sleep now
        }
        if (!p->sleep_heard && time_now() >= p->system_retry) hear_sleep(p);
        reconcile(p, (u32)KeepAwake::System);
        reconcile(p, (u32)KeepAwake::Display);
    }
    for (Held& h : p->hold) release(p, h);
    let_sleep(p);
    if (p->session) dbus_close(p->session);
    if (p->system) dbus_close(p->system);
    p->session = p->system = nullptr;
}

} // namespace power_linux

using power_linux::how_name;

OsPower* os_power_start(PowerWakeFn wake, void* user, char* why, u32 cap) {
    OsPower* p = new (mem_alloc(sizeof(OsPower))) OsPower{};
    p->wake = wake;
    p->wake_user = user;
    power_linux::app_name(p->app, sizeof p->app);
    os_mutex_init(&p->lock);
    os_event_init(&p->event);
    if (!os_thread_start(&p->thread, power_linux::run, p)) {
        format(why, cap, "the power thread would not start");
        os_event_destroy(&p->event);
        os_mutex_destroy(&p->lock);
        p->~OsPower();
        mem_free(p);
        return nullptr;
    }
    return p;
}

void os_power_stop(OsPower* p) {
    if (!p) return;
    os_mutex_lock(&p->lock);
    p->stop = true;
    os_mutex_unlock(&p->lock);
    os_event_set(&p->event);
    os_thread_join(&p->thread);
    os_event_destroy(&p->event);
    os_mutex_destroy(&p->lock);
    p->~OsPower();
    mem_free(p);
}

void os_power_want(OsPower* p, bool system, const char* system_why, bool display, const char* display_why) {
    os_mutex_lock(&p->lock);
    p->want[(u32)KeepAwake::System]  = system;
    p->want[(u32)KeepAwake::Display] = display;
    format(p->why[(u32)KeepAwake::System], sizeof p->why[0], "%s", system_why);
    format(p->why[(u32)KeepAwake::Display], sizeof p->why[1], "%s", display_why);
    os_mutex_unlock(&p->lock);
    os_event_set(&p->event);
}

void os_power_state(OsPower* p, AwakeState* out) {
    os_mutex_lock(&p->lock);
    out->system  = p->held[(u32)KeepAwake::System];
    out->display = p->held[(u32)KeepAwake::Display];
    format(out->system_how, sizeof out->system_how, "%s", how_name(p->how[(u32)KeepAwake::System]));
    format(out->display_how, sizeof out->display_how, "%s", how_name(p->how[(u32)KeepAwake::Display]));
    if ((out->system_holds && !out->system) || (out->display_holds && !out->display)) format(out->why_not, sizeof out->why_not, "%s", p->why_not);
    os_mutex_unlock(&p->lock);
}

} // namespace kv

namespace kv {

u32 os_power_take(OsPower* p, PowerNote* out, u32 cap) {
    os_mutex_lock(&p->lock);
    u32 n = p->note_count < cap ? p->note_count : cap;
    for (u32 i = 0; i < n; ++i) out[i] = p->notes[i];
    for (u32 i = n; i < p->note_count; ++i) p->notes[i - n] = p->notes[i];
    p->note_count -= n;
    os_mutex_unlock(&p->lock);
    return n;
}

void os_power_sleep_ok(OsPower* p) {
    os_mutex_lock(&p->lock);
    p->sleep_ok = true;
    os_mutex_unlock(&p->lock);
    os_event_set(&p->event);
}

} // namespace kv
