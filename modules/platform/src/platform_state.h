// Korvid platform: the module's state. The module's own: everything in it is reached
// through a function in module.h or io.h (platform_io, platform_base_dir, platform_wait).
#pragma once
#include "korvid/platform/module.h"
#include "korvid/core/path.h"
#include "dispatch.h"

namespace kv {

struct PlatformState {
    IoQueue io;                               // the process's read queue, pumped by platform_pump
    PathBuf base_path;                        // the executable's directory, trailing separator
    PathBuf pref_path;                        // the per-user data directory once asked for (UserDir::Data)
    PathBuf settings_path;                    // UserDir::Settings, once asked for
    PathBuf cache_path;                       // UserDir::Cache, once asked for
    struct SettingsStore* settings = nullptr;    // platform_settings, once asked for
    struct PowerState*    power = nullptr;       // power.h: the holds, once one is taken
    struct  Pump { PlatformPumpFn fn; void* user; } pumps[KV_PLATFORM_PUMP_MAX];
    u32     pump_count = 0;
    // platform_wait's: the window's wait if one is set, else the dispatcher's (Linux and
    // Android: dispatch.h), else an event of its own (os_event_wait: to the time asked for,
    // where a condition's wait on Windows rounds up to 15.6 ms).
    PlatformWaiter waiter;
    PlatformWaits  waits;
    u32     woken = 0;      // atomic: platform_wake since the last wait took it
    // atomic: the waits that have returned. The watching thread stamps what fires with it,
    // and a wait watches again only what fired before the last return: what a pass since
    // has read (wake_watch_rearm).
    u64     wait_returns = 0;
    OsMutex wait_lock;
#if !KV_PLATFORM_DISPATCH
    OsEvent wait_event;
#endif
    // The epolls every owner's handles are in, window or none, and whose eventfd
    // platform_wake writes. Made at startup; null where the OS has none.
    Dispatch* dispatch = nullptr;
    // The watch thread: while a window's waiter is set, polling the dispatcher's inner epoll
    // alone; where there is no dispatcher, platform_wake_set's handles, once one is given.
    struct WakeWatch* watch = nullptr;
    // What each owner is watched for (watch.cc): what it stated last (platform_watch), and
    // what stands until it closes or the owner takes it back (platform_watch_add). The
    // thread is given the two together.
    // `want`: kPlatformRead and kPlatformWrite, as stated (a standing member reads, and its
    // socket's room to write is asked for by its kOsQueued flag). `queued`: that flag as the
    // owner's last push saw it.
    struct WatchMember { const void* owner; Handle h; bool standing; u8 want; bool queued; };
    Array<WatchMember> members;
    Array<Handle> push_list;   // members_push's, kept for the next
    Array<u8>     push_wants;
    Array<Handle> taken_list;  // platform_wake_set's, kept for the next
    Array<u8>     taken_wants;
    // Alerts (alert.h): the sources the last Input phase saw on entities, which the waker
    // states for a waiting loop; the waker is added when the first is seen.
    Array<Handle> alert_sources;
    bool    alert_waker = false;
    bool    ring_watched = false; // the queue's ring is in the wait (platform_ring_watch)
    // platform_stirred's: what the last wait's dispatcher reported, whether that is known
    // (the dispatcher was the wait, no window's), and the passes then, so a pass that did not
    // follow it answers true. `stirred_warned`: handles a dev build has warned of, once each.
    Array<Handle> stirred;
    Array<Handle> stirred_warned;
    bool    stirred_known = false;
    u64     passes = 0;          // platform_pump's calls
    u64     stirred_passes = 0;  // `passes` when the last wait returned
};

} // namespace kv
