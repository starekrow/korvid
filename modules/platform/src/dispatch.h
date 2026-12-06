// Korvid platform: the dispatcher (docs/PRDs/Events-Slice-2-PRD.md). One epoll for a
// platform, made at its startup, holding every handle every owner watches, and an eventfd
// that platform_wake writes: platform_wait with no window's waiter is one epoll_pwait2 on
// it, woken by what it waits on, with no thread between. Linux and Android; elsewhere
// dispatch_create gives none and the platform waits as before (slice 8).
#pragma once
#include "korvid/platform/module.h"
#include "korvid/core/memory.h"

#if defined(__linux__)
#define KV_PLATFORM_DISPATCH 1
#else
#define KV_PLATFORM_DISPATCH 0
#endif

namespace kv {

struct Dispatch;

// Null where the OS has none, or where epoll or the eventfd could not be made (logged).
// `alloc` holds its tables. The loop's thread, as every call here but dispatch_wake.
Dispatch* dispatch_create(Allocator* alloc);
void      dispatch_destroy(Dispatch* d);
// What `owner` is watched for now, replacing what it said before; none (n 0) forgets it.
// `wants`: each handle's interest (kPlatformRead, kPlatformWrite), null for read alone.
// Each handle is held once however many owners give it, for what they want between them
// (a change is an EPOLL_CTL_MOD), and leaves the epoll when the
// last lets it go, or when it is closed (os_handle_release takes it out first, on any
// thread). A handle the epoll refuses for being always ready (a regular file, /dev/null
// on stdin) is reported by every wait, as poll would. False if one could not be added.
bool      dispatch_set(Dispatch* d, const void* owner, const Handle* handles, const u8* wants, u32 n);
// Ends the wait under way, or the next one: the eventfd written. Any thread. The caller
// writes once for each wake its own flag did not already hold.
void      dispatch_wake(Dispatch* d);
// Waits up to `seconds` for a handle to stir or the eventfd to be written: epoll_pwait2,
// to the nanosecond the kernel keeps; on a kernel before 5.11, epoll_wait with the time
// rounded up to a whole millisecond (never cut short). *woke is set when the eventfd was
// written (and drained). Returns how many handles stirred, each in dispatch_stirred until
// the next wait.
u32       dispatch_wait(Dispatch* d, f64 seconds, bool* woke);
// The handles the last wait reported. Valid until the next.
Span<const Handle> dispatch_stirred(Dispatch* d);
// The handles held now (each once), for a test.
u32       dispatch_held(Dispatch* d);
// What the epoll is asked about `h` for (kPlatformRead, kPlatformWrite); 0 if not held. A test's.
u8        dispatch_want(Dispatch* d, Handle h);
// The epoll_wait fallback, forced (a test: no kernel here lacks epoll_pwait2). Process-wide.
void      dispatch_force_ms(bool on);

} // namespace kv
