# Events Slice 1 — What needs no dispatcher

Dec 6, 2026 · reviewed Dec 6 (see Decided) · built, EV5 moved to slice 3 (see Decided 6)

## Goal and exit criteria

The first slice of [docs/design/thread-event-refactor.md](../design/thread-event-refactor.md)
(slice 1 of its eight). It fixes what the survey found that does not wait for the
dispatcher: threads the OS can name, two spins that stand for a wake, a pump run twice, a
tick run for a read that has not finished, and what continuous pacing never does. It
confirms or strikes the record's two *suspected* items, since slice 2 changes the code
they are in. And it builds the measurement every later slice is held to, so the record's
numbers can be taken again by a script and not by hand.

No dispatcher, no epoll, no change to how `platform_wait` waits or to what the watch
thread is. Nothing here changes a public type but `os_thread_start`. No game's behaviour
changes: every demo hashes as it did.

It is done when:

- `tools/wake-numbers.sh` runs `ticker` idle and with a CLI line every 10 ms and prints the
  record's table (threads, wakeups a thread, main's syscalls a line, the round trip), and
  its numbers on `main` are the record's, near enough to say so (EV1).
- `top -H` on a running game shows each of the engine's threads by a name that says whose
  it is, and a profile's tracks carry the same names (EV2).
- `http_provider_stop` and net_tls's loader contain no `time_sleep`, and their tests pass
  as before, under `--sanitize thread` too (EV3, EV4).
- ~~A pass of the frame loop that draws pumps once: main's zero-time polls a CLI line fall
  by about half in EV1's table (EV5).~~ Moved to slice 3 (Decided 6).
- A tool reading a file through the queue runs no tick between the submit and the
  completion: `ticks` in its last line is what it is for the same work with `--io sync`,
  give or take the heartbeat's (EV6).
- Under `Pacing::Continuous` a standing member that closed is let go within a frame, and
  `engine_wake` is called once a pass (EV7).
- The watch thread with a member closed under it, its number given out again and left
  readable, is shown by a test to spin or not to; if it spins it no longer does (EV8).
- The window's wait with a gamepad open, and with no window shown, is measured, and the
  record says what was found in place of *suspected* (EV9).
- The net thread's wait for a deadline less than a millisecond off is no longer rounded
  up to one (EV10).

## What the code has

Checked Dec 6 on `main` (783a81e8).

| ID | Where | What is there now |
|---|---|---|
| EV1 | — | The record's numbers were taken by hand: a Python script in a scratch directory, `/proc/<pid>/task/*/status` read twice, `strace -f -ttt` and awk. `tools/concurrency-numbers.sh` and `tools/cpu-numbers.sh` are the shape a script of the engine's has |
| EV2 | core `os_thread.h`, `posix/os_thread.cc` (128), `profile.cc` (261) | `os_thread_start(t, fn, arg)` takes no name. `prof_thread_name` names the profiler's track and is called in three places: the job workers and the two loops' "main". Nothing calls `pthread_setname_np`. 33 calls of `os_thread_start` in the tree, 14 of them outside tests; three threads are made by `pthread_create` directly (`net_lookup_posix.cc` 169, Android's ring and its game thread) |
| EV3 | http `client.cc` (1561 to 1572) | `http_provider_stop` sets `stop_req`, wakes the guest, then reads `stopped` every 0.2 ms for 5 s at most. Past that it warns and goes on to free what the net thread may still hold |
| EV4 | net_tls `linux/openssl.cc` (136) | `while (atomic_exchange(&g_loading, 1u)) time_sleep(0.0005)` around the one `dlopen` and its `dlsym`s. Taken by the net thread's first context and by any `net_connect_now` caller |
| EV5 | frameloop `frameloop.cc` (653, 721, 874) | `demand_frame` and `decoupled_pass` pump to decide; a pass that draws then pumps again in the frame's body. Measured: about six zero-time `poll`s a pump under Wayland, twelve a line |
| EV6 | tool `tool.cc` (262, 263, 279) | `io_busy` (a read queued, in flight, or a completion to take) makes every pass a tick, and a tick that only waited sleeps 0.1 ms. A read out is a full `engine_frame` up to 10,000 times a second |
| EV7 | frameloop (864 to 906), platform `module.cc` (222), `watch.cc` (171) | The continuous body is pump, ticks, work, render. It never calls `engine_wake` or `platform_idle_time`. Modules that hold a waker pair it with an Input system (asset_live's `live_pump`, the CLI's), so nothing is missed there today; what does not happen is `platform_members_soon`, where a standing member that closed is let go, and `wake_due` is never cleared |
| EV8 | platform `posix/wake_watch_posix.cc` (60 to 124), `fs_watch.cc` (254), `process_posix.cc` (306) | The poll set is built from each handle's value at the top of a pass. An entry whose handle closed while the thread is in `poll` is still in the set by number. If the number is given out again and is readable, `poll` returns, the match by `os_handle_value` finds no entry, nothing is disarmed, and the loop polls again. *Suspected*, not run |
| EV9 | platform_hid `sdl3/host_window_sdl3.cc` (1164) | `SDL_WaitEventTimeout(nullptr, ms)`. Seen in the trace with a hidden window and no gamepad: one `ppoll` on the display's descriptor for the whole 250 ms. With a gamepad open, or on X11: not looked at |
| EV10 | platform `posix/net_unix_posix.cc` (58, 317) | `poll_ms` rounds up to a whole millisecond for `net_wait_many`, `net_wait` and the connect's wait: three calls. The net thread's deadlines (a race's next attempt, a guest's) come up to 1 ms late |

## What is built

### The measurement (EV1)

`tools/wake-numbers.sh [program] [--port N]`, beside `concurrency-numbers.sh`. It builds
`ticker` in dev if it is not built, and runs three things:

1. **Idle**: `ticker --hidden --pacing demand --run-seconds 8`. Reads each thread's name
   and voluntary switches from `/proc` at 3 s and at 7 s. Prints the threads and each
   one's wakeups a second.
2. **A line every 10 ms**: the same with `--cli-port`, 300 lines of a command the CLI
   refuses, one sent after the last is answered and 10 ms have passed. Prints the round
   trip (least, p50, p90, p99) and each thread's wakeups a line. Then 2,000 lines back to back.
3. **The syscalls**, if `strace` is there: the second run again under `strace -f -ttt`,
   and each thread's syscalls a line by name.

The client is a few lines of a tool of the engine's own, not Python: `sockit2m` gains a
`lines` scenario's twin that takes a port of another program's (`--to PORT --every MS`),
since it already has the socket, the clock and the percentiles. The script's output is
the table in the record, and its first run's numbers on `main` go into Status as the
baseline every later Events slice quotes.

With no display (`ticker` cannot open a window) the script says so and runs the same
against goldberg headless, which is the no-window wait.

### Threads with names (EV2)

```cpp
// `name`: what the OS and the profiler call the thread, 15 bytes at most on Linux (the
// kernel's limit; a longer one is cut, and a debug build says so once).
bool os_thread_start(OsThread* t, OsThreadFn fn, void* arg, const char* name);
// The calling thread's name, for one the engine did not start (main, the audio device's).
void os_thread_name(const char* name);
```

The name is required: a thread nobody named is the thing being fixed. `thread_start` sets
it on the new thread before `fn` runs: `pthread_setname_np` on Linux and Android,
`pthread_setname_np(name)` from the thread itself on Apple, `SetThreadDescription` on
Windows (written, not built). Both functions also call `prof_thread_name`, so a profile's
tracks and `top -H` agree and the three calls of `prof_thread_name` in the tree go.

| thread | name |
|---|---|
| the loop's (frameloop, tool) | `main` |
| job workers | `job 1` … `job N` |
| the I/O queue's task workers | `io 1` … |
| the watch thread | `watch` |
| the net thread, its handshakes | `net`, `net tls` |
| a lookup's helper | `lookup` |
| http's files | `http files` |
| a D-Bus connection | `dbus system`, `dbus session` |
| power | `power` |
| settings' writer | `settings` |
| a `tool_task` | `task` and the task's own name, cut |
| the audio device's (marked in the callback, where realtime is) | `audio` |

The lookup's helper moves from `pthread_create` to `os_thread_start` if it can keep being
detached; if `OsThread` has no way to say that, it calls `os_thread_name` itself and stays
as it is. Tests name theirs `test`.

### Two spins become waits (EV3, EV4)

**`http_provider_stop`.** `HttpState` gains an `OsEvent stopped_ev`. The guest's pass sets
it where it stores `stopped`; the stop waits `os_event_wait(&stopped_ev, 5.0)`. The 5 s and
its warning stay. What follows the warning does not: today the main thread goes on to
`http_let_go` over connections the net thread may still be in. After a timeout it leaves
them, says how many, and frees only what is its own (the inbox, the outbox, the shares):
a leak at a shutdown that already went wrong, in place of a use after free.

**net_tls's loader.** `g_loading` becomes an `OsMutex` made once (`g_state`'s compare and
exchange decides who makes it, as `os_handle.cc`'s `ensure` does for its table, whose own
`time_sleep(0.0001)` at line 112 goes the same way). The fast path is unchanged: one atomic
load when the library is loaded.

### One pump a pass (EV5): moved to slice 3

Not built here (Decided 6): the pumps it counts are SDL's own, in its wait. As written at
review:

`demand_frame` and `decoupled_pass` have pumped by the time they say "draw". The frame's
body is told so (`s.pumped`), and skips its own `platform_pump` for that pass. Under
continuous pacing nothing changes: the body's pump is the only one. The raw input
compared before and after is the first pump's, which is the one that read it.

### A read in flight is pumped for, not ticked for (EV6)

In the tool's loop, `io_busy` splits. A completion to take, or a request queued that the
pump has yet to hand over, is a reason to tick, as now. A read in flight with nothing to
take is a reason to come round again and pump, and nothing else:

```
platform_pump
if (in flight, nothing completed, nothing else asks)  ->  time_sleep(0.0001), continue
```

The 0.1 ms stays until the ring's descriptor is in the wait (slice 2): a tool that reads
many files one after another would otherwise wait `kPlatformSoon`, 4 ms, for each. What
goes is the `engine_frame` between. The comment above the loop that says the workers wake
it is made true of what it describes (tasks) and says of reads what is so.

The frame loop's `demand_frame` has the same `io->pending()` test and gets the same split.

### Continuous pacing does its housekeeping (EV7)

Once a pass, after the pump, the continuous body calls `engine_wake(engine)` and a new
`platform_members_tend(engine)`: `platform_members_soon`'s letting-go without its answer.
`engine_wake`'s result is not used there (a frame is coming anyway); what it does is ask
each waker, so a watch is restated and `wake_due` means the same under every pacing.
`platform_idle_time` calls `platform_members_tend` too, so the letting-go is written once.

### The watch thread and a number given out again (EV8)

A test first, in `platform_tests`: a pipe added as a standing member, the watch thread
asleep on it, the pipe's read end closed with `os_handle` and a new pipe opened until one
has its number, a byte written to that one. The thread's passes are counted (a counter in
`WakeWatch`, read by the test) over 50 ms with no `platform_wait` called.

If the count runs away, the fix is in `watch_main`: a descriptor that fired and matched no
entry is remembered for that pass and left out of the next `poll`, and the set is built
again only when it is poked. Closing a watched handle also pokes the thread
(`os_handle_close` knows the handle's kind; the watch keeps one flag saying it has
members), so a closed number leaves the set before anything else can have it.

If it does not run away, the test stays, the record's line is struck, and Status says why.

### What the window's wait does (EV9)

Measured, not changed: `wake-numbers.sh --pads` runs idle with a gamepad open (a virtual
one by `uinput` where the machine allows; by hand otherwise), and once with
`SDL_VIDEO_DRIVER=x11`. The number is main's wakeups a second. About 4 is the wait
holding; about 1,000 is SDL sleeping a millisecond at a time. What is found goes into the
record in place of *suspected*, and into slice 3's reasons either way.

### A deadline is not rounded (EV10)

`net_unix_posix.cc`'s three waits call `ppoll` with a `timespec` on Linux and Android,
and keep `poll` and `poll_ms` on Apple, which has no `ppoll`. The watch thread waits
without a time and is not touched.

## Out of scope

- **One pump a pass (EV5).** Moved to slice 3 after it was measured (Decided 6): in the
  hidden window `wake-numbers.sh` runs, the two extra pumps a line are inside
  `SDL_WaitEventTimeout`, not the frame's body.
- **The dispatcher, and everything that needs one.** epoll under `platform_wait`, write
  interest, the ring's descriptor in the wait, the 64 handles: slice 2.
- **The CLI accepting only when its listener stirred.** The record put it here. It needs
  the wait to say which handle fired, and `wake_watch_readable` is a `poll` of its own:
  no syscall saved. Slice 2, where the dispatcher hands the handle back.
- **No `os_event_set` while a window's waiter is set.** Also the record's. `hid_wait`
  answers -1 while the window is closed and the platform then waits on the event, so a
  wake that skipped the event could be lost; guarding that is a flag and a second look
  on each side. With no waiter asleep on it the set is a lock and a signal that make no
  syscall. Not worth the race. It goes with the event itself in slice 2.
- **Android's and iOS's `wake`.** The record's too. Nothing here can build or measure
  them: the ports' catch-up, with the looper's pipe named there.
- **The other timeouts in the record's table**: goldberg's 2 ms and 50 ms, power's 50 ms,
  `Process::wait`'s 1 ms, the 250 ms slices. Each is in code a later slice rewrites.
- **A job worker woken for a tick that has nothing for it.** Seen in the trace, one a
  line. The pool's, and a measurement of its own.
- **The audio mutex held across a decode.** Not an event. Noted in the record.
- **Windows and macOS**: `SetThreadDescription` and Apple's name are written, not built.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| EV1 | `tools/wake-numbers.sh`: idle, a line every 10 ms, back to back, the syscalls; `sockit2m`'s client for another program's port; the baseline on `main` in Status | P0 |
| EV2 | `os_thread_start` takes a name; `os_thread_name`; both name the profiler's track; every thread of the engine's named as in the table | P0 |
| EV3 | `http_provider_stop` waits on an event; after its timeout it frees nothing the net thread holds | P0 |
| EV8 | The test; the fix if the test shows the spin; the record corrected either way | P0 |
| W1 | Every game's demo hashes and render-gate's pictures as they were; `kormake test` as it was | P0 |
| EV5 | ~~One pump a pass that draws, under demand and decoupled pacing~~: slice 3 (Decided 6) | — |
| EV6 | No tick for a read in flight, in the tool's loop and `demand_frame` | P1 |
| EV7 | `engine_wake` and `platform_members_tend` once a pass under continuous pacing | P1 |
| EV4 | net_tls's loader and `os_handle.cc`'s `ensure` wait on a mutex | P1 |
| EV9 | The window's wait measured with a gamepad and on X11; the record corrected | P1 |
| EV10 | `ppoll` with a `timespec` in the net waits, Linux and Android | P2 |
| R14 | core's module page and quick reference change with `os_thread.h`; `docs/tasks.md` gains "measure what a wake costs"; `tools/doccheck.sh` reports nothing new | P0 |

## Milestones

1. **The measurement** (EV1). Before any fix, so the baseline is `main`'s. Its numbers
   against the record's are the first check of the record itself.
2. **Names** (EV2). The signature changes, every call follows. No behaviour changes;
   `wake-numbers.sh` then prints threads by name, which every later milestone reads.
3. **The suspected items** (EV8, EV9). The test and the measurement, then the fix if
   there is one to make. The record is edited here.
4. **The spins** (EV3, EV4). http's and net_tls's tests, and platform's, under
   `--sanitize thread`.
5. **The loops** (EV6, EV7, EV10; EV5 moved to slice 3). `wake-numbers.sh` after each, and the tool's
   tick count for EV6 from `sockit2m`'s file scenario under the tool loop.

**Verification.** `kormake test` on linux-debug, linux-dev and linux-ship after every
milestone. core, platform, net, net_tls and http under `--sanitize thread` after
milestones 2 and 4. `tools/determinism-check.sh` and `tools/render-gate.sh` after
milestone 5, since it is the one that touches the frame loop. `wake-numbers.sh` before
and after, both tables in Status. The Win32 and Apple halves of EV2 are written, not
built.

## Decided

Dec 6, 2026, by the owner, at review.

1. **The name is a required argument of `os_thread_start`.** All 33 calls change. A
   thread the engine did not start names itself with `os_thread_name`.
2. **After `http_provider_stop`'s 5 s, what the net thread may still hold is leaked**,
   with a count in the warning, not freed.
3. **EV6's 0.1 ms sleep stays until slice 2** puts the ring's descriptor in the wait. No
   wait in `io_uring_enter` in between.
4. **The client for EV1 is a scenario of `sockit2m`'s**, for now.
5. **Three things the record listed for this slice move**, as Out of scope says: the CLI's
   accept and the event's set to slice 2, Android's and iOS's wake to the ports' catch-up.
6. **EV5 moves to slice 3.** Dec 6, after milestone 5's trace: in the hidden window the
   frame's body never pumps, and the two pumps a line beyond `decoupled_pass`'s are SDL's,
   inside `SDL_WaitEventTimeout`. Skipping the body's pump would change nothing in EV1's
   table. Slice 3, which takes the window's wait out of SDL, owns both: the body's second
   pump under a shown window, and SDL's in its wait.

## Status

**Milestone 1, the measurement (EV1): built.** `tools/wake-numbers.sh` and `sockit2m --to`
(`examples/sockit2m/src/remote.cc`). The baseline, on `main`'s code (2242775f, which
changes no code since 783a81e8), linux-dev, Ryzen 7 7840U, Wayland, governor powersave:

| | baseline | the record's |
|---|---|---|
| threads | 28 | 28 |
| main's wakeups a second, idle | 4.0 | about 4 |
| round trip every 10 ms, p50 / p90 / p99 | 0.56 / 0.77 / 1.25 ms | 0.48 / — / 0.87 ms |
| round trip back to back, p50 | 0.03 ms | 0.06 ms |
| wakeups a line, all threads | 6.0: main 1.7, the Wayland reader 1.3, the engine's others 3.0 | about 5: main 1.7, watch 2, Wayland reader 1.3 |
| main's syscalls a line | 28.7, 15.9 of them zero-time polls | about 37, 22 of them `poll` or `ppoll` with no time |

Near enough to say the record holds in its shape and its order. Where it differs:

- The p99 moves from run to run between 0.9 and 1.5 ms on this machine at powersave;
  p50 between 0.46 and 0.61. Quote p50 and p90 for a change, p99 only with several runs.
- The engine's other threads wake 3.0 a line where the record has the watch thread's 2:
  the job worker the trace saw one a line (Out of scope) is the third. Until milestone 2
  names them they are one row.
- Main's syscalls are counted here only between the first line's send and the last one's
  answer, and a call strace splits across two lines once; the record's 37 was counted by
  hand over a wider window. The script's count is the one later slices compare against.

Back to back is quicker than the record's (0.03 against 0.06 ms): the client is now the
engine's own, in C++, where the record's was Python.

**Milestone 2, names (EV2): built.** `os_thread_start` takes a name and `os_thread_name`
names a thread the engine did not start; both call `prof_thread_name`, which now only
remembers the name (a thread's ring takes it when the thread first records, so naming
claims no ring). Every thread in the table is named, the three `prof_thread_name` calls
are gone, and the lookup's helper, Android's ring workers and its audio restart thread name
themselves (`lookup`, `io ring`, `audio restart`): `OsThread` cannot say detached. Not in
the table and named here: `net peer`, `window` (Win32's), `floor` (cpukiller's). A
`tool_task` is `task ` and its name, cut to 15 bytes where it is made, so the dev build's
warning for a cut name stays for names that were not meant to be. Windows' and Apple's
halves are written, not built.

One change from the table. On Linux the process's first thread keeps the program's name
for the OS and is `main` only in the profiler: that thread's name is the process's, in
`ps`, `pgrep`, `killall` and `top` without `-H`, and every game would be called `main`
there. `top -H` shows it as the program, every other thread by its own name; a profile
calls it `main`. A loop on another thread (Android's game thread) takes `main` in both.

`wake-numbers.sh` after it, a line every 10 ms, wakeups a line: watch 2.0, main 1.7, the
Wayland reader 1.3, a job worker 1.0. The record's split exactly, with the job worker it
left out. Idle, the job workers wake 4 times a second between them, one a heartbeat.

**Milestone 3, the suspected items (EV8, EV9): measured, nothing to fix.**

EV8 is struck. `platform_tests`' "a number given out again" closes a standing member's
pipe under the watch thread's `poll`, opens a pipe that takes its number, puts a byte in
it, and counts the thread's passes over 50 ms (`wake_watch_passes`, a counter in
`WakeWatch`). It makes none: a `poll` under way holds the file, not the number, and never
sees the new pipe. A byte down the old pipe's write end makes it return for a number no
entry names; it then builds its set from each handle's value, the closed one's is -1, and
it sleeps after one pass. With the set built from the stale number instead (tried, not
kept) the test fails at 78,214 passes. No fix is made; the PRD's for it (left out for a
pass, a poke on close) is not built.

EV9 is confirmed for a gamepad and struck for a hidden window. `wake-numbers.sh --pads`,
idle, a virtual gamepad by uinput (`/dev/uinput` is writable here by an ACL):

| display | gamepad | main's wakeups a second | all threads' |
|---|---|---:|---:|
| Wayland | none | 4 | 8 |
| Wayland | virtual | 932 | 936 |
| X11 (XWayland) | none | 4 | 8 |
| X11 (XWayland) | virtual | 948 | 952 |

With a gamepad open SDL wakes every millisecond on both; with none the wait holds on both,
the window hidden. The record says so in place of *suspected*, as one of slice 3's reasons.

**Milestone 4, the spins (EV3, EV4): built.** `http_provider_stop` waits on
`HttpState::stopped_ev`, set by the guest's pass beside `stopped`. After 5 s it warns with
the exchanges and connections it leaves, frees the main thread's own (the inbox, the
outbox, the shares, what the pump collected) and leaks the rest, the state, its lock and
the files thread with it: what the net thread may still be in. That path is written and
not run: nothing in the tests stalls the net thread for 5 s.

net_tls's loader takes `g_load_lock`, an `OsMutex` made once: `g_state`'s compare and
exchange picks who makes it, and the others pause (`atomic_pause`) only for the few
instructions of its `os_mutex_init`, then sleep on the lock through the `dlopen`. Loaded,
it is one atomic load, as before. `os_handle.cc`'s `ensure` is the same, its maker holding
the table's own lock while it makes the table. No `time_sleep` is left in http's or
net_tls's sources. core, platform, net, net_tls and http pass under `--sanitize thread`.

Rebased onto `main`'s Android catch-up (net slice 5), whose SSLEngine loader
(`net_tls/src/android/sslengine.cc`) came with the same spinlock and a 0.5 ms poll for the
thread that makes a Java VM. It takes the same mutex made once, and waits for the VM on an
`OsEvent` in `VmStart`; that thread names itself `tls vm`. net_tls's tests pass in the
emulator (`kormake test net_tls androidemu-debug`, 8,512 checks), the VM made by that path.

**Milestone 5, the loops: EV6, EV7 and EV10 built; EV5 moved to slice 3 (Decided 6).**

EV6. The tool loop ticks for a completion to take or a request the pump has yet to hand
over; a read in flight with nothing else asking goes round again to pump, 0.1 ms apart, and
runs no tick. `demand_frame` wants a frame for those and for tasks and providers, as
before, and not for a read in flight alone, which the idle wait polls for. Measured with
`kpack --prof-report pack out.kpak modules` (every file through the queue, hot): 63 to 65
ticks before, 7 or 8 after, 0.17 s either way. Not measured against `--io sync`, as the
exit criterion has it: a tool takes no `--io`.

EV7. The continuous body, after its pump, calls `engine_wake` and the new
`platform_members_tend`, which is `platform_members_soon`'s letting-go without its answer
(`platform_idle_time` still calls `platform_members_soon`, so the letting-go is written
once). Built and run under the tests, the determinism check and the render gate; no test
of its own says a closed member is let go within a frame.

EV10. `net_unix_posix.cc`'s two `poll`s (`net_wait_many`, which `net_wait` calls, and a
Unix-domain connect's wait) go through `poll_for`: `ppoll` with a `timespec` on Linux and
Android, `poll` and `poll_ms` on Apple. `net_posix.cc`'s straight-line helpers
(`net_wait_writable`, `net_wait_readable`) still round up: not the net thread's deadlines.

EV5 is not built, because what it was to fix is not where the PRD put it. In the case
`wake-numbers.sh` measures, a hidden window, the frame's body never runs: every pass is
`decoupled_pass`, which pumps once and ticks. The trace of one line shows three pumps of
six zero-time polls each: `decoupled_pass`'s, then two inside `platform_wait`, which are
SDL's own `SDL_WaitEventTimeout` pumping before it sleeps. Skipping the body's pump when
`demand_frame` or `decoupled_pass` has pumped is still right for a shown window under
demand pacing, but it moves nothing in EV1's table, so the exit criterion ("zero-time polls
a line fall by about half") cannot be met by it. What would meet it is SDL's wait, slice
3's. The owner moved EV5 there (Decided 6).

`wake-numbers.sh` after milestone 5: p50 0.48 ms, p99 0.90 ms; wakeups a line 6.0 (main
1.7, watch 2.0, Wayland reader 1.3, job 1.0); main's syscalls 28.8 a line, 15.9 zero-time
polls. As before it, as expected: nothing built here is on that path.

`tools/determinism-check.sh`: ok. `tools/render-gate.sh linux vulkan`: 53 of 53 gallery
pictures within tolerance, sort checks and validation clean, one check failed for want of a
baseline (`--baseline` at `main`, never taken on this machine); this slice changes no
shader.
