# Events Slice 3 — The window in the wait

Dec 6, 2026 · reviewed Dec 6 (see Decided) · not started

## Goal and exit criteria

The third slice of [docs/design/thread-event-refactor.md](../design/thread-event-refactor.md)
(slice 3 of its eight). On Linux, a program with a window waits in the dispatcher's own
`epoll_pwait2`, as one with no window does since slice 2. The display's descriptor sits
in the inner epoll beside every other handle. A socket's line wakes the loop once, with no
compositor round trip and no watch thread between. `platform_wake` is the eventfd alone.
An open gamepad is heard by its own descriptor, so the loop no longer wakes every
millisecond while one is plugged in. With SDL no longer pumping inside its wait, a pass
pumps once (Events slice 1's EV5, moved here).

Wayland and X11, through SDL 3.4. Android keeps its waiter (the ports' catch-up). Windows
and macOS keep SDL's wait (slice 8). No public type changes but `PlatformWaiter`, which
gains the calls a window needs around the dispatcher's wait. No game's behaviour changes:
every demo hashes as it did.

The first milestone is a probe, and the slice turns on it. SDL 3.4 on Wayland runs a
thread of its own that reads the display's socket (below, EV24). If a wait outside SDL
cannot be made to see every event while that thread runs, the slice keeps SDL's wait, says
why in Status and in the record, and builds only what needs no change to the wait
(Decided 1).

It is done when, measured with `wake-numbers.sh` against slice 2's windowed table
(ticker, `--hidden --pacing demand`):

- A CLI line every 10 ms wakes all threads at most 2.1 times, where it wakes them 6.0
  times now: main once, and the job worker the tick wakes. No watch thread is started
  (EV22).
- The round trip's p50 for a line every 10 ms is under 0.30 ms, where it is 0.50 to 0.65
  ms now. The back-to-back p50 does not rise from 0.025 ms (EV22).
- Main's syscalls a line fall from 27.6 to under 15, and its zero-time polls from 16.8 to
  under 8 (EV22, EV5).
- Idle with a virtual gamepad open (`--pads`), main wakes fewer than 10 times a second, on
  Wayland and on X11. Today it wakes 932 and 948 times (EV23).
- No event is missed: the probe's test, run under `platform_hid`'s tests wherever there
  is a display, passes 1,000 waits of 1,000 on Wayland and on X11 (EV21).
- The same numbers hold on X11 (`SDL_VIDEO_DRIVER=x11`), near enough to say so.

## What the code has

Checked Dec 6 on `thread-event-refactor` (77d518c8). Linux 7.0, SDL 3.4.2, GNOME on
Wayland.

| ID | Where | What is there now |
|---|---|---|
| EV21 | platform_hid `sdl3/host_window_sdl3.cc` (1164) | `HostWindow::wait` is `SDL_WaitEventTimeout(nullptr, ms)`, the time rounded up to a whole millisecond. `hid_wait` (`module.cc`, 72) answers -1 with no window open, and the platform then waits on the dispatcher's outer epoll |
| EV22 | platform `module.cc` (`platform_set_waiter`), `posix/wake_watch_posix.cc` | Under a window the watch thread polls the dispatcher's inner epoll and calls `platform_wake` when a handle is ready. The wake writes the eventfd, then calls `HostWindow::wake`: an `SDL_PushEvent`, which on Wayland sends 12 bytes to the compositor so its answer ends SDL's `ppoll`. The watch thread wakes 2.0 times a line |
| EV24 | SDL 3.4's Wayland backend | A "cursor animation event thread", named `wl_cursor_surface`, dispatches a queue of its own on the display. It reads the display's socket for every queue, the main one included, and wakes 1.3 to 1.6 times a line |
| EV23 | platform_hid `sdl3_pads/gamepad_sdl3.cc` (56) | Pads are opened with `SDL_OpenGamepad` on `SDL_EVENT_GAMEPAD_ADDED`. While one is open, `SDL_WaitEventTimeout` polls every millisecond (slice 1's EV9: 932 wakeups a second on Wayland, 948 on X11). Nothing uses rumble or sensors |
| EV5 | frameloop `frameloop.cc` (660, 731, 887) | `demand_frame` and `decoupled_pass` pump to decide. SDL pumps twice more inside its wait. A pass that draws pumps again in the frame's body. About six zero-time polls a pump |
| — | `host_window_sdl3.cc` (121, 291) | The engine already calls Xlib and libwayland-client, loaded by name through `SDL_LoadObject`, for transparency and input shapes |

Slice 2's windowed numbers, at 87a0049f (eight runs), are this slice's baseline:

| ticker windowed, Wayland | now |
|---|---|
| threads | 28 |
| idle wakeups a second, main / all | 4.0 / 8.0 |
| round trip every 10 ms, p50 | 0.50 to 0.65 ms |
| round trip back to back, p50 | 0.024 to 0.025 ms |
| wakeups a line: main, watch, Wayland cursor thread, all | 1.41 to 1.72, 2.00, 1.30 to 1.61, 6.02 to 6.03 |
| main's syscalls a line | 27.5 to 27.6: `ppoll` 10.0, `poll` 9.0, `futex` 3.2, `recvfrom` 2.0 |
| main's zero-time polls a line | 16.8 to 16.9 |

Slice 2's `perf record --switch-events` split a line three ways. From the client's write
to the watch thread running: 0.03 ms. From the watch thread to main running: 0.16 to 0.28
ms, all of it SDL's wake through the compositor. From main running to the answer: 0.21
to 0.24 ms, most of it three pumps. This slice takes out the middle hop and two of the
three pumps.

## What is built

### The probe (EV21)

Before anything changes, a test answers the slice's question on this machine: can the
loop wait on the display's descriptor outside SDL and still see every event, with SDL's
cursor thread reading the same socket?

libwayland's rule for a client with more than one reader is `wl_display_prepare_read`
before the wait and `wl_display_read_events` (or `wl_display_cancel_read`) after it. A
thread that has prepared holds the others' reads: the cursor thread's
`read_events` waits until every thread that prepared has read or cancelled. SDL's own
wait does exactly this. Waiting on the descriptor without preparing is a race: the cursor
thread can take the bytes first and queue main's events, and epoll, which looks at the
socket again before it reports it, then reports nothing. The loop would sleep through
input until its time ran out.

The test, in `platform_hid_tests`, skipped where there is no display:

- It opens a hidden window, so SDL's video is up and, on Wayland, its cursor thread runs.
- A second thread of the test's own dispatches a queue of its own on the same display in
  a loop of `wl_display_roundtrip_queue`, the way the cursor thread does, to make the race
  likely.
- 1,000 times: it sends a `wl_display.sync` on the main queue and waits on the display's
  descriptor in the dispatcher with prepare and read around the wait, up to 1 s. A wait
  that times out with the sync's callback unread is a miss.
- The same with no prepare and no read, to show the race is real here. It is expected to
  miss, and the test reports the count rather than failing on it.
- On X11, the same with a `ClientMessage` sent to the window by `XSendEvent` from a
  second `Display`, and the check before the wait that Xlib holds nothing queued
  (`XEventsQueued(dpy, QueuedAfterFlush)`).

If the first count is not zero, the slice stops at the probe. See Decided 1.

### The display in the dispatcher (EV22)

`PlatformWaiter` gains three calls, all optional. A window that gives them is waited for
by the dispatcher. One that does not is waited for as now, and that is what Windows and
macOS do.

```cpp
struct PlatformWaiter {
    int  (*wait)(void* user, f64 seconds) = nullptr;   // as now: the window's own wait
    void (*wake)(void* user) = nullptr;
    // Where the dispatcher waits for the window (Linux): the display's descriptor, held in
    // the inner epoll like any handle; the null handle when there is none (no window open).
    Handle (*display)(void* user) = nullptr;
    // Called just before the dispatcher's wait, on the loop's thread. False when the window
    // already has something to pump (events queued, or a read that could not be prepared):
    // the wait is not made, and platform_wait answers Window.
    bool (*before)(void* user) = nullptr;
    // Called just after it, with whether the display stirred: the read is made or cancelled.
    void (*after)(void* user, bool stirred) = nullptr;
    void* user = nullptr;
};
```

`wait_body` with a display:

```
if woken (exchange to 0): return Wake
if !before(user): return Window
n = the dispatcher's wait on the inner epoll (the eventfd in it, as with no window)
after(user, display among what stirred)
return the display stirred ? Window : woken or a handle stirred ? Wake : Time
```

On Linux, with a display, there is no watch thread and no window mode in the dispatcher.
The eventfd stays in the inner epoll, and `platform_set_waiter` registers the display's
handle as the waiter's own, a new `OsKind::Display`. `platform_wake` writes the eventfd and
does not call the window's `wake`, so a wake no longer goes by the compositor.
`platform_stirred` is exact after every wait, with no look. The slice 2 path (the watch
thread on the inner epoll, the outer epoll for a waiter that answers -1) stays for a
waiter that gives no display: SDL's `offscreen` and `dummy` drivers, and KMSDRM until
someone wants it.

platform_hid gives the calls on Wayland and X11, from what SDL puts in the main window's
properties:

| | Wayland | X11 |
|---|---|---|
| the descriptor | `wl_display_get_fd` of `SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER` | `ConnectionNumber` of `SDL_PROP_WINDOW_X11_DISPLAY_POINTER` |
| `before` | false if `SDL_HasEvents`; false if `wl_display_prepare_read` fails (main's queue has events: the pump dispatches them); then `wl_display_flush` | false if `SDL_HasEvents` or `XEventsQueued(dpy, QueuedAfterFlush)` is not zero |
| `after` | `wl_display_read_events` if the display stirred, else `wl_display_cancel_read` | nothing: the pump reads |

The functions are loaded by name, as `host_window_sdl3.cc` already loads them for input
shapes, so neither library is linked (Decided 3). The display comes and goes
with the main window. `hid_wait` answering -1 becomes `display` answering the null handle,
and the platform then waits as with no window.

`wl_display_flush` can return `EAGAIN` when the compositor is slow to read. The display is
then registered for writing as well for that wait, as a socket with output queued is.

The waits keep to the microsecond under a window too: `epoll_pwait2`, where
`SDL_WaitEventTimeout` takes whole milliseconds.

### Gamepads (EV23)

An open pad is heard by a descriptor of the platform's own on the same device. For each
pad `SDL_GetGamepadPath` gives the node SDL reads: `/dev/input/eventN` (evdev) or
`/dev/hidrawN` (SDL's HIDAPI drivers). The platform opens it read-only and non-blocking,
as `OsKind::Device`, and keeps it as a standing member while the pad is open. Both evdev and
hidraw give every reader its own copy of what the device sends, so reading ours takes
nothing from SDL. When it stirs, the platform reads it empty and throws that away. The pump
that follows the wait reads the pad through SDL.

Pads that come and go are heard by inotify on `/dev/input` and `/dev`, for nodes named
`event*` and `hidraw*` made, removed or given new permissions. That event is enough to pump;
SDL finds the pad itself.

A pad whose node cannot be opened (another owner's permissions, a path that is not a node)
is asked about every `kPlatformSoon` while it is open, logged once. That is 250 wakeups a
second where SDL's wait made 1,000, and the loop says why.

Rumble and sensors are not used. Each has SDL update the device on a clock (a rumble ends
on time; some HIDAPI pads want rumble sent again). Whoever adds them asks for a wake at the
time SDL needs, with `engine_want_wake_at` (Out of scope).

### One pump a pass (EV5)

With SDL no longer pumping inside its wait, a pass's pumps are the platform's own.
`demand_frame` and `decoupled_pass` have pumped by the time they say "draw". The frame's
body is told so (`s.pumped`) and skips its own `platform_pump` for that pass. Under
continuous pacing nothing changes: the body's pump is the only one. This is slice 1's
EV5 as written at its review. Slice 1's own measurement showed it was not what made the
pumps there; with the wait out of SDL, it is.

### The measurement (EV25)

`wake-numbers.sh` gains `--x11`, which runs the windowed program under
`SDL_VIDEO_DRIVER=x11` (XWayland here), so both display servers get the full table and not
only `--pads`' idle line. Slice 2's windowed table is the baseline for Wayland. X11's is
taken at milestone 1, before anything changes.

## Out of scope

- **Rumble and sensors.** Nothing uses them. Whoever adds them asks for the times SDL's
  updates need.
- **Android's and iOS's wake**: still the ports' catch-up.
- **Windows and macOS**: SDL's wait, slice 8. `PlatformWaiter`'s new calls are left null
  there.
- **The ring off the main thread**: slice 4. **The net thread on the dispatcher**: slice 5.
- **libdecor's own descriptors.** With libdecor's GTK plugin, title bars come from GTK.
  Whether it reads anything the display's descriptor does not cover is checked at
  milestone 2 by a window shown with decorations (Wayland, `SDL_VIDEO_WAYLAND_PREFER_LIBDECOR`),
  not designed for.
- **The watch thread's code.** It stays for a waiter with no display and for the other
  OSes. On Linux with a window it is not started.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| EV25 | `wake-numbers.sh --x11`; X11's windowed baseline in Status | P0 |
| EV21 | The probe in `platform_hid_tests`: 1,000 waits on the display's descriptor with prepare and read, no miss, on Wayland and X11; the count without them reported | P0 |
| EV22 | `PlatformWaiter`'s `display`, `before`, `after`; the dispatcher waits for a window that gives them; no watch thread then; `platform_wake` by the eventfd alone; `OsKind::Display` | P0 |
| W1 | Every game's demo hashes and render-gate's pictures as they were; `kormake test` as it was | P0 |
| EV23 | A pad's own descriptor, `OsKind::Device`; hotplug by inotify; `kPlatformSoon` for a pad that cannot be opened | P1 |
| EV5 | One pump a pass under demand and decoupled pacing | P1 |
| R14 | platform's and platform_hid's module pages and quick references change with `module.h`; the record's slice 3 entry links here, and its open question is answered; `tools/doccheck.sh` reports nothing new | P0 |

## Milestones

1. **The measurement and the probe** (EV25, EV21). `--x11`, X11's baseline. The probe's
   test. If it misses with prepare and read, stop. Status says what was seen, and the record
   answers its open question with it.
2. **The display in the wait** (EV22). `PlatformWaiter`'s calls, the dispatcher's path for
   them, platform_hid's for Wayland and X11. Tests in `platform_tests`, with a fake waiter
   whose display is a pipe:
   - a byte on the pipe ends the wait as Window;
   - `before` answering false makes no wait;
   - `after` is told whether the display stirred;
   - a wake from another thread ends the wait as Wake, and the waiter's `wake` is not called;
   - no watch thread is started;
   - the display handle closed (the window gone) leaves the dispatcher.

   In `platform_hid_tests`, where there is a display: a window opened, a wake from another
   thread, a wait timed out. `wake-numbers.sh`, Wayland and `--x11`, before and after.
3. **Gamepads** (EV23). `--pads` on both before and after. A test with a uinput pad where
   `/dev/uinput` can be written: a button pressed by the test ends the wait, and the pad
   unplugged and plugged again is heard.
4. **One pump a pass** (EV5). `wake-numbers.sh` before and after. Both tables, and
   `--pads`, at the end in Status.

**Verification.** `kormake test` on linux-debug, linux-dev and linux-ship after every
milestone. platform, platform_hid, cli, net and http under `--sanitize thread` after
milestones 2 and 3. `kormake test platform androidemu-debug` after milestone 2, since
`PlatformWaiter` changes and Android's waiter must build with the new calls null.
`tools/determinism-check.sh` and `tools/render-gate.sh linux vulkan` after milestones 2
and 4. A demo run by hand on Wayland and on X11 after milestone 2: keys, the pointer,
a resize and the window's close button each heard at once. The tests do not cover
compositor input.

## Decided

Dec 6, 2026, by the owner, at review. Each question took the recommendation.

1. **If the probe misses**, keep SDL's wait, as the record's way 2. The watch
   thread stays on the inner epoll, as slice 2 left it. Status and the record say what the
   probe saw, and the slice builds EV5's skip of the body's pump under a shown window, which
   needs no change to the wait. Gamepads then stay at SDL's millisecond poll. The other way
   is to hold `wl_display_prepare_read` across SDL's own wait from outside, which reaches
   into SDL's backend and was not taken.
2. **Gamepads**: a descriptor of the platform's own on each pad's node, as
   above. Other ways: ask every `kPlatformSoon` while a pad is open (250 wakeups a second,
   simple, and still a game that does not sleep), or fall back to SDL's wait while a pad
   is open (the slice's gain lost for every player with a pad).
3. **The display's library calls** are loaded by name through `SDL_LoadObject`,
   as `host_window_sdl3.cc` does already, so the engine links neither libwayland-client
   nor Xlib and a build with SDL alone still runs on either. The other way is to link
   them, which adds two system libraries to every Linux program.
4. **The display lives in `PlatformWaiter`**, the platform holding the
   display as the waiter's own handle. The other way is for platform_hid to state it as a
   standing watch with its own hooks around the wait. That needs the same `before` and
   `after` anyway, and spreads one wait over two modules.
5. **`OsKind::Display` and `OsKind::Device`**, two new kinds rather than `Notify` for
   both, so a handle says what it is and the watch thread's `wake_watch_takes` can refuse
   what it should not poll.

## Status

Not started.
