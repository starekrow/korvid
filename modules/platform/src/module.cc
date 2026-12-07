#include "korvid/platform/module.h"
#include "korvid/platform/settings.h"
#include "korvid/core/format.h"
#include "korvid/core/engine.h"
#include "korvid/core/phase.h"
#include "korvid/core/log.h"
#include "korvid/core/atomic.h"
#include "korvid/core/time.h"
#include "os_paths.h"
#include "os_file.h"
#include "platform_state.h"
#include "power_internal.h"
#include "korvid/platform/power.h"
#include "wake_watch.h"
#include "platform_parts.h"
#include "korvid/platform/alert.h"

namespace kv {

namespace {

PlatformMounts g_mounts; // what platform_configure_mounts said, for the next startup

// The Work cycle (docs/design/cycles.md): in the time the cycle has, the queue admits what
// the frame's pumps held back, idle reads included, sized to that time; more while
// something went in.
void io_idle(TickContext& ctx) {
    PlatformState& s = ctx.state_as<PlatformState>();
    f64 left = ctx.time_left();
    if (left <= 0.0) return;
    if (s.io.pump_idle(s.io.idle_bytes_for(left))) ctx.more();
}

bool platform_startup(Engine&, ModuleInstance& self) {
    PlatformState* s = arena_push<PlatformState>(self.arena);
    if (!s) return false;
    self.set_state(s);
    os_mutex_init(&s->wait_lock);
    s->alert_sources.alloc = &self.general;
    s->members.alloc = &self.general;
    s->push_list.alloc = s->taken_list.alloc = &self.general;
    s->push_wants.alloc = s->taken_wants.alloc = &self.general;
    s->stirred.alloc = s->stirred_warned.alloc = &self.general;
#if KV_PLATFORM_DISPATCH
    s->dispatch = dispatch_create(&self.general);
    if (!s->dispatch) return false;
#else
    os_event_init(&s->wait_event);
#endif
    if (!os_bundle_archive() && !os_base_path(s->base_path)) {
        KV_WARN("platform", "the executable's directory is unknown; assets resolve from the working directory");
        s->base_path.clear();
    }
    if (!s->io.init(&self.general, 4096, g_mounts.io_backend)) return false;
    io_tree_attach(s->io); // its mounts are the process's tree: the regular file functions read /assets and /user through them (engine slice 16, KR58)
    // A task that finishes on the queue's workers ends a loop's wait: nobody polls for it.
    s->io.set_wake([](void* st) { platform_wake_state(*(PlatformState*)st); }, s);
    // The machine's sleep, heard by every program from the start (KR46), and keep-awake (KR47).
    s->power = power_startup(*s);
    // A program whose files are inside an archive (an Android app's package): what would
    // be assets/ beside the executable is the archive's entries under <prefix>assets/, and
    // <exe>.kpak a stored entry mounted where it lies. There is no directory to look in.
    if (const char* archive = os_bundle_archive()) {
        s->base_path.clear();
        LocalPath name;
        if (!g_mounts.none) {
            name.setf("%sassets/", kBundlePrefix);
            s->io.mount_pack(archive, name.c_str());
        }
        u64 at = 0, size = 0;
        if (g_mounts.exe_name) {
            name.setf("%s%s.kpak", kBundlePrefix, g_mounts.exe_name);
            if (io_archive_entry(archive, name.c_str(), &at, &size)) s->io.mount_pack_at(archive, at, size);
        }
        for (u32 i = 0; i < g_mounts.pack_count; ++i)
            if (!s->io.mount_pack(g_mounts.packs[i])) return false;
        if (g_mounts.assets_dir && !s->io.mount_dir(g_mounts.assets_dir)) return false;
        return true;
    }
    // What the program reads is the first mount, when there is one; the frame loop mounts
    // packs over it. In a build tree that is the output tree goldberg cooked for this
    // executable, named by <exe>.assets beside it (one line: the directory; kormake writes
    // the file). A packaged program has no such file and reads assets/ beside itself.
    LocalPath path;
    if (!g_mounts.none && platform_assets_dir(path)) s->io.mount_dir(path.c_str());
    if (g_mounts.exe_name) {
        path.setf("%s%s.kpak", s->base_path.c_str(), g_mounts.exe_name);
        if (os_path_kind(path.c_str()) == OsPathKind::File) s->io.mount_pack(path.c_str());
    }
    for (u32 i = 0; i < g_mounts.pack_count; ++i)
        if (!s->io.mount_pack(g_mounts.packs[i])) return false; // asked for by name: not having it is an error
    if (g_mounts.assets_dir && !s->io.mount_dir(g_mounts.assets_dir)) return false;
    return true;
}

void platform_shutdown(Engine& e, ModuleInstance& self) {
    PlatformState* s = self.state_as<PlatformState>();
    if (!s) return;
    platform_alerts_shutdown(e, *s); // before the watch thread goes
    if (s->pump_count) KV_WARN("platform", "%u pump hooks still added at shutdown", s->pump_count);
    wake_watch_destroy(s->watch); // the thread stopped before what it wakes goes
    s->watch = nullptr;
    s->members.free(); // what owners left watched: the thread that watched it is gone
    s->push_list.free();
    s->taken_list.free();
    s->push_wants.free();
    s->taken_wants.free();
    s->stirred.free();
    s->stirred_warned.free();
    dispatch_destroy(s->dispatch); // what it held, let go with the epoll
    s->dispatch = nullptr;
    settings_close(s->settings); // what was set, written
    s->settings = nullptr;
    power_shutdown(s->power); // what the OS was holding awake, let go
    s->power = nullptr;
    s->io.free();
    s->base_path.free();
    s->pref_path.free();
    s->settings_path.free();
    s->cache_path.free();
    io_bundle_close();
    if (s->waiter.wait) KV_WARN("platform", "a waiter still set at shutdown");
#if !KV_PLATFORM_DISPATCH
    os_event_destroy(&s->wait_event);
#endif
    os_mutex_destroy(&s->wait_lock);
}

// Alertable is not simulation state: what an alerted entity reads is from outside the run.
constinit const FieldDesc k_alertable_fields[] = {KV_FIELDS(Alertable, source, alerts)};
constinit const ComponentDesc k_components[] = {KV_COMPONENT(Alertable, k_alertable_fields, CompCosmetic)};
constinit const FieldDesc k_alerted_fields[] = {KV_FIELDS(Alerted, entity, source)};
constinit const FieldDesc k_woke_fields[] = {KV_FIELDS(SystemWoke, asleep)};
constinit const EventTypeDesc k_events[] = {
    KV_EVENT_EX(Alerted, k_alerted_fields, EvStaleOk), // a source closed, or an entity gone, since: dropped
    KV_EVENT(SystemSleeping),
    KV_EVENT_EX(SystemWoke, k_woke_fields, 0),
};
constinit const CliMountDesc k_mounts[] = {
    {.path = "/dev", .list = platform_dev_list, .describe = platform_dev_describe},
    {.path = "/assets", .list = platform_assets_list, .describe = platform_assets_describe, .read = platform_assets_read},
    {.path = "/user", .list = platform_user_list, .describe = platform_user_describe, .read = platform_user_read},
};

constinit const SystemDesc k_systems[] = {
    {.name = "platform.alerts", .phase = Phase::Input, .fn = platform_alerts, .writes = "*[Alertable].Alertable", .emits = "Alerted",
     .main_thread = true, .runs = RunWhen::Always},
    {.name = "platform.power", .phase = Phase::Input, .fn = power_pump, .emits = "SystemSleeping, SystemWoke", .main_thread = true,
     .runs = RunWhen::Always},
    {.name = "platform.io_idle", .phase = Phase::Work, .fn = io_idle, .main_thread = true}, // the full name: nothing to intern
};

} // namespace

KV_MODULE_DEFINE(platform_module) = {
    .name     = "platform",
    .events   = k_events,
    .components = k_components,
    .systems  = k_systems,
    .mounts   = k_mounts,
    .startup  = platform_startup,
    .shutdown = platform_shutdown,
    .memory   = {.reserve = 64 * 1024},
};

static PlatformState* state(Engine& e) {
    return engine_module_state_as<PlatformState>(e, "platform");
}

void platform_configure_mounts(const PlatformMounts& mounts) { g_mounts = mounts; }

void platform_pump(Engine& e) {
    PlatformState* s = state(e);
    if (!s) return;
    ++s->passes; // a pass: platform_stirred's answer is the last wait's only in the first after it
    for (u32 i = 0; i < s->pump_count; ++i) s->pumps[i].fn(e, s->pumps[i].user);
    s->io.pump();
}

bool platform_pump_add(Engine& e, PlatformPumpFn fn, void* user) {
    PlatformState* s = state(e);
    if (!s) { KV_ERROR("platform", "module not started"); return false; }
    if (s->pump_count == KV_PLATFORM_PUMP_MAX) { KV_ERROR("platform", "too many pump hooks"); return false; }
    s->pumps[s->pump_count++] = {fn, user};
    return true;
}

void platform_pump_remove(Engine& e, PlatformPumpFn fn, void* user) {
    PlatformState* s = state(e);
    if (!s) return;
    for (u32 i = 0; i < s->pump_count; ++i) {
        if (s->pumps[i].fn != fn || s->pumps[i].user != user) continue;
        for (u32 j = i + 1; j < s->pump_count; ++j) s->pumps[j - 1] = s->pumps[j]; // keeps the order
        --s->pump_count;
        return;
    }
}

namespace {
PlatformWoken wait_body(PlatformState* s, f64 seconds) {
    // Which handles stirred is known when the dispatcher is the wait. Under a window's
    // wait it is not: platform_stirred looks into the inner epoll when asked.
    s->stirred.clear();
    s->stirred_known = s->dispatch && !s->waiter.wait;
    // A wake that came before the wait began ends it at once. What woke it has not been
    // read yet (the pass after this one reads it), so nothing is watched again here.
    if (atomic_exchange(&s->woken, 0u, MO_ACQ_REL)) { ++s->waits.woken; return PlatformWoken::Wake; }
    // A wait that waits: what fired before the last wait returned has been read since.
    if (s->watch) wake_watch_rearm(s->watch, atomic_load(&s->wait_returns, MO_ACQUIRE));
    int ended = s->waiter.wait ? s->waiter.wait(s->waiter.user, seconds) : -1;
    bool stirred = false;
    if (ended < 0) {
        // No window to wait on: the dispatcher (or the event), till woken, a handle stirs, or
        // the time is up. A wake already taken leaves its write in the eventfd (or its set
        // in the event): that ends one wait early, and the loop waits out the rest. With a
        // window's waiter set (one that answered -1: closed) the dispatcher waits on its
        // outer epoll, which has the eventfd and the inner, and so the handles too.
        f64 until = time_now() + seconds;
        for (;;) {
            if (atomic_load(&s->woken, MO_ACQUIRE)) break;
            f64 left = until - time_now();
            if (left <= 0.0) break;
#if KV_PLATFORM_DISPATCH
            bool woke = false;
            if (dispatch_wait(s->dispatch, left, &woke)) {
                for (Handle h : dispatch_stirred(s->dispatch)) s->stirred.push(h);
                stirred = true;
                break;
            }
#else
            os_event_wait(&s->wait_event, left);
#endif
        }
        ended = 0;
    }
    // A handle that stirred is counted as a wake, as the watch thread's platform_wake is.
    if (atomic_exchange(&s->woken, 0u, MO_ACQ_REL) || stirred) { ++s->waits.woken; return PlatformWoken::Wake; }
    if (ended > 0) { ++s->waits.window; return PlatformWoken::Window; }
    ++s->waits.timed;
    return PlatformWoken::Time;
}
} // namespace

PlatformWoken platform_wait(Engine& e, f64 seconds) {
    PlatformState* s = state(e);
    if (!s) { if (seconds > 0.0) time_sleep(seconds); return PlatformWoken::Time; }
    if (seconds <= 0.0) return PlatformWoken::Time; // no wait: a wake stays for the next
    print_flush_lines(); // nothing printed sits in a buffer while the loop sleeps
    ++s->waits.waits;
    PlatformWoken why = wait_body(s, seconds);
    s->stirred_passes = s->passes;
    atomic_add_fetch(&s->wait_returns, (u64)1, MO_RELEASE);
    return why;
}

void platform_wake(Engine& e) {
    if (PlatformState* s = state(e)) platform_wake_state(*s);
}

// The platform's own queue's ring, in the wait while reads are in flight on it (a stated
// watch, its owner the queue). True when reads are in flight and nothing will say when
// they land: a ring with no descriptor.
static bool platform_ring_watch(Engine& e, PlatformState& s) {
    Handle h = s.io.in_flight ? s.io.wake_handle() : Handle{};
    bool want = os_handle_open(h) && platform_watches_kind(e, OsKind::Ring);
    if (want != s.ring_watched) {
        s.ring_watched = want;
        PlatformWatch w(e);
        if (want) w.add(h);
        platform_watch(e, &s.io, w);
    }
    return s.io.in_flight && !want;
}

f64 platform_idle_time(Engine& e, f64 most) {
    f64 wait = most;
    f64 now = time_now();
    if (e.wake_due > 0.0 && e.wake_due - now < wait) wait = e.wake_due - now;
    bool ask = e.wakers_polled != 0;
    if (PlatformState* s = state(e)) {
        // A request queued moves only when the pump runs; a completion not yet taken is
        // somebody's to take on the next pass. Tasks wake the loop themselves, and a read on
        // a ring with a descriptor is heard by it, which is in the wait while one is out:
        // only a ring with none is asked about soon.
        if (s->io.queued.len || s->io.completed_count()) ask = true;
        if (platform_ring_watch(e, *s)) ask = true;
        if (s->members.len && platform_members_interest(e, *s)) ask = true; // standing members that cannot be heard

    }
    if (ask && wait > kPlatformSoon) wait = kPlatformSoon;
    return wait;
}

void platform_wake_state(PlatformState& st) {
    PlatformState* s = &st;
    // A wake that finds one already set does nothing: the wait it is meant to end sees the
    // flag before it sleeps, or has been ended already by the wake that set it.
    if (atomic_exchange(&s->woken, 1u, MO_ACQ_REL)) return;
    // The eventfd (or the event) stays written for a wait that has yet to begin, so nothing
    // is missed between a waiter's check and its wait. The lock keeps the window's waiter
    // from being cleared while it is called.
#if KV_PLATFORM_DISPATCH
    dispatch_wake(s->dispatch);
#else
    os_event_set(&s->wait_event);
#endif
    os_mutex_lock(&s->wait_lock);
    if (s->waiter.wake) s->waiter.wake(s->waiter.user);
    os_mutex_unlock(&s->wait_lock);
}

void platform_set_waiter(Engine& e, const PlatformWaiter* w) {
    PlatformState* s = state(e);
    if (!s) return;
    bool was = s->waiter.wait != nullptr;
    os_mutex_lock(&s->wait_lock);
    s->waiter = w ? *w : PlatformWaiter{};
    os_mutex_unlock(&s->wait_lock);
    // The dispatcher holds every handle, window or none. Under a window the eventfd leaves
    // its inner epoll, and the watch thread polls that epoll's one descriptor, waking the
    // window's wait when a handle is ready; with none, the thread goes.
    bool now = s->waiter.wait != nullptr;
    if (!s->dispatch || was == now) return;
    dispatch_window(s->dispatch, now);
    if (now) {
        if (!s->watch) s->watch = wake_watch_create(*s);
        Handle inner = dispatch_handle(s->dispatch);
        if (!s->watch || !wake_watch_set(s->watch, s, &inner, nullptr, 1))
            KV_ERROR("platform", "the watch thread could not be made: a handle that stirs under the window wakes nothing");
    } else {
        wake_watch_destroy(s->watch);
        s->watch = nullptr;
    }
}

bool platform_watches_kind(Engine&, OsKind kind) { return wake_watch_supported() && wake_watch_takes(kind); }

// Where the watch thread can, so can the dispatcher (Linux: both are there).
bool platform_watches_write(Engine&) { return wake_watch_supported() && wake_watch_writes(); }

bool platform_wake_set(Engine& e, const void* owner, const Handle* handles, const u8* wants, u32 n) {
    PlatformState* s = state(e);
    if (!s || !wake_watch_supported()) return false;
    // Only what this OS can watch is held. A handle of another kind is the caller's
    // mistake (platform_watches_kind says beforehand): named, left out, and the answer
    // false, so the owner asks to be woken by the clock as it would with no watch.
    Array<Handle>& taken = s->taken_list;
    Array<u8>& taken_wants = s->taken_wants;
    taken.clear();
    taken_wants.clear();
    bool writes = wake_watch_writes();
    bool all = true;
    for (u32 i = 0; i < n; ++i) {
        if (!os_handle_open(handles[i])) continue;
        if (!wake_watch_takes(os_handle_kind(handles[i]))) {
            KV_ERROR("platform", "platform_wake_set: a %s handle cannot wake a waiting loop on this OS; it is not watched",
                     os_kind_name(os_handle_kind(handles[i])));
            all = false;
            continue;
        }
        u8 w = wants ? wants[i] : kPlatformRead;
        if (!writes) w &= (u8)~kPlatformWrite; // never asked for here (PlatformWatch says soon): kept from the OS that cannot
        if (!w) continue;
        taken.push(handles[i]);
        taken_wants.push(w);
    }
    // The dispatcher, window or none, with no limit but the process's descriptors.
    if (s->dispatch) return dispatch_set(s->dispatch, owner, taken.data, taken_wants.data, taken.len) && all;
    // No dispatcher here: the watch thread, 64 in every owner's sets together.
    if (!s->watch) {
        if (!taken.len) return all; // nothing to forget, and no thread for nothing
        s->watch = wake_watch_create(*s);
        if (!s->watch) return false;
    }
    return wake_watch_set(s->watch, owner, taken.data, taken_wants.data, taken.len) && all;
}

bool platform_stirred(Engine& e, Handle h) {
    if (!os_handle_open(h)) return false;
    PlatformState* s = state(e);
    if (!s || !s->dispatch) return true; // no dispatcher: cannot tell
    if (!s->stirred_known || s->passes != s->stirred_passes + 1) {
        // Not the pass after the dispatcher's wait (a window's wait, a tick that asked for
        // more, an idle pass's wakers before its wait): its inner epoll is looked into once,
        // with no time, for this pass. One syscall in place of whatever the caller would
        // have tried. An eventfd write it takes (with no window) belongs to a wake whose
        // flag the next wait still sees.
        s->stirred.clear();
        if (dispatch_look(s->dispatch))
            for (Handle x : dispatch_stirred(s->dispatch)) s->stirred.push(x);
        s->stirred_known = true;
        s->stirred_passes = s->passes - 1;
    }
    for (Handle x : s->stirred) if (x == h) return true;
    if (!dispatch_want(s->dispatch, h)) {
        // Never waited on: nothing would have said. True, so the caller looks.
#if KV_DEV || KV_DEBUG
        bool warned = false;
        for (Handle x : s->stirred_warned) if (x == h) { warned = true; break; }
        if (!warned) {
            s->stirred_warned.push(h);
            KV_WARN("platform", "platform_stirred asked of a %s the loop does not wait on: true, as it cannot tell", os_kind_name(os_handle_kind(h)));
        }
#endif
        return true;
    }
    return false;
}

PlatformWaits platform_waits(Engine& e) {
    PlatformState* s = state(e);
    return s ? s->waits : PlatformWaits{};
}

IoQueue* platform_io(Engine& e) {
    PlatformState* s = state(e);
    return s ? &s->io : nullptr;
}

const char* platform_user_dir(Engine& e, UserDir which, const char* org, const char* app) {
    PlatformState* s = state(e);
    if (!s) return "";
    PathBuf& out = which == UserDir::Settings ? s->settings_path : which == UserDir::Cache ? s->cache_path : s->pref_path;
    if (out.empty()) {
        if (!os_user_dir(which, org ? org : "korvid", app ? app : "korvid", out)) {
            out.clear();
            return "";
        }
        KV_INFO("platform", "%s directory %s", which == UserDir::Settings ? "settings" : which == UserDir::Cache ? "cache" : "data", out.c_str());
    }
    return out.c_str();
}


const char* platform_base_dir(Engine& e) {
    PlatformState* s = state(e);
    return s ? s->base_path.c_str() : "";
}

bool platform_exe_dir(PathBuf& out) { return os_base_path(out); }
bool platform_user_dir_at(UserDir which, const char* org, const char* app, PathBuf& out) {
    if (!os_user_dir(which, org ? org : "korvid", app ? app : "korvid", out)) {
        out.clear();
        return false;
    }
    return true;
}

bool platform_assets_dir(PathBuf& out) {
    LocalPath base, exe, path;
    if (!os_base_path(base)) return false;
    if (os_exe_name(exe)) {
        path.setf("%s%s.assets", base.c_str(), exe.c_str());
        IoBytes named;
        if (os_path_kind(path.c_str()) == OsPathKind::File && io_read_file(path.c_str(), &named)) {
            usize n = 0;
            while (n < named.size && named.data[n] != '\n' && named.data[n] != '\r') ++n;
            out.set((const char*)named.data, n);
            named.free();
            if (n && os_path_kind(out.c_str()) == OsPathKind::Dir) return true;
            KV_WARN("platform", "%s names '%s', which is not a directory: the assets were not cooked (build the program, or run goldberg cook)", path.c_str(), out.c_str());
            return false;
        }
    }
    out.setf("%sassets", base.c_str());
    return os_path_kind(out.c_str()) == OsPathKind::Dir;
}


} // namespace kv
