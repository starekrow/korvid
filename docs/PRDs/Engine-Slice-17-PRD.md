# Engine Slice 17 — What the skins and three windows found

Nov 28, 2026 · @starekrow · reviewed Nov 28 (see Decided)

## Goal and exit criteria

Drafted from what building Blackwing's slice 6, milestones 4 to 6, found
(`docs/PRDs/More-Korvid-Changes-for-Blackwing.md` in Blackwing's checkout, "Found in building
slice 6"): KR59 to KR67. Each keeps Blackwing's ID. None blocks a milestone but KR63, which
the overlay on Wayland waits for. The rest are small faults with a workaround in Blackwing, or
none, found by running 999 real skins and three windows: what slice 16 built, meeting the
world.

A small slice. Most of it is a fix in one function, with a test that makes the case by hand.
Two of it are found before they are fixed: KR60 (where the last column goes) and KR66 (where
the click goes).

It is done when:

- The nine RLE sheets in Blackwing's corpus decode, a run past its row clipped there, and a
  run past the image's last row is still refused (KR59).
- A 344 x 87 image at 1:1 on a coloured box reads back exactly, every pixel, on the CPU
  renderer and on Vulkan (KR60).
- The three skins with bytes after their end record mount and read as Python's `zipfile` reads
  them; a zip whose junk looks like an end record is still refused (KR61).
- A transparent window given a null shape first, and again after a real one, keeps running and
  takes input, under Wayland and X11 (KR62).
- A transparent window with no frame is maximized under GNOME's Wayland session and told so at
  the work area's size; and told when a compositor will not (KR63).
- A program that gives a `/pixels` path and then draws it logs no warning (KR64).
- A program whose main window is hidden from its first tick shows no window but its own
  (KR65).
- Under GNOME, a click on a button in one of the program's windows and then one on a button in
  another are both the buttons' (KR66).
- Resizing one of three windows under GNOME with vsync on keeps the loop, and the other two
  windows, at the display's rate (KR67).

## What the code has

Checked Nov 28 on `main` (9cfccd0).

| ID | Where | What is there now |
|---|---|---|
| KR59 | image `bmp.cc` (185, 210) | A run, or an absolute run, with `x + count > W` gives up: "an RLE run past its row". `bmp_test.cc` checks that it does |
| KR60 | renderer-cpu-raster `sample` (`raster.cc`) | Nearest takes `floor(u * width)`; linear steps back half a texel and **wraps** the neighbour (`at()` is `wrap` unless `clamp`). Where the quad's edge lands is not yet looked at. Not known whether Vulkan shows it |
| KR61 | pack `zip_find_end` (`zip.cc`) | Scans back for a signature whose comment length lands exactly on the end of the file. Bytes after the comment never match, so the archive is "no end of central directory record" |
| KR62 | platform_hid `hid_window_shape` (`host_window_sdl3.cc`) | With no shape held, calls `SDL_SetWindowShape(w, nullptr)` whether or not SDL ever had one. That is the fault Blackwing found |
| KR63 | platform_hid `HostWindow` | `minimize`, `resize`, `display_bounds`; no `maximize`. `SDL_EVENT_WINDOW_MAXIMIZED` is taken only as "not minimized" |
| KR64 | asset_render `texture_load` (`texture.cc`, 230) | A `/pixels` path not yet given fails with `NotFound` and its warning. `asset_texture_set` calls it for a path it has not seen, so every first give warns, then succeeds |
| KR65 | platform_hid `WindowDesc`, frameloop `FrameLoopConfig` | No way to open a window hidden; `show(false)` comes after it is up. The loop already draws nothing in a hidden main window (`view.main_surface` checks `visible()`) |
| KR66 | platform_hid, Krome `view.cc` (1975) | Krome confines on a press and lets go on the window under the pointer at the release. SDL's trace shows no button for the lost click: it is lost below Krome. Not reproduced here yet |
| KR67 | renderer-vulkan `rb_surface_acquire` (`vk_swapchain.cc`), frameloop | Each surface's `vkAcquireNextImageKHR` waits up to the **frame's** deadline (`rc_timeout_ns`), which frameloop sets two ticks on (`kDeadlineTicks`, 33 ms at 60 Hz). One surface the compositor holds spends the whole deadline, every frame: the ~35 ms Blackwing measured. A timeout already means "drawn at a later frame" |

KR67's cause is found by reading: the wait is bounded, but by the frame's deadline, not the
surface's. Its fix is small.

## The fixes

### An RLE run past its row (KR59)

- A run, or an absolute run, past its row's end writes to the row's end and drops the rest.
  An absolute run's bytes, and its padding, are still read, so the next escape is where it
  was. The decode goes on at the next escape, on the same row: the run does not wrap.
- A run past the image's last row, and a delta out of the image, are still errors.
- `BmpImage::clipped_runs` counts them, for a test; the decode logs nothing (a skin is not
  news). Texture loads say the count once, at debug.
- **Tested** by a hand-made RLE8 and RLE4 file of each case (run, absolute run, odd absolute
  run in RLE4), checked against the pixels written, and Pillow where it agrees.

### An image's last column (KR60)

- **Found first.** A test draws a 344 x 87 image at 1:1, `pixel`, on a magenta box, nearest and
  linear, and reads back every pixel, on the CPU renderer and Vulkan. The candidates, in order:
  the quad's right and bottom edges computed in normalized coordinates and rounded short; the
  half-texel step of linear sampling wrapping the last column's neighbour to the first (which
  would be the image's own first column, not magenta, so this is likely only part of it); and
  coverage of the last pixel's centre.
- **Fixed where found.** An image quad at whole pixels covers whole pixels; a sample at the
  edge's centre reads the edge's texel. The renderer's clamp is used for images that do not
  repeat.
- **Kept**: render-gate's pictures, every game's demo hashes (W1). A change in them is looked
  at, not taken.

### A zip with bytes after its end record (KR61)

- `zip_find_end` takes the **last** end signature in the final 65,557 bytes (the record and the
  largest comment) whose central directory, where the record says, begins with a central
  directory header (`PK\1\2`), or whose Zip64 locator checks. The exact-landing match is tried
  first, so an archive that reads today reads the same.
- The bytes passed over are counted (`ZipTail::trailing`) and the mount says them once in the
  log, by the archive's name.
- A signature in the trailing bytes whose directory does not check is passed over, and if none
  checks the archive is refused as now. The check needs the directory's first four bytes, so
  `zip_find_end`'s callers (pack's reader, the mount) read them; the function takes a reader
  for it.
- **Tested** with the hostile script's corpus grown by three: 13,840 bytes of junk after a
  record (reads), junk holding a false end record whose offset lands on nothing (refused),
  and junk holding a second, real-looking record whose directory is wrong (the true one is
  found).

### A shape cleared that was never set (KR62)

- **The fault is SDL's null.** In SDL 3.4.2, `SDL_SetWindowShape(w, NULL)` hands NULL to
  `SDL_ConvertSurface`, which reads `surface->props` before any check: a null clear faults
  every time, after a real shape too, not only on a window that never had one.
- **Cleared without it** (Decided 3). SDL keeps the shape as the window's
  `SDL_PROP_WINDOW_SHAPE_POINTER`, and its backends read it there (Cocoa at each mouse move,
  the resize path to apply it again). `shape(nullptr)` clears that property, which frees
  SDL's copy, and resets what was set from it: X11's input shape (as SDL's own X11 clear does)
  beside the bounding shape the backend already resets, and Wayland's input region, as now.
  SDL is never handed NULL.
- Win32 is checked for the same (`SetWindowRgn(nullptr)` is safe there; a layered window's
  mask is the engine's).
- **Tested** in `platform_hid_tests` with a real transparent window: null first, a mask, null
  again, a resize, each followed by pumps and a synthetic click that lands. Under Wayland and
  X11, on the CPU renderer and Vulkan.

### A window maximized (KR63)

- `HostWindow::maximize(bool)` asks; `maximized()` is what the OS last said. A change is
  `WindowMaximized{on, w, h, id}` at the pump the compositor says it, after any
  `WindowResized`. `SDL_MaximizeWindow` and `SDL_RestoreWindow` on SDL (Wayland's
  `xdg_toplevel.set_maximized`, X11's `_NET_WM_STATE`); `ShowWindow(SW_MAXIMIZE)` on Win32.
- `SDL_EVENT_WINDOW_MAXIMIZED` and `RESTORED` set the state as well as clearing "minimized".
- **Declined** is told as well as granted: a window asked to maximize that is not maximized by
  the second configure after (Wayland), or a quarter second after (elsewhere), is one
  `WindowMaximized{false, ...}`. A tiling compositor that tiles it says what it gave in
  `WindowResized`, as now.
- A borderless, transparent window is the case tested: SDL's libdecor path is not taken
  without a frame, so whether GNOME honours `set_maximized` on a frameless toplevel is checked
  at the desktop first. Phones refuse (false).

### The first give warns (KR64)

- `asset_texture_set` makes the record itself for a path it has not seen, `Pending` with no
  failure, then gives it: one `AssetReady`, no `AssetFailed`, no warning.
- A screen that loads the path before it is given still gets `AssetFailed` and the warning, as
  now. So does a path given and then dropped.

### The main window opened hidden (KR65)

- `WindowDesc::hidden`: opened with `SDL_WINDOW_HIDDEN` (on Win32, not shown), `visible()`
  false with `HiddenByProgram`, shown only by `show(true)`.
- `FrameLoopConfig::hidden` and `--hidden` open the main window so. The loop already skips a
  hidden main window's frames; it still makes the renderer's surface, so showing it later
  draws at once.
- A hidden main window does not end the run by being hidden; its `CloseRequested`, if a
  program shows and closes it, ends it as now.

### A click lost in a second window (KR66)

- **Found first**, with a two-window test program (`examples/` or platform_hid's manual tests):
  a button in each, under GNOME's Wayland session, with `KV_TRACE_MOUSE=1` and
  `WAYLAND_DEBUG=1`. Whether the compositor sends `wl_pointer.button` for the first click on an
  unfocused window, and whether SDL drops it, says whose it is.
- The confinement is the first suspect: a press confines the pointer
  (`zwp_pointer_constraints`), and a confinement on one surface while another is clicked may
  eat the press. Tried: no confinement at all, and confining only after the pointer leaves
  the window.
- **If ours** (platform_hid, or what we ask of SDL), fixed here. **If SDL's**, worked around in the
  backend, with the fault written up for SDL. **If the
  compositor's**, written down with the protocol log and closed here, Blackwing keeping the
  second click (Decided 1).

### One window waiting for an image (KR67)

- **Each surface's acquire waits only for itself.** A window other than the main one acquires
  with a timeout of 0: no image now is `VK_NOT_READY`, and that surface is drawn at the next
  frame, as a timeout already is. The main window keeps the frame's deadline, so a lone
  window paces as now.
- A surface passed over asks for a frame soon (`kRetryNotTaken`), so it is drawn once an image
  is there, and its lag is counted (`RenderTimes`, per surface) for a test and the CLI.
- **The main window held** (the playlist is not the main window in Blackwing, but a game's
  could be): while other windows are open the main window's acquire waits at most one tick,
  not the frame's two, so it cannot hold the others past a tick (Decided 2). Alone, it waits
  to the deadline as now.
- D3D12 is looked at for the same (`d3d_swapchain.cc` names the zone too): a waitable object
  per swapchain, waited with 0 for a window other than the main one.
- **Tested** with a fake slow surface in the Vulkan tests where the loader allows, and at the
  desktop: three windows under GNOME, one resized by its corner with vsync on, the frame times
  logged.

## Out of scope

- **KR57**, still: damage on a present (slice 16's Decided 7).
- **Inflating a pack's entry on the workers**, slice 16's KR58 "not met". Its own change.
- **Native Wayland window backends.** Everything here goes through SDL and the small raw calls
  the backend already makes.
- **Other BMP leniency.** Only runs past a row; the other refusals stay until a skin needs one.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| KR62 | `shape(nullptr)` never hands SDL a null: the shape property cleared, X11's input and bounding shapes and Wayland's region reset | P1 |
| KR63 | `HostWindow::maximize`, `maximized()`, `WindowMaximized`, declined told; SDL and Win32 | P1 |
| KR67 | A window other than the main one acquires without waiting, the main one at most a tick beside others; a passed-over surface drawn next frame; Vulkan, D3D12 looked at | P1 |
| KR66 | The lost click found; fixed if ours or SDL's, closed if GNOME's | P1 |
| KR59 | An RLE run past its row clipped, counted; past the image still refused | P2 |
| KR60 | An image at whole pixels covers its last column and row, on the CPU renderer and Vulkan | P2 |
| KR61 | The end record found past trailing bytes, checked by its directory; the bytes logged | P2 |
| KR64 | The first `asset_texture_set` of a path makes it without a failure or a warning | P2 |
| KR65 | `WindowDesc::hidden`, `FrameLoopConfig::hidden`, `--hidden` | P2 |
| W1 | Every game's demo hashes and render-gate's pictures as they were, but where KR60 changes an edge, looked at | P0 |
| R14 | Module pages and quick references change with their headers; `tools/doccheck.sh` reports nothing new | P0 |

## Milestones

1. **The small three** (KR59, KR61, KR64): image, pack, asset_render, each its own commit, each
   with its hand-made files. Blackwing's corpus run after, from its checkout.
2. **Windows** (KR62, KR65, KR63): platform_hid and frameloop, under Wayland and X11. KR63's
   GNOME check first, since a frameless toplevel may be refused.
3. **The acquire** (KR67): renderer-vulkan, then D3D12 written. Unblocks smooth resizing in
   Blackwing.
4. **The edge** (KR60): found, then fixed; render-gate before and after.
5. **The click** (KR66): found, then fixed or written down. Last, since it may not be ours.

**Verification.** `kormake test` on linux-debug, linux-dev and linux-ship after every
milestone; image, pack, asset_render, platform and platform_hid under `--sanitize
address,undefined`. BMP's and the mount's fuzz loops a minute each (`KV_FUZZ_SECONDS=60`) after
milestone 1, since both change what is refused. Render-gate on Vulkan and the CPU renderer
after milestones 3 and 4. KR63, KR66 and KR67 want a person at a GNOME Wayland desktop; KR62 and
KR65 run in `platform_hid_tests` with real windows. Win32 halves written, not built.

## Decided

Nov 28, 2026, at review.

1. **KR66, if GNOME's, is let go.** The fault written down with the protocol log, KR66 closed
   here, and Blackwing keeps its second click. No fight with the compositor.
2. **The main window's wait is bounded too.** Beside other windows it waits at most one tick
   for its image, not the frame's two (KR67).
3. **KR62 clears through SDL's property**, not an all-opaque surface: the easy thing that was
   missed. SDL's null clear faults in its own conversion (above), and the property is what
   its backends read.
