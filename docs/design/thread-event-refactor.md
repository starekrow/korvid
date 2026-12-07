# Threads and events: one place to wait

Dec 6, 2026. A survey of how the engine waits on the OS (threads, wakes, files, sockets,
children, timers), what has crept in through per-subsystem work, and a proposal: one
dispatcher under `platform_wait`, on epoll on Linux, with the io_uring registered in it.
Nothing is built yet. This record is the survey, the numbers, the design proposed and the
order to build it in.

**Principles:** [8. Numbers or it didn't happen](../principles.md#8-numbers-or-it-didnt-happen)
for the measurements below and the ones each slice owes,
[10. Say it once](../principles.md#10-say-it-once) for ten wait loops becoming one,
[9. Minimize dependencies, especially from outside](../principles.md#9-minimize-dependencies-especially-from-outside)
for what the window library is trusted with.

Linux is the subject. Other OSes are side notes, marked as such. Items marked *suspected*
were read as likely and not confirmed.

## What was done

Core, platform, net, the frame loop and the I/O queue were read whole where they wait.
platform_hid, audio, the renderers, http, net_tls, D-Bus, power, settings, the tool loop
and goldberg were read by two helpers with the same questions. `ticker` (dev build,
Wayland, `--hidden --pacing demand`) was run idle and with a CLI line sent every 10 ms,
with per-thread context switches from `/proc` and, in a separate run, `strace -f -ttt`.
The latencies are from the run without strace; the syscall counts from the run with it.

## What is healthy

- **An idle program is idle.** 28 threads, about 20 of them the engine's (15 job workers
  on this machine, the watch thread, the power and D-Bus threads) and the rest SDL's, GTK's
  and libdecor's. The main thread wakes about 4 times a second, all of it the 250 ms
  heartbeat. A job worker wakes less than once a second.
- **The job pool** (`core/src/job.cc`): one atomic add a chunk, a spin before a sleep, a
  batch on its caller's stack. Nothing here to change.
- **Audio's realtime path**: SPSC rings and atomics, no lock and no allocation in the
  engine's code on the device's thread.
- **The handshakes between threads are right.** The net thread, the handshake thread,
  http's files thread, D-Bus, settings and the lookups were each checked for a missed
  wake and for lock order. None was found.

## Measured: one socket event

A CLI line every 10 ms, to a loop asleep in `platform_wait`:

| | |
|---|---|
| round trip, p50 / p99 | 0.48 / 0.87 ms |
| round trip, lines back to back | 0.06 ms p50 |
| thread wakeups per line | about 5: the watch thread 2, main 1.7, a Wayland reader 1.3 |
| main thread's syscalls per line | about 37, 22 of them `poll` or `ppoll` with no time |

The path, in order, from the trace:

1. The watch thread's `poll` returns for the socket (`posix/wake_watch_posix.cc`).
2. `platform_wake_state` sets the `OsEvent`, which nobody waits on while a window is
   open, then calls the window's `wake` under `wait_lock`: `SDL_PushEvent`.
3. SDL's Wayland wake writes 12 bytes to the compositor on the display's socket.
4. The compositor answers. A second thread that reads the display's socket takes the
   answer and wakes main with a futex.
5. Main pumps SDL three times, about six zero-time polls each: once to decide, then
   twice inside `SDL_WaitEventTimeout` before the loop sleeps again (the window hidden, so
   the frame body never runs; Events slice 1 traced it). The CLI calls `accept4` on both
   listeners, both `EAGAIN`, then reads the line.
6. The tick wakes a job worker. The next wait rearms the socket by a byte down the watch
   thread's pipe, which wakes it to build its poll set again.

A socket of the program's own reaches its loop by way of another process. In the same
wait as the display's descriptor it would be one wakeup.

## What has crept in

### The loop does not wait on descriptors

`platform_wait` waits in the window's wait (`SDL_WaitEventTimeout`) or, with no window,
an `OsEvent`. Everything else is brought to it by a thread: the watch thread, for up to 64
handles, readable only. What that thread cannot say becomes `kPlatformSoon`, a 4 ms poll:

- a socket with output queued (`kOsQueued`), since nothing waits for writable;
- a half-closed CLI session still owed output;
- a 65th handle;
- a read queued or in flight on the I/O queue.

### The ring is polled

Every `io_ring_enter` is `(ring, 0)`, and the ring's descriptor is in no wait. A file
read in flight caps an idle wait at 4 ms and is collected at the pump after. The tool
loop is harder on it: while any read is out it ticks every pass and sleeps 0.1 ms between
(`tool/src/tool.cc`, the `time_sleep(0.0001)`), a full `engine_frame` at up to 10,000 a
second, though the comment above says the workers wake the loop.

`ring_open` opens and sizes each file on the main thread inside the pump, and a read from
a hot cache runs its whole copy inside the submit ([idle.md](idle.md) says so): up to
`bytes_per_pump`, 8 MB, of copying in a frame.

### Two socket stacks

`NetSocket` with the watch thread (the CLI, asset_live, goldberg, D-Bus), and the net
thread with `net_wait_many` and streams (http, TLS). [net.md](net.md), Decided, already
moves the first three onto the second; they have not moved. The net thread builds its
poll list afresh every pass and `poll` scans it: a cost per pass that grows with the
connections held, not with the ones that stirred.

### Continuous pacing hears none of it

Under `Pacing::Continuous` the frame loop never calls `platform_wait`, `engine_wake` or
`platform_idle_time`. Wakers and `engine_want_wake_at` are served only because frames
come round. Standing members that closed are let go in `platform_idle_time`, so there
they are never let go.

### The same thing written many times

- About ten wait loops: the watch thread, `net_wait_many`, the single-descriptor helpers
  in `net_posix.cc`, `Process::wait`, and condition or event loops in the io tasks, http's
  files thread, settings, power and D-Bus.
- Two wake descriptors (the watch thread's pipe, `NetWaker`), three ways to sleep and be
  woken (a flag and a condition; a sleeping/work pair of atomics; an `OsEvent`), and seven
  or more inbox and outbox lists each under a mutex of its own.
- A thread for each D-Bus connection, and a power thread started at every program's
  startup which opens the system bus: two threads in every Linux program to hear that the
  machine will sleep. A detached thread for each DNS lookup, with no limit on those alive
  (only on those abandoned, `kNetLookupsLeft`).
- No thread has a name the OS knows. `top -H` shows twenty threads called `ticker`.

### Events that cross many threads

| event | hops before the game sees it |
|---|---|
| a socket readable (above) | watch thread, compositor, Wayland reader, main |
| an https connect by name | lookup helper, net, handshake, net, main |
| a download landing in a file | net, files, net, main; and net to files and back for every 64 KiB |
| the machine about to sleep | D-Bus thread, power thread, main |

One download's `fsync` holds every other transfer's file work, since http has one files
thread.

### Timeouts in place of wakes

| where | period |
|---|---|
| `http_provider_stop`, waiting for the guest to stop | 0.2 ms, 5 s at most |
| net_tls's loader (`g_loading`) | a spinlock that sleeps 0.5 ms |
| goldberg headless, idle | 2 ms (500 a second) |
| goldberg's task, to notice a cancel | 50 ms |
| power, while a sleep is held off | 50 ms |
| `Process::wait` with nothing to poll | 1 ms |
| `net_now.cc`, `net_datagram.cc` with no deadline | 250 ms slices, for nothing |
| the Metal renderer's wait for a frame (macOS) | 0.5 ms |
| the window's wait on Android and iOS | a 4 ms sleep; `wake` is empty |
| another window's acquire that missed | 4 ms |

Every `poll` timeout is rounded up to a whole millisecond, so a wait for the next tick
comes up to 1 ms late.

### Shutdown and safety

- Joins with no bound, or a long one: power's stop (several calls of 2 s each on a bus
  that has gone), `dbus_close` (5 s for each write queued), http's files thread behind an
  `fsync`, the tool's `reap_tasks`, `settings_close`.
- The audio command mutex is held on the main thread across a stream's decode and its
  allocation, and a worker's `audio_play` waits behind it.
- ~~*Suspected:* a watched descriptor closed and its number given out again while the
  watch thread is in `poll` makes it spin.~~ Struck by a test (Events slice 1, EV8:
  `platform_tests`, "a number given out again"). A `poll` under way holds the file it was
  given, not the number, so it never sees the new one; when it returns for the old one, the
  pass that follows builds its set from each handle's value now, and a closed handle has
  none. One pass, then sleep. The test fails, at about 78,000 passes in 50 ms, if the stale
  number is polled.
- **Measured:** `SDL_WaitEventTimeout` does fall back to waking every millisecond with a
  gamepad open: main wakes about 930 times a second idle on Wayland and 950 on X11, where it
  wakes 4 with none (Events slice 1, EV9: `tools/wake-numbers.sh --pads`, a virtual gamepad
  by uinput). With no window shown and no gamepad the wait holds, on both. A game with a
  gamepad plugged in does not sleep: one of slice 3's reasons.

## The proposal

`PlatformWatch` and `platform_watch_add` are the right way to say it and do not change:
an owner says what it waits on, and how it is heard is the platform's business. What
changes is underneath. The loop's thread owns the wait.

### A dispatcher under `platform_wait`

One epoll instance, the loop's thread's. `platform_wait` is `epoll_wait`. In it:

| what | as |
|---|---|
| the display's connection | the descriptor the window library gives (below) |
| a socket, a listener | read interest; write interest while output is queued |
| a child's pipes and its exit | the pipes, and the pidfd |
| an `FsWatcher` | inotify's descriptor |
| the I/O queue's ring | the io_uring's own descriptor, readable when a completion waits |
| a wake from another thread | one eventfd: `platform_wake` |
| a time | the wait's own timeout, by `epoll_pwait2` where the kernel has it (5.11), so a deadline is not rounded to a millisecond |

What goes: the watch thread, its pipe, the rearm by `wait_returns`, the 64 handles, and
every `soon()` that stands for writable or for a read in flight. What `platform_idle_time`
still asks about soon is what truly cannot be watched, which on Linux is a polled
`FsWatcher` root and little else.

epoll, and not the io_uring as the reactor: epoll is on every kernel the engine runs on,
is allowed where a sandbox refuses io_uring, and is kqueue's shape on macOS. The ring
stays what it is, the file backend, and gains two things: `IOSQE_ASYNC` on reads so a
hot one is copied off the main thread, and the open and the size as ring operations
(`OPENAT`, `STATX`) linked ahead of the read, so `ring_open` blocks nothing.

### The window

The window library owns the display's descriptor and its wait. Two ways:

1. **Wait on its descriptor ourselves.** SDL gives the display through a window's
   properties, and the display gives its descriptor. The loop waits in epoll and pumps
   SDL when it fires. This is the one that takes the compositor out of a socket's path.
   Not verified: whether SDL's own reading of that descriptor (the second thread in the
   trace) lets a wait outside it see every event. That is the first thing to build and measure.
2. **Keep the window's wait.** The watch thread stays, on epoll, with write interest and
   no limit of 64, and the wake still goes by the compositor. Less won, nothing risked.

X11 gives its connection's descriptor the same way and has no reader thread of its own.

### The net thread stays, as a second dispatcher

[net.md](net.md)'s reason holds: TLS records, HTTP parsing and a download's writes must
not cost a frame. It becomes an instance of the same dispatcher in place of
`net_wait_many`, registering a socket once and hearing only those that stir. Into it go
the handshakes' sockets (the handshake thread then exists for CPU alone, or goes to the
task workers), and D-Bus's connections, which need a wait and no thread. `NetWaker` and
the watch thread's pipe become the dispatcher's one wake.

The CLI, asset_live and goldberg move onto streams as already decided. That leaves one
socket stack.

### Threads that stay, and why

| thread | why it is one |
|---|---|
| job workers | the tick's parallel work |
| the audio device's | the OS's, in its realtime class |
| the I/O queue's task workers | work that blocks and has no other form: `fsync`, `getaddrinfo`, a child run to its end |
| the net thread | above |
| `tool_task` | a straight-line function that lives as long as the run ([waiting.md](waiting.md)) |

DNS moves to the task workers, in a lane with a limit, in place of a thread for each
lookup; this reverses "a helper of the platform's" in net.md's Decided, and wants the
owner's word. http's file work moves to the same workers, a task per step, so one
`fsync` holds one download. The power thread goes: its bus is a connection on a
dispatcher and its notes are read at the pump.

Side notes for the other OSes. None changes the shape.

- **Windows**: the dispatcher is a completion port. A window needs its thread (it has
  one), which posts to the port in place of setting an event. A child's pipes, opened
  overlapped, are heard at last ([waiting.md](waiting.md), Not done).
- **macOS, iOS**: kqueue, with the main run loop as the thing that wakes it or is woken
  by it. The window's events must be taken on the main thread and the loop is already there.
- **Android**: the looper has a wake pipe the window's `wait` does not use. Using it ends
  the 4 ms sleep before any dispatcher exists.

### What it should buy

To be measured by each slice, against the numbers above:

- a socket event: about 5 wakeups to 1, about 37 main-thread syscalls to under 10, and
  the idle round trip toward the 0.06 ms the back-to-back case shows;
- a file read finishing while the loop is idle: heard at once, not within 4 ms;
- three to five fewer threads in a program that does nothing with them;
- one wait loop to port to an OS, not ten.

## Slices

Each is a change that stands alone and is measured with `ticker` and the CLI line as above.

1. **What needs no dispatcher.** Threads named for the OS. An event for
   `http_provider_stop` and a mutex for net_tls's loader. `engine_wake` and the letting-go
   of closed members under continuous pacing. No `os_event_set` while a window's waiter is
   set. The CLI accepts when its listener stirred. The tool loop waits while a read is out.
   Android's and iOS's `wake`.
   ([Events Slice 1](../PRDs/Events-Slice-1-PRD.md), which moves three of these to later
   slices and says why.)
2. **The dispatcher, with no window** (tools, tests, goldberg headless): epoll under
   `platform_wait`, the eventfd, write interest, the ring's descriptor. The watch thread
   stays for programs with a window.
   ([Events Slice 2](../PRDs/Events-Slice-2-PRD.md), which also puts the watch thread on the dispatcher.)
3. **The window in it** (way 1 above), or the record of why not. With it, one pump a pass
   (Events slice 1's EV5, moved here): the frame body's second pump under a shown window,
   and SDL's own two inside its wait.
   ([Events Slice 3](../PRDs/Events-Slice-3-PRD.md), with a probe of the open question first.)
4. **The ring off the main thread**: `IOSQE_ASYNC`, the open and size as ring operations.
5. **The net thread on the dispatcher**; the handshake thread's sockets with it.
6. **One socket stack**: the CLI, asset_live, goldberg on streams; D-Bus and power on a
   dispatcher with no thread of their own.
7. **Blocking work to the task workers**: DNS, http's files.
8. **Windows and macOS**, each in the slice that ports it.

## Open questions

- Does a wait outside SDL on the display's descriptor see every event, on Wayland, with
  SDL's reader thread running? Slice 3 answers it.
- Does the frame loop under continuous pacing gain anything from the dispatcher beyond
  slice 1's fixes? It is paced by the present; the pump after it would find the same
  things by one `epoll_wait` with no time.
- DNS on the task workers against a helper of its own: the owner's to decide.
- ~~The two *suspected* items above want confirming or striking before slice 2 changes the
  code they are in.~~ Done in Events slice 1: the watch's spin struck, the gamepad's
  millisecond wakes confirmed.
