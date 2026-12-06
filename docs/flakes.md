# Known flakes

Tests that have failed once and then passed, kept here so a flake outlives the slice that
saw it. Each entry says what failed, where, what is known, and where it was first written
down. When one is explained and fixed, remove it and say so in the commit. When a new one
turns up, add it here as well as in the milestone's status.

A full run means every suite at once (`ninja -k 0` on the test targets), which loads the
machine far more than any one suite does.

## Not explained

- **Crashes (signal 11) in programs on the platform's queue, in full runs only.** None has
  reproduced alone, under load or under a sanitizer, and no core was kept. Next time, set
  `ulimit -c unlimited` before the run and keep the core.
  - `cli_tests`, linux-dev, Dec 5. Then 92 clean runs, alone and twelve at a time.
    `cli` uses files and the queue, and no lent stream
    ([Net Slice 4](PRDs/Net-Slice-4-PRD.md), milestone 5).
  - `goldberg_tests`, linux-dev, Dec 5. Then four clean runs
    ([Net Slice 4](PRDs/Net-Slice-4-PRD.md), milestone 4).
  - `goldberg_tests`, linux-dev, Dec 3, with another build running. Then 13 clean runs,
    three of them under load, and clean under both sanitizers
    ([Net Slice 2](PRDs/Net-Slice-2-PRD.md), milestone 5, second part).
- **`asset_tests`: one check fails, in full runs.**
  - The glyph check at linux-dev on Dec 5 ([Net Slice 4](PRDs/Net-Slice-4-PRD.md),
    milestone 4).
  - Unnamed checks at linux-dev and linux-ship on Dec 3, with the failing line not kept.
    Each was followed by 40 to 50 clean runs, alone and under load
    ([Net Slice 2](PRDs/Net-Slice-2-PRD.md), milestones 5 and 6).
  - The font fallback, which waits on a read, at linux-dev on Nov 24
    ([Engine Slice 12](PRDs/Engine-Slice-12-PRD.md)).
  - The font fallback again (`font_test.cc:107`), at linux-ship on Dec 6, in a full run
    (Events slice 2, milestone 5); three runs alone passed. Its wait is 2,000 frames of
    `platform_pump` and `engine_frame` with no sleep between, so it lasts as long as 2,000
    frames take, not a time: a read slower than that, on a loaded machine, misses it.
    Nothing in the slice touches that loop. A wait by time (as `settle` has, a
    millisecond between frames) would not race.

  A guess, not a finding: the reload and font tests wait about two seconds for an asset
  to settle, and a loaded machine could miss that.
- **`http_tests`' `http pool (thread), two a host`, `!left && at[3] < at[2]`**, macos-dev
  in a full run and macos-debug beside the determinism check, Dec 5; then six clean runs
  alone. Likely the test's own race: the peer accepts the first two connections together
  (`accept_after` 0.3 s), so both of the pool's slots free in one pump and the High and Low
  requests start together; the check compares when they *finish*, which is the peer's and
  loopback's timing, not the pool's order. A check on the order they start in (or one slot
  freed at a time) would not race. Not changed here ([Net Slice 4](PRDs/Net-Slice-4-PRD.md),
  the macOS catch-up).
  Seen again at linux-ship, Dec 6, in a full run (Events slice 2's milestone 1, which
  changes nothing http runs): done at 0.155 s, all four together. It passed run alone.
- **`krome_tests`' `sparse` check, `worst < 8.3`**, linux-dev, Dec 5, in a full run.
  The check is a wall-clock bound: the longest of 181 frames while dragging through
  50,000 rows must fit a 120 Hz refresh. A loaded machine can miss that. Checked in
  dev and ship builds only (`virtual_test.cc`).
  Seen again at macos-dev, Dec 5, in a full run; and at linux-dev, Dec 6, in a full run
  (11.67 ms the longest, 0.26 ms on average; three runs alone passed).
- **`krome_tests`' `placed: timers`**, macos-dev, Dec 5, with every suite run at once. Its
  scene was not ready and settled within 230 frames (`placed_test.cc:282`), and the timer
  checks after it failed with it. Three runs alone passed. A guess, not checked: the scene's
  load finishes on the I/O queue, so a fixed number of frames is a wall-clock bound in
  disguise on a loaded machine.
  Seen again at androidemu-dev, Dec 6, in a full run in the emulator; three runs alone passed.
- **`goldberg_tests`' `berg cli` test**, linux-ship, Nov 24. Passed on rerun
  ([Engine Slice 12](PRDs/Engine-Slice-12-PRD.md)). Its port was random then, and a
  random port could collide with a socket in TIME-WAIT, so this may have been that.
  Since Dec 5 the tests take a port the OS picks. If it is not seen again, remove it.
- **`platform_tests`' `io tasks`** on windows-debug, Nov 24, during a full run. Its
  `free()` must return within a second. Passed on rerun
  ([Engine Slice 12](PRDs/Engine-Slice-12-PRD.md)).
