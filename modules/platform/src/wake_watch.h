// Korvid platform: the thread that watches sockets for platform_wake_set (KR26), behind a
// seam each OS fills (posix/wake_watch_posix.cc; win32/wake_watch_win32.cc). module.cc owns the state and calls these from the loop's thread.
#pragma once
#include "korvid/platform/module.h"
#include "platform_state.h"
#include "os_handle_table.h"

namespace kv {

// What the watching thread calls when a socket can be read: platform_wake, given the state.
void platform_wake_state(PlatformState& s);

// Under PlatformWatch (watch.cc): the handles `owner` wants the loop woken by, replacing
// what it said before; none (n 0) forgets it. With no window's waiter set, the dispatcher
// holds them (dispatch.h), with no limit. Under a window, or where there is no dispatcher,
// the platform watches every owner's from one thread of its own, blocked in poll (WSAPoll on
// Windows), started when the first handle is given, which calls platform_wake when one can
// be read. False where the thread's sets pass 64 handles or the thread cannot be had. A handle of a kind this OS cannot watch
// (platform_watches_kind) is an error, logged with its kind: left out, the rest watched,
// and the answer false. PlatformWatch::add asks first, so it never gives one.
bool platform_wake_set(Engine& e, const void* owner, const Handle* handles, const u8* wants, u32 n);
// Whether a handle of this kind can be watched here: a socket everywhere; a pipe or a
// notify descriptor on POSIX only (Windows' watch is WSAPoll, which takes sockets).
bool platform_watches_kind(Engine& e, OsKind kind);
// Whether a socket can be watched for room to write (kPlatformWrite) here, by the dispatcher
// and the watch thread alike: Linux and Android. Elsewhere a socket with output queued is
// asked about soon.
bool platform_watches_write(Engine& e);
// Standing members (watch.cc): those closed since are let go; a socket whose kOsQueued flag
// changed since its owner's last push is pushed again, asking for room to write or no
// longer; and true if one asks to be looked at again soon: a kind the thread cannot watch,
// or a socket with output queued where the OS cannot watch for room. platform_idle_time
// asks before each wait.
bool platform_members_interest(Engine& e, PlatformState& s);
// The waiter was set or cleared (platform_set_waiter): every owner's handles leave the side
// that held them (the dispatcher when `from_watch` is false, the watch thread when true) and
// go to the other. In practice once, at platform_hid's startup.
void platform_members_move(Engine& e, PlatformState& s, bool from_watch);

bool       wake_watch_supported();
// Whether the thread takes kPlatformWrite: poll's POLLOUT. Not on Apple's kevent path nor
// Windows' (written for, not built: Events slice 8).
bool       wake_watch_writes();
// Whether a handle of this kind can be watched here: wake_watch_set is given only those.
bool       wake_watch_takes(OsKind k);
// Whether the handle has something to read now, asked of the OS without waiting: data, a
// connection to accept, or the end. False for a handle that is not open, and for a kind
// that is never read (a file, a process). Any kind that can be, whether or not the
// watching thread can take it: this is how a pipe on Windows is looked at.
bool       wake_watch_readable(Handle h);
// Null when the OS cannot watch. The thread starts at the first socket given.
WakeWatch* wake_watch_create(PlatformState& s);
void       wake_watch_destroy(WakeWatch* w); // stops and joins the thread
// `wants`: each handle's interest (kPlatformRead, kPlatformWrite); null for read alone.
bool       wake_watch_set(WakeWatch* w, const void* owner, const Handle* fds, const u8* wants, u32 n);
// Watches again what woke the thread before the wait numbered `returned` returned (the
// platform's wait_returns now): a pass has run since, and read it. What fired after (in
// the pass, or in this very wait) stays out till the wait after: rearming it unread would
// fire it again, and end that wait for nothing.
void       wake_watch_rearm(WakeWatch* w, u64 returned);
// The thread's passes so far: one each time its wait returns. For a test that a pass is not
// spent on nothing (a number polled that no entry names any longer). Any thread.
u64        wake_watch_passes(WakeWatch* w);

} // namespace kv
