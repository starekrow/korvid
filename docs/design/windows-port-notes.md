# Windows port notes

What Windows does differently from Linux and macOS, as the engine and its tools found it,
and what each one costs: most of it is about starting processes and making files, which
Windows does in milliseconds where Linux takes microseconds. Measured on Windows 11
(26200) on the Linux machine itself, dual-booted (a Ryzen 7 7840U, 16 threads, NVMe), so
a difference from Linux's numbers is the OS's: NTFS, Defender on with the repository
excluded, MSVC 14.51, Nov 14 and 15, 2026. The renderer is `renderer-d3d12.md`'s; goldberg's cook at scale, with the
numbers before and after each change, is `goldberg-notes.md` ("Windows" and "Windows at
scale").

## The build

- **cl's C4701 on Lua.** The optimizer reports a possibly uninitialized local (`n1`, `n2`
  in lvm.c and lobject.c) past the `push, 0` around the vendored lines. It is off for the
  whole of `modules/lua/src/lua.cc`, which is Lua's alone (`unity = false`), so it does
  not leak into a unity build.
- **One runtime, the release DLL (/MD)** in every config, so prebuilt libraries link
  whatever the config (`modules/toolchain-windows/module.lua`).
- **Delay-loaded system DLLs.** The platform module uses shell32 and ole32 for one call
  (`SHGetKnownFolderPath`, the preference directory) and ws2_32 for sockets. Imported
  outright, shell32 loads user32, gdi32 and much of the shell into every program before
  `main`. The toolchain links them with `/DELAYLOAD`, so they open at the first call:

  | An empty program, started and waited for | |
  |---|---|
  | nothing but the CRT | 6.0 ms |
  | shell32, ole32 and ws2_32 imported | 10.1 ms |
  | the same, delay-loaded | 6.7 ms |

  `/DELAYLOAD` cannot go in a `#pragma comment(linker)`; it is on the link line, with
  `delayimp.lib`, and LNK4199 (a program that never calls one of them) is ignored. A new
  system DLL that only some programs need belongs in the same list.
- **`far` and `near`** are macros in windows.h; code that names a variable either
  undefines them after the include (`renderer-d3d12/src/renderer_internal.h`).
- **Vendored code's warnings** (found bringing the 3D slices over, Dec 4, 2026). cl reports
  `#pragma GCC diagnostic` itself (C4068, an error at `/W4 /WX`), so a file that silences a
  vendored library does it both ways: `#pragma warning(push, 0)` under `_MSC_VER`, the GCC
  pragmas otherwise (`cgltf`, `meshopt`, goldberg's `jpeg.cc`). Recast's and Detour's
  prelude pushes and their public headers pop, so a file of ours that includes one is
  warned about as usual. C4505 (an unused static function) is reported at the end of the
  file, after any pop: `jpeg.cc` turns it off and is compiled alone, out of goldberg's
  unity file, so nothing of ours loses the warning.
- **`__builtin_bswap32`, `__builtin_memcpy`, `__builtin_strcmp`** are gcc's and clang's: cl
  has none of them. The D-Bus wire code has its own swap; tests use `<string.h>`.
- **`__FILE__` in an included header has backslashes** under cl (it joins the `/I`
  directory and the name with one), so `test_source_path`, which walks up from `test.h` to
  the repository's root, takes either separator. With `/` alone it found no root, and every
  test that reads the source tree (fonts, the case folding table, patherizer's references)
  failed to open its files.

## Processes

`modules/platform/src/win32/process_win32.cc`. CreateProcessW, the child suspended until
it is in a job object (KILL_ON_JOB_CLOSE: killing it ends what it started too), stdout and
stderr on pipes, only the three standard handles inherited
(`PROC_THREAD_ATTRIBUTE_HANDLE_LIST`).

- **`cmd /c` reads its line its own way.** Given more than two quotes it strips the first
  and the last of the whole line, which took the closing quote off the last argument.
  `cmd /d /s /c "<the line, quoted as usual>"` is the form it reads as written; spawn and
  kormake's .bat cooks both use it.
- **A console for every child is a process for every child.** `CREATE_NO_WINDOW` gives the
  child a console of its own, and every console a `conhost.exe`: three times the cost of a
  start (24.7 ms against 7.9 ms, one at a time). With a console attached (`GetConsoleCP()`
  is nonzero: a terminal, Ninja, mintty's hidden one) the child shares it; only a parent
  with none (a GUI) passes `CREATE_NO_WINDOW`. `GetConsoleWindow` is the wrong test: it is
  null under mintty, which has a console. `DETACHED_PROCESS` costs the same as sharing,
  but gives a shell's own children a console each.
- **What a start costs.** CreateProcess and waiting for an empty program to exit: 6 ms in
  an excluded directory, 14 ms in one Defender scans, 9 ms for a signed system program;
  CreateProcess alone is 3 ms of it. Eight at once, 650 starts a second; it keeps scaling
  past eight (820 at 12 threads, 950 at 24) though each call gets slower (4 to 5.5 ms).
  The figure drifts with what else the machine is doing: the same eight-thread test read
  4.8 ms and 8.4 ms hours apart, with nothing of ours changed. Linux's `posix_spawn` of the
  same program is well under a millisecond.
- **A program launched very often gets slower to launch.** An executable started about
  100,000 times took 28 to 40 ms a launch where a copy of it (any name, any directory) or
  a fresh link took 12 to 14: about 0.12 ms more a launch for each thousand before it.
  The state is the file's, not its path's or its contents': writing the same bytes over
  it kept it slow, and a new file at the same path was fast. Where Windows keeps it was
  not found (Prefetch and the compatibility stores need an administrator to read). A
  benchmark that starts one program many times starts a copy made for the run
  (`goldberg_heavy`); a tool's converter would see it after a great many cooks, and
  relinking or reinstalling it starts over.
- **A new directory on the command line costs.** CreateProcess takes 3 ms more when its
  command line names a directory made a moment ago than one that has been there. Seen in
  a launcher; reusing directories in goldberg measured nothing, inside the noise
  (`goldberg-notes.md`).
- **`Process::wait`.** Anonymous pipes cannot be waited on, so it looks at each pipe and
  waits on the process for a millisecond at a time until something is there.

## Files

- **A stat is a handle opened and closed.** `os_path_stat` uses `GetFileAttributesExW`
  (no handle) and only opens a reparse point to follow it. A walk does better still:
  `FindFirstFileExW` already carries each entry's size, time and attributes, and
  `io_list_files_stat` hands them to the walk's callback (`os_dir_each_stat`), where
  asking each name was a CreateFile and a close: 1,733 ms to 20 ms for 18,000 files. The
  watcher's walk uses it too.
- **A new file costs** 8 to 9 ms outside the Defender exclusion and 3.7 ms in it, which is
  most of a small file's cook.
- **`rename` does not replace.** The C library's will not rename onto an existing file;
  `io_rename` does, and the tests use it.
- **Nor does MoveFileEx, onto a file that is open** (Dec 4, 2026). A watched archive
  (`IoMountHeld | IoMountWatch`, engine slice 16) keeps its file open between reads, and
  MoveFileExW with replace refuses that target with ERROR_ACCESS_DENIED even though every
  reader here opens with `FILE_SHARE_DELETE`; it retried for half a second and failed the
  platform test "io tree, a watched archive". `os_rename` now renames with POSIX
  semantics: `SetFileInformationByHandle(FileRenameInfoEx)` with
  `FILE_RENAME_FLAG_POSIX_SEMANTICS | FILE_RENAME_FLAG_REPLACE_IF_EXISTS`, the source
  opened for `DELETE` alone and the target given as a full `\\?\` path. The name moves to
  the new file at once, and the open handle goes on reading the file it had, as on Linux:
  a read queued before the swap completes with the old bytes. It needs Windows 10 1607 and
  NTFS or ReFS; a volume that says ERROR_INVALID_PARAMETER or ERROR_NOT_SUPPORTED (FAT,
  exFAT, most shares) gets MoveFileExW as before, and there a held target still cannot be
  replaced. Not holding the file between reads was the other way, and was not taken: a
  pack mount's descriptor is what the ring reads through.
  What an outside tool can do to an archive the engine holds, tried against a file held
  open as the mount holds it: writing it in place (truncate and write) works, and the
  watcher sees it; deleting it and writing a new one works (DeleteFile is POSIX on NTFS
  now); `ReplaceFileW` (.NET's `File.Replace`, editors that keep a backup) works. A plain
  `MoveFileExW` with replace, which is Python's `os.replace` and .NET's
  `File.Move(overwrite)`, is still refused, ERROR_ACCESS_DENIED, until the archive is
  unmounted: a tool that saves that way fails while the program runs.
- **The watcher** (`win32/fs_watch_win32.cc`): ReadDirectoryChangesW over each root's
  tree, overlapped, so a poll never waits. It does not say whether a name that went was a
  directory, so each root keeps the directories it knows of, found by hash (5,541 of them:
  760 ms to 320 ms to start).

## Sockets

`modules/platform/src/win32/net_win32.cc`, `net_lookup_win32.cc`; found Dec 4, 2026, when
net slices 1 and 2 were first built here (Net Slice 2's Status).

- **`WSAPoll` cannot wait for room on a half-closed connection.** Once a peer has sent its
  end, `WSAPoll` answers `POLLHUP` for the socket at once and for good: with no events
  asked, with only `POLLWRNORM` asked and the send buffer full, before the end is read and
  after. `select` keeps reading, writing and a failed connect apart, and a socket in the
  write set alone waits for room. So a wait on many sockets with no waker is `select`.
  Its `fd_set` is a count and an array, and `select` reads the count, not `FD_SETSIZE`:
  300 sockets in one set made by hand worked.
- **`WSAPoll` fails whole for one bad socket.** A socket closed while another thread is in
  the call is `WSAENOTSOCK` for the call, where `poll` says `POLLNVAL` for the one. An
  entry with `INVALID_SOCKET` is passed over (`POLLNVAL`, not counted), but a call with
  nothing else is refused. The socket watch reads its list again and goes on.
- **A failed connect is in the exception set only**, never the write set; `WSAPoll` says
  `POLLERR | POLLHUP | POLLWRNORM` for it. On loopback it comes about 2 seconds after the
  connect, since Windows tries a refused connect again first.
- **A waker is a completion port**, and a wait with one sleeps in
  `ProcessSocketNotifications` (ws2_32, Windows 11 and Server 2022; looked up by name, so
  Windows 10 loads the program). On Windows 10 the waker is a UDP socket on 127.0.0.1
  connected to its own port, and the wait is `select` with it in the read set. It is made
  overlapped (`socket()`'s default, `WSASocketW` only with the flag): one thread sends on
  it while another is in `select` on it. `KV_NET_WAIT=select` in the environment chooses
  that wait on Windows 11, to test it. What the port's call did when tried:
  - Level-triggered and persistent, it answers again for as long as the condition holds,
    as `epoll` does. One-shot, it answers once and is armed again by registering again.
    Registering over a registration replaces its filter. A filter of nothing is refused.
  - **A peer's end is `HANGUP`, not `IN`**: a socket registered for `IN` alone never
    hears it. `HANGUP` then answers for good, the end read or not, so it is not asked
    for once the end is read.
  - `OUT` alone on a half-closed socket with a full buffer waits, and answers when the
    peer reads: what `WSAPoll` cannot do.
  - A reset is `ERR` whatever was asked. A refused connect is `ERR` to one registered
    for `OUT`, about 2 seconds in. A connection to accept is `IN`.
  - **One port a socket.** Registering a socket with a second port is `WSAEINVAL` for
    that registration. Closing the socket ends its registration and queues nothing more,
    but a completion already in the port stays there, under a key the next socket with
    that number may share: `net_wait_many` empties the port before each wait.
  - The key cannot be changed without removing the registration and waiting to be told
    it is gone. The socket's number as the key needs no change.
  - **A socket keeps its first port for life.** Found Dec 5 with `net`'s handshake thread
    (Net Slice 3, Decided 9), which waits on a connection's socket with a waker of its own
    and hands it back to the net thread's: the net thread's registration was then
    `WSAEINVAL` ("a socket could not be waited on in a waker's port"), and the connect
    hung. A removal (`SOCK_NOTIFY_OP_REMOVE`) was tried: with no entries back the call
    said `WSAEINVAL`, and with room for them the removal's completion never came. So a
    waker whose sockets move to another (`NetWaker::shares_sockets`, set before `open`)
    waits with `select`, its wake the UDP socket; the handshake thread's is one. The net
    thread, where a socket spends its life, keeps the port.
  - A posted completion (`PostQueuedCompletionStatus`) comes out with the sockets': the
    wake. A wait that ends by time returns `WAIT_TIMEOUT`.
- **A wait's time is the system's tick.** 50 ms asked returns after about 62.
- **A bind refused for a port held alone** is `WSAEADDRINUSE` when the asker set nothing
  and `WSAEACCES` when it set `SO_REUSEADDR`.
- **`SIO_UDP_CONNRESET`** is declared in `mswsock.h`.
- **Multicast on loopback works**, both families, by the loopback interface's index (1),
  with or without a member.
- **A UDP socket's receive buffer is 64 KB by default**, where Linux's is 208 KB: 64
  datagrams of 1,200 bytes sent at once to one socket lose some.
- **The firewall asks once** for a program that opens a socket to every interface. A test
  that sends while the prompt is up can fail.

## Tests and the machine

- **`sh`.** The platform and goldberg tests run shell scripts, and Windows PowerShell has no
  `sh` on PATH: run them from Git Bash, or `kormake test` from it. From PowerShell, 60 of
  goldberg's checks and 19 of platform's fail, all of them scripts.
- **Paths with spaces.** `C:/Users/A B/...` splits wherever a path goes down a command
  line unquoted; the tests quote theirs.
- **The clock can move back.** The system clock fell 7.5 hours mid-session (it read like a
  change from UTC to Pacific), and every file written before it was in the future: Ninja
  rebuilt `build.ninja` forever, its inputs always newer. Setting those files' times to now
  ended it; git does not keep times.
- **Defender.** Excluding the repository halves the cost of a new file and of a start from
  it; it does not remove either.
- **A stale `bin/assets/`** (Dec 4, 2026). A program with no `<exe>.assets` beside it
  mounts `assets/` beside itself, as a packaged one does; test binaries have no
  `.assets`. The Windows build tree still had `build/windows-dev/bin/assets/`, cooked
  Nov 8 to 14 before the cook moved to `build/assets/<program>`, so every test engine
  mounted it at `/assets` first, and the cli test that counts `/assets`'s mounts found
  five, not four. The test now starts its engine with `PlatformMounts::none`, as a tool
  does, since it is about its own mounts; the directory is still there, and nothing else
  in the tests reads it.

- **The gate's shader baseline never held** (Dec 4, 2026). `tools/render-gate.sh` summed each
  compiled shader whole, and a `.dxil.zip` from slang is not the same file twice: the zip's
  entry dates are the compile's, and the `.slang-module` beside the DXIL (which the renderer
  never reads) differs too: 15 bytes of `post`'s 75,312, five 3-byte values near its end, not
  identified; it also records the compiler's search paths (`renderer-cpu.md`). A baseline
  matched until the next shader rebuild, then failed with no shader changed: the failures of
  Nov 26 (two of arcfire's shaders a byte apart) and Dec 4 read as that, though only Dec 4's
  was opened. The gate now sums a `.dxil.zip` by its `.dxil`
  entries alone, which a recompile leaves the same. The baseline was taken again from main:
  main does not build on Windows (engine slice 14's D-Bus code), so its build was generated in
  a worktree and Ninja asked for the nine shaders alone, which need none of the C++. Their DXIL
  is this branch's, entry for entry. `bench.txt` is still Nov 26's.

## kvbinlink, the linked tools' shim

Dec 4, 2026. Milestone 3 of `Kormake-Link-Tools-PRD.md` had been written for but never
compiled, and the bootstrap failed at `kvbinlink.c`: `S_ISREG`, `S_ISDIR` and `strtok_r`
unresolved, `_getcwd` undeclared (no `<direct.h>`), and C4047 where `strtok_r`, undeclared,
was taken to return an int. Now:

- **The CRT's names.** `_stat64` for `stat` (64-bit sizes and times; its `st_mtime` is the
  Unix seconds kormake's `kos_stat` writes in the table's `watch` lines), the mode tests
  from `_S_IFMT`, `strtok_s` for `strtok_r`.
- **Paths as kormake writes them.** The registry and the table's file name (a hash of the
  anchor) are compared with the shim's own reading of a path, so `real` is
  `kos_realpath`'s: `GetFinalPathNameByHandle`, no `\\?\`, `/` separated. `_fullpath` gave
  backslashes and kept short names (`DAVIDO~1`), and every engine read "not linked".
- **The link home** is `%LOCALAPPDATA%\korvid-link`, not the shim's directory: a link is a
  hard link in `bin\`, so the shim finds itself there, not in the home.
- **The name** is the module file's (`kpack.exe`), not `argv[0]`, which is what was typed.
- **Running a tool.** No `exec`: `CreateProcess` suspended, put in a job object with
  kill-on-close, resumed, waited for; the shim exits with its exit code. Ctrl-C reaches the
  tool through the console; the shim's handler ignores it (a handler, since
  `SetConsoleCtrlHandler(NULL, TRUE)` would be inherited and the tool would ignore it too).
  A captured run (`_link`, Ninja's dry run) reads a pipe. Arguments are quoted for the
  CRT's parser; spaces, quotes, trailing backslashes and empty words came through
  unchanged.
- **The lock** is `LockFileEx` on the byte of `.korvid.lock` that kormake's `kos_lock`
  takes, so the two take turns.
- **Replace-aside** (`scripts/link.lua`). A hard link keeps the file it was made to, so a
  new shim in the home reached no link: `link tools` said "already linked" and the links
  ran the old shim. On Windows it now moves the old shim and each link whose bytes differ
  aside to `NAME.old` (a running `.exe` can be renamed, not replaced or deleted), links
  again, deletes the `.old` files it can, and the rest on a later run.

Tried here with `KORVID_LINK_HOME`, `_CACHE` and `_BIN` in a scratch directory: `link
tools`, `--diagnose-tool-lookup` for a module tool and for `kormake`, a tool rebuilt by
Ninja and then run with its standard output only its own, an exit status (2, 7) passed
through, outside a tree. Not done or not tried: `link tools --path` (R17, still a hint);
Ctrl-C by hand; eight concurrent runs on a cold build; the test's link half
(`tools/kormake/tests/run.sh`, still skipped on Windows); paths outside the ANSI code page
(the shim uses the A calls; kormake is UTF-8 throughout). Git Bash rewrites some arguments
before any Windows program sees them (`x\\y` arrives as `x\y`), shim or not.

## Measuring

Every tool takes `--profile FILE` (a Chrome trace) and `--prof-report` (the zones by total
time, printed at exit), before its command: `goldberg --prof-report cook ...`
(`modules/tool`, `profiler.md`). The numbers above came from that and from a stand-alone
launcher (CreateProcess in a loop on N threads, with each of spawn's options on or off),
which separates what the OS charges from what the program adds.
