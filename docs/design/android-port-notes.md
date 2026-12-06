# Android port notes

What bringing Korvid to Android found, in the manner of `macos-port-notes.md`. The plan is
`docs/PRDs/Engine-Slice-8-PRD.md`. There is no device: everything here ran in the emulator
(an x86-64 guest, Android 16, API 36, on a Linux host), and the arm64 build is built and
never run.

## Milestone 1: ground

### The tooling

Installed with `sdkmanager` under `~/Android/Sdk`: command-line tools, platform tools,
build tools 36.0.0, platform 36, NDK r30 (30.0.16248370), the emulator, and the
`google_apis` x86-64 image of Android 16. One AVD, `korvid`, a Pixel 9. No Android Studio,
no Gradle. What the installing turned up:

- `avdmanager create avd` prints "Could not load devices from .../devices.xml" for this
  image and makes the AVD all the same: the file is optional and the image has none.
- `ANDROID_HOME` must be set before the `PATH` line that uses it; set after, `emulator` and
  `adb` are looked for in `/emulator` and `/platform-tools`. kormake needs neither on
  `PATH`: the probe and the test runner fall back to `~/Android/Sdk`.
- `/dev/kvm` was already writable by the desktop's user (an ACL from the seat), so the
  emulator ran accelerated without joining the `kvm` group.

### The emulator's Vulkan: go

`adb shell cmd gpu vkjson`, read before any renderer work. The guest's device is the
host's own GPU (`AMD Radeon 780M Graphics (RADV PHOENIX)`) at Vulkan 1.3.0. Everything
`renderer-vulkan` requires is there (`dynamicRendering`, `synchronization2`,
`shaderDrawParameters`, `drawIndirectFirstInstance`, descriptor indexing with the runtime
array, non-uniform indexing, update-after-bind, partially bound and variable count, 8.4
million update-after-bind sampled images, `VK_KHR_swapchain`, `VK_KHR_android_surface`),
and the optional three (`multiDrawIndirect`, pipeline statistics, timestamps). Calibrated
timestamps are not, so the GPU's spans will not sit on the CPU's clock. The guest has no
Vulkan layers of its own. None of this says what a phone's GPU will answer.

### The build

- **`toolchain-android`** serves `android` (arm64) and `androidemu` (x86-64) from one
  module with a section each, as `toolchain-apple` serves its three. The sections hold
  only the tag, the architecture and the test runner.
- **`arch`**, a new toolchain field. Until now a platform's name carried its architecture
  silently; these two differ in nothing else. `probe_android` passes
  `--target=<arch>-<triple>` (`x86_64-linux-android33`), and `probe_xcode` reads the same
  field where it had `arm64-` written in.
- **`probe_android`** finds the NDK the toolchain's `ndk` field pins (`ANDROID_NDK_HOME`,
  else `<sdk>/ndk/<version>` under `ANDROID_HOME`, `ANDROID_SDK_ROOT` or `~/Android/Sdk`)
  and hands back its `clang++` and `llvm-ar` by absolute path. The NDK holds a sysroot for
  every architecture, so there is nothing else to find.
- **API 33** is in the triple, and the linker's default page size is 16 KiB (NDK r28 and
  later): the executables' load segments are aligned to 0x4000 with no flag of ours.
- **`-static-libstdc++`**: the engine uses no STL, but the compiler's runtime calls come
  from libc++, and linked in a test is one file to push. A test needs `liblog`, `libm`,
  `libdl` and `libc`, all the system's.
- **No `render` binding yet.** A toolchain's binding must name a module that supports the
  platform, and `renderer-vulkan` joins at milestone 4.
- **The `android` root** is the twelve modules below the window: lua, tool, core, math,
  inflate, image, pack, xml, platform, cli, save, bulletml.

### Bionic

Nothing. The posix and linux sources compiled for bionic unchanged under
`-Wall -Wextra -Werror`, in debug, dev and ship, for both architectures: what the macOS
port made portable (the `mmap` flags, `accept` and `fcntl`, the paths behind
`os_base_path`) was what bionic would have tripped on. `/proc/self/exe` is right for a
test run from adb's shell; an app's paths are milestone 3's.

**io_uring is refused, cleanly.** The emulator answers `io_uring_setup` with `EPERM` to
adb's shell (an app is refused by seccomp as well), the queue logs "io_uring unavailable
(Permission denied): synchronous reads" and its default backend is sync. Nothing to change;
the thread ring is R4's.

### The tests

`tools/android/emu_test.sh` is both platforms' `test_runner`: it pushes the executable to
`/data/local/tmp/korvid/<target>/bin/` with the build's `assets/` and `shaders/` (adb's
sync, under a lock, so suites that start together send them once), runs it from the
directory above with `TMPDIR` beside it, and passes on exit code 0 and the suite's own
"checks passed" line together. It refuses, by name, a device of the other architecture.
Four suites at once.

- `kormake test androidemu-debug`, `-dev` and `-ship`: all twelve suites pass, with the
  check counts Linux has (core 6163, inflate 3344, pack 1168, platform 200, math 131,
  save 95, cli 75, image 55, xml 49, bulletml 48, lua 26, tool 8).
- **The math.** `math_tests` and `lua_tests` hold kv's golden hashes and pass: a third
  libc, a different compiler from Linux's (clang against g++), the same bits.
- **The stress loop.** `core_tests` (the job pool, the parallel suites, the remote frees
  among them) a hundred times in dev and a hundred in debug, in the emulator's four cores:
  200 passes, no failure. This is x86-64 again, so it says nothing new about weak memory;
  arm64 was macOS's to prove.
- `kormake build` for `android-debug`, `-dev` and `-ship` builds and links the same twelve
  for arm64. Not run.
- Linux: `kormake test linux-debug` and `linux-dev` pass as before, and kormake's own
  tests (`tools/kormake/tests/run.sh`).

## Milestone 2: an app

`window` builds as `libwindow.so`, `kormake package androidemu-debug window` writes
`dist/window/window.apk`, and it installs, launches, logs and survives being sent away.

### The build

- **An app is a shared library.** Three toolchain fields: `app_module` (`platform_hid`),
  `app_file` (`lib%s.so`) and `app_ldflags` (`-shared -Wl,--no-undefined
  -Wl,-u,ANativeActivity_onCreate`). An executable whose closure holds the window's module
  links that way; the rest, every test among them, stay programs for adb's shell. `main`
  stays `main`: the entry calls it by name.
- **`package = "apk"`** (`package_apk.lua`): a generated manifest (`org.korvid.<exe>`, API
  33 to 36, one `NativeActivity`, `hasCode="false"`, `extractNativeLibs="false"`,
  `configChanges` for turns and resizes, debuggable unless ship), then `aapt package` over
  the staged `lib/<abi>/` and `assets/` with every entry stored, `zipalign -P 16`,
  `apksigner` with the debug key (made by `keytool` the first time). Three tools from the
  build tools and the Java runtime; no Gradle, no `javac`.
- **`aapt`, not `aapt2`.** `aapt2 link` takes a manifest, resources and an assets directory
  and has no way to take `lib/`; `aapt add` has no "store this" switch and deflated the
  library, which a package with `extractNativeLibs="false"` may not hold. `aapt package`
  does all of it in one call. It is the old tool, still in build tools 36; if it leaves,
  the replacement is appending one stored entry to `aapt2`'s output ourselves.
- `apksigner` on Java 25 prints four "restricted method" warnings about its own native
  library and signs correctly; they go to `build/<target>/package.log`.

### The entry

`platform_hid/src/android/host_window_android.cc`, our own, in place of the NDK's
`native_app_glue`. `ANativeActivity_onCreate` (the OS's thread) sets the callbacks and
starts a thread that calls the game's `main`; `platform_app_main` is a plain call. The
callbacks post to a ring and wake an `ALooper` through a pipe; `pump` drains both and the
input queue. The window and the input queue are handed over under a lock with the OS's
thread waiting, since on its return the old one is gone.

- **Arguments**: the intent's string extra `args`, split at spaces.
  `adb shell 'am start -n org.korvid.window/android.app.NativeActivity --es args
  "--run-seconds 14"'`: the outer quotes matter, adb's shell splits the line again without
  them (the first try launched with `--run-seconds` alone and "6" as a package).
- **Output**: core gained `output_set_sink` (format.h): `print`, `print_err` and the log
  go through one `output_write`, to the C streams unless a sink is set. The Android entry
  sets one that cuts lines for logcat, tag `korvid` (`adb logcat -s korvid`). Core knows
  nothing of Android.
- **The end**: when `main` returns the activity is finished and the process `_exit`s with
  its result (logged as `exit N`). A library stays loaded in a process that lives on, and
  the next launch would meet the last one's statics.
- **Full screen**: the system's bars hidden through the window's insets controller and the
  window laid out under the cutout, by JNI on the OS's thread, again each time focus
  returns. The window's shape follows what was asked (`setRequestedOrientation`, sensor
  landscape or portrait) and `open` waits for the turn: `window` asked for 960x540 and got
  2424x1080.

### What it found

- **io_uring kills an app.** Under adb's shell `io_uring_setup` answered `EPERM` and the
  queue fell back, which is what milestone 1 saw. In an app the seccomp policy answers
  with `SIGSYS`: "Fatal signal 31 (SIGSYS), code 1 (SYS_SECCOMP), syscall 425". There is
  no error to fall back from, so `io_uring.cc` is compiled out on Android
  (`__linux__ && !__ANDROID__`) and the queue has no ring there until R4's.
- **The system's "Viewing full screen" tip takes the focus.** The first time any app hides
  the bars, Android shows a tip in a window of its own (`ImmersiveModeConfirmation`) and
  the app loses window focus until it is dismissed: `window` logged "focus gained, focus
  lost" in its first second and took no key. That is the system working, and the sim
  holding under it is right. In the emulator, once:
  `adb shell settings put secure immersive_mode_confirmations confirmed`.
- **Home in under a second does not take the surface.** A loop of Home and relaunch at
  0.4 s a step never destroyed the window (the launcher's animation had not finished); at
  a second a step each round does.

### What ran

- `window` in the emulator: opened, key A from `adb shell input keyevent`, Home ("focus
  lost", "no surface: waiting"), relaunched ("a surface again", "focus gained"), the
  recents screen and back, Back arriving as Escape, which closes it: `exit 0`. About 243
  frames a second with gaps of 4 to 7 ms while on screen.
- **The lifecycle loop**: Home and relaunch fifty times: 50 surfaces lost, 50 regained, the
  process alive and taking a key at the end, no ANR and no fatal signal.
- `kormake test` for `androidemu-debug`, `-dev` and `-ship`: thirteen suites now
  (`platform_hid_tests` with the Android key table), all passing. arm64 builds the same and
  packages `lib/arm64-v8a/libwindow.so`; not run.
- Linux: both suites' configs pass, kormake's own tests pass, `rocks --demo --hash` runs
  through the changed log and print.

### Not done here

- Touches reach `Input` (the code is iOS's shape) but `window` logs only the mouse, so
  nothing has shown them yet: milestone 5, with the touchpad.
- The insets read `142 137 0 63` in landscape; whether the top is the real status bar there
  or the portrait one read too early is checked with the touchpad on screen.
- A ship library is not stripped separately: ship compiles without `-g`.

## Milestone 3: files

An app's files are entries of its package, and the package is a zip: the engine's own pack
code reads it. No `AAssetManager`, one read path on every platform.

- **The layout.** What a desktop build has beside its executable is under `assets/` in the
  package: `assets/assets/<module>/...` (loose assets), `assets/shaders/`,
  `assets/<exe>.kpak`, the licenses. Every entry stored; `zipalign -P 16 4096`, so the
  library is on a 16 KiB boundary and every other entry on a 4 KiB one, which keeps a
  pack's own entries where it aligned them.
- **Two general forms of a mount** (`io.h`): `mount_pack(path, prefix)` shows only the
  entries under a prefix, named without it; `mount_pack_at(path, offset, size)` mounts an
  archive lying inside a file, every read at its offset. `io_archive_entry` finds a stored
  entry's bytes for the second. Opening an archive no longer needs a queue (`archive_open`
  inside io.cc), so the two helpers below have none.
- **`io_read_bundled(name)`**: a file that ships with the program, read now:
  `<exe dir>/<name>` on the desktop, the package's `assets/<name>` on Android (stored or
  deflated, the CRC checked). `renderer-vulkan` loads its SPIR-V through it instead of
  building a path from the base path. Metal and D3D12 still build theirs, which is right
  where they run; they were not touched, being unbuildable here.
- **Startup** (`platform/src/module.cc`): when `os_bundle_archive()` names an archive, the
  first mount is its `assets/assets/` and the game's pack is mounted in place from
  `assets/<exe>.kpak`. Elsewhere `os_bundle_archive` is an inline null.
- **The paths** (`platform/src/android/paths_android.cc`; the toolchain's source
  directories are now `posix` and `android`, since the one file under `linux` was the
  paths). `platform_android_app(package, internal)` (`korvid/platform/android.h`) is called
  by platform_hid's entry with `getPackageResourcePath()` and the activity's internal
  directory. An app has no base path, and its preference directory is
  `<internal>/<org>/<app>/`. A program that was never told (a test) keeps
  `/proc/self/exe`, and its preference directory is under `TMPDIR`.

### What ran

- `platform_tests` grew from 200 to 233 checks: an outer archive holding a pack and loose
  files under `assets/`, the pack mounted in place and read on both backends, the prefix
  hiding what is outside it, a prefix over a plain zip's deflated entry, the refusals. They
  pass on Linux and in the emulator.
- `window --bundled LICENSE --asset window/hello.txt`, packaged and launched: "mounted
  pack .../base.apk (under assets/assets/)", "bundled 'LICENSE': 11358 bytes", "asset
  'window/hello.txt': 30 bytes". The same two options on Linux read
  `shaders/sprite.spv` and the loose file.
- Linux: every suite, `rocks --demo --hash` unchanged (`4fb2e4cb04ff9ee4` at tick 600)
  with its shaders loaded through `io_read_bundled`, and from `rocks.kpak` in ship.

### Not shown yet

- A game's pack inside a package: no Android executable has a pack until the games build
  (milestone 5). The mount is tested with a made archive, not an installed one.
- The log's "9 unaligned" for the package is the pack format's own measure (its 4 KiB
  rule read from the central directory), not a fault.

## Milestone 4: drawing

`testbed` bounces its balls in the emulator at 60 fps, 2424x1080, and the gallery's nine
pictures are the Vulkan references' to the byte.

### The renderer

- **`vk_platform_android.cc`**: `dlopen("libvulkan.so")`, `VK_KHR_android_surface`, a
  surface from the `ANativeWindow`. `renderer-vulkan` is the toolchain's `render` binding;
  the headers are the NDK's (1.4.335).
- **The surface taken and given back.** New in the render interface:
  `renderer_set_surface(r, native)`. With null the Vulkan backend waits for the device,
  destroys the swapchain and every retired one in the frames' garbage (they were made from
  the surface), then the surface; with a window it makes a surface, checks the queue still
  presents to it, and the next frame builds the swapchain. A frame without a surface runs
  its uploads and presents nothing. Metal and D3D12 answer true and do nothing (two
  one-line functions, not compiled here).
- **Who calls it.** `HostWindow::on_surface` and `platform_surface_hook` (platform_hid):
  the frame loop registers the renderer after creating it. On Android the hook runs inside
  the window's handoff, on the game's thread: let go, then tell the OS's thread it may
  return, then take the new one. Nothing else calls it.
- **Rotation.** The swapchain passed the surface's `currentTransform` back as its
  `preTransform`, a promise to draw pre-rotated that nothing kept. It now asks for identity
  when the surface is turned and supports it, and the compositor turns the image: a
  landscape game on the Pixel's portrait panel is upright. Such a swapchain is "suboptimal"
  at every present for as long as it lives, so that answer no longer marks it dirty (it
  would be rebuilt every frame) and is not logged as an error. True pre-rotation is still
  R7's P1.
- **Composite alpha** is opaque where offered, else inherit.
- **A refused GPU is told why**: `score_device` logs the device and the one requirement it
  failed, each by name, and now checks the update-after-bind sampled-image limit against
  the texture slots.
- **The package** of a game that draws declares `android.hardware.vulkan.version` 1.3 and
  level 1, required.

### What it found

- **The emulator's driver crashes on debug names.** `vkSetDebugUtilsObjectNameEXT` on a
  query pool, and on an image, is a null dereference inside the guest's
  `vulkan.ranchu.so` (`vk_common_SetDebugUtilsObjectNameEXT+283`, emulator 37.2.13, API
  36 image revision 7). The extension is offered, so the renderer named its objects, as it
  does everywhere. `vk_platform_object_names()` is false when `ro.boot.qemu` is 1 and
  `rv_name` asks it; labels on command buffers are untouched and work. A device is
  unaffected, and the names come back by themselves there.
- **`wm size` gives the gallery its size.** The window is the screen, so the gallery drew
  at 2424x1080, comparable with nothing. `adb shell wm size 540x960` makes the emulator's
  display 960x540 in landscape; `wm size reset` after.
- **The gallery's `--out DIR` wants the directory to exist**; `--out .` is the app's
  external files directory.
- The insets in landscape read `142 137 0 63`, and `0 137 142 63` after the emulator is
  turned the other way up: the cutout follows the turn. The 137 at the top is what Android
  reports for the status bar there even while it is hidden.

### What ran

- `testbed --check-sort --screenshot shot.ppm`: 16 sort checks passed, 0 failed; the
  screenshot (2424x1080) pulled from `/sdcard/Android/data/org.korvid.testbed/files/`; 0
  validation errors (the layer was not there: see below).
- **The lifecycle loop with the renderer drawing**: Home and relaunch fifty times: "surface
  released" 50, "surface taken" 50, 60 fps and passing sort checks after, the sim's tick
  count showing it held while away, no error and no fatal signal. The emulator turned
  through all four ways up, drawing throughout.
- **The gallery** at 960x540 against `references/vulkan`: nine of nine, largest channel
  difference 0. The same GPU drew both, through a different OS, loader, surface and
  swapchain; that is what this proves.
- `kormake test` for the three `androidemu` configs: eighteen suites (asset, sprite, scene,
  text and touchpad joined). arm64 builds and packages. Linux: both configs' suites,
  kormake's tests, the gallery against its references, `rocks` and `arcanum` hashes
  unchanged (`4fb2e4cb04ff9ee4` at 600, `a3256024dcf1f933` at 1864).

### Not done

- **The validation layer is not downloaded**, so "debug builds run with it and it reports
  nothing" is unproved. The packager is ready: a debug package of a game that draws takes
  `<abi>/libVkLayer_khronos_validation.so` from `KORMAKE_ANDROID_VK_LAYERS` or
  `~/Android/Sdk/vulkan-validation-layers/` and says in its last line whether it did.
- Pre-rotation (P1).

## Milestone 5: playing

Every game runs in the emulator with sound and the touchpad, and every hash is Linux's.

### Sound

`platform_audio/src/android/audio_aaudio.cc`: an AAudio output stream, float at the rate
asked, low-latency mode, the data callback on AAudio's realtime thread pulling from the
mixer in chunks of at most 1024 frames as RemoteIO's does. The emulator gives 48000 Hz and
bursts of 960 frames. The stream stops on the activity's pause and starts on its resume:
platform_hid's entry calls `platform_android_foreground` (`korvid/platform/android.h`) and
the audio backend listens, so neither module knows the other. A disconnected device
(`AAUDIO_ERROR_DISCONNECTED`) is answered by a thread that closes the stream and opens
another, since the error callback may not close it. rocks, played by touch for 14 seconds:
"688448 frames rendered in 1379 callbacks, peak 2 voices, 0 clipped samples, 0 commands
dropped". `audio_tests` pass. Not exercised: the disconnect (the emulator has no headset
to pull), and latency, which an emulator cannot say.

### The hashes

All at 1 and 8 threads in the emulator, against Linux:

| Run | Tick | Hash | Linux |
| --- | --- | --- | --- |
| `rocks --demo --run-seconds 12` | 600 | `4fb2e4cb04ff9ee4` | the same |
| `arcanum --demo` | 1864 | `a3256024dcf1f933` | the same, and every one of the 1865 ticks before it |
| `arcfire --demo` (Shoreline) | 14153 | `0581f62fde0741db` | the same |
| `arcfire --demo --stage orbit` | 18864 | `4def9ab637bb3288` | the same |
| `arcfire --replay normal.kvr` | 14122 | matched, 236 hashes | recorded on Linux |
| `arcfire --replay hard.kvr` | 15264 | matched, 255 hashes | recorded on Linux |

A different OS, libc and compiler (clang against g++), the same simulation: kv's math
doing what it was written for. `cpukiller --quick` reports its engine hashes equal across
its own thread counts.

### What it found

- **rocks diverged from Linux at tick 60, and the fault was the game's.** Android agreed
  with itself at 1 and 8 threads (`b78127534d031c8e`) and not with Linux. `--hash-systems`
  on both put the first difference at the first wave's spawn, where three expressions each
  draw more than one random number: `heading(rng) * rng`, `normalize(...) * rng`, and two
  draws among one call's arguments. C++ leaves the order of a product's operands and of a
  call's arguments to the compiler; gcc takes them right to left, clang left to right, so
  the same seed made two games. Each draw is now a statement of its own, in the order gcc
  had, so Linux's hash is what it was and clang's is the same. (macOS and iOS, clang both,
  will have had Android's old hash for rocks; they should now have Linux's. Not run here.)
  Worth a rule: one draw from an `Rng` a statement. arcanum and arcfire had no such
  expression on the paths their demos take, or they would not match.
- **The program's name.** The entry passed `korvid` as `argv[0]`, and the frame loop names
  the game's pack by it: rocks looked for `assets/korvid.kpak`, mounted nothing and warned
  that every asset was missing. `argv[0]` is now the library's name without `lib` and
  `.so`, from `dladdr`. With it: "mounted pack .../base.apk (an archive inside it): 23
  entries, indexed". That is milestone 3's unproved case, a real pack read in place from
  inside an installed package, index and all.
- **bionic deprecates `strtok`**, which under `-Werror` stopped arcanum's credits test; it
  cuts its lines by hand now.
- **The emulator itself crashed once** (`Segmentation fault (core dumped)`, after a run of
  "glGetIntegerv: error null ctx" lines from its GLES translator), between installing
  rocks and launching it, after an hour of installs, launches and display-size changes. It
  was restarted and did not do it again through everything in this milestone. Nothing of
  ours was running in it at the time; noted in case it recurs.
- **Saves** go where they should: arcanum's demo wrote and read
  `/data/user/0/org.korvid.arcanum/files/korvid/arcanum/save-demo.json` and logged matching
  state hashes.

### Touch

rocks without `--demo`, driven by `adb shell input`: "touchpad: on: the screen is
touched", the layout loaded, a swipe in the stick's region turned the ship and taps on the
buttons fired and thrust. `adb` injects one pointer at a time, so two fingers at once (the
stick held while a button is tapped) are the one thing here that only a hand on the
emulator's window, or a phone, shows.

### What ran

- `kormake test` for the three `androidemu` configs: twenty-six suites, the games' own
  among them, all passing. arm64 builds all eight apps in three configs; unrun.
- stones and cpukiller run; sockit2m builds as a program for adb's shell.
- Linux: both configs' suites, kormake's tests, rocks' hash at 1 and 16 threads.

## Milestone 6: ship

The P1s that fit, the documents, and what is left for a device.

### The thread ring

`platform/src/android/io_ring_android.cc`: the Apple dispatch ring's shape with four
threads of its own in place of GCD's workers (a submission list and a completion list
under one lock, a condition for each side). It is the queue's default on Android
(`backend_name()` is `threads`); `--io sync` still picks the synchronous path, and the
platform tests run every I/O test on both. The two files were not merged into one posix
ring: the Apple one cannot be built here, and its GCD pool grows where this one is fixed.

- `platform_tests` (233 checks, both backends) fifty times in a loop in the emulator: 50
  of 50.
- `sockit2m --compare` in the emulator, hot cache, 256 MB in 256 files: 2880 MB/s through
  the ring against 2199 synchronous in the tight loop (1.3 times), 2212 in engine mode;
  latency 19.6 ms against 25.4; the worst pump 4.1 ms against 8.2. Sockets: 489 MB/s
  echoed and verified. An emulator's numbers on a desktop's disk: the shape, not the size.
- rocks on the ring: `4fb2e4cb04ff9ee4` at tick 600, as before.

### Gamepads

`input_android.cc`: a key event from a gamepad source is a pad's button
(`AKEYCODE_BUTTON_*`), a motion event from a joystick source its sticks (`AXIS_X/Y`,
`AXIS_Z/RZ`), triggers (`LTRIGGER` or `BRAKE`, `RTRIGGER` or `GAS`, the larger) and hat
(the four dpad buttons). A pad takes a slot the first time its device id is heard from.
`adb shell input gamepad keyevent BUTTON_A` (and `BUTTON_START`, `DPAD_LEFT`) reached
`window` as "gamepad 0", "pad 0 South", "pad 0 Start", "pad 0 DpadLeft", and a keyboard's
arrow stayed a key. Sticks and triggers are written from the documentation and have had
no event to answer. A pad is never reported gone: Android tells that to Java only.

### Not done

- **Pre-rotation** (R7's P1). The compositor turns the image, which is correct, and the
  emulator's compositor does it for nothing, so nothing here could measure what
  pre-rotation saves; it touches the sprite pass's projection, the post pass and the
  screenshot, all of which work. It waits for a phone to say what the turn costs.
- **The validation layer** is still not downloaded (milestone 4): the debug run with it
  on is unproved.
- **The last end-to-end pass was cut short.** After the ring and the gamepads went in,
  every suite passed again in the three emulator configs and rocks hashed as Linux's on
  the ring. arcfire's Orbit on the ring, and a Home-and-relaunch loop with sound playing
  (the AAudio stream stopped and started), were next when the emulator crashed, and have
  not run. The ring is the tests' default and passed them; the audio stop and start ran
  once per round in milestone 5's play test, unlooped.

### The emulator crashes

Twice in this slice the emulator's own process died: `Segmentation fault (core dumped)`,
exit code 139, each time after about thirty lines of
`gfxstream/host/gl/glestranslator/gles_v2/gles_v2_imp.cpp:glTexParameteri: error null
ctx` (and `glGenTextures`, `glBindTexture`, `glTexImage2D`, `glGetString`). Both times one
of our apps had just exited (its `VkDevice` and `VkInstance` destroyed are the log's last
Vulkan lines) and the next was being launched; the first was after an hour of use, the
second after about fifty minutes. Well over a hundred other launches in the same pattern
were fine. Emulator 37.2.13, `-gpu host`, RADV 26.0.8, API 36 image revision 7.

What is known: the fault is in the host's GLES translator, which draws Android's own
interface (the launcher, the app-start animation), not in the Vulkan path the games use,
and a guest app cannot by rights bring the host process down. What is not: whether the way
our process ends (`_exit` from the game's thread as soon as `main` returns, the activity
finishing behind it) makes the race more likely. Untried: a newer emulator, `-gpu
swiftshader_indirect`, and exiting only after `onDestroy`. A restart recovers; the AVD's
state survives.

### What only a device can settle

- Whether a phone's GPU passes the renderer's requirements at all, and which fail: the
  update-after-bind sampled-image count, `descriptorBindingVariableDescriptorCount`,
  `drawIndirectFirstInstance` on older Mali drivers. The refusal names the one that did.
- Performance on a tile-based GPU: the compute sort, the post pass, load and store
  actions; whether pre-rotation is worth its code; frame pacing (Swappy, if it is uneven).
- arm64: the build has never run. The lock-free code met a weakly ordered CPU on macOS;
  this is the same code on another one. `kormake test android-dev` is the first thing to run.
- 16 KiB pages (Android 15 and later may; the emulator image used here has 4 KiB).
- The job pool on big and little cores, thermal throttling, battery.
- Audio latency, and the stream surviving a headset pulled or a call coming in.
- Gamepad sticks and triggers; two fingers on the touchpad at once; whether the insets'
  137 pixels at the top in landscape is wanted or wasteful there.
- The debug names on Vulkan objects, off in the emulator only.

## After milestone 6: the checks finished, and validation

The emulator restarted (it came back with its installed apps), the JDK installed, and the
validation layer fetched: the `android-binaries` archive of Vulkan-ValidationLayers
1.4.363.1, its `x86_64` and `arm64-v8a` libraries under
`~/Android/Sdk/vulkan-validation-layers/`. A debug package now ends "with the validation
layer" and carries the 30 MB library beside the game's.

- **The two checks the crash cut short.** arcfire's Orbit on the thread ring, 8 threads:
  `4def9ab637bb3288` at tick 18864, Linux's. rocks through Home and relaunch 25 times with
  its sound playing: 25 surfaces released and taken, no error, and at its exit "2914752
  frames rendered in 5801 callbacks, 0 clipped samples, 0 commands dropped".
- **Debug builds under validation report nothing.** testbed, stones, rocks, arcanum and
  arcfire's Shoreline and Orbit, each a debug package run through its demo: "0 validation
  errors, 0 warnings", and the hashes what they are without the layer. testbed through
  Home and relaunch fifty times with the layer on: 50 released, 50 taken, 177 sort checks
  passed, 0 errors, 0 warnings. Milestone 4's unproved criterion is proved.
- **One note is expected and no longer counted**: `WARNING-Swapchain-PreTransform`, which
  the layer raises at every swapchain made with an identity transform on a turned screen.
  That is the choice milestone 4 made, and the messenger passes over it as it does the
  shaders' unread outputs. It was the layer's only remark (two a run: the first swapchain
  and the one after the turn settles). Pre-rotation would remove the note with its cause.
- The emulator did not crash in this session's hundred-odd launches. Each run here waited
  four seconds after an app's exit before starting the next, where the two crashes had
  followed an exit at once; that is a correlation, not a finding.

## Milestone 7: text

`platform_text_input` raises the on-screen keyboard and what is typed on it reaches
`InputState::text`.

- **One Java class**, `platform_hid/src/android/java/org/korvid/KorvidActivity.java`: a
  `NativeActivity` that adds a one-pixel view. While a text field wants typing the view
  holds the focus and offers an `InputConnection` (plain text, no suggestions, so a Latin
  keyboard commits each character as typed); `commitText` goes to the engine as UTF-8
  bytes, composing text is kept until the input method finishes it, `deleteSurroundingText`
  is backspaces, the keyboard's Done is Enter as a key. `textInput(boolean)` shows and
  hides the keyboard on the UI thread.
- **Native side** (`host_window_android.cc`): the two native methods are registered with
  `RegisterNatives` in `ANativeActivity_onCreate` (the library is loaded by NativeActivity,
  not `System.loadLibrary`, so the VM would not find them by name); they append to a
  buffer under the app's lock and `drain` hands it to `input.raw.type`. Whether the
  activity is ours is asked once, by looking for `textInput`.
- **A hardware keyboard's characters.** Its keys reach native code first, as keys, with no
  character. While text is wanted the entry leaves the printable ones unhandled, so they
  go on to `KorvidActivity.dispatchKeyEvent`, which knows the layout's character
  (`getUnicodeChar`, Shift applied) and sends it the same way. The key's state and its
  KeyDown are set either way.
- **The packager** compiles `src/android/java/` of the toolchain's `app_module` with
  `javac --release 17` against `android.jar` and `d8 --min-api 33` into `classes.dex`,
  when `javac` is on the host; the manifest then names `org.korvid.KorvidActivity` and
  `hasCode` is true. Without `javac` the package is as it was before (NativeActivity, no
  code) and its last line says "without Java". Still no Gradle.
- **The launch name changed**: `am start -n org.korvid.<game>/org.korvid.KorvidActivity`.
  (The earlier milestones' commands in these notes say `android.app.NativeActivity`, which
  is what a package built without a JDK still has.)

### What ran

`window --text` in the emulator (`adb shell settings put secure
show_ime_with_hard_keyboard 1`, so the keyboard shows beside the host's):

- The keyboard came up over the window; `dumpsys input_method` names the served view as
  `KorvidActivity$TextSink` and its connection as `KorvidActivity$Connection`.
- Taps on its keys: `typed "k"`, `typed "o"`, Shift then v: `typed "V"`, the delete key:
  `1 backspaces` and `key Backspace`, Done: `key Enter`.
- `adb shell input text Hi5` (key events, the hardware path): `typed "H"` with `key
  LShift` and `key H`, `typed "i"`, `typed "5"`.
- Every game repackaged with the class: arcanum and rocks hash as before at 8 threads,
  testbed through Home and relaunch twenty times (20 released, 20 taken, 91 sort checks,
  no error). Twenty-six suites in the three emulator configs; arm64 packages carry
  `classes.dex`; Linux's suites and kormake's tests pass.

### Not shown

- Anything beyond ASCII: an accented key, an input method that composes (the code path
  is there, nothing injected it), an emoji (sent as UTF-8 from Java, so not CESU-8).
- A game's own text field on a phone-sized screen: arcanum's name entry was not driven by
  the on-screen keyboard here, and nothing moves a field out from under the keyboard.

## The slice, against its exit criteria

Met in the emulator: the suites in three configs; every game packaged, installed, drawing,
sounding and touched; demo and replay hashes equal to Linux's at 1 and 8 threads; the
gallery identical to the Vulkan references; the lifecycle loop; debug builds clean under
validation; the other platforms' behaviour on Linux unchanged; the README and these notes.

Not met, or not provable here: anything on arm64 or a real GPU ("What only a device can
settle", above); pre-rotation (P1, deferred); Windows, macOS and iOS were not built after
these changes (the two renderer stubs, `probe_xcode`'s `arch`, core's output sink and
io.cc's mounts all compile on Linux, and none of them was compiled anywhere else).

## Catching up: slices 9 to 13

Android was last brought up in slice 8. What it took to build and run what came after,
in the emulator as before (Android 16, x86-64).

- **The root** holds what the iOS root does: the CPU renderer and its kernels, script, the
  text stack (truetype, dejavu, typeset), kim and kimb, patherizer, krome, kromedemo and
  kromescreens. `render` is bound to renderer-vulkan, then renderer-cpu, as on every other
  platform; androidemu builds the kernels again for AVX2 as Linux does (`isa` in its
  per_platform), chosen at start-up.
- **The I/O ring's sentinel** was named `kNone`, which slice 12's handle table also defined:
  one unity file holds both now. Renamed `kNoOp`, as the Apple ring's is.
- **The CPU renderer's game shaders.** slangc's C++ prelude is pasted text with the C
  headers it includes already expanded, as the libc slangc was built against had them:
  glibc's `<math.h>` and the rest, from this Linux host's slangc. On Linux they sit behind
  guards that shader_glue.h's own includes have set; bionic's guards are other names and
  glibc's text does not compile. slang's shader_cpu rule has an Android variant that runs
  `modules/slang/cpu_prelude.awk` over the output, putting back the prelude's `#include`s
  in place of the pasted text. kormake's tool rules gained `%{dir}`, the exporting module's
  directory, to name the script.
- **A software window.** `software_frame` locks the surface's next buffer
  (`ANativeWindow_lock`, RGBX_8888 at the window's size, set once each time a surface
  arrives) and `present_software` posts it. Each lock is another buffer of the queue, so
  the frames rotate; the queue's wait for a free buffer paces them by the display. A
  surface taken away while a frame is locked gets it back first.
- **Tests that read the source tree** (fonts, reference pictures, krome's icons): the runner
  pushes what `<suite>.files` lists into `bin/source/` beside the executable, and
  `test_source_path` looks there on Android, as on an iOS device.
- **user_dir_test** checked Linux's XDG directories on Android (`__linux__` is defined
  there too); it checks Android's own now: under `TMPDIR` for a program with no app.

### What ran

- `kormake test androidemu-dev`: all 37 suites. patherizer's corpus hash is Linux's
  (`866c2af2152dfe1b`). `android-dev` (arm64) builds.
- testbed with `--renderer cpu`: 60 fps at 2424x1080, drawn at half the pixels and scaled
  up; the screen matches the Vulkan one, colours included. arcfire's menu with its game
  shaders and post pass on the CPU: 57 to 60 fps.
- kromedemo and kromescreens on Vulkan: 60 fps, 0 validation errors.
- window `--round` draws its disc (the window takes no shape: it is the screen). `--two`,
  `--two-script` and `--snap` are refused, as on iOS: a phone has one window, and the OS
  places it.

### Not done

- krome on a phone: the game's touchpad overlay is drawn over krome's UI, and krome lays
  out under the camera cutout rather than inside `safe_insets`.
- The software path honours no `software_size`: the surface could be set smaller and
  scaled up by the compositor, but that scaling is filtered, not nearest-neighbour.
- `HostWindow::wait` is still slice 12's 4 ms poll here.

## Catching up: 3D slices 1 to 5, the net slices, the window's wait

Dec 6, 2026, in the emulator as before (Android 16, x86-64, the host's RADV through the
guest's Vulkan 1.3).

### The 3D slices

- **The root** names the 3D modules the Windows root does (scene3, render3, mesh3, camera3,
  debug3, light3, mok, model3, anim3, lok, collision3, level3, recast, detour, navbake, nav3,
  audio3), with billboard3, decal3, particle3, asset_live, orbit and warren. Not viewer3,
  which is the host's. They built for Android with no change to compile.
- **The gallery read its models from a directory** (`platform_assets_dir`), and an app's
  assets are entries of its package, not a directory: the model, level and skin scenes
  drew nothing ("no asset tree"). It reads them through the engine's queue now
  (`IoQueue::read_now` on `/assets/...`), which is a directory on the desktop and the
  package on Android.

What ran:

- The gallery at 960x540 (`wm size 540x960`) against `references/vulkan`: 53 of 53, every
  3D scene among them, largest channel difference 0.
- warren and orbit, `--demo`, at 2424x1080: 60 fps, no error. warren's debug package under
  the validation layer: 2,390 frames, 0 validation errors, 0 warnings.
- Every 3D suite in `kormake test androidemu-dev`.

### The net slices

Net slices 1, 2 and 4 (addresses, connections on the I/O queue, HTTP) on Android, as on
macOS: the posix halves met bionic and compiled unchanged. `getifaddrs` is bionic's since
API 24, under the toolchain's 33 (net slice 1's open question). TLS came after, the same
day: [below](#tls-the-sslengine-over-jni).

- **The root** names idna, net, net_peer, net_tls and http, so their tests run in
  `kormake test androidemu-dev`; idna's and net's already ran there, brought in by others.
- **The manifest's INTERNET permission.** The toolchain's `app_permissions` ties a module to
  what a package asks for (`net` to `android.permission.INTERNET`); the packager adds it when
  the game links the module. Packaging `window` with `net` added to its deps writes it
  (`aapt dump permissions`), and without, not.
- **http's fuzz test** called `strtok`, which bionic marks deprecated: an error under
  `-Werror`. `strtok_r` (`strtok_s` on Windows).
- **A Unix socket by path** is refused to adb's shell: SELinux gives the shell domain no
  `sock_file` create, even under `/data/local/tmp`, and Android has no `/tmp`. The test makes
  its socket under `TMPDIR` and, refused (EACCES) on Android, says so and checks the rest. An
  app makes them in its own cache directory (`docs/design/net.md`).

What ran: `net_tests` 1,135 checks, `http_tests` 1,155, `platform_tests` 4,204, idna's three
suites. Not run: a live lookup or connection from an app, and a device.

### A directory listed in the tick it changed

`mount_test`'s "io mounts, case" made `Rocks/Late.png` after a miss had listed `Rocks/`,
and the case-folding lookup did not find it: it lists a directory again only when the
directory's time changes, and the emulator's kernel (6.6) stamps times from the coarse
clock, one jiffy a step, so a file made in the tick of the listing leaves the time as it
was. Linux's own kernel (7.0 here) has fine-grained times since 6.13 and never showed it.
A listing made within 2 s of the directory's time is not trusted now: a miss lists it
again, as git treats its "racy" entries. Any file system with coarse times (FAT's 2 s) had
the same hole.

### A still window drew every frame

ticker (`--pacing decoupled`, asking for nothing) drew 604 frames in 10 s and never waited.
The frame loop says whether input came by copying the raw input before the pump
(`before = in->raw`) and comparing the bytes after (`memcmp`). `InputState` ends in four
bytes of padding, and Android's clang copies it member by member, so those bytes differed on
every pass: every pass was input, and drew. The snapshot is a `memcpy` now
(`input_snapshot`): 42 frames in the same run, the first ones and the heartbeat's. GCC copies
the struct whole, which is why Linux never showed it (44 waits in ten seconds, as before).
ticker joins the Android root, as the measure of the window's wait below.

### The window's wait

`HostWindow::wait` was slice 12's 4 ms sleep, and `wake` did nothing: an idle window woke
about 240 times a second, and a `platform_wake` (the I/O queue's completions, the net
thread, a watched socket) was heard at the next of those. It waits in the game thread's
looper now (`ALooper_pollOnce`), which the wake pipe and the input queue end, and `wake` is
`ALooper_wake`, from any thread. Neither takes anything off a queue: the pump does.

Writing it found that the looper had never had either fd. It was prepared with
`ALooper_prepare(0)`, which refuses an fd added by ident with no callback (that takes
`ALOOPER_PREPARE_ALLOW_NON_CALLBACKS`), and `ALooper_addFd`'s answer was not read: the
surface and input queue handed over by the OS's thread, and the touches, were found when a
poll's time ran out (50 ms at open, 250 with no surface), never when they came. A touch
waited out the rest of the wait it fell in. With the looper's fds in place, `poll_looper`
stops at a readable input queue (the pump drains it), and with no window to give the
events to (before open, or no surface) it finishes them unhandled, so they cannot end
every poll after.

ticker, 10 s at `--pacing decoupled`:

| | waits | ended by the window | by a wake | by the time |
|---|---|---|---|---|
| asking for nothing, the 4 ms sleep | 2,387 | 0 | 1 | 2,386 |
| asking for nothing, the looper | 42 | 0 | 1 | 41 |
| five taps, the looper | 43 | 5 | 1 | 37 |
| `--want-ticks`, the looper | 600 | 0 | 1 | 599 |

`--frame-every 100`: 99 frames drawn, 1.13 ms late on average and 2.06 at most (the looper
takes whole milliseconds, rounded up, as SDL's wait does). The CLI on `--cli-port`,
reached through `adb forward`: replies in 1.6 to 2.0 ms on a still window, 9 waits ended
by a wake. warren through Home and back three times: the surface released and taken each
time, 60 fps after.

### Not done

- **The CLI's listener needs INTERNET**: an app without it is refused a socket ("cannot
  listen on port 4100: operation not permitted"). Every game links the CLI through the frame
  loop; `app_permissions` gives INTERNET only to one that links `net`. The CLI run above
  packaged ticker with `net` in its deps for the run. Whether a debug or dev package should
  ask for it is open.
- **iOS's `HostWindow::wait`** is the same 4 ms sleep, and `wake` does nothing.
- **A device.** TLS since: [below](#tls-the-sslengine-over-jni).

## TLS: the SSLEngine over JNI

Dec 6, 2026: net slice 5's Android half (`docs/design/net.md`, TLS), in the emulator as
above. `modules/net_tls/src/android/sslengine.cc` is a third filter behind net's TLS seam,
beside OpenSSL's and SChannel's: `javax.net.ssl.SSLEngine` (Conscrypt, BoringSSL inside),
called from C++ through method IDs cached at the first context. Nothing of Java is built or
shipped; every class is the system's, found by name.

- **The Java VM.** An app has one before the game's main runs, and
  `JNI_GetCreatedJavaVMs` (libnativehelper, opened at the first context) finds it: 1 ms. A
  test under adb's shell has none, and the first context makes one with libnativehelper's
  `JniInvocationCreate` and `JniInvocationInit`, then `JNI_CreateJavaVM` (about 200 ms).
  It does that on a thread of its own that then parks, since the thread that makes a VM
  may not leave it. A thread that steps a session is attached as a daemon the first time
  and detached by a pthread key's destructor when it ends. Outside ship, the VM made here
  runs with CheckJNI, as a debuggable app's does.
- **The filter.** wrap and unwrap over four direct `ByteBuffer`s on the session's own
  memory: ciphertext in (a record and more), ciphertext out (a record), plaintext in (a
  record's), plaintext out (the holder's, a record's at a time). Nothing is wrapped while a
  record waits for net's `cout`, and nothing is unwrapped while a record's plaintext waits
  for the holder, so the stream's limits hold as with OpenSSL.
- **The checks are the engine's**, made in the handshake, so a refusal is an alert to the
  peer: the chain against a `TrustManagerFactory` over a `KeyStore` (null for the system's,
  which in an app is its network security config; the caller's PEM roots for `Only`;
  AndroidCAStore's 149 copied in beside them for `SystemAnd`), and the name by endpoint
  identification `HTTPS`. An address is given to the engine as `inet_ntop` writes it,
  since the verifier compares the certificate's IP entries as text (`::1`, not Java's
  `0:0:0:0:0:0:0:1`). The failure is named by the exception chain:
  `CertificateExpiredException` and `NotYetValid`, the hostname verifier's words,
  `CertPathValidatorException`, and BoringSSL's alert names for a peer that refused our
  certificate. Pins are checked once the handshake is up, against the chain
  `X509TrustManagerExtensions` verifies again. An identity is a `PKCS12` `KeyStore` under
  a `KeyManagerFactory`.
- **A listener reads the client's hello itself** before the engine begins, for two
  reasons:
  - **ALPN.** Conscrypt answers an offer with nothing in common by leaving ALPN out, where
    OpenSSL and SChannel refuse. The listener's first that the client offers is the one
    protocol the engine is given, and none in common is refused here with
    no_application_protocol.
  - **The server name.** Conscrypt hands the client's SNI bytes to `NewStringUTF`
    unchecked. Under CheckJNI that aborts the process ("input is not valid Modified
    UTF-8"): a debuggable app's listener could be killed by one hello. The fault tests'
    flips found it in the first CheckJNI run. A name that is not ASCII is refused
    (decode_error) before the engine sees it, as is a hello that does not parse or does
    not fit its first record. A real client's hello is a few hundred bytes to two
    thousand.

What cannot be made the same, said in `net.md` and the module's README:

- **No half-close.** The engine answers the peer's close_notify with its own and takes no
  more data (the unwrap says CLOSED and NEED_WRAP, the next wrap emits close_notify and
  consumes nothing). TLS 1.3 encrypts its alerts, so the filter cannot hold the peer's
  close back from it. A close ends both ways on Android: the reader gets the end in
  order, and a write after it fails `Err::Pipe` instead of going nowhere. `tls_test`'s
  half-close case checks exactly that on Android. In the fault tests, a cut that delays
  the client's writes past the listener's close now and then ends `Pipe` (3 of about
  6,300).
- **`NetTrust::None`** needs a trust manager that takes anything, which is a Java class
  of its own: refused `NotSupported` in dev and debug, with the advice to give the dev
  server's root as `Only`.
- **`NetIdentity::stored`** (a `KeyChain` alias) is asked through an activity, which net
  does not have: `NotSupported`.

What ran:

- `net_tls_tests` in the emulator, on the thread and inline: 8,508 checks, under CheckJNI
  too. That covers both ends by name and by each address, 1 MB each way through 16 KiB
  queues, every certificate that must fail by its name, SystemAnd, pins, mutual TLS,
  ALPN, splice both ways, 600 echo rounds, the blocking twin's 1,000, and every cut and
  flip of a handshake and three records each way (none wrong, none stalled past its
  deadline). The first context with the system's roots costs about 210 ms, the VM's
  making included; the test root alone 0.4 ms; a listener's identity 12 to 19 ms.
- `http_tests`: 1,185 checks, its https cases among them.
- `KV_NET_LIVE=1`: example.com:443 with the system's roots, TLS 1.3, `HTTP/1.1 200`.
- From an app: a scratch app (removed after) made the same request from a thread of its
  own in the activity's VM (debuggable, so CheckJNI on), then again with a pin none of
  example.com's four certificates has: 200, then `TlsPin`, and nothing in ART's log.
- sockit2m's tls scenarios in the emulator (8 streams, 64 KB chunks, 2 s): bulk echo 118
  MB/s each way, by splice 120, 545 handshakes/s with ECDSA P-256 and 521 with RSA 2048, a
  stream beside bursts of 64 handshakes at 107% of its speed alone. The net thread's
  longest pass, 258 ms, is the first context making the VM, which only a program under
  adb's shell does.
- Linux after: every suite (76 test targets), net_tls's 15,360 checks among them.

Not run: a device.

