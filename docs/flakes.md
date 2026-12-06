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

  A guess, not a finding: the reload and font tests wait about two seconds for an asset
  to settle, and a loaded machine could miss that.
- **`goldberg_tests`' `berg cli` test**, linux-ship, Nov 24. Passed on rerun
  ([Engine Slice 12](PRDs/Engine-Slice-12-PRD.md)).
- **`platform_tests`' `io tasks`** on windows-debug, Nov 24, during a full run. Its
  `free()` must return within a second. Passed on rerun
  ([Engine Slice 12](PRDs/Engine-Slice-12-PRD.md)).

## Explained, not fixed

- **A random test port inside Linux's range for outgoing ports.** Two tests pick their
  listening port at random from a range that overlaps the ports Linux hands out for
  outgoing connections:
  - `cli`'s TCP test uses 42,000 to 62,000;
  - `goldberg`'s `watch` test uses 41,000 to 61,000.

  After the network suites, tens of thousands of sockets sit in TIME-WAIT (14,709 and
  34,108 were counted), and the port the test picked can be one of them. Each passes alone,
  or once those sockets have gone. Seen on Dec 5 at linux-dev and linux-ship
  ([Net Slice 4](PRDs/Net-Slice-4-PRD.md), milestones 2 to 5), and earlier as an
  unexplained `goldberg` `watch` failure ([Krome Slice 7](PRDs/Krome-Slice-7-PRD.md)). The
  fix is a port the OS picks (bind to 0), or a range below 32,768.
