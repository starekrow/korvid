# Engine Slice 14 — Frames that wait, windows put back, and the machine's sleep

Nov 27, 2026 · @starekrow · built on Linux (see Status)

## Goal and exit criteria

Drafted from what Blackwing still asks of the engine
(`docs/PRDs/Korvid-Changes-For-Blackwing.md` in Blackwing's checkout): KR45, the rest of
KR44, and KR46 and KR47 from Blackwing's slice 5. Each keeps Blackwing's ID. KR48, the
main thread's run loop for Apple's frameworks, is left out of this slice on purpose. The
Krome half of KR44 (a scroll box's place) is [Krome slice 9](Krome-Slice-9-PRD.md)'s.

The four have one thing in common: a program that runs for days is unlike a game. A game is
on screen, in front, and quit at the end of an evening. A music player sits paused behind
other windows, is put back where it was left at the next login, keeps the machine awake
only while it plays, and has to notice when the lid closes. Nothing here is specific to a
music player: a game also wants its window back where it was, the display kept on during a
cutscene, and to pause when the machine sleeps.

KR45 is P0 for Blackwing's slice 5. The others are P1 and wanted by its milestone 3; it
works around them in its own `media_platform` until they land.

It is done when:

- A program that asks for ticks at 60 Hz and a frame a second, in a window whose presents
  block for a second each, runs 600 ticks in ten seconds (KR45).
- A program that saved its window's rectangle opens with it as it was, on each desktop that
  lets a program place a window, and at its size where it does not. It can resize its window
  after it opens. It can read its own settings before it starts an engine (KR44).
- A module is told before the machine sleeps and after it wakes, on Linux, Windows and
  macOS, with a window and headless (KR46).
- A program can keep the machine awake, with or without the display, and let it go; a window
  of its own no longer keeps the display on unless it asks (KR47).
- A game is the program it was: the demos' hashes, goldberg's window, render-gate.

## What the code has

Checked Nov 27 on `main` (09a4d13).

| ID | Where | What is there now |
|---|---|---|
| KR45 | `frameloop/src/frameloop.cc` (`run`, `decoupled_pass`) | One thread: pump, `engine_frame`, Work, the Frame cycle, `renderer_render`. A decoupled pass that draws then ticks and renders in the shared body, so a render that blocks delays the next ticks |
| KR45 | `render` (`core/frame.inl`) | `rb_frame_wait`, `rb_frame_acquire`, record, submit, present. `kFramesInFlight = 2`. `renderer_last_wait` measures the blocking and the loop uses it only as slack for Work |
| KR45 | `renderer-vulkan` | `vkWaitForFences` and `vkAcquireNextImageKHR` with `UINT64_MAX`; FIFO when vsync is on; `minImageCount + 1` images |
| KR45 | `renderer-d3d12`, `renderer-metal` | D3D12 waits on the frame-latency object for up to 1 s and ignores the result. Metal's `nextDrawable` uses the system's 1 s timeout; `waitUntilCompleted` is unbounded |
| KR44 | `platform_hid` (`host_window.h`) | `WindowDesc` has a size and no place. `position`, `move_to`, `display_bounds` and `platform_can_place` from slice 13. No resize |
| KR44 | `frameloop` | `--size WxH` to `WindowDesc`; no place |
| KR44 | `platform` (`paths.h`) | `platform_user_dir(Engine&, ...)` caches in `PlatformState`; it uses the engine for nothing else. `os_user_dir` underneath needs none, and is internal. `platform_exe_dir` and `platform_assets_dir` are engine-free already |
| KR46 | anywhere | Nothing about the machine's sleep. Android's `platform_android_on_foreground` is the nearest thing |
| KR47 | anywhere | Nothing. SDL3's video init disables the screen saver by default (`SDL_HINT_VIDEO_ALLOW_SCREENSAVER`), so every windowed program keeps the display on (to be confirmed at milestone 4) |
| KR46, KR47 | Linux | No D-Bus client in the engine; KR49's Unix sockets and `net_wait` are there. Blackwing's `dbus` module (2,200 lines, written on them in the engine's style, fuzzed) is |

## A present that blocks (KR45)

The fix is to never begin a frame that cannot be taken, rather than to move the render to a
thread of its own. The render on a thread of its own is the larger change (every renderer's
state, `renderer_ui_set` and the Frame cycle's handoff) and is kept as the fallback if the
first does not hold.

1. **Acquire with a deadline.** Each backend's `rb_frame_acquire` and `rb_frame_wait` take a
   deadline instead of waiting forever: Vulkan's `vkAcquireNextImageKHR` and
   `vkWaitForFences` with a timeout, `VK_TIMEOUT` and `VK_NOT_READY` meaning no image; the
   D3D12 latency wait with a timeout whose result is read; Metal with
   `allowsNextDrawableTimeout` and a nil drawable, and a check of the last command buffer's
   status instead of `waitUntilCompleted`. The deadline is the loop's: the next tick due, so
   at most a tick or two is lost.
2. **A frame not taken.** `renderer_render` says whether it drew (`RenderResult::not_taken`
   or a bool). The loop keeps the frame wanted and tries again on a later pass. Nothing that
   was recorded is lost: the Frame cycle's lists stay as they were until a frame is drawn.
3. **The present itself.** Where the present call blocks (some X11 WSI paths block in
   `vkQueuePresentKHR`, not in acquire), the loop counts how long the last one took and, past
   a threshold, gives the ticks it owes before it begins another frame. Milestone 1 measures
   which call holds the second under XWayland before any of this is written.
4. **The CPU renderer** has no queue: its present is `SDL_UpdateWindowSurface`. If that is
   what blocks, it is not bounded here, and the page says so.

Under `Pacing::Continuous` a game sees no change unless its presents block, which no game
on a desktop does today.

## A window put back (KR44)

- **`WindowDesc::x`, `y` and `placed`.** A place in desktop pixels (`HostWindow::position`'s),
  used at open where `platform_can_place` says yes and ignored where it does not. SDL3: the
  create properties `SDL_PROP_WINDOW_CREATE_X_NUMBER`, `Y`. Win32: instead of
  `CW_USEDEFAULT`, and the DPI of the monitor at that place.
- **A place on a display that has gone** is not used. `platform_display_bounds` exists for
  the program to check; the backend also refuses a rect that no display's bounds touch, and
  opens where the OS chooses.
- **`HostWindow::resize(w, h)`**, in framebuffer pixels as `bounds` is, held to the window's
  bounds; the OS may refuse (a tiled window on Wayland), and `WindowResized` says what it got.
  The phones return false.
- **`--pos X,Y`** beside `--size` in `frameloop`.
- **`platform_user_dir_at(UserDir, org, app, char* out, u32 cap)`**: the same directory with
  no engine, beside `platform_exe_dir`. `platform_user_dir` keeps its cache and calls it.
  Android needs `platform_android_app()` to have run, which it has before `main`.

## The machine's sleep (KR46)

Two events in `platform` (not `platform_hid`: a headless program wants them):
**`SystemSleeping`**, emitted before the machine sleeps where the OS says so in advance, and
**`SystemWoke`**, after, with the seconds asleep where known.

| platform | before | after |
|---|---|---|
| Linux | logind's `PrepareForSleep(true)` on the system bus, with a delay inhibitor held so the program has its moment (released after the tick that saw the event) | `PrepareForSleep(false)`; seconds from `CLOCK_BOOTTIME` minus `CLOCK_MONOTONIC` |
| Windows | `PBT_APMSUSPEND` through `RegisterSuspendResumeNotification` on a message-only window of the platform's own, so headless works | `PBT_APMRESUMEAUTOMATIC` |
| macOS | `IORegisterForSystemPower`'s `kIOMessageSystemWillSleep`, on a thread with a run loop of its own: needs nothing of the main thread (so not KR48) | `kIOMessageSystemHasPoweredOn` |
| Android, iOS | not offered: the app's lifecycle is the answer there, and the page says so | |

Where the bus or the service cannot be reached, the program is told once in the log and gets
no events; nothing else fails.

## Keeping awake (KR47)

`platform_keep_awake(e, KeepAwake what, const char* why)` returns a hold;
`platform_release_awake(e, hold)` lets it go. `what` is `System` (the machine does not idle
to sleep; the display may) or `Display` (neither). Holds count: the machine sleeps when none
is left. A lid closed or a sleep the user asks for is never stopped.

| platform | System | Display |
|---|---|---|
| Linux | logind `Inhibit("idle:sleep", ..., "block")`, which answers with a descriptor (KR49 carries it); closed to release | `org.freedesktop.ScreenSaver.Inhibit` on the session bus; with a window, SDL's screen saver call as well |
| Windows | `PowerCreateRequest` with `PowerRequestSystemRequired` | `PowerRequestDisplayRequired` |
| macOS | `IOPMAssertionCreateWithName(kIOPMAssertPreventUserIdleSystemSleep)` | `kIOPMAssertPreventUserIdleDisplaySleep` |
| Android | a partial wake lock (needs the permission in the manifest; refused and logged without) | `FLAG_KEEP_SCREEN_ON` through `KorvidActivity` |
| iOS | not offered | `idleTimerDisabled` |

**A window no longer keeps the display on by itself.** `platform_hid` sets
`SDL_HINT_VIDEO_ALLOW_SCREENSAVER` and `frameloop` takes a `Display` hold while the window
is shown and focused under `Pacing::Continuous`, so a game behaves as it does now, and an
on-demand or decoupled window keeps nothing awake unless it asks. This is the one change a
game could notice.

## D-Bus on Linux

KR46 and KR47 need the system and session buses on Linux. The draft's answer is to take
Blackwing's `dbus` module into the engine as it is, since it is written on the engine's
platform, in the engine's style, tested and fuzzed, and Blackwing's `media_platform` would
then use the engine's. `platform` would depend on it only on Linux, through a small part of
its own that holds one connection to each bus on a thread, opened on first use. The other
choice is a minimal client inside `platform` (authenticate, `AddMatch`, one call, one
signal), which is a second D-Bus client in the same program.

## Out of scope

- **KR48**, the main thread's run loop for Apple's frameworks.
- **The render on a thread of its own**, unless milestone 1 shows the deadline does not hold.
- **Battery and power source** (on battery, low power mode). Nothing asks yet.
- **The display's own sleep as an event.** `WindowHidden` covers what a program draws.
- **Phones' sleep**: the lifecycle events already there.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| KR45 | Acquire and the frame's fence wait take a deadline in every renderer; `renderer_render` says when a frame was not taken | P0 |
| KR45 | The loop keeps a frame not taken wanted and runs the ticks owed before it begins another | P0 |
| KR44 | `WindowDesc` place at open; `HostWindow::resize`; `--pos` | P1 |
| KR44 | `platform_user_dir_at` with no engine | P1 |
| KR46 | `SystemSleeping` and `SystemWoke` on Linux, Windows and macOS, headless as well | P1 |
| KR47 | `platform_keep_awake` and its release, `System` and `Display`, on every platform in the table | P1 |
| KR47 | A window keeps the display on only under continuous pacing, or when asked | P1 |
| D1 | D-Bus in `platform` (`dbus.h`, from Blackwing's `dbus`); the connection on Linux | P1 |
| W1 | A game runs as before: the demos' hashes, goldberg's window, render-gate | P0 |
| R14 | The module pages and quick references of `platform`, `platform_hid`, `render` and `frameloop` change with their headers; `tools/doccheck.sh` reports nothing new | P0 |

## Milestones

1. **Measure KR45.** A test window whose presents block (XWayland not on screen, as
   Blackwing found; and a fake backend that sleeps in acquire, in present, and in the fence),
   with each call's time logged. Which call holds the second is written here before any fix.
2. **Deadlines** (KR45). Vulkan and the loop first, with the fake backend's test running 600
   ticks; then the CPU renderer as far as it can; D3D12 and Metal written.
3. **The window put back** (KR44). The place at open, `resize`, `--pos`,
   `platform_user_dir_at`. `examples/window --pos` on X11 and Wayland; Win32 written.
4. **D-Bus in `platform`** (D1), and Blackwing's `media_platform` moved onto it in Blackwing's
   tree.
5. **Keep-awake** (KR47). Linux on logind and the screen saver, the hint and the frame loop's
   hold; then Windows, macOS, Android and iOS written.
6. **Sleep and wake** (KR46). Linux first (suspend the laptop with a program headless and with
   a window); Windows and macOS written.

**Verification.** `kormake test` on linux-debug, linux-dev and linux-ship; `platform`,
`platform_hid`, `frameloop` and `dbus` under `--sanitize address,undefined` and `thread`;
render-gate on each backend after milestone 2; the demos' hashes as recorded. Windows, macOS
and the phones are written and not verified unless a machine is to hand: the status says
which.

## For review

1. **Deadlines, not a render thread** (KR45). Cheaper, and it leaves the one-thread loop
   every game knows. If milestone 1 finds the second spent in a call that takes no timeout
   (the present, or the CPU renderer's update), the render thread comes back as the answer.
2. **`dbus` from Blackwing into the engine** (D1), or a minimal client in `platform`.
3. **The screen saver.** A windowed game today keeps the display on whether it is played or
   paused in the background. The draft ties that to continuous pacing and a shown, focused
   window. A game that wants the old behaviour takes a hold.
4. **Sleep in `platform`, not `platform_hid`.** A headless program (Blackwing with no face)
   wants it, and so it is not a window's event.
5. **Linux's delay inhibitor** (KR46). Holding one gives a program its tick before the
   machine sleeps, and logind waits at most `InhibitDelayMaxSec` (5 s by default) for it. A
   program that hangs holds the suspend for that long.

### Decided

Nov 27, 2026, by @starekrow:

1. **Deadlines first.** Try them; the render thread stays the fallback if milestone 1 or 2
   says they do not hold.
2. **D-Bus is a part of `platform`**, not a module of its own: it is core to a desktop
   program. Blackwing's `dbus` comes in as `korvid/platform/dbus.h`, its connection Linux's,
   and Blackwing's `media_platform` moves onto it.
3. **The screen saver does its thing unless the game is being played.** A game paused in the
   background keeping the system spun up is the annoyance this fixes: the display is held
   only while a window is shown, focused and paced continuously, or when a program asks.
4. **Everyone gets sleep awareness.** In `platform`, with no opt-in: every program, headless
   or windowed, game or not, is told.
5. **The delay inhibitor stays.** A program that hangs adding up to 5 s to a suspend is an
   acceptable cost.

## Status

Reviewed Nov 27; built Nov 27 on Linux (below).

**Milestone 1, KR45 measured: built Nov 27, 2026.** As above, and:

- **What a render's time went to.** `renderer_last_times` (`renderer.h`): the core times each
  call that can block, on the wall clock around the backend's call, so every backend has it:
  the slot's fence, the main window's acquire, its present, and the other windows'. The loop
  logs a render that holds it 50 ms or more with that split, the first five times, and the
  worst of each at the end of the run.
- **A display that does not take frames, on demand.** `renderer_dev_stall` and the loop's
  `--dev-stall fence|acquire|present[:S]` (dev builds) sleep inside the named call every
  frame. Not a fake backend: a sleep in the core around the real one's call reaches every
  backend with no backend of its own to keep.
- **Measured** with `ticker --pacing decoupled --want-ticks --frame-every 1000 --run-seconds
  10` (Blackwing's shape: every tick wanted and a frame a second), Vulkan on RADV (Radeon
  780M, Mesa 26.0.8), SDL 3.4.2, GNOME 50:

| run | ticks in 10 s (600 owed) | frames drawn | held renders, the worst |
|---|---|---|---|
| Wayland, no stall | 600 | 30 | none |
| Wayland, `--dev-stall present:1` | 37 and 204 in two runs | 11, 7 | present 1000.5 ms |
| Wayland, `--dev-stall acquire:1` | 37 | 11, none without a tick | acquire 1004.3 ms |
| Wayland, `--dev-stall fence:1` | 261 | 6 | fence 1000.6 ms |
| X11 (Xwayland), no stall, on screen | 600 | 30 | none |
| X11, continuous, minimized at tick 120 and restored at 240 | 342, and 112 in an earlier run | 1 fps from just after the restore | **acquire 1002.3 ms**; fence 0.0, present 0.1 |

- **What holds the second under Xwayland is the acquire.** `vkAcquireNextImageKHR` with
  `UINT64_MAX`, on a FIFO swapchain of four images, waits about a second each time, as the X
  server paces a window it has not put back on screen. The fence and the present take
  nothing. This is the call milestone 2 gives a deadline, so the draft's plan holds:
  no render thread is needed for the case Blackwing found.
- **The 37-tick runs** are the loop's own share of it: a render held a second leaves the frame
  asked for at "a second after the last" already due, so every pass draws and no pass ticks
  alone. A frame not taken must not count as a frame drawn when the next is asked for.
- **Not reproduced every time.** The restore stall came in two runs of four; in the others
  the restore was not seen, or the window came back on screen at once. Blackwing's own case
  (a window covered or on another workspace, under Xwayland) is not tried here: it needs
  someone at the desktop.
- **Checked:** `render_tests` (99), linux-ship builds (the stall compiled out), render-gate
  on Vulkan with one failure that is not this slice's: `goldberg watch`, 49 of 329 checks,
  failing the same on `main` without these changes.

**Milestone 2, deadlines (KR45): built Nov 27, 2026.** As above, and:

- **`RenderView::deadline`**, on `time_now()`'s clock; the loop sets it two ticks from the
  render's start. The core keeps it on `RenderCore` with `not_taken`, and gives the backends
  `rc_timeout_ns` and `rc_timeout_ms`. A wait that gives up sets `not_taken` and returns
  true, so a failure is still a lost device. Given up at the fence, the frame changes
  nothing and the slot is not advanced; at the acquire it runs its uploads with no image, as
  an out-of-date swapchain does. `RenderTimes::not_taken` says which frames.
- **Vulkan**: the fence and both acquires (the main window's and the others') take the
  timeout; `VK_TIMEOUT` and `VK_NOT_READY` are no image. **D3D12** (written, not built): the
  fence's wait is bounded and looks again after each wake, since a wait that gave up leaves
  the event set (`rb_wait_fence` loops for the same reason); the latency waitable's result is
  read, a second at most as before. **Metal** (written, not built): the command buffer's
  status is looked at to the deadline in place of `waitUntilCompleted`; `nextDrawable` is
  not bounded (Core Animation's second), a nil one is a frame not taken. **CPU**: nothing
  waits but the software present.
- **The loop**: a frame not taken is not counted as drawn and is wanted again 50 ms later
  (`engine_want_frame_at`); the passes between tick alone. A present that blocks 50 ms or
  more holds off the next frame three times as long, under any pacing: what was wanted then
  is wanted at the end of it (`no_frame_before`), and the passes till then are decided as
  decoupled pacing decides them, ticking as the pacing would.
- **`--dev-stall`** now models a display: a fence or an acquire is ready its seconds after
  the last was taken, and gives up at the deadline; a present sleeps, as one cannot be cut.
- **Measured**, the same `ticker` run as milestone 1 (600 ticks owed):

| run | ticks | frames | not taken / held off |
|---|---|---|---|
| Wayland, `--dev-stall acquire:1` | 600 (37 before) | 5 | 60 not taken |
| Wayland, `--dev-stall fence:1` | 600 (261) | 5 | 60 not taken |
| Wayland, `--dev-stall present:1`, decoupled / continuous / on demand | 488 / 432 / 428 (37) | 2, 3, 3 | 2 or 3 held off |
| CPU renderer, `acquire:1` / `present:1` | 600 / 488 | | 36 not taken / 2 held off |
| X11, continuous, minimized at 120 and restored at 240, eight runs | 599 or 600 in every run (342 and 112 before) | | 145, 113 and 8 not taken in the three runs the stall came |
| Wayland, continuous, no stall | the clock's rate, 120 fps | | none |

- **What KR45's exit asks** holds for every wait a backend can bound, which is the case
  Xwayland makes: the ticks run at the clock's rate. For a present that blocks, a quarter of
  the time is still the frame's. A render thread is the answer if that is ever seen on a real
  display; nothing has shown it yet.
- **Checked:** `render_tests` (99); linux-ship builds; render-gate on Vulkan and on the CPU
  renderer, every check but `kormake test dev`, whose failures are `fs_watch` in
  `platform_tests` (26) and `goldberg` (23). Both are this machine: 120 of the user's 128
  inotify instances (`fs.inotify.max_user_instances`) are held by desktop programs, so a
  test's watcher cannot open one. The same failure is on `main` (milestone 1's note).

**Milestone 3, a window put back (KR44): built Nov 27, 2026.** As above, and:

- **The place at open.** SDL opens a placed window hidden, places it in its own scale
  (desktop pixels over `pixel_scale`, as `move_to`), and shows it, so the desktop never maps it
  elsewhere first. A place where the window would touch no display (`SDL_GetDisplayBounds`;
  Win32's `MonitorFromRect`) is logged and left to the desktop. Win32 (written, not built)
  moves the window before its first `ShowWindow`, so its client area lands at the place.
- **`HostWindow::resize`**: SDL's size in its coordinates; Win32's window rect from the client
  size and the frame at its DPI, posted as `move_to` is. The phones refuse.
- **`--pos X,Y`** and `FrameLoopConfig::x`, `y`, `placed`; **`platform_user_dir_at`** calls the
  same `os_user_dir` with no engine, and `platform_user_dir` is unchanged.
- **`ticker --report-place --resize-to WxH`** logs the place and size at ticks 30 and 60 and
  resizes at 30.
- **Seen on this machine** (GNOME 50, SDL 3.4.2): under X11 (Xwayland), `--pos 300,200 --size
  640x360` opened at (300, 200) and 640x360, and resized to 800x500 at the next tick, staying at
  (300, 200). On Wayland the size was honoured and the resize too, and no place was asked.
  `--pos 90000,90000` was refused and the desktop placed it.
- **Checked:** `platform_tests` (1,338; the 26 that fail are `fs_watch`'s, as above),
  `platform_hid_tests` (258), linux-ship builds of everything.

**Milestone 4, D-Bus in `platform` (D1): built Nov 27, 2026.** As above, and:

- **As Blackwing had it.** `dbus.h` and `dbus_wire.cc`, `dbus_message.cc`, `dbus_connection.cc`
  in `platform`, from Blackwing's `modules/dbus` at its `slice-6` (5dc98fd); its tests are
  `platform_tests`' (`test_names` to `test_session_bus`). Changed: the include path, the names
  its tests own on a bus (`net.korvid.Test`, `org.mpris.MediaPlayer2.korvid`), and one struct
  renamed (`DbusPropSlot`) for `platform`'s unity build.
- **Blackwing on it**, in Blackwing's tree: `media_platform` and `hifi_platform` include
  `korvid/platform/dbus.h` and depend on `platform`; `modules/dbus` is removed. Its
  `media_platform_tests` (46), `hifi_platform_tests` (48) and `blackwing_media_tests` (32) pass,
  and the whole of Blackwing builds.
- **Checked:** `platform_tests` (1,500, of which 162 are D-Bus's, with the private
  `dbus-daemon` and the session bus run here: Ping 200 times through the bus, a median of
  43 us), clean under `--sanitize address,undefined`; the 26 that fail are `fs_watch`'s, as
  above. Windows and macOS compile only the wire format's half and `dbus_open`'s refusal, as
  in Blackwing, and are not built here.

**Milestone 5, keep-awake (KR47): built Nov 27, 2026.** As above, and:

- **`power.h`**: `platform_keep_awake`, `platform_release_awake`, `platform_awake_state`. The
  holds are counted on the main thread (`power.cc`, 64 at most); the OS's half is told only
  when a kind's want changes (`power_internal.h`).
- **Linux** (`linux/power_linux.cc`): Blackwing's order, on a thread of the platform's own that
  opens the buses when first wanted. System: the portal's `Inhibit` with suspend (4), else
  logind's `idle` inhibitor in block mode. Display: the portal with idle (8), else
  `org.freedesktop.ScreenSaver.Inhibit`. One that cannot be had is tried again after 30 s, and
  the state says why. **Windows** (written): a power request per kind, the display's with the
  system's. **macOS** (written; `IOKit` linked): an assertion per kind. **Android and iOS**:
  not offered yet, and the state says so. That differs from the draft's table: the phones'
  wake lock, `FLAG_KEEP_SCREEN_ON` and `idleTimerDisabled` are the window's (`platform_hid`'s)
  and are left for later.
- **The screen saver** (decided 3): `platform_hid` sets `SDL_HINT_VIDEO_ALLOW_SCREENSAVER`, and
  the frame loop holds the display while its window is shown and focused under continuous
  pacing, with the window's title in the reason.
- **Seen on this machine** (GNOME 50): GNOME's session manager listed the hold with flag 4 and
  "ticker is keeping awake" for `ticker --keep-awake system`, with flag 8 for `display`, and
  neither after the run; `ticker --pacing continuous`, focused, listed "korvid ticker is being
  played" with flag 8; `--pacing decoupled` listed nothing of ours, SDL's included.
- **Checked:** `platform_tests` (1,511, every one passing this time, `fs_watch`'s too, with
  inotify instances to spare), also under `--sanitize address,undefined`; linux-ship builds.

**Milestone 6, sleep and wake (KR46): built Nov 27, 2026.** As above, and:

- **For every program** (decided 4): `platform`'s startup starts the power part, and its
  `platform.power` system (Input, always) emits `SystemSleeping` and `SystemWoke{asleep}` from
  the notes the OS's half keeps (`os_power_take`), and tells it the program has had its tick
  (`os_power_sleep_ok`) on the run after a `SystemSleeping`. A note wakes a waiting loop
  (`platform_wake_state`).
- **Linux**: the power thread opens the system bus at once, matches `PrepareForSleep` with
  `sender='org.freedesktop.login1'` (so no other process can fake one), and takes a delay
  inhibitor (decided 5); it is let go on the program's word or after 3 s, and taken again on
  waking. The time asleep is `CLOCK_BOOTTIME` less `CLOCK_MONOTONIC`, before and after.
  **Windows** (written): `PowerRegisterSuspendResumeNotification` with a callback, no window and
  no user32 (`powrprof`, delay-loaded); no delay to hold. **macOS** (written): `IORegisterForSystemPower`
  on a thread with its own run loop, `IOAllowPowerChange` after the tick or 3 s; nothing of the
  main thread's run loop, so KR48 is not needed for it. **Phones**: not offered; their
  lifecycle is.
- **`ticker`** logs each as it comes, for a lid closed by hand.
- **Tested** (`platform_tests`' "the machine's sleep") against a stand-in logind on a private
  `dbus-daemon` given as `DBUS_SYSTEM_BUS_ADDRESS`: the delay taken at startup in delay mode,
  `PrepareForSleep(true)` a `SystemSleeping` at the next tick and the delay let go 10 ms after
  the signal, `PrepareForSleep(false)` a `SystemWoke` and a new delay, and shutdown letting it go.
  On the real bus, `systemd-inhibit --list` shows `ticker` holding "Told the program before the
  machine sleeps" (sleep, delay) while it runs, and nothing after.
- **Not tried:** a real suspend of this laptop, which needs someone at it: `ticker --want-ticks
  --run-seconds 60`, then close the lid.
- **Checked:** every test on linux-dev (26 programs, none failing; the whole run 19 s, every
  engine now starting the power thread); `platform_tests` (1,523) clean under `--sanitize
  address,undefined` and `thread`; linux-ship builds.

**The slice, Nov 27:** milestones 1 to 6 built on Linux; Windows and macOS written and not
built here; the phones' keep-awake and sleep not offered (above). Blackwing's own keep-awake and
sleep in `media_platform` are still its own, and can move onto `power.h` in Blackwing's tree.

**On Windows, Dec 4, 2026** (built with 3D slices 1 to 4, df9315eb). Windows had not built
since this slice: its build stopped at the D-Bus wire code's gcc byte swaps, which now have
their own. The Win32 halves (the window put back, the power requests, the suspend and resume
callback) build, and `platform_tests` and `platform_hid_tests` pass; the D-Bus tests and the
stand-in logind's say they are skipped, being Linux's. **Not tried on Windows:** `examples/window
--pos` putting a window back, a power request seen held (`powercfg /requests`, as an
administrator), and a real sleep and wake.
