`user`, `owner`, `error` (errno, by `Err`'s names), `not_found()`, `stat` (a `stat_file`'s answer) |# platform

The operating system as an engine sees it with no display and no devices: a file read
queue with its mounts, the executable's and the user's directories, TCP sockets and Unix-domain ones. It
links no external library, so a tool built on the engine (`kpack`) needs nothing
installed on the build machine beyond the compiler. The window, the keyboard and gamepads
are `platform_hid`'s; the audio device is `platform_audio`'s. Nothing here blocks the
thread that calls it unless its name or its header says it is for tools (the blocking
file calls, `Process::wait`, and the sockets' waiting twins: `write_now`, `accept(seconds)`, `read(buf, cap, seconds)`, `net_connect_local_now`, and KR49's `net_connect_unix_now`, `write_now_with` and `net_wait`): everything else is polled or pumped once per frame, by the
frame loop in a game and by the `tool` module in a tool. The module's own threads are
few and never call a caller's code but to wake it: the queue's task workers once
`start_tasks` asks for them, the ring's workers where the OS has no ring of its own
(Apple, Android), one thread watching what a waiting loop is woken by while a window waits
(on Linux and Android, only the dispatcher's epoll; elsewhere every handle, and always),
and the settings store's writer.

**One shape for all of it.** What the OS opened is a `Handle`, the engine's own, as an
entity or a texture is: it knows what kind of thing it names, describes itself
(`kv_handle_describe`), and goes stale in every copy when what it names is closed. What is opened is closed (`open`, `close`, `is_open`). A blocking call that
can fail takes a last `i32* err`, an errno on every OS, compared by name (`Err::NotFound`,
`core/os_error.h`) and never by number. A read gives an `IoBytes`,
whether it was asked for now or later. What a waiting loop is woken by goes in a
`PlatformWatch`, whatever it is. Times are seconds, paths are UTF-8 with `/`.

## How it works

**Files** (`io.h`). A batched asynchronous read queue shaped like io_uring: submit any
time with a priority, the pump hands reads to the backend and collects completions, and
a completion sits on the list until its consumer reaps it and takes the data. Nothing
completes inline. The async backend is a ring: on Linux an io_uring driven by raw
syscalls, on Windows 11 the OS's I/O rings (`ioringapi.h`, version 3 or later for writes;
looked up in KernelBase by name, so an executable still starts on Windows 10). Either way
one submit per pump, completions reaped without waiting, short reads continued, cancels
honoured when the ring answers, and the same plain file handles the synchronous path
uses. The Apple family and Android have no such ring an app may use, so there the ring is
a few workers behind the same seam. When the OS refuses a ring, or `IoBackend::Sync` asks,
the pump performs the reads itself in priority order. `IoBackend::Ring` asks for the ring
whatever the OS calls it;
`backend_name()` says which ran: `io_uring`, `ioring`, `dispatch` (the Apple family: Grand
Central Dispatch's workers), `threads` (Android, whose apps are refused io_uring: four
threads of the ring's own) or `sync`. A pump is bounded in bytes, not requests
(8 MB per pump, 64 MB in flight by default), because the kernel does work at submission
in proportion to the size; what does not fit waits. `IoPriority::Idle` reads wait for
idle time: the module's Work unit `platform.io_idle` serves them in the Work cycle
(`docs/design/cycles.md`), sized to the time the cycle has left. `docs/design/idle.md`.

**Another module's requests, and streams** (`io_provider.h`, net slice 2). What the task
workers do from inside the queue, a module does from outside: it adds a provider (`net`
does), begins a request for each thing it is asked, finishes it on a thread of its own,
and completes it from the pump. A caller cannot tell its requests from a file's: the same
handle, owner's list, `take`, `cancel` and `drain`. A provider's requests have their own
count, so a burst of reads cannot refuse a connect, nor a storm of connects a read; the
byte budget does not apply to them. A completion's `made` is what a request brought into
being. A **stream** is one of those: a handle of the queue's (`platform.stream`) over two
bounded byte queues, one the holder reads and one it writes, with a backend on its own
thread at the other end. The holder's `read`, `write`, `room`, `unsent`, `shut_write`,
`close` and `stream_info` are a copy and a few atomics: no lock, no system call, no
allocation. Each queue has one writer and one reader, whose positions only grow; a side
that waits (a backend with nothing to send, or a full inbound queue) raises a flag before
it looks once more, and only then does the other side poke it. A queue starts at 4 KiB and
grows to its limit as it fills, with nobody waiting and the holder never allocating
(`io_provider.h` has how). The contract is
`NetSocket`'s: `read` says -1 at the far end's end and the stream still takes writes; it is
over once both ends have said theirs, or on a failure. `write` is all or nothing, and a
refusal is counted. `drain(owner)` closes the owner's streams and asks each provider to
close what else it holds for the owner.

**Sockets** (`net.h`). A listener accepts without blocking; a socket reads what has
arrived and queues what is to be sent, draining the queue when flushed. A queue that
grows past its limit drops writes and counts them rather than stall the frame. Loopback
by default. This is the CLI's transport and may be a game's.

A listener opened by port hears IPv4 and IPv6, on a socket for each (`fds[2]`), at one
port: `127.0.0.1` and `::1`, or with `NetScope::Any` every interface. Every IPv6 socket of
the engine's hears IPv6 alone, so the answer is the same on every OS and a peer's address
is never an IPv4 one dressed as IPv6. A machine without one family opens with the other,
says so in one log line, and `families` has the bits. `net_connect` reaches an address of
either family, `net_connect_now` with a deadline that is kept (an address that drops
packets is `Err::TimedOut` at that time, not minutes later), and each socket knows its
`peer` and `local`. `shut_write` half-closes: no more from this end, reads go on. The
other way round, a socket that has read its peer's end (`ended`) still sends, so it can
answer a peer that asked and half-closed; the connection is over (`closed`) once both
ends have said theirs, or when it fails.

**Addresses** (`net.h`, net slice 1). A `NetAddr` is an IPv4 or IPv6 address with its port:
24 bytes of plain data, the one type for both families. `net_addr_parse` reads
`127.0.0.1:80`, `[::1]:80`, `fe80::1%eth0` and a bare address, and refuses what other
parsers disagree about: a host name, the short and hex dotted forms, a leading zero.
`net_addr_format` writes the one form the engine logs (RFC 5952, a scope as its index), so
two addresses that are equal print the same. An IPv4 address carried inside an IPv6 one
(`::ffff:1.2.3.4`) is always V4.

```cpp
NetAddr a;
if (!net_addr_parse(text, &a, 7000)) return false;   // 7000 unless the text has a port
char shown[kNetAddrText];
net_addr_format(a, shown, sizeof shown);             // "10.0.0.2:7000", "[fe80::1%2]:7000"
```

**Datagrams** (`net.h`, net slice 1). `NetDatagram` is UDP on both families, bound by port
as a listener is or to one address: what a game's own netcode is written on. Nothing waits
and nothing queues. A datagram the kernel will not take now is dropped and counted; one
larger than the buffer it is received into is cut and counted; a send to a port nobody
holds breaks nothing, on any OS (Windows' report of it as a reset is turned off).
`recv_from` says whether there was a datagram and gives its size apart, since an empty one
is one. Broadcast and multicast are options, for finding a game on a LAN: `join` a group on
an interface, `set_multicast` for how far sends go, whether this machine hears its own,
and which interface they leave by. Watched like a socket.

```cpp
NetDatagram d;
d.open(7000, NetScope::Any);
u8 buf[kNetDatagramSafe]; u32 n; NetAddr from;
while (d.recv_from(buf, sizeof buf, &n, &from)) d.send_to(from, reply, reply_size);
```

A port is one socket's: the second to open it gets `Err::AddrInUse`, as a listener does.
For discovery, where two copies of a game on one machine must both hear the port, each
sets `shared` before its `open`:

```cpp
NetDatagram d;
d.shared = true;                 // every holder says so, or the port is taken
d.open(7000, NetScope::Any);
d.join(group, interface_index);  // what is sent to the group reaches each holder
```

Not here: connected UDP, and path-MTU discovery. `kNetDatagramSafe` (1,200) is a payload that crosses the internet whole.

**Names** (`net.h`, net slice 1). `net_lookup_now` gives a host name's addresses under a
deadline that is kept: the OS's lookup cannot be stopped, so on POSIX it runs on a helper
thread that is left to finish when the caller's time is up (8 left behind at most, then
`Err::Busy`), and on Windows it is cancelled. A literal address is parsed and `localhost`
is loopback, with no resolver asked. The name is ASCII, as DNS holds it: one that is not
is `Err::Invalid`, and the `idna` module is what turns a name as people write it into that.
A name that does not exist is `Err::NoName`.

```cpp
NetAddrs found; i32 err = 0;
if (!net_lookup_now(host, 443, &found, 5.0, NetFamily::None, &err)) return fail(os_error_text(err));
for (u32 i = 0; i < found.count; ++i) if (net_connect_now(found.at[i], &sock, 5.0)) break;
```

`net_interfaces` lists this machine's addresses, one call for each, with the interface's
name and index, the prefix and (IPv4) the broadcast address: for a host that wants to say
where it can be reached.

**Unix-domain sockets** (`net.h`, KR49) are for the other way of using a socket: a thread of
its own that speaks a local protocol (D-Bus, a desktop portal). `net_connect_unix_now`
reaches a name (a path, or Linux's abstract namespace), `net_socket_pair` makes two ends
in one process, `read_with` and `write_now_with` carry descriptors with the bytes
(`SCM_RIGHTS`), and `net_wait` sleeps on the socket and a `NetWaker` with no slices, so
an idle thread costs nothing until the peer speaks or another thread wakes it. Linux and
macOS; on Windows each says `EAFNOSUPPORT` until something there needs it.

**D-Bus** (`dbus.h`, engine slice 14). A client of the session and system buses written from
the D-Bus Specification with no library under it, taken from Blackwing's: the desktop's own
services (logind, the screen saver, MPRIS, portals) are reached through it. `dbus_open(Session
or System)` reads the bus's address (`unix:` with `path=` or `abstract=`), authenticates with
`EXTERNAL`, asks for descriptors, says `Hello` and starts the connection's thread, which owns
the socket and sleeps in `net_wait` until the bus speaks or a caller posts: an idle bus costs
no wakeups. `dbus_send`, `dbus_call` (waits for the answer), `dbus_next` (what arrived: calls
to our objects, matched signals, replies), `dbus_reply`, `dbus_signal`, the bus's own
`dbus_request_name` and `dbus_add_match`; `dbus_export` puts an object at a path, and its
thread answers `Introspect`, `Peer` and `Properties` from the description and
`dbus_property_set`. Everything that arrives is checked before it is read: a message that is
not what the specification says is refused in words (`dbus_refused`) and the connection kept;
bytes that cannot be framed end it (`dbus_lost_why`). `DbusWriter` and `DbusReader` are the
wire format, checked against the signature as they go. Linux's: on Windows and macOS
`dbus_open` says so, and the wire format still builds and is tested.

**The machine's sleep** (`power.h`, engine slice 14, KR46). Every program is told, with nothing
to start: `SystemSleeping` in the Input phase of a tick before the machine sleeps, where the OS
says so in advance, and `SystemWoke` after, with the seconds asleep where known. On Linux the
platform's power thread takes a logind delay inhibitor at startup and matches
`PrepareForSleep` (from `org.freedesktop.login1` only); the sleep waits for the tick after the
one that told the program, or 3 s, and a new delay is taken on waking. Windows' suspend and
resume notifications give no delay; macOS's `kIOMessageSystemWillSleep` is allowed after the
program's tick, on a run loop of the platform's own. The phones are told through their app
lifecycle instead.

**Keeping awake** (`power.h`, engine slice 14, KR47). `platform_keep_awake(e, KeepAwake::System
or Display, why)` holds off the machine's idle sleep, or that and the display's, until
`platform_release_awake`; holds count, and a lid closed or a sleep the user asks for is never
stopped. Linux asks the desktop portal's `Inhibit` (GNOME's and KDE's session inhibitor, which
their idle suspend and blanking honour), else logind's idle inhibitor or the screen saver's
`Inhibit`, over D-Bus on a thread of the platform's own, so a hold never blocks a tick;
Windows makes a power request, macOS an IOKit assertion. `platform_awake_state` says what is
held and how, or why not. Not offered on the phones yet. A window does not keep the display
on by itself: the frame loop holds it while a game is played (its window shown and focused
under continuous pacing).

**Watching** (`fs_watch.h`). An `FsWatcher` is given directory trees and polled, like a
socket: no thread of its own, no blocking. The native backend asks the OS (inotify on
Linux, ReadDirectoryChangesW on Windows, FSEvents on macOS); the polling backend, which
is all there is on iOS and Android and what any root can ask for, walks the trees at an
interval and compares sizes and modification times. A link to a directory inside a root is neither
gone down nor reported, on either backend. Events are hints (added, changed, removed, a
directory come or gone, rescan): the reader compares content before believing one. The
header says what holds on both backends. The backend is chosen per root: on a share
(`io_path_is_remote`: NFS, SMB, any FUSE mount) the OS hears only this machine's writes,
so a watcher made with `Auto` polls such a root every `remote_interval` seconds (5), and
`add_root(dir, FsWatchBackend::Poll)` polls one the test misses; `root_backend(id)` says
which a root got. A loop that waits adds the watcher to its `PlatformWatch` and is woken
when there is news; underneath, `wake_handle()` is inotify's descriptor (a `Handle`, else
null), `set_wake(fn, user)` has ReadDirectoryChangesW (a one-shot wait in the thread pool
on each root's read) or FSEvents (its queue's callback) call `fn` once till a poll takes
the news, and `due()` is the time by which `poll()` should next be called for what neither
tells of (a polled root's walk).

**Processes** (`process.h`). `Process::spawn` takes an argument vector, a working
directory and additions to the environment; `running`, `read_out`, `read_err` and `kill`
never block; `wait(seconds)` is for a thread that owns the child and has nothing else to
do. A process whose spawn failed and is used anyway reads as a child that printed nothing
and exited 0, so check spawn's answer (`error` says why). The child has no stdin and its own process group (a job object on Windows), so
killing it takes what it started. `process_supported()` is false only on iOS. For tools.

**Standard input** (`stdin.h`). `io_stdin_read` takes what has arrived on the process's
stdin without blocking, whatever it is (a pipe, a file, a terminal): the CLI's transport
when another program drives this one.

**Directories** (`paths.h`). `platform_base_dir` is the executable's directory (an Apple
bundle's resources), asked of the OS at startup. `platform_user_dir(e, which, org, app)`
is one of the three places a program keeps what is its user's, where each OS keeps that
kind, created on first use: `Settings`, `Data` (saves) and `Cache` (which backups leave
out); the header has the table for every OS. These end in a separator.
`platform_assets_dir` is where the program's loose assets are, and does not.

**Locks.** `io_lock_file(path, who, &lock, holder, cap, &err)` is a lock between
processes by a file's name, asked for without waiting: a tool that must be the only one
on its output tree. The OS lets go of it when the process ends, however it ends.

**Settings** (`settings.h`). `platform_settings(e, org, app)` is the program's store:
named integers, numbers, strings and structs (by their field tables) in `settings.json`
in the settings directory, read whole when opened and written whole, off the calling
thread, soon after each set: to a temporary file, flushed, renamed over the old, so a
kill leaves the old file or the new one. A write holds `settings.lock` between processes
and merges what the file has by key, so two programs writing it lose nothing of each
other's. `settings_flush` waits for what was set; the platform's shutdown writes the rest. Each OS has its own source under `src/<os>/`.

**The pump.** `platform_pump(e)` runs the pump hooks other modules added
(`platform_pump_add`: `platform_hid` turns window events into bus events there), then the
I/O queue's own pump. One call per frame covers every platform module linked.

**The wait.** `platform_wait(e, seconds)` blocks till the window has something for the pump,
`platform_wake(e)` is called, or the time is up, and says which (`PlatformWoken`). It takes
nothing off any queue: the pump after it reads what came. The window's module sets the
wait (`platform_set_waiter`: SDL's `SDL_WaitEventTimeout` with no event to fill, woken by a
user event it pushes). With no window it is the **dispatcher** on Linux and Android: one
`epoll_pwait2` holding every handle every owner watches and an eventfd, on the loop's own
thread, to the microsecond (a kernel before 5.11 has `epoll_wait`, the time rounded up to
a whole millisecond); elsewhere a condition, timed. `platform_wake` may be called from any
thread, not a signal handler; a wake that arrives before the wait begins ends it at once,
and a second wake before the wait has returned costs nothing. A frame loop with nothing to do waits here between passes
(`frameloop`); `platform_waits(e)` counts what ended them, and `platform_stirred(e, h)`
says whether a handle was among what the wait reported (after a window's wait, a look with
no time into the dispatcher): the CLI accepts only when its listener was.

**What wakes it.** One way to say it, whatever the thing is, handed over in one of two
ways. A **standing watch**: each thing added once, watched until it closes, with no waker
and nothing stated again; the tick that follows a stir is the owner's systems' to read it
in.

```cpp
platform_watch_add(e, &me, listener);   // and the socket once accepted, the child once started
platform_unwatch(e, &me);               // at shutdown, before closing them
```

A **stated watch**: an owner with a waker (`engine_add_watched_waker`, the owner its
`user`) fills a `PlatformWatch` each time its waker is asked and hands it over, replacing
what it stated before. For a set worked out afresh each pass, or one with a time in it:

```cpp
PlatformWatch w(e);
w.add(listener);  w.add(sock);  w.add(watcher);  w.add(child);  w.add(queue);
w.at(next_retry);
platform_watch(e, &me, w);        // platform_unwatch(e, &me) at shutdown
```

An owner may have both. How each is heard is the platform's business. On Linux and
Android every handle goes to the dispatcher's epoll, held once however many owners give
it, level-triggered: a socket nobody drains ends each wait until it is read. The epolls are
two, nested: the inner holds the handles, the outer the inner and the eventfd. With no
window the eventfd is in the inner too and the loop waits there. Under a window the
eventfd leaves the inner, and one thread of the platform's polls the inner's descriptor,
readable only when a handle is, and calls `platform_wake`; the window's wake is the
waiter's own. On the other OSes that thread holds the handles themselves (`poll`, `WSAPoll`
on Windows), started at the first. Either way it leaves what fired out till the next
`platform_wait`, by when the pass it woke has read it: a socket nobody drains wakes each
wait, not the thread for ever. An `FsWatcher` gives inotify's descriptor, or has the OS call
(`ReadDirectoryChangesW`, FSEvents), and a polled root gives the time of its next walk. A
`Process`'s pipes are watched where a pipe can be (POSIX), and its exit wherever the OS
gives a handle for it: a pidfd (Linux from 5.3, Android) or a kqueue (Apple), a one-shot
wait in the thread pool on Windows. The exit is heard once. An `IoQueue`'s task workers wake the loop as each task
finishes. A socket with output still queued is watched for room to write on Linux and
Android (`kPlatformWrite`), by the dispatcher and the watch thread alike; a standing one's
interest follows its queue, looked at by `platform_idle_time`, so a loop asks that before
each wait, as the frame loop and the tool's do. A read on io_uring is heard by the ring's
own descriptor (`IoQueue::wake_handle`), in the wait while a read is out; the platform's
own queue's is put there by `platform_idle_time`. Elsewhere such a socket, a read on
another ring (or one the full ring has yet to take), and whatever this OS cannot watch (a pipe on Windows, whose watch takes sockets
only) are asked about again in
`kPlatformSoon` (4 ms) instead: the owner's code is the same on every OS, and only how
promptly it hears differs. The wait keeps to the time asked for on every OS (an
`OsEvent`, a high-resolution timer on Windows), so soon is 250 times a second. The
dispatcher holds as many handles as the process has descriptors, window or none; where
there is none the watch thread holds 64 in all, and past that, soon. A handle knows its kind (`os_handle_kind`), so the wrong one
cannot be watched by mistake: a file's is refused with an error line. A handle closed
while it is watched is stale, and left out: it leaves the dispatcher's epoll before its
descriptor closes, its number is never polled for whatever has it next, and a standing
member that closed is let go. Why it is shaped this way:
[waiting](../../docs/design/waiting.md).

**Alerts** (`alert.h`). An entity with an `Alertable` component names an OS handle, and is
sent an `Alerted` event in the Input phase every tick that handle has something to read;
a loop asleep is woken for it. The platform watches on the entity's behalf: the game
registers no waker. A closed handle is stale and asks for nothing. The handle may also be
a stream of the queue's (net slice 2): then the alert is one look at its inbound queue (bytes,
or an end or a failure not yet read), and its backend, not the OS, wakes the loop when the
first bytes come. An alert is a wake,
not data: `Alertable` is a cosmetic component and nothing of it is recorded, so it is for
tools, UI and debug channels, not for gameplay that must replay (`docs/design/handles.md`,
"Alerts", has what would change that).

**Which to use.** A standing watch (`platform_watch_add`) for a module that waits on
things it opens and closes: a listener, its connections, a child, its exit; nothing to
state again, and closing ends it. A stated watch (a watched waker and `PlatformWatch`)
when what to wait on is worked out each pass, or includes a time (`at`), an
`FsWatcher`'s or an `IoQueue`'s. An `Alertable` when an entity reads one handle in a
handler, as an event. A tool's pump is the first kind
([tool](../tool/README.md#a-tool-that-waits) has it whole).

**Looking at it.** In a program with the CLI, `ls /dev/handles` lists the kinds of OS
handle, `ls /dev/handles/socket` each open socket with what it is, who
opened it and the bytes each way, and `print /dev/handles/file/7` one of them in full.
A handle opened outside any module's code is the program's main module's.

## Using it

**Declare the dependency**: `deps = { "core", "platform", ... }` in `module.lua`. The
frameloop module depends on it already, so a game gets it for free.

**Read a file.** Now, or later: the two read alike. Both give an `IoBytes` (the file, a NUL
after it, the allocator it came from), freed with `free()`:

```cpp
IoBytes b;                                       // now: tools, startup, tests
if (io_read_file(path, &b)) { use(b.data, b.size); b.free(); }

IoRequest req; req.path = path;                  // later: anything in a tick
Handle h = platform_io(engine)->read_file(req);
// ... in a main-thread system, each tick until it answers:
IoCompletion c;
if (platform_io(engine)->take(h, &c)) {          // false while it is on its way
    if (c.status == IoStatus::Done) use(c.bytes.data, c.bytes.size);
    c.bytes.free();                              // empty on a failure: frees nothing
}
```

A consumer of many requests (the asset module) submits them under an owner, any address
that is its own, and gets a list of its own: `completions(owner)` holds what is its and
nobody else's, so no module walks another's completions. At its shutdown it says
`drain(owner)`: what it has out is cancelled and waited for, and what came is freed.

```cpp
IoRequest req; req.path = full_path; req.alloc = &self.general; req.user = my_handle.bits; req.owner = &state;
platform_io(engine)->read_file(req);

IoQueue* io = platform_io(*ctx.engine);
for (u32 i = 0; i < io->completions(&state).len;) {
    IoCompletion c = io->completions(&state)[i];
    if (!ready_for(c.user)) { ++i; continue; } // stays on the list for a later pass
    io->reap(c.request);                       // the bytes are yours now
    if (c.status == IoStatus::Done) use(c.bytes.data, c.bytes.size);
    else if (c.not_found()) missing();         // by name: c.error == Err::NotFound
    c.bytes.free();
}
```

A preload goes in at `IoPriority::Idle` and loads only when the frame has time. The
asset module is the model consumer.

**Serve a socket.** Own a listener and the sockets it accepts; step them from a
main-thread system every tick:

```cpp
for (Handle h; !(h = listener.accept()).is_null();) sessions.push(...).sock.adopt(h);
for (Session& s : sessions) {
    i32 n = s.sock.read(buf, sizeof buf);      // 0: nothing yet; -1: the peer closed
    if (n > 0) s.sock.write(buf, (u32)n);      // queued
    s.sock.flush();                            // sent, as much as the kernel takes
}
```

Throughput through a tick system is what the kernel buffers hold times the tick rate;
`sockit2m` prints the numbers.

**Writes** go through the same queue: `write_file(IoWriteRequest{path, data, size})` copies
the bytes at submission (the caller's buffer is free to go), creates or truncates the file
at the pump under the same priorities and budget as reads (`IORING_OP_WRITE` on io_uring;
the blocking layer's own write on the synchronous path), and completes with the bytes written and no data. A save or a
settings file is a write to `platform_user_dir(e, UserDir::Data, org, app)`, the per-user directory
for the names given ($XDG_DATA_HOME, or ~/.local/share, then `<org>/<app>/`, or `<app>/` for an empty org) (created on first use).

**A part of a file** is the same request with `offset` and `length`: `read_file` reads
`length` bytes from `offset` (0 for either: from the start, to the end), cut to the file
at open, so a range past the end completes `Done` with what is there and an offset past
it with 0 bytes. The budget counts the range, so the first 64 KB of a large file costs
64 KB. `read_asset` reads whole files only.

**Ask what a path is without waiting** with `stat_file(IoRequest{path})`: the completion's
`stat` has `kind` (`is_file()`, `is_dir()`), `size`, `mtime_ns` and `volume`, as `io_stat_file` gives them, and no
data. Nothing there is `Done` with `IoKind::None`; `Failed` is an error on the way. On
io_uring it is one `IORING_OP_STATX`; where the ring has no stat (Windows, Apple, Android)
it runs on the task workers, and under `--io sync`, or with no workers started, at the
pump.

**Paths have no limit of the queue's.** A request's path is a `PathBuf` (core `path.h`):
inline to 119 bytes, past that on the request's allocator, freed with the request; a path
the OS refuses (past 4,096 bytes on Linux, or a name past 255) fails at the pump with the
OS's error. On Windows a path past `MAX_PATH` is opened under the `\\?\` prefix. A mount's
directory, its prefix and a logical path are of any length too: a logical path of 5,000
bytes reads from a directory mounted at a long prefix and from a pack.

**Assets go through mounts, in one tree** ([docs/design/paths.md](../../docs/design/paths.md)).
`read_asset(IoRequest{path = "rocks/rock.png"})` takes a path of the tree: absolute
(`/assets/rocks/rock.png`), or relative and read from `/assets`, as C++ writes it.
`io_tree_path` resolves it (core's `path_resolve`: `a//b`, `./a`, `x/../a`, and `\` a
separator as `/` is; above the root, or not UTF-8, fails with `EINVAL`), and the queue looks it up in its
mounts, the last mounted first, each having the paths under its place: a directory
(`mount_dir`) is a whole-file read of the file under it, a pack
(`mount_pack`, any zip: see `modules/pack`) is a ranged read on the pack's own descriptor,
inflated on delivery for a deflated entry and checked against its CRC-32 in every build.
An archive's sizes are its own word, so an entry is held to its mount's `IoMountCaps` before
anything is allocated for it: one that claims more than 256 MiB, or more than deflate could
make from what it stores (1,032 to 1), fails `EFBIG`, logged once by name; a stored entry
whose two sizes differ fails `EILSEQ`. A path no mount has completes `Failed` with `ENOENT`;
the completion looks the same whichever answered. Mounting a pack reads its tail, central directory and index
synchronously and logs one line: entries, whether the index was used, how many entries
are deflated or unaligned. At startup the module mounts, in order, the program's loose
assets (the output tree goldberg cooked for it, named by `<exe>.assets` beside the
executable in a build tree; `<exe dir>/assets/` for a packaged program: `platform_assets_dir`),
`<exe dir>/<exe>.kpak`, then what `platform_configure_mounts` named (the frame loop's
`--pack FILE` and `--assets DIR`), so a pack overrides loose files and a mod overrides the
pack. A tool mounts nothing.

**Blocking files**, for tools, startup, shutdown and tests (a tick uses the queue):
`io_read_file(path, &bytes)` reads a whole file into an `IoBytes` (a NUL after the bytes,
so text is a C string; `free()` returns them), `io_write_file(path, data, size)` writes one
whole, and an `IoFileWriter` (`open`, `open_append`, `write`, `print`, `sync`, `close`, a failure that
sticks) writes one in pieces. An `IoFileReader` (`open`, its `size` at open, `read_at`,
`close`) reads one at any offset, for a reader that goes back to the start or checks that
a file did not grow. A file that must survive a power cut is written to a temporary name,
`sync`ed, renamed with `io_rename`, and the directory flushed with `io_sync_dir`.
`io_is_file` and `io_is_dir` say what a path names. Each that can fail
takes a last `i32* err`: an errno on every OS, set on failure, with `Err`'s names for the
common ones (the numbers differ from OS to OS; `os_error_name` and `os_error_text` say one).
A dev or debug build warns when a system of a paced loop (the frame loop's) makes one of
these calls, once for the system and the call: a tick asks the queue. They stand on
the queue's own OS layer, UTF-8 paths and all, so nothing in the engine needs `<stdio.h>`
to touch a file. `io_list_files(dir, fn, user)` walks a directory (sorted, hidden entries
skipped) and `io_make_dirs(path)` is `mkdir -p`. `io_list_dir(dir, flags, fn, user, &err)`
lists one directory without its subdirectories, for a walk that picks its own order:
links marked, hidden entries with `IoListHidden`, sizes and times with `IoListSizes`
(without them, POSIX asks nothing of a file), and a reason when it fails. A name comes
back as the OS gave it, UTF-8 or not, and opens the same file.
**The process's tree** (engine slice 16, KR58). The queue the platform module makes is
attached as the process's tree (`io_tree_attach`), and the blocking functions above read
through it any absolute path under `/assets` or `/user`: `io_read_file`, `io_stat_file`,
`io_list_dir`, `io_list_files_stat`, `io_is_file` and `io_is_dir`, and the queue's own
`read_file` and `stat_file`, on any thread. So a skin mounted at `/user/skins/blue`, a
directory or a `.wsz`, is listed, statted and read by the same calls either way: a zip's
entries are files, the directories its names imply are directories (listed once, whatever
their case, as written), sizes are inflated sizes, and a range of a deflated entry is
inflated whole, checked against its CRC, and cut. The tree is read-only: `io_write_file`,
`IoFileWriter::open`, `io_make_dirs`, `io_remove`, `io_remove_tree`, `io_rename`,
`io_copy_file`'s target and the queue's `write_file` fail `EROFS` under it. Every other path
is the OS's; with no tree attached (a tool without an engine), every path is. Mounting,
unmounting and every lookup hold the tree's lock; a regular function opens an archive again
by its path for each read, and an unmounted pack's file stays open until no queued read
borrows it, so neither a worker's read nor the queue's sees a mount go under it. An archive
is held to `IoMountCaps` at mount (65,535 entries and 1 GiB claimed in all, or refused
`EFBIG`) and per entry (above). Two entries whose names fold to one keep the last in the
central directory, as a pack's index does. Mounted with `IoMountWatch`, an archive's file is
looked at again by the pump every quarter second: replaced, its new central directory is
read under the lock (a read made before completes from the old file), and gone or no longer
a zip, it is unmounted; either is an `IoMountChange` in `mount_changes()` until the next pump.

`io_make_temp_dir(prefix, out)` makes a fresh directory under the OS's temporary one, and
`io_remove_tree(path)` removes a directory and all under it (a link inside goes as a link,
never followed): a test's scratch, made and cleaned up.

## Quick reference

Header `korvid/platform/io.h`:

| name | kind | what |
|---|---|---|
| `IoPriority` | enum | `Idle` (idle time only), `Low`, `Normal`, `High` |
| `IoStatus` | enum | `Pending`, `Done`, `Failed`, `Cancelled` |
| `IoBackend` | enum | `Auto`, `Sync`, `Ring` (the async ring: io_uring, or Windows I/O rings): what `init` tries |
| `IoBudget` | record | `bytes_per_pump` (8 MB), `bytes_in_flight` (64 MB), `idle_bytes_per_call` (4 MB); 0 is unlimited |
| `IoRequest` | record | `path` (copied, any length), `alloc` (the data's home; null: general), `priority`, `user`, `offset` and `length` (a part of the file, for `read_file`; 0: to the end) |
| `IoStat`, `IoKind` | record, enum | `kind` (`None`, `File`, `Dir`, `Other`), `is_file()`, `is_dir()`, `size`, `mtime_ns`, `volume` (for equality: another disk at the same path differs; 0 where not asked): what a path names, following links |
| `io_tree_attach(q)`, `io_tree_detach(q)`, `io_tree_attached(q)` | function | the queue whose mounts are the process's tree: the regular functions read `/assets` and `/user` through it |
| `IoMountCaps` | record | `entry_bytes`, `ratio`, `entries`, `total_bytes`: what an archive mount may claim; `mount(src, at, flags, caps)` |
| `IoDirEntry` | record | `name`, `st`, `is_link`, `hidden`, `utf8`: one entry of `io_list_dir` |
| `io_list_dir(dir, flags, fn, user, err)` | function | one directory's entries in name order; flags (`IoListFlags`) `IoListHidden`, `IoListSizes`; false with the errno |
| `IoCompletion` | record | `request`, `status`, `bytes` (a read's `IoBytes`: `data`, `size`, a NUL after, `cap` when the block is bigger (an HTTP response's head after its body), `free()`), `written`, `user`, `error` (errno), `stat` (a `stat_file`'s answer), `made` (what the request brought into being: a stream, a listener) |
| `IoQueue::read(stream, buf, cap)`, `write(stream, data, size)`, `room(stream)`, `unsent(stream)`, `shut_write(stream)`, `close(stream)`, `stream_info(stream, &info)`, `IoStreamInfo` | methods, record | a stream's holder: bytes, 0 or -1 (the end, or a failure); all or nothing (false: no room, counted, or over); this end's end; the handle stale at once. `IoStreamInfo`: `open`, `ended`, `shut`, `closed`, `error`, `bytes_in`, `bytes_out`, `in_limit`, `out_limit`, `in_queued`, `out_queued`, `in_high`, `out_high`, `refused` |
| `IoQueue` | record | `init(storage, max, backend)`, `free()`, `read_file(req)`, `stat_file(req)`, `read_asset(req)`, `mount(dir_or_pack, at, flags)`, `unmount(at)`, `mount_dir(dir)`, `mount_pack(path, prefix)`, `mount_pack_at(path, offset, size)`, `mount_count()`, `mount_table(i)`, `locate(path, &size)`, `read_now(path, &bytes)`, `list_now(i, dir, fn, user)`, `mount_place_of(i)`, `mount_source(i)` (the tree as the CLI shows it: blocking, for a person's request), `capacity()`, `write_file(IoWriteRequest{path, data, size})`, `cancel(h)`, `pump()`, `pump_idle(bytes)`, `idle_bytes_for(seconds)`, `take(h, &c)`, `is_pending(h)`, `completions(owner)`, `completed_count()`, `reap(h)`, `pending()`, `pending(owner)`, `drain(owner)`, `budget`, `backend_name()`, `wake_handle()` (the ring's descriptor, an `OsKind::Ring` handle, for a loop's wait; null but on io_uring), `stat_on_tasks` (a test of the workers' stat); counters `pumps`, `pumps_capped`, `bytes_submitted`, `idle_bytes`, `stats_done`, `stats_failed` |
| `IoQueue::splice(req)`, `IoSpliceRequest` (`from`, `to`, `shut_after`, `priority`, `user`, `owner`) | method, record | everything `from` receives written to `to` by their backend until `from` ends; then `to` shut; the completion's `written` the count. While it runs the holder's read of `from` says 0 and its write to `to` false. A stream lent is refused |
| `IoQueue::pending()` | method | queued, in flight, on the workers, or a provider's |
| `io_read_file(path, &bytes, alloc, &err)`, `io_write_file`, `io_copy_file`, `io_stat_file`, `io_read_each` | functions | the blocking twins of the queue's requests, for tools, startup and tests |
| `IoFileWriter`, `IoFileReader`, `io_sync_dir(dir)` | records, function | a file written in pieces (`open`, `open_append` for one that is there, `write`, `print`, `sync`, `close`), read at any offset (`open`, `size`, `read_at`, `close`), each with a failure that sticks; a rename into a directory flushed (nothing on Windows) |
| `io_make_dirs`, `io_remove`, `io_remove_tree`, `io_rename`, `io_make_temp_dir`, `io_list_files`, `io_current_dir`, `io_is_file`, `io_is_dir` | functions | directories and names, blocking; each that can fail takes a last `i32* err` |
| `io_lock_file(path, who, &lock, holder, cap, &err)`, `io_unlock_file(lock)` | functions | a lock between processes by a file's name, asked for without waiting; `EWOULDBLOCK` and the holder's line when another has it |
| `io_warn_blocking_on_thread(name)`, `io_blocking_meant(on)` | functions | a thread that must never block (`net`'s): a blocking call on it warns in a dev or debug build, once a call; its own wait says it is meant |
| `platform_io(engine)` | function | the module's queue |
| `platform_settings(engine, org, app)`, `SettingsStore` | function, record | the program's settings store, opened in the settings directory at the first call |
| `settings_open_dir`, `settings_close`, `settings_flush` | functions | a store in a directory; closed (written); waited on |
| `settings_has`, `settings_int`, `settings_number`, `settings_string`, `settings_struct` | functions | a value, or the fallback; a struct's stored fields into it |
| `settings_set_int`, `settings_set_number`, `settings_set_string`, `settings_set_struct`, `settings_remove` | functions | a value set (written soon, off the thread), or gone |

Header `korvid/platform/io_provider.h`:

| name | kind | what |
|---|---|---|
| `IoProvider` | record | `name`, `user`, `requests` (what it may hold at once, at most `kIoProviderRequests`, 4,096), `pump(user, q)`, `cancel(user, h)`, `owner_gone(user, owner)`, `stop(user)`, `taken(user, h)` (a completion of its own reaped, taken or dropped) |
| `io_provider_add(q, p)`, `io_provider_remove(q, id)`, `kIoProviders` | functions, constant | its id (0: no room; 8 at most); stopped, and what it had out completed Cancelled |
| `io_provider_begin(q, id, what, priority, user, owner)`, `io_provider_complete(q, c)`, `io_provider_wake(q)` | functions | a request of its own; ended from its `pump`; the loop woken, from any thread |
| `IoStream`, `IoStreamOps` (`poke`, `describe`, `splice`), `kIoStreamShut`, `kIoStreamClosed` | records, constants | a stream's backend side, and what the holder has said |
| `io_stream_splice_move(from, to)`, `io_stream_splice_end(from, to)`, `io_stream_backend_shut(s)`, `io_stream_in_queued(s)` | functions | the backend's, while a splice runs: what `from` holds moved into `to`'s queue; the holder's side given back; shut_after |
| `io_stream_make(in_limit, out_limit, &ops, ops_user, user)`, `io_stream_user`, `io_stream_release` | functions | the backend's: a stream whose queues start at 4 KiB and grow to their limits; its part over (the memory goes with the last side) |
| `io_stream_tend(s)` | function | the backend's, each time it serves the stream: the buffers the queues grew out of freed, and a bigger outbound one offered while the holder writes |
| `io_stream_in_room`, `io_stream_fill(s, data, size, &was_empty)`, `io_stream_in_span(s, &data)`, `io_stream_in_commit(s, n, &was_empty)`, `io_stream_in_full` | functions | the backend fills the holder's queue, by copy or straight into the ring; stops at full, told by a poke when room comes |
| `io_stream_is(s, &ops)` | function | whether a stream is one made with these ops: a backend's own |
| `io_stream_out_queued`, `io_stream_out_peek(s, &data)`, `io_stream_out_consume(s, n)`, `io_stream_out_idle` | functions | the backend drains the holder's writes; waits, told by a poke when bytes come |
| `io_stream_end(s)`, `io_stream_fail(s, err)`, `io_stream_fail_in_order(s, err)`, `io_stream_holder(s)` | functions | the far end's end, a failure (read -1 at once), a failure after what is queued is read (TLS's), and what the holder said |
| `io_stream_take_poke(s)` | function | the backend's: whether the holder poked this stream since the last take (a poke itself may touch nothing the backend frees) |
| `io_stream_adopt(q, s, owner)`, `io_stream_of(q, h)` | functions | the main thread's: the holder's handle (a completion's `made`); the stream behind one |
| `io_stream_lend(q, stream, ways, wake, user)`, `io_stream_lend_end(s)`, `kIoLendRead`, `kIoLendWrite` | functions, constants | a handle's stream held for a while by another thread by pointer (an HTTP request's `conn` body or sink): the ways lent say 0 or false to the handle, the handle's close reaches the borrower, and the backend's moves call `wake` as well as the queue's; a stream lent or spliced is refused |
| `io_stream_unhold(s)` | function | the reference `io_stream_hold` took, given back with no close: the stream goes on with a handle `io_stream_adopt` made (a guest's connection handed over) |
| `io_stream_hold(s)`, `io_stream_hold_read`, `io_stream_hold_peek(s, &data)`, `io_stream_hold_take(s, n)`, `io_stream_hold_write`, `io_stream_hold_room`, `io_stream_hold_unsent`, `io_stream_hold_shut`, `io_stream_hold_close`, `io_stream_hold_error` | functions | a holder with no handle (net's guests, on the backend's own thread): the queue's stream calls by pointer, and a peek of what has arrived without a copy |

Header `korvid/platform/paths.h`:

| name | kind | what |
|---|---|---|
| `platform_user_dir(engine, which, org, app)`, `UserDir` | function, enum | `Settings`, `Data` or `Cache`: where each OS keeps that kind, created on first use, trailing separator |
| `platform_user_dir_at(which, org, app, out)` | function | the same directory with no engine, for settings read before one starts (KR44) |
| `platform_base_dir(engine)`, `platform_exe_dir(out)` | functions | the executable's directory with a trailing separator; assets live beneath it. The second asks the OS, for code with no engine |
| `platform_assets_dir(out)` | function | the program's loose assets, no trailing separator |

Header `korvid/platform/os_handle.h`:

| name | kind | what |
|---|---|---|
| `OsKind` | enum | `None`, `File`, `Socket`, `Pipe`, `Notify`, `Process`, `Ring`: what sort of OS object a `Handle` names |
| `os_handle_kind(h)`, `os_handle_open(h)` | functions | the kind, or `None` for a handle that is null, stale or not the OS's; whether it is still open |
| `os_handle_info(h, &info)`, `OsHandleInfo` | function, record | dev and debug builds: what was opened (`what`), by which module (`by`), when, and `bytes_in`, `bytes_out` |
| `os_handles_open()`, `os_handles_each(fn, user)` | functions | how many the process has open through the platform, and each in turn |

Header `korvid/platform/alert.h`:

| name | kind | what |
|---|---|---|
| `Alertable` | component (cosmetic) | `source` (the OS handle, or the queue's stream, to hear about; null: none), `alerts` (how many so far) |
| `Alerted` | event | `entity`, `source`: the handle has something to read; every tick it has, in the Input phase |

Headers `korvid/platform/fs_watch.h`, `process.h`, `stdin.h`:

| name | kind | what |
|---|---|---|
| `FsWatcher` | record | `open(backend, poll_interval, remote_interval, &err)`, `close()`, `is_open()`, `add_root(dir, how, &err)`, `remove_root(id)`, `poll(now)`, `backend_name()`, `root_backend(id)`, `lateness()`, `wake_handle()`, `set_wake(fn, user)`, `due()` |
| `Process`, `ProcessDesc` | records | `spawn(desc)` (`error` says why not), `running()`, `read_out`, `read_err`, `wait(seconds)`, `kill()`, `close()`, `is_open()`, `code` |
| `io_stdin_read(buf, cap)`, `io_stdin_is_terminal()`, `io_stdin_handle()` | functions | the process's stdin without blocking; whether it is a terminal; what a `PlatformWatch` watches for it |

Header `korvid/platform/net.h`:

| name | kind | what |
|---|---|---|
| `NetAddr`, `NetFamily` (`None`, `V4`, `V6`) | record, enum | an address of either family: `family`, `port` (host order), `scope` (an interface's index, for a link-local IPv6 address), `ip[16]` (network order; V4 in the first 4); `is_loopback()`, `is_any()`, `is_link_local()`, `is_multicast()` |
| `net_addr_parse(text, &addr, default_port)`, `net_addr_format(addr, out, cap, with_port)`, `net_addr_equal(a, b, with_port)`, `kNetAddrText` | functions, constant | text to an address (false, and the address cleared, for anything but an address) and the one canonical form back; `kNetAddrText` (64) bytes hold any |
| `net_addr_loopback(family, port)`, `net_addr_any(family, port)` | functions | `127.0.0.1` or `::1`, `0.0.0.0` or `::` |
| `NetListener` | record | `open(port, scope, &err)` (both families at one port; port 0: the OS picks, see `port`; `NetScope::Loopback` or `Any`; `error` keeps why it failed), `open(addr, &err)` (exactly that address), `close()`, `is_open()`, `accept()` (a `Handle`, or null), `accept(&peer)` (and who), `accept(seconds)` (waits for one), `fds[2]` (IPv4, IPv6), `families` (`kNetV4`, `kNetV6`), `skip` (families to leave out), `backlog` (8: what the OS holds before an accept; set before `open`) |
| `NetSocket` | record | `adopt(handle)`, `read(buf, cap)` (bytes, 0, or -1: the peer's end, or the connection lost), `read(buf, cap, seconds)` (waits for bytes or the end), `write(data, size)`, `write_str(s)`, `write_now(data, size, seconds)` (blocks till the kernel has it all; false: over, or with `seconds`, the time ran out and the rest is queued), `flush()`, `shut_write(seconds)` (half-close: what is queued, then no more; reads go on), `set_nodelay(on)`, `pending()`, `room()`, `close()`, `is_open()`, `link()`, `out_limit`, `closed` (over, both ways), `ended` (the peer's end read; writes go on), `shut`, `error`, `peer`, `local`, `bytes_in`, `bytes_out`, `dropped` |
| `net_connect(addr, &sock, &err)`, `net_connect_now(addr, &sock, seconds, &err)` | functions | a connect to an address of either family: non-blocking, or waiting for the answer (false: refused, or `Err::TimedOut`). A link-local IPv6 address with no scope is `Err::Invalid` |
| `net_connect_local(port, &sock)`, `net_connect_local_now(port, &sock, seconds, &err)` | functions | the same to `127.0.0.1`, for tools and tests |
| `NetDatagram` | record | `open(port, scope, &err)`, `open(addr, &err)`, `close()`, `is_open()`, `send_to(addr, data, size)`, `recv_from(buf, cap, &size, &from)` (false: none waiting), `recv_from(..., seconds)`, `set_broadcast(on)`, `join(group, interface)`, `leave(group, interface)`, `set_multicast(hops, loop_back, interface)`, `fds[2]`, `port`, `families`, `skip`, `shared` (set before `open`: the port may be held by others that say so too), `error`, `sent`, `received`, `dropped`, `truncated`, `refused` |
| `kNetDatagramSafe` | constant | 1,200: a datagram's payload that is not fragmented on the way |
| `net_lookup_now(host, port, &addrs, seconds, only, &err)`, `NetAddrs` (`at[16]`, `count`, `more`), `kNetLookupsLeft` | function, record, constant | a name's addresses in the OS's order, each at `port`, waiting no longer than `seconds`; false with `Err::NoName`, `Again`, `TimedOut`, `Busy` or `Invalid`. Literals and `localhost` need no resolver |
| `net_lookup_start(host, port, only, done, user, &err)`, `net_lookup_take(job, &addrs, &err)`, `net_lookup_cancel(job)`, `NetLookupJob` | functions, record | the same lookup without waiting (what `net`'s thread runs): `done(user)` from the helper once answered, never after a cancel; a literal and `localhost` answered before start returns |
| `net_interfaces(fn, user, &err)`, `NetInterface` | function, record | `fn` once for each address of this machine (`name`, `index`, `addr`, `prefix`, `broadcast`, `up`, `loopback`, `multicast`, `point_to_point`); the count, or -1 |
| `net_connect_unix_now(name, NetUnixName::Path or Abstract, &sock, seconds, &err)`, `net_socket_pair(&a, &b, &err)` | functions | a Unix-domain socket by name (ENOENT, ECONNREFUSED, ENAMETOOLONG; Abstract is Linux's), or two connected ends (POSIX; EAFNOSUPPORT on Windows) |
| `NetSocket::send_some(data, size)`, `NetSocket::close_reset()` | methods | one send of what the kernel takes now, past the socket's own queue (bytes, 0, or -1: over), for a thread with a queue of its own; a close with a reset (ECONNRESET at the peer) |
| `NetSocket::read_with(buf, cap, handles, cap, &got)`, `write_now_with(data, size, handles, count, seconds)`, `handles_dropped` | methods, field | descriptors across a Unix-domain socket: those received become handles (a socket, a pipe, else a file) the caller owns; at most `kNetMaxHandles` (16) a time |
| `NetWaker` (`open`, `close`, `wake`, `is_open`), `net_wait(sock, want_write, &waker, seconds)`, `kNetReadable`, `kNetWritable`, `kNetWoken` | record, function, constants | a thread's exact wait on its socket, ended by another thread's `wake()`: what happened, or 0 when the time ran out |
| `net_wait_many(items, count, &waker, seconds, &woken)`, `NetWaitItem` (`fd`, `want_read`, `want_write`, `got`) | function, record | a wait on many sockets and a waker: the items with something, 0 for the waker or the time, -1 when the OS refused. `poll`; on Windows the waker's completion port; `select` with no waker, and on Windows 10 |

Header `korvid/platform/power.h`:

| name | kind | what |
|---|---|---|
| `platform_keep_awake(engine, what, why)`, `KeepAwake`, `AwakeHold` | function, enum, record | holds `System` (the machine's idle sleep) or `Display` off until released; counted; main thread |
| `platform_release_awake(engine, hold)` | function | lets a hold go; none or one released already is nothing |
| `SystemSleeping`, `SystemWoke{asleep}` | events | the machine is about to sleep (this tick is the program's), and has woken; every program, from startup |
| `platform_awake_state(engine)`, `AwakeState` | function, record | the holds, whether the OS holds each kind and how (`portal`, `logind`, `screensaver`, `power request`, `assertion`), and why not |

Header `korvid/platform/dbus.h`:

| name | kind | what |
|---|---|---|
| `dbus_open(bus, seconds, why, cap)`, `dbus_open_socket(sock, ...)`, `dbus_close(c)`, `DbusBus` | functions, enum | a connection to the `Session` or `System` bus, on a thread of its own; null with the reason. Linux's |
| `dbus_send`, `dbus_call`, `dbus_next`, `dbus_reply`, `dbus_reply_error`, `dbus_signal` | functions | messages out and in: a serial, an answer waited for, what arrived |
| `dbus_request_name`, `dbus_release_name`, `dbus_add_match`, `dbus_remove_match`, `dbus_set_notify` | functions | the bus's own calls; a function on the connection's thread to wake a loop |
| `dbus_export`, `DbusInterfaceDesc`, `dbus_property_set`, `dbus_reply_get_all` | functions, record | an object of ours: methods, properties and signals, answered from the description |
| `DbusWriter`, `DbusReader`, `DbusMessage`, `DbusHeader`, `dbus_encode`, `dbus_parse`, `dbus_message_free`, `dbus_copy_value` | records, functions | the wire format, checked as it is written and read |
| `dbus_valid_path`, `dbus_valid_interface`, `dbus_valid_member`, `dbus_valid_bus_name`, `dbus_valid_signature`, `dbus_refused`, `dbus_lost_why` | functions | names and signatures by the spec's rules; what was refused, and why a connection ended |

Header `korvid/platform/module.h`:

| name | kind | what |
|---|---|---|
| `platform_module` | `ModuleDesc` | the record; kormake puts it in the list |
| `PlatformMounts`, `platform_configure_mounts(mounts)` | record, function | what startup mounts: `exe_name`, `packs`, `assets_dir`, `none`, `io_backend` |
| `platform_pump(engine)` | function | once per frame: the pump hooks, then the I/O queue's pump |
| `platform_pump_add(engine, fn, user)`, `platform_pump_remove` | functions | a device module's per-frame work, run by `platform_pump`; up to `KV_PLATFORM_PUMP_MAX` (8) |
| `platform_wait(engine, seconds)`, `PlatformWoken` | function, enum | blocks till the window has something, a wake, or the time: `Window`, `Wake`, `Time`; no time is no wait |
| `platform_wake(engine)` | function | ends the wait under way or the next; any thread |
| `platform_set_waiter(engine, w)`, `PlatformWaiter` | function, record | the window's `wait(user, seconds)` (1 early, 0 the time, -1 cannot now) and `wake(user)`; null clears |
| `platform_waits(engine)`, `PlatformWaits` | function, record | `waits`, and of them ended by the `window`, `woken`, `timed` |
| `platform_stirred(engine, h)` | function | whether the last wait reported `h` ready, so a caller skips an `accept` or a read that would find nothing: exact with the dispatcher, window or none (a pass not after its own wait asks it once, with no time); true where it cannot tell (another OS) and for a handle not waited on (a dev build warns) |
| `platform_watch_add(engine, owner, thing)`, `platform_watch_remove(engine, owner, thing)` | functions | a standing watch: a listener, a socket, a datagram socket, a `Process` (pipes and exit) or a `Handle`, watched till it closes, no waker |
| `platform_members_tend(engine)` | function | lets go of standing members that closed, as an idle wait does: once a pass for a loop that never idles (continuous pacing) |
| `PlatformWatch`, `platform_watch(engine, owner, w)`, `platform_unwatch(engine, owner)` | record, functions | what an owner's waiting loop is woken by: `add` a listener, a socket, an `FsWatcher`, a `Process`, an `IoQueue` or a `Handle`, `at(when)`, `soon()`; each handle's `want` is `kPlatformRead`, `kPlatformWrite` or both (a socket with output queued asks for room to write on Linux and Android); replaces what the owner stated (its standing members stay); `platform_unwatch` forgets both; what this OS cannot watch is asked again in `kPlatformSoon` |

What the module registers with the engine:

| name | kind | notes |
|---|---|---|
| `platform.io` | handle kind | an I/O request; `kv_handle_describe` prints its state and path |
| `os.file`, `os.socket`, `os.pipe`, `os.notify`, `os.process`, `os.ring` | handle kinds | what the OS has open, registered once for the process at the first one opened; `kv_handle_describe` prints what it is and, in dev and debug, who opened it and the bytes each way |
| `platform.alerts` | system, phase Input, main thread | asks the OS about every `Alertable`'s source and emits `Alerted` |
| `Alertable`, `Alerted` | component, event | `alert.h` |
| `/dev` | CLI mount | `/dev/handles/<kind>/<slot>`: the open OS handles |
| `/assets`, `/user` | CLI mounts | the tree the queue reads, its mounts merged, newest first; `print /assets` lists the mounts, `cat` a file's bytes |
| `platform.io_idle` | system, phase Work, main thread | serves idle reads and what the pumps held back, in the time the cycle has |

## Behaviour worth knowing

- **The pump is the heartbeat.** Window events, input and the I/O queue advance only in
  `platform_pump`, which the frame loop calls once per frame before the ticks. A tool
  that drives the engine itself must call it too, or nothing arrives (`tool_main` does).
- **Reads complete in the disk's order** within a priority, and in priority order only on
  the synchronous backend. Consumers find theirs by the user word.
- **The byte budget shapes the frame.** A pump's cost is proportional to the bytes it
  admits (a hot-cache read runs inside the submit); the default 8 MB is about 9 ms worst
  on an NVMe here against 34 ms unbounded. `pumps_capped` says how often the budget held
  something back.
- **Completions you do not reap are leaked at shutdown with a warning** naming the path.
  An owner that is going away says `drain(owner)` and leaves none.
- **Sockets never block and never stall**, but for `write_now`. A queue past `out_limit`
  drops and counts; `closed` says the peer went away. Served from a tick system, a
  connection's throughput is bounded by what the kernel buffers hold per tick.
- **Straight-line code** has its blocking calls, each given a time: `net_connect_local_now`
  says whether anybody answered, `accept(seconds)` waits for a connection, `read(buf, cap,
  seconds)` for bytes or the end, `write_now` sends everything or says the connection is
  over (or, given `seconds`, that the peer is not reading), `Process::wait` sleeps till the
  child writes or exits, `io_read_file` and `io_write_file` block. In a tool, run it with
  `tool_task` and the engine goes on ticking beside it; there, it is as fast as code gets
  (a child streamed at 100 MB/s on Windows, against 28 for a pump paced by the loop). A
  loop of `write` and `flush` that retries until the bytes are taken never ends once the
  peer has gone: `write` refuses a closed socket for good.
- **A shared port is for hearing, not for being answered at.** A datagram sent to a
  group the holders joined, or broadcast, reaches each of them. One sent to the port by
  address reaches one, and which is the OS's choice (by the sender on Linux, the last
  to open elsewhere). So answer a discovery at the asker's address, and ask from a
  socket with a port of its own (`open(0)`). A socket that did not set `shared` shares
  with nobody, and any program on the machine that sets it may join, another user's
  too: nothing sent to a shared port is private.
- **A peer's end is not the connection's.** `read` says -1 and sets `ended`; the socket
  is still open and still sends, because a peer that only half-closed is waiting for its
  answer. Code with nothing more to say calls `close()` at -1. Code that keeps its
  connections by a flag keeps one while `is_open() && !ended`: `closed` alone turns true
  only when a send fails or `shut_write` is called, so a loop that waits for it holds a
  finished connection open. An answer written to a peer that had closed entirely fails
  as any write to a gone peer does, `closed` with `EPIPE` or `ECONNRESET`. A watch
  (`PlatformWatch::add`) and `net_wait` stop asking about reads once the end is read.
- **Used after it is over, a socket, listener or process tells you**, in a dev or debug
  build: a warning, once per object, when code writes to a connection that is over, reads
  a socket after `close()`, accepts on a listener whose open failed (with the reason), or
  reads, polls, waits on or kills a process that is not running (with spawn's `error`).
  The calls still return quietly (false, 0, -1), as they do in ship.
- **No external libraries.** Keep it that way: a module that needs SDL, a GPU or a sound
  card is a module of its own (`platform_hid`, `platform_audio`, a renderer), so a tool
  that does not need one never links it.

## Not in this module

The window and input (`platform_hid`), the audio device (`platform_audio`), inflating on
the job pool (a deflated pack entry is inflated on the main thread at the pump),
unmounting, the ring for sockets, IPv6, UDP and connections to another machine, and one
wait over every kind of handle on Windows (a pipe is asked about again soon instead of
watched: `PlatformWatch`). Residency streaming sits above the queue, in the asset module
and whatever comes after it.

## A program's own files

On the desktop they are beside the executable; in an Apple bundle, in its resources; on
Android, inside the installed package, which is a zip the queue reads like any pack.

- `io_read_bundled(name, &bytes)` reads one such file now, by its name under the program's
  directory (`shaders/sprite.spv`): what must be read before the mounts exist.
- `mount(dir_or_pack, at, flags)` puts a directory or a pack at a place under `/assets` or
  `/user` (`/assets/skins/blue`, `/user/data`; relative is under `/assets`):
  `/assets/skins/blue/a.png` is the directory's `a.png`, and the mount serves nothing outside
  its place. `IoMountHeld` holds a directory to itself: a file whose real path, links
  resolved, is not inside it is refused (`EACCES`, with its name in the log). For what a
  program is handed rather than made: a skin a user dropped in. `unmount(at)` takes the
  newest at that place away. `mount_dir`, `mount_pack` and `mount_pack_at` are mounts at
  `/assets`.
- **Whatever its case** (engine slice 15, P6): a pack's entry is found by its exact name, then
  by its folded one (core `utf8_fold`); a directory's file by its exact path (one stat),
  then, on Linux and Android, segment by segment from the directory's listing, made at its
  first miss and again when the directory's time changes. macOS's and Windows' file systems
  fold already. The places of mounts (`/assets`, `/user/...`) keep their case.
- `mount_pack(path, "assets/")` mounts only an archive's entries under a prefix, named
  without it. `mount_pack_at(path, offset, size)` mounts an archive stored (uncompressed)
  as an entry of another, in place; `io_archive_entry` finds the offset.
- On Android the module's startup does both for the package: its `assets/assets/` is the
  first mount and `assets/<exe>.kpak` the game's pack. `platform_android_app`
  (`korvid/platform/android.h`) is how the app's entry says where the package is, and
  `platform_android_foreground` how it says the app left the screen.
