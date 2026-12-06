# sockit2m

Sock it to me: an I/O torture test the way the engine does I/O. Nothing blocks and
everything is pumped. It writes a working set of files, reads it back through the I/O
queue cold and hot with a bounded number of reads in flight, blasts loopback TCP through
the non-blocking sockets with an echo server on the same thread (bulk chunks, then
CLI-sized lines), runs file reads and the socket echo at the same time, and loads the
whole set again at idle priority from the slack of paced frames. Every byte that comes
back is checked against the pattern that went out. The numbers are throughput, request
latency, message rate and round trip, and how long a frame takes at worst and at the
99th percentile, which is the number that says whether a sim would have hitched.

## Building and running

From the repository root, once, to build the build tool:

```bash
tools/kormake/bootstrap.sh
```

Then build the configuration you want and run the executable from its bin directory
(no window, no assets: the tool runs anywhere):

```bash
tools/kormake/bin/linux/kormake sockit2m dev    # or, in this directory: kormake dev
build/linux-dev/bin/sockit2m --quick
```

`kormake sockit2m` builds this example and what it links, in linux-debug unless a config follows:
debug is everything checked with the validation layers on, `dev` the build to measure
with, `ship` neither. `kormake test sockit2m` runs its tests; at the root, `kormake` builds
every module and example and `kormake test` runs every suite.
The debug build runs too, but it measures its own checks: use dev for numbers.

## Two modes

**Engine** (the default). The jobs are stepped by a module's systems the way a game's I/O
runs: the platform module owns the queue and `platform_pump` pumps it once per frame;
`sockit2m.sockets` steps the echo server and the clients once per tick in phase Input;
`sockit2m.files` reaps and refills in PreSim on the main thread; the driver loop is
`platform_pump` plus `engine_frame` on real time with a fixed tick clock (`--tick-hz`,
60 by default); file data lands in the module's allocator; the idle scenario paces frames
and hands the slack to the Work cycle (`engine_work`). The platform module needs no display and
links no SDL. This is what a game gets.

**Direct** (`--direct`). The same jobs in a tight loop over the primitives: an `IoQueue`
of its own pumped as fast as it can, sockets stepped every iteration. This is what the
primitives can do. `--compare` prints both in one table with a mode column.

## Another program's CLI

`--to PORT [--every MS] [--count N] [--line TEXT]` runs none of the above. It is the lines
scenario's client against another program's CLI on 127.0.0.1: one line at a time, each sent
once the last was answered and `--every` milliseconds (10 by default; 0, back to back) have
passed since it went, and it prints one line of round trips (least, p50, p90, p99, most,
mean). The line is one the CLI refuses, so the program does the least a command can make
it do. `tools/wake-numbers.sh` runs it against `ticker` while it reads ticker's threads.

## The scenarios

| scenario | what it measures |
|---|---|
| fs write | the disk's write number: `fwrite` then `sync` (on Windows, `FlushFileBuffers` on each file), setup |
| fs read cold | the set evicted from the page cache, read through the async ring (io_uring, Windows I/O rings) with `--inflight` reads out. Linux evicts with `posix_fadvise`; Windows opens each file once with `FILE_FLAG_NO_BUFFERING`, which makes the cache manager purge it; macOS cannot evict without root, so there it is warm and the run warns |
| fs read hot | the same with the cache warm: the kernel completes the reads inside the submit |
| fs read sync | the synchronous backend, hot (direct mode only; the platform's queue chose its backend) |
| sockets bulk | `--conns` connections each streaming `--chunk` KB chunks, echoed and verified byte for byte |
| sockets lines | four connections sending `N\n` lines, timed round trip: the CLI's shape |
| stream bulk, stream lines | the two above on the I/O queue's streams (net slice 2): `net`'s thread does every send and receive, the tick only copies bytes in and out. The rows to read against the polled ones; each says the main thread's time in the network's calls (a tick's, or a pump's direct) and its wakes of the net thread |
| stream splice | stream bulk with the echo done by `splice(s, s)` on the net thread: no tick touches the echo |
| stream conns 16, 256, 1024 | that many connections open, one busy: the net thread's time a pass as its wait grows (1024 is left out of `--quick`) |
| stream connect | connections opened and closed as fast as they complete, 16 at a time |
| tls bulk, tls splice | stream bulk and stream splice with TLS at both ends (net slice 3; `net_tls`, the test certificates of `modules/net_tls/tests/data`) |
| tls handshakes, tls handshakes rsa | stream connect with TLS: full handshakes a second, both ends on the one net thread, with an ECDSA P-256 key and with RSA 2048 |
| tls burst | one TLS stream, alone for the first half of the run, then beside bursts of 64 handshakes at once: the stream's rate in each half, the handshakes a second, the thread's longest pass |
| datagrams | `--conns` UDP sockets each sending 1,200-byte datagrams (`kNetDatagramSafe`) to one that echoes them, every byte verified: a netcode's shape. At most 64 are out at once, which is what one socket's receive buffer holds at the OS's default. Lost datagrams are counted and are not errors; wrong ones are |
| both | file reads and the echo together, with the queue's byte budget |
| both, no budget | the same with the budget lifted: what the budget buys |
| idle reads cold, hot | every read at `IoPriority::Idle`, frames paced at `--frame-ms` (one tick by default): the disk served only from the slack |

Each row reports throughput, latency, what was verified, and the frame (or pump) time at
average, p99 and worst. The run fails, with a non-zero exit, on any data error, dropped
byte, or allocation left live: after each scenario, any block its jobs took and did not
give back (they allocate through a counting allocator of the program's own), and at the
exit, with the engine shut down, anything at all.

## What it found

On the development laptop (NVMe, 256 MB in 256 files, 8 connections), engine mode at
60 Hz: cold reads 1.27 GB/s at 3 us per frame; hot reads 1.65 GB/s with a worst frame of
9 ms under the 8 MB budget against 34 ms unbounded; sockets 120 MB/s each way, which is
exactly the 256 KB flow mark times eight connections times the tick rate (four times
that at `--tick-hz 240`), and a line round trip of one tick; under file load the sockets
keep 103% of their solo rate with the budget and 79% without, with a 45 ms worst frame;
256 MB of idle reads load from the slack of 16.7 ms frames at 1.37 GB/s cold with the
frame's work staying at the period. Direct mode: sockets 700 MB/s each way and 13.8 M
lines per second at 0.3 ms round trip. Zero data errors throughout.

On Windows 11 on the same laptop (2026-11-13, the same set, dev build), the queue on
Windows I/O rings: cold reads 1.69 GB/s at 4 us per frame, against 0.75 GB/s with
`--io sync`; in direct mode a cold pump costs 0.4 ms on the ring against 11.7 ms
synchronous. Hot reads 2.1 GB/s on either backend (a hot read is a copy inside the
submit, as with io_uring), worst frame 8 ms under the budget. Idle reads from the slack
1.36 GB/s cold (0.59 synchronous). Sockets the same 120 MB/s each way in engine mode and
100% of solo under file load with the budget; direct mode is loopback's own number,
260 MB/s each way and 7.9 M lines per second at 0.55 ms round trip, under half of
Linux's. Zero data errors. The ring needs overlapped handles: on a synchronous one
Windows performs the ring's reads one by one inside the submit (cold: 0.8 GB/s, the
whole read time spent in the pump), so `os_file_open` makes every handle overlapped.

On macOS (an M3 Max, 2026-11-13, dev build, three runs of each backend, medians), the
queue on the dispatch ring (Grand Central Dispatch's workers doing `pread`; macOS has no
kernel ring): in direct mode 8.8 GB/s cold and 9.2 hot against 6.2 and 6.6 with `--io
sync` (1.4 times), latency 6.5 ms against 9.2, worst pump 1.0 ms against 1.6; idle reads
from the slack 4.5 GB/s cold and 7.0 hot against 3.5 and 4.8; direct mode with sockets and
no budget keeps sockets at 279 MB/s against 145. Engine-mode reads are 3.0 GB/s on both:
their latency is a tick, and the tick, not the backend, sets that number. The cold pass is
partly warm (macOS cannot drop one file's pages without privileges). Sockets as before:
120 MB/s each way in engine mode, 629 MB/s and 10.4 M lines per second direct. Zero data
errors.

Datagrams and IPv6 (net slice 1, 2026-12-02, the same laptop, dev build). `--v6` runs the
socket and datagram scenarios over `::1`, and costs nothing that shows: engine mode is the
same 120.0 MB/s each way and 245,760 lines per second as over `127.0.0.1`, direct mode
634 MB/s against 655 and 12.8 M lines per second against 13.0. The datagram echo in engine
mode is 3,840 datagrams per second at 60 Hz and 15,360 at 240: the 64 out at once times the
tick rate, with a round trip of one tick (16.6 ms) and a worst frame of 1.0 ms. Direct mode
is 133,000 a second over `127.0.0.1` (152 MB/s, round trip 0.48 ms) and 122,000 over `::1`.
None lost and none wrong in any run. With 256 out for each socket instead of 64 in all, the
first round lost 7,332 of them every time, in both modes: the echo socket's buffer was full,
and nothing queues. A netcode on `NetDatagram` paces what it sends by what comes back, or
loses it.

Streams (net slice 2, 2026-12-03, the same laptop, dev build, `--compare`, 3 s runs).
Engine mode at 60 Hz: stream bulk 331 MB/s each way against the polled sockets' 120, since
a tick is no longer bound to what the kernel holds: the thread keeps the socket's buffers
moving between ticks and each queue holds 1 MB. The main thread's time in the network's
calls is 1.6 ms a tick for 5.5 MB moved, against 1.2 ms for 2 MB polled: a third of the
cost a byte. A line's round trip is two ticks (32.3 ms) where the polled one is one: the
client and the echo are in the same tick, and the echo's bytes reach the client's stream
through the thread a moment after the tick has read it. A peer outside the program (a
person at `nc`) sees no such second tick. The splice echo runs at 510 MB/s with the tick
touching only the clients. Open idle connections cost the thread's pass: 12, 46 and 94 us
at 16, 256 and 1,024 (`net_wait_many` is `poll` over all of them). Connects and closes:
24,000 a second direct, 960 in engine mode (16 at a time, reaped once a tick). Direct mode:
744 MB/s each way, 6.0 M lines a second at a 1.0 ms round trip, the main thread 0.12 ms a
pump in the queue's calls against 0.93 polled. Under `strace -f`, two seconds of stream
bulk in engine mode make no socket call on the main thread at all: its system calls are
130 eventfd writes, the net thread's wakes, and the files and log lines of the run's
setup. The polled run's main thread made 10,488 `recvfrom` and 1,904 `sendto`.

The pattern, 2026-12-04. Until then sockit2m made and checked its pattern a byte at a
time, and in direct mode that, not the network, was the bound: `stream bulk` at 744 MB/s
had the main thread busy the whole run and 0.002 ms a pump in the queue's calls. The
pattern is now a 2 MB table (its byte depends on the offset's low 21 bits), and filling or
checking a chunk is a copy or compare 16 bytes at a time: 30 GB/s where the arithmetic did
2.7. Direct mode, dev, 8 connections: stream bulk 2,967 MB/s each way, polled sockets
2,388, splice 1,927, every byte checked; raw loopback TCP in C with one thread making every
socket call of the echo gets 2.5 to 3.1 GB/s on this laptop, so `net` carries what one
thread can. The stream queues are 256 KB (`--queue`): at 1 MB, 16 streams' rings are 32 MB
that every byte passes twice, past the 16 MB L3, and direct bulk is 1,940. Engine mode is
120 MB/s for both stream bulk and splice, the same as the polled sockets: the client's
256 KB flow mark times eight connections times the tick rate. The 331 and 510 above were
the slow pattern's doing: filling a chunk took long enough that the net thread sent some
of `unsent` while the client was still writing in the same tick, so it wrote past the
mark. Now it reaches the mark in microseconds and the tick moves what the mark allows.

TLS, 2026-12-04 (net slice 3, milestone 5; dev, 3 s a row, the laptop loaded by another
build at a load average of 7). Engine mode: TLS bulk and splice 119 and 120 MB/s, the same as
plain streams, since the tick and the flow mark bound them; the main thread 0.6 ms a tick in
the queue's calls and frame p99 under a microsecond; 955 handshakes a second (ECDSA) and
949 (RSA), both ends on the one thread. Direct mode: TLS bulk 685 MB/s and splice 701 each
way against plain streams' 2,967 and 1,927: every byte is encrypted and decrypted at both
ends on the one thread. 1,184 and 992 handshakes a second. **`tls burst`**: in engine mode
the stream holds its rate beside the bursts (105%), but the thread's longest pass is about
20 ms, more than a frame, during which no other connection is served; in direct mode the
stream falls to 23% of its rate alone (15 to 19% in runs under a heavier load, with
passes of 70 to 85 ms). A pass serves every connection that is ready, and 64 handshakes
at both ends are about a millisecond each. The slice's PRD sent that number to review.

Handshakes on a thread of their own (net slice 3, Decided 9; dev, 4 s, load average 5 to
6): in direct mode the stream keeps 79 to 84% of its rate alone beside the bursts, at
1,050 to 1,120 handshakes a second; in engine mode 105%, frame p99 under a microsecond.
The handshake thread's longest pass is 18 to 27 ms (a burst's 64 at both ends) and touches
no stream. The net thread's longest passes in a burst are 4 to 6 ms: the connections a
burst churns through (64 connects, 64 accepts, 128 TLS closes and frees), with 10 to 20 ms
outliers on the loaded machine that no work accounts for. The burst row names both
threads' longest pass.

The leak check once compared the whole process against a baseline taken after startup,
and failed every engine-mode scenario by the same 5 allocations (84 KB): the platform's
D-Bus connection growing its buffers on its own thread after the baseline. Memory the
engine's threads take in their own time is not a scenario's, so each scenario now answers
for its jobs' memory and the exit for the whole.

The findings that changed the engine: a pump's cost is proportional to the bytes it
admits, hence the queue's byte budget; sockets served from a tick system are bound by
what the kernel buffers hold per tick; the first cold submission of 64 MB costs 43 ms
where 8 MB costs 5. `docs/design/idle.md` has the design that came of it.

## Options

| option | default | what |
|---|---|---|
| `--dir PATH` | next to the executable | where the working set goes |
| `--files N`, `--size KB` | 256, 1024 | the working set |
| `--inflight N` | 64 | reads out at once (the queue's byte budget still applies) |
| `--conns N`, `--chunk KB` | 8, 64 | the socket torture |
| `--queue KB` | 256 | each busy stream's queue limits, both ways (the `stream` rows); at 1024 the 16 streams' queues outgrow the cache |
| `--seconds S` | 3 | per socket run |
| `--tick-hz N` | 60 | the engine's tick clock |
| `--budget KB` | the queue's (8192) | bytes per pump; 0 is unlimited |
| `--frame-ms N` | one tick | the paced period of the idle scenarios |
| `--quick` | | a small set, one-second socket runs |
| `--keep` | | leave the files behind |
| `--v6` | | the socket and datagram scenarios over `::1` instead of `127.0.0.1` |
| `--io sync`, `--io ring` | the platform's choice | the queue's backend in both modes: `ring` is io_uring, Windows I/O rings, or the dispatch ring on the Apple family |
| `--direct`, `--compare` | | the tight loop instead; both |
| `--only NAME` | | the scenarios whose names begin with NAME, alone: for `strace` and the like |

## Where things are

| file | what |
|---|---|
| `src/torture.h`, `src/torture.cc` | `Options`, the pattern, `PumpClock`, the working set, `FsJob`, `SockJob`, `DgramJob`, and the module with its two systems |
| `src/stream.cc` | `StreamJob`: the socket scenarios on the I/O queue's streams, `net` attached; the TLS scenarios with `net_tls` |
| `src/main.cc` | the driver (engine or direct), the scenarios, the report, `main` |
| `include/korvid/sockit2m/module.h` | the record, `sockit2m_set_jobs`, `sockit2m_set_datagrams`, `sockit2m_set_stream`, `sockit2m_allocator` |
