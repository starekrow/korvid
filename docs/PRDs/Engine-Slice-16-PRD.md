# Engine Slice 16 — Pictures a program makes, zips read as directories, and windows beside windows

Nov 28, 2026 · @starekrow · reviewed Nov 28 (see Decided) · built on Linux (see Status)

## Goal and exit criteria

Drafted from what Blackwing's slice 6, the faces, asks of the engine
(`docs/PRDs/More-Korvid-Changes-for-Blackwing.md` in Blackwing's checkout): KR50 to KR58.
Each keeps Blackwing's ID. Two block its classic face, KR50 (an image given as pixels) and
KR51 (BMP). Three are wanted by named milestones: KR53 (a popup window), KR57 (what a present
changed) and KR58 (a zip read with the regular functions). The other four have workarounds in
Blackwing and are small. KR52, KR55 and KR56 are Krome's alone, kept in this slice (Decided 1).

Most of this is a skin: a `.wsz` is a zip of BMPs, drawn in small shaped windows, with menus
larger than the windows and a visualizer that changes 60 times a second. None of it is
specific to a music player. A game wants a minimap or a camera's picture drawn by Krome, a
mod's zip read like its directory, a menu that leaves its window, and a still window that
does not cost a full present each frame.

It is done when:

- A 76 x 16 image a program replaces 60 times a second draws in a Krome image node, costs one
  upload a frame of its bytes, and never shows an older frame. A name dropped while shown
  draws nothing, with one log line (KR50).
- Every BMP in Blackwing's skin corpus decodes to the reference pixels and draws by path as a
  `.png` does. The fuzz loop, a heavy test, runs a minute clean under the sanitizers (KR51).
- Every `.wsz` in the corpus, mounted, gives the same listing, stats and bytes through
  `io_list_dir`, `io_stat_file`, `io_read_file` and the queue's reads as the same skin
  unzipped. Each of the corpus's hostile zips is refused at the cap or check that names it
  (KR58).
- A display-sized window whose only change is a 76 x 16 rectangle presents that rectangle on
  Vulkan and on the CPU renderer under Wayland. The program's and the compositor's time at 4K
  are written beside the full-frame numbers (KR57).
- A menu 600 pixels high opens at the pointer from a 116-pixel window on Linux (Wayland and
  X11), Windows and macOS. It flips or slides at the screen's edge and closes on a click
  outside it (KR53).
- A 275 x 116 window asked for 2x is 550 x 232 on a 1x display and 1,100 x 464 on a 2x one,
  Linux included, nearest-sampled, with its mask and hits matching (KR54).
- A toggle shows four looks, a strip draws 28 frames at a 15-pixel pitch, and std's slider
  shows a pressed thumb, takes the knob's size from the knob, and works with no track (KR52,
  KR55, KR56).

## What the code has

Checked Nov 28 on `main` (19e8dc4).

| ID | Where | What is there now |
|---|---|---|
| KR50 | krome `image_for` (`view.cc`) | An image node's look names a path. Every path that is not `.svg` or `.kshape` goes to `asset_load_texture`. Nothing registers pixels under a name |
| KR50 | render `renderer.h` | `renderer_texture_upload` (whole, any size, slot kept) and `renderer_texture_update` (a rectangle) exist. Krome uses the second for its shape pages only |
| KR50 | krome `on_asset_reloaded` (`module.cc`) | Asks for a frame and nothing more. A reloaded texture of a new size is not laid out again; its UVs are the old size's until something else repaints |
| KR51 | `image` | PNG, JPEG (KR25) and PPM. No BMP, and no dispatcher: asset_render's `land()`, Krome's masks and bitmap fonts each call `png_decode` |
| KR51 | `png.h` | `PngImage::index` is given (KR33), the palette is not. JPEG has `max_pixels`; PNG's caps are literals (16,384 a side) |
| KR51 | `image/tests/jpeg_test.cc` | The fuzzer is a seeded mutation loop inside the unit test (7 files, 400 rounds each), run by every `kormake test`, as XML's and D-Bus's are. No libFuzzer anywhere; no PNG fuzzer |
| KR52 | krome `resolve_look` (`tree.cc`) | One pointer state (focused, pressed, hover), then `selected`, then `disabled`, each over the last. One slot per state; kim takes the five single words |
| KR53 | platform_hid `WindowDesc` | Title, size, place, `borderless`, `transparent`. No parent, owner or popup. `SDL_CreateWindow` for every window on Linux and macOS; Win32's `WS_POPUP` is its borderless style, with no owner |
| KR53 | `capture_mouse` | Captures or confines. Nothing dismisses on an outside click |
| KR54 | `HostWindow::pixel_scale` | The only scale. On Linux it is 1 at any Wayland scale (`SDL_WINDOW_HIGH_PIXEL_DENSITY` is set on Apple only) and the compositor scales the buffer. No program-asked scale; the CPU renderer's `cpu_scale` is the renderer's, not the window's |
| KR55 | krome `frames=` (`tree.cc`) | One count, 1 to 4,096; frames are equal divisions of the region, end to end |
| KR56 | krome `state_of` (`view.cc`) | Pressed is the captured node's alone; hover goes up to ancestors, never down; `selected` and `disabled` are inherited. A behaviour's parts never see its pressed |
| KR56 | `std.lua`, `std.kim` | `local knob = 14`, again as the style's `w=14` and the def's padding. The knob is not a part. A missing part is an error from `krome_set_part` |
| KR57 | the renderers | No damage anywhere. Vulkan's present has no `pNext` and the device asks for no `VK_KHR_incremental_present`; D3D12 calls `Present`, not `Present1`. The CPU renderer presents with `SDL_UpdateWindowSurface`, the whole surface |
| KR57 | `renderer-cpu` `frame.cc` | A 64 x 64 tile cache already skips a tile whose draws hash as last frame's, so the CPU renderer already draws only what changed. Off for windows other than the main one. The set of drawn tiles is counted, not handed to the present |
| KR57 | krome | No dirty nodes or rectangles: a repaint rebuilds a layer's whole `UiList` |
| KR58 | platform `IoQueue::mount` | Takes any zip, Zip64 included, through `pack`'s `zip.h`. Only `read_asset`, `locate`, `read_now` and `list_now` see in. `list_now` names a directory once per entry under it |
| KR58 | `io_read_file` and the rest (`files.cc`) | Take OS paths and never look at a mount. The queue's `read_file`, `stat_file` and `write_file` pass the path through |
| KR58 | `pack` `zip.cc` | No CP437 (a name not UTF-8 is flagged, kept as bytes), no time, a duplicate name keeps the last. The CRC is checked in dev builds only |
| KR58 | `io.cc` `deliver`, `read_entry_now` | **No cap.** An entry is allocated at the inflated size its central directory claims, before a byte is inflated. A hostile zip mounted today asks for any amount of memory |
| KR58 | `fs_watch.h` | `add_root` takes a directory; a file cannot be watched. Nothing watches a pack |
| KR58 | core `os_error.h` | `Err::Malformed` (`EILSEQ`) and `Err::NotSupported` (`ENOTSUP`). No names for `EROFS` or `EFBIG` |

Two findings change the slice's shape. Half of KR57 is built: the CPU renderer draws only
changed tiles already, and what is missing is telling the present. And the uncapped entry is a
hole in what slice 15 shipped, so it goes first, before anything else in this slice.

## An image given as pixels (KR50)

- **In asset_render, as a texture with a path.** `asset_texture_set(e, path, const
  AssetPixels&)` makes or replaces a texture that is `Ready` at once, at a path under
  `/pixels` (a place of the tree's that no mount can take). `AssetPixels` is RGBA8, or a
  palette and one index a pixel, as BMP and PNG give them. Krome's image nodes draw it by
  that path through `image_for` unchanged, so regions, `frames`, `fit` and the computed looks
  work as they do on a file. `asset_texture_drop(e, path)` takes it away.
- **Replacing at the same size** is `renderer_texture_update` of the whole rectangle into the
  same slot: one upload of its bytes, nothing reallocated. A new size is
  `renderer_texture_upload`, and Krome lays out again.
- **No older frame shown.** The update is recorded into the frame that reads it, so the frame
  after a `set` draws the new pixels. Vulkan's staging ring and D3D12's upload heap are checked
  for a write that a frame still in flight reads.
- **Krome hears a change.** `AssetReloaded` marks each screen showing the texture for repaint,
  and for layout when its size changed. That also fixes the reload of a file at a new size.
- **A dropped path** draws nothing and logs once, as a region outside its file does.
- **Hits.** A node's own-alpha hit (`in_own_alpha`) reads the pixels kept on the CPU. A
  texture made by `set` keeps its last pixels only when asked (`AssetPixels::keep`), since a
  visualizer's need no hit. A `mask=` naming a `/pixels` path reads them too, by palette index
  where there is one.

## BMP in `image` (KR51)

- **`bmp.h`**: `bmp_decode(data, size, const BmpOptions&, Allocator*, BmpImage&, error)`. It
  covers `BITMAPCOREHEADER` and the `BITMAPINFOHEADER` family (V4 and V5 read for their masks),
  1, 4, 8, 16, 24 and 32 bits, `BI_BITFIELDS`, both row orders, and RLE4 and RLE8 with their
  deltas and ends of line and of image. The palette and the indexes are given for 1, 4 and 8
  bits, as `BmpImage::palette` and `index`.
- **`PngImage` gives its palette too**, so a palette image looks the same from either decoder.
- **Bounded.** `BmpOptions::max_pixels` (64 Mi pixels by default, as JPEG's) is checked from
  the header before anything is allocated. So are a width or height of 0, a negative width, a
  palette larger than its depth allows, and pixel data that begins past the file. A run or a
  delta past its row or past the image is an error, not a write. PNG's literals become a named
  `max_pixels` of its own, with the same default.
- **One dispatcher.** `image_decode(data, size, opts, alloc, ImageOut&, error)` picks by magic
  bytes (`\x89PNG`, `\xFF\xD8`, `BM`), never by extension. asset_render's `land()`, Krome's
  masks and bitmap fonts call it, so JPEG reaches textures in the same commit (KR25's last
  step). The texture kind's `suffix` takes a list.
- **Fuzzed** as a heavy test (Decided 4): a mutation loop over embedded BMPs of each depth,
  header and RLE form, run only when `KV_FUZZ_SECONDS` is set, for a minute in this slice's
  checks. `kormake test` runs the hand-made bad files instead: each cap, a run past its row, a
  palette past its depth, a file cut in each part. PNG gets the same loop.
  KR51's hours are in the backlog.
- **The reference** is a table of each corpus file's decoded-pixel hash, made once by a script
  in the tree from a second decoder (Pillow). The corpus is Blackwing's and stays in Blackwing;
  the engine keeps the small files the tests and the fuzz loop start from.

## A zip read with the regular functions (KR58)

- **First, the cap that is missing.** `deliver` and `read_entry_now` check an entry's inflated
  size against the mount's caps before allocating. Inflate must produce exactly that many
  bytes, as it already must. The CRC is checked on every whole read, in every build.
- **Caps given at mount**: `IoMountCaps` (entries, one entry's inflated size, the inflated
  total, and the ratio of inflated to stored), with defaults (65,535 entries, 256 MiB, 1 GiB,
  1,032:1). The ratio's default is deflate's own limit, so it refuses only an entry that lies
  about its size: a solid-colour bitmap honestly compresses past 500:1. An entry past a cap is listed with its size and fails to read with `EFBIG`, logged
  once. An archive past the entries cap is refused at mount. `EROFS` and `EFBIG` get `Err::`
  names.
- **Where the regular functions see a mount.** `io_read_file`, `io_list_dir`,
  `io_list_files_stat`, `io_stat_file`, and the queue's `read_file` and `stat_file` take a path
  under `/assets` or `/user` as the tree's, and every other path as the OS's, as now. A mount
  put at `/user/skins/blue` is then read by the same calls that read a directory. This shadows a
  real OS directory named `/assets` or `/user` (Decided 3).
- **Listing** a zip names each directory once, including directories that exist only inside
  an entry's name. `list_now` is fixed the same way, so the CLI's merge stops seeing repeats.
  Sizes are inflated sizes.
- **Times** come from the extended-timestamp field (`0x5455`) where an entry has one, and from
  its DOS time otherwise, read in `zip_read_central` into a new `PackEntry::mtime_ns`.
  `IoStat::volume` is the archive file's.
- **Names as old zips write them.** Backslashes are already separators (slice 15). A name
  without bit 11 that is not UTF-8 is transcoded from CP437. Found whatever its case
  (`pack_find_folded`), listed as written. Two entries that fold to one name keep the last in
  the central directory, as the pack does now (Decided 6); the rest are counted and logged
  once.
- **Hostile names.** An absolute path, a drive letter or a `..` anywhere is not listed and
  cannot be read, and is logged by name. `pack_normalize` refuses them already; the mount now
  logs what it skipped rather than only counting it. Encrypted entries and methods other than
  stored and deflate are listed and fail with `ENOTSUP`, as now.
- **Read-only.** Under a mount, `io_write_file`, `write_file`, `io_make_dirs`, `io_remove`,
  `io_remove_tree` and `io_rename` fail with `EROFS`.
- **Ranged reads.** The queue's `read_file` honours `offset` and `length`: a stored entry is a
  ranged read of the archive in place; a deflated one is inflated whole on a worker (never on
  the thread that pumps) and then cut to the range.
- **Change.** A mount made with `IoMountWatch` watches the archive's directory and filters to
  its file, since `FsWatcher` takes only directories. A replaced file is one `Rescan` of the
  mount point: the mount reads the new central directory, or goes with a log line if the file
  is no longer a usable zip. Reads already made complete as they were. A directory mount takes
  the same flag.
- **Fuzzed** as a heavy test: `zip_read_central` and a mount's reads, from the archive's
  bytes, as a mutation loop in `pack_tests` and `platform_tests` run only when
  `KV_FUZZ_SECONDS` is set. The hostile corpus, which `kormake test` does run, (two bombs, `../x`,
  `/etc/x`, `C:\x`, 65,536 entries, a bad CRC, an encrypted entry, a truncated central
  directory) is generated by a script in the tree, so the tests do not depend on Blackwing's.

## What a present changed (KR57)

- **The damage is the renderer's to find, not Krome's.** Krome has no dirty rectangles and
  rebuilds a layer's list on any repaint. The CPU renderer's tile cache already knows which
  tiles it drew. The GPU renderers get the same by comparing each surface's UI lists with last
  frame's, item by item, by bounds, texture and hash. A Krome repaint that changes one node
  then damages that node's bounds and nothing else, with no change to Krome.
- **`RenderTimes::damage`** reports what was presented, so a test and the CLI can see it.
- **Presents.** Vulkan asks for `VK_KHR_incremental_present` where the device has it and hands
  `VkPresentRegionsKHR`. D3D12 uses `Present1` with dirty rectangles where the swap effect
  allows them, which is checked when built. The CPU renderer's `HostWindow::present_software`
  takes the rectangles and calls `SDL_UpdateWindowSurfaceRects` on SDL. Whether SDL passes them
  to Wayland as `wl_surface.damage_buffer`, and to X11 as a part-image, is checked first. If it
  does not, the Linux backend posts damage on SDL's surface itself, as it already sets the
  input region there. Win32's software path uses `UpdateLayeredWindowIndirect`'s `prcDirty`
  and `SetDIBitsToDevice` of the rectangles.
- **The tile cache on every surface.** It is off for windows other than the main one today,
  and Blackwing's classic face is three. It is turned on for each, with its own previous
  frame.
- **A present with nothing changed** is not made: a frame whose damage is empty presents
  nothing on every renderer (FIFO is not starved, since the swapchain image is not acquired).

## A popup window (KR53)

- **`WindowDesc::parent`** and **`WindowDesc::popup`**: an anchor rectangle in the parent's
  coordinates, with a preferred side, and the edges it may flip or slide past. Its window is
  closed with the parent.
- **On SDL** it is `SDL_CreatePopupWindow` with `SDL_WINDOW_POPUP_MENU`. On Wayland that is an
  `xdg_popup` with an `xdg_positioner`, on X11 an override-redirect window, and on macOS a
  child window. Which of flip and slide SDL's positioner asks for is checked. Where the
  compositor does not keep the popup on screen, the engine clamps it to the parent's display.
- **On Win32** it is `WS_POPUP` with the parent as its owner, placed by the engine's own clamp
  to the monitor's work area.
- **Dismissal.** A popup holds the pointer's grab while it is up. A click outside it, the
  compositor taking it away (Wayland's `popup_done`), or its parent's focus going closes it,
  and the program hears `WindowClosed` with the popup's id. A popup can open a popup, for
  submenus, and closing one closes those it opened.
- **In Krome**, `krome_popup(e, window, anchor, screen)` opens a popup window holding an
  overlay of that screen. Its `UiList`s draw there as any other window's do. A popup takes a
  slot of the eight (`KV_WINDOWS`, `KV_RENDER_SURFACES`); the cap is not raised here.
- **Android and iOS** refuse a popup (`ENOTSUP`); Krome's overlay inside the window is the
  answer there.

## A window's own scale (KR54)

- **`WindowDesc::scale`** and `HostWindow::set_scale(n)`: a whole multiple, 1 to 8, of the
  window unit. A window of 275 x 116 at 2 is 550 x 232 window units. `pixel_scale()` is the
  display's times `n`, so Krome lays out, hits and converts input at it without a change of
  its own. Masks are already scaled to the window, and grips and bounds are reapplied on a
  change. A change while the window is up is a resize.
- **Nearest sampling.** At a program's scale, Krome's image nodes sample nearest unless their
  look says otherwise (`smooth`). A display's own fractional part (1.5 on Windows) samples as
  the look says.
- **Full resolution on Linux** (Decided 5). SDL is asked for `SDL_WINDOW_HIGH_PIXEL_DENSITY`
  on Linux as on Apple, so `pixel_scale()` is the display's there too, and a 2x window on a 2x
  Wayland display is 1,100 x 464 buffer pixels. A fractional display scale (1.5) gives a
  buffer at the display's pixels as well. The CPU renderer's automatic `cpu_scale` keeps its
  cost down at 2 and above, as on Apple.

## Krome's three (KR52, KR55, KR56)

- **KR52.** A look block may name two states: `selected pressed { ... }`, and
  `selected hover`. It is chosen over each state alone, so the order is base, then the pointer
  state, then `selected`, then the pair, then `disabled`. kim's parser takes the pair. Only
  pairs with `selected` are taken, since the pointer states are one at a time.
- **KR55.** `frames=28,15`: a count and a pitch in the image's pixels, along the strip's axis.
  The frame's size is still the region's. A pitch smaller than the frame's size is an error,
  as is a strip that runs past its file.
- **KR56.** A part's look that names `pressed` sees its behaviour's node's state, whether or
  not the pointer is on the part itself (a dragged thumb is under the pointer). The behaviour
  is the nearest ancestor with one.
  Std's slider makes its knob a part, takes its size from `w:part_rect("knob")` (KR36b's call)
  with 14 as the fallback before the first layout, and calls neither `part` nor `part_rect` on
  a part that is not there. `krome_set_part` still reports a part that is missing, since that
  is a typo everywhere else.

## Out of scope

- **A zip inside a zip** (`mount_pack_at` serves a stored one), and a zipped album read in
  place.
- **Writing into a mount.** Read-only is all that is asked.
- **More than eight windows.** Three windows and a popup with a submenu are five.
- **Krome's own dirty rectangles.** The renderer finds damage by comparing lists; Krome is not
  changed for KR57.
- **Native Wayland and X11 window backends.** Everything here goes through SDL3 and the small
  raw calls the backend already makes on SDL's surface.
- **GIF, TGA, ICO and `.cur`**: a skin's cursors are drawn by Blackwing, not asked of the
  engine.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| Z1 | An entry's inflated size checked before it is allocated; the CRC on every whole read | P0 |
| KR51 | `bmp_decode`; PNG's palette; `image_decode` by magic in every caller; bounded; a fuzz loop as a heavy test; the suite's loops moved out | P0 |
| KR50 | `asset_texture_set` and `drop` under `/pixels`; one upload a frame at one size; Krome repaints and lays out on a change | P0 |
| KR58 | The regular functions see mounts under `/assets` and `/user`; caps; names, times, listing; read-only; ranged; watched; fuzzed | P1 |
| KR57 | The renderer finds damage; presents take it on Vulkan, D3D12, and the CPU renderer on SDL and Win32; the tile cache on every surface. Left out of the slice (Decided 7) | P1 |
| KR53 | `WindowDesc::parent` and `popup` on SDL and Win32; dismissal; `krome_popup` | P1 |
| KR52 | A look for `selected` with a pointer state | P2 |
| KR55 | `frames=count,pitch` | P2 |
| KR56 | A part sees its behaviour's pointer state; std's slider by its parts | P2 |
| KR54 | A window's own whole scale; nearest sampling at it; full-resolution buffers on Linux | P2 |
| W1 | Every game's demo hashes and render-gate's pictures as they were | P0 |
| R14 | Module pages and quick references change with their headers; `tools/doccheck.sh` reports nothing new | P0 |

## Milestones

1. **The cap** (Z1). Alone, on `main`'s slice 15 code, with the hostile corpus's two bombs as
   its tests. Mergeable by itself.
2. **BMP** (KR51). `bmp.h`, PNG's palette, `image_decode` and its callers, the fuzz loops, the
   reference table. Blackwing's milestone 3 can take the decoder from here.
3. **Pixels** (KR50). asset_render first, then Krome's repaint and layout on a change, then
   hits. A test that replaces an image 600 times and counts uploads, and a render-gate picture
   of a replaced image.
4. **The zip** (KR58). pack's names and times first, then the caps, then the regular functions
   in platform, then the watch, then the fuzz loop. With 2 and 3, Blackwing's milestone 3 is
   unblocked and its `ui_wsz` reader interface can go.
5. **Damage** (KR57). Left out of the slice (Decided 7).
6. **Popups** (KR53). SDL on Wayland and X11, then macOS and Win32, then `krome_popup`.
7. **Krome's three** (KR52, KR55, KR56). Can run beside any milestone after 3.
8. **Scale** (KR54).

**Verification.** `kormake test` on linux-debug, linux-dev and linux-ship after every
milestone; image, pack, platform, asset_render and krome under `--sanitize address,undefined`,
and platform's mount, read, replace and unmount under `--sanitize thread`. Each fuzz loop,
a heavy test, run for 60 seconds (`KV_FUZZ_SECONDS=60`) under the address and undefined
sanitizers. Render-gate on
Vulkan and the CPU renderer after milestones 3, 5 and 8. Blackwing's skin corpus run through
milestones 2 and 4 from Blackwing's checkout. The Win32 and macOS halves are written there and
checked where a machine is to hand; KR53's and KR57's Linux halves are checked under both a
Wayland compositor and X11.

## Decided

Nov 28, 2026, at review.

1. **One slice.** KR52, KR55 and KR56 stay here as milestone 7, not a Krome slice of their own.
2. **A path.** Pixels a program gives are a texture at a path under `/pixels`, so image nodes,
   masks and the CLI take them unchanged.
3. **The tree's prefixes in the regular functions.** `/assets/...` and `/user/...` are the
   tree's in `io_read_file` and the rest, and a real OS directory with either name is not
   reached through them. If that ever matters, a program can mount the directory it was run
   from at a place of its own (`/gamedir`), which may be wanted anyway.
4. **Fuzzing is a heavy test, for a minute.** No mutation loop runs in `kormake test`: each
   runs only when `KV_FUZZ_SECONDS` is set, and this slice's checks run each for 60 seconds.
   The loops already in the suite (JPEG's, XML's, D-Bus's) move out with milestone 2; their
   hand-made bad inputs stay. Longer runs, and a clang libFuzzer target, are kept in
   [the backlog of heavy tests](../design/heavy-tests.md) with the rest that is too slow for
   `kormake test`.
5. **Full-resolution buffers by default.** The engine knows the desktop's scale and draws at
   the display's pixels, so text stays crisp: on Linux, SDL is asked for high pixel density
   as on Apple. A program's whole scale (KR54) multiplies on top of it. This is milestone 8.
   A software window off Apple stays at window size (decided Nov 28, after milestone 8): the
   CPU renderer draws at half resolution at 2x anyway, and SDL's software present on Wayland
   copied four times the pixels for nothing seen.
6. **The last of two duplicate names wins**, as the pack does today, in a plain zip as in a
   `.kpak`. KR58 asked for the first; the rule is written in `zip.h` and the platform README.
7. **KR57 is left out of this slice** (decided Nov 28, when milestone 5 began). Under Wayland,
   SDL has no software framebuffer of its own: a `WAYLAND_DEBUG` log of a CPU-rendered
   kromedemo shows `SDL_UpdateWindowSurface` uploading the frame to a texture and presenting
   it through Mesa's EGL, the window's surface damaged whole on every present. Damage there
   would need the engine's own `wl_shm` present beside SDL's surface, and a partial present
   would be usable on too few paths to be worth that now. Wayland can be less thrifty than the
   other platforms for a while. Nothing of milestone 5 is built, the Vulkan half and the tile
   cache on every surface included; Blackwing keeps its workaround (the overlay refused while
   the visualizer runs, and on the CPU renderer).

## Status

Reviewed Nov 28; built Nov 28 on the branch `slice-16` (from `main`, 19e8dc4): milestones 1 to 4
and 6 to 8, KR57's milestone 5 left out (Decided 7). The Win32 halves are written, not built;
macOS's go through SDL and are not run.

Two changes at review, after Decided: fuzzing is a heavy test and never part of
`kormake test` (Decided 4 says how); and the ratio cap's default is 1,032 to 1, deflate's own
limit, not 1,000, since a solid-colour bitmap honestly compresses past 500 to 1 and a cap of
1,000 would sit just under what a real skin could hold.

**Milestone 1, the cap (Z1): built Nov 28, 2026.** As above, and:

- **`IoMountCaps`** (`korvid/platform/io.h`): `entry_bytes` (256 MiB) and `ratio` (1,032). Every
  archive mount is held to the defaults; the mount's own caps, the entries count and the
  inflated total are milestone 4's. `io_entry_over_caps` checks an entry in `read_asset` and
  in the blocking reads (`read_now`, `io_read_bundled`) before either allocates, logs it once
  by name, and marks it `PackEntryOverCap`. A capped entry is still listed and located with
  its claimed size.
- **A stored entry whose two sizes differ** fails `EILSEQ` in `read_asset` too, as it already
  did in the blocking reads: before, the queue read its stored bytes and gave them as the file.
- **The CRC on every whole read, in every build.** Before, only debug and dev checked it.
- **Found on the way:** a `.kpak/index` entry was allocated at its claimed size before its
  size was checked against the file. It is now checked first, and its two sizes must agree.
- **`Err::ReadOnly`** (`EROFS`) and **`Err::TooBig`** (`EFBIG`) in core's `os_error.h`.
- **Checked:** `platform_tests` (`io mount caps, a zip's lies`: an archive built byte by byte
  with an honest entry, a 64 MiB claim from a few bytes, a 300 MiB claim from 1 MiB, a stored
  entry of 4 bytes claiming 8 MiB, and a bad CRC, each refused as named, on both backends and
  through `read_now`; `io mounts`' flipped byte now fails in ship too). Every suite on
  linux-debug, linux-dev, linux-ship, and linux-debug under `--sanitize address,undefined`;
  `tools/doccheck.sh` reports nothing new.

**Milestone 2, BMP (KR51): built Nov 28, 2026.** As above, and:

- **`bmp_decode`** (`korvid/image/bmp.h`): the core, info, V2 to V5 and OS/2 2.x headers; 1 to
  32 bits; bit fields with and without alpha; both row orders; RLE8 and RLE4. A 16-bit
  channel is scaled as Pillow scales it, rounded down (`v * 255 / 31`), so Blackwing's
  reference decoder and the engine agree. A 32-bit `BI_RGB` file's fourth byte is ignored, as
  Windows does. A pixel an RLE delta skips is index 0.
- **`image_decode`** (`korvid/image/image.h`) picks PNG, JPEG or BMP by the first bytes.
  asset_render's textures, Krome's masks and bitmap fonts call it, so JPEG reaches textures
  here too. The texture kind's `suffix` is a list of words (`.png .jpg .jpeg .bmp`), read by
  the CLI's `scope load`. kvimagetool and kvscript still read PNG and PPM alone.
- **PNG** gives its palette (`PngImage::palette`, RGBA with tRNS's alpha) and takes
  `max_pixels` (`KV_PNG_MAX_PIXELS`, 64 Mi pixels), which replaces its 16,384-a-side limit.
- **Fuzzing is a heavy test.** core's `TestFuzz` (`test.h`) is a loop's switch, clock and
  numbers: off unless `KV_FUZZ_SECONDS` is set, seeded from the clock or `KV_FUZZ_SEED`, the
  seed logged. JPEG's, XML's and D-Bus's loops moved behind it (`DBUS_FUZZ_ROUNDS` is gone),
  and BMP and PNG have one each. `kormake test` runs none of them.
- **The reference**: `tests/make_bmp_data.py` writes 17 files from known pixels and checks 14
  against Pillow 12.1. Pillow is wrong in three places, which the script names and which
  are checked against their written pixels only: after an RLE delta it loses the rest of the
  image, it refuses an RLE image that ends early, and in RLE4 it drops the last pixel of an
  odd absolute run.
- **Found on the way:** the first minute of BMP fuzzing stopped on a fault in the test's own
  mutation (a header byte picked past a file already cut short), not the decoder's.
- **Checked:** `image_tests` (each file's pixels, indexes and palette; `image_decode` on each
  format and on neither; the cap through each decoder; 31 hand-made refusals, from a header
  past the end to an RLE delta out of the image; the last row's missing padding read), and
  `asset_render_tests` (a 3 x 2 BMP loaded as a texture). Every suite on linux-debug, linux-dev,
  linux-ship, and linux-debug under `--sanitize address,undefined`. Each fuzz loop a minute
  under the address and undefined sanitizers: JPEG 0.9 million mutated files, BMP 6.1 million,
  PNG 42.5 million, XML and D-Bus, all clean. `tools/doccheck.sh` reports nothing new.
  Blackwing's skin corpus is not run yet: it is the backlog's, from Blackwing's checkout.

**Milestone 3, pixels (KR50): built Nov 28, 2026.** As above, and:

- **`asset_texture_set(e, path, AssetPixels)`** and **`asset_texture_drop`**
  (`korvid/asset_render/texture.h`). A path under `/pixels/` is never read: loaded before it
  is given, it is Failed (`NotFound`) and drawn as nothing, so a screen that names it does
  not keep the loop waiting. The first give makes it Ready (`AssetReady`) and holds it for the
  run; each later one sends `AssetReloaded`, without the reload's log line (sixty a second is
  not news). A palette image is spread through its palette on the CPU before the upload; its
  indexes are kept with `keep`.
- **One update, nothing reallocated.** At the same size a give is `renderer_texture_update`
  of the whole image into the live one; on Vulkan that stages into the frame's ring and
  records the copy into the next frame's command buffer, so a frame in flight never sees a
  half-written image. The CPU renderer's tile cache already mixes each texture's version into
  its hashes, so a replaced image is never skipped as unchanged.
- **`renderer_texture_stats`** (`korvid/render/renderer.h`, new): whole uploads, updates in
  place, and the bytes of both, for tests and the CLI.
- **Krome hears a change.** `AssetReady`, `AssetReloaded` and `AssetFailed` for a texture a
  node shows repaint every screen, and lay them out again when the size changed
  (`krome_texture_changed`). That also fixes the hot reload of a file at a new size, which
  before kept its old size until something else laid the screen out. A mask or an
  own-alpha hit on a `/pixels` path is taken from the kept pixels, and again after each change.
- **Not done:** a render-gate picture of a replaced image. The tests count the updates and
  check the layout, the mask and the repaint; the picture is the eye's check, for kromedemo
  when Blackwing's visualizer is there to show.
- **Checked:** `asset_render_tests` (675: loaded before given; 600 gives at 76 x 16, 600 updates
  and no upload, 600 `AssetReloaded`; a 4 x 2 palette image kept, its index past the palette
  black; refusals; not reloaded with files; dropped, dropped again, given again), and
  `krome_tests` (834: an image node measured at 10 x 4, repainted without a layout at the
  same size, laid out at 20 x 6, its alpha mask taken again, dropped). Every suite on
  linux-debug, linux-dev, linux-ship, and linux-debug under `--sanitize address,undefined`;
  render-gate on Vulkan and the CPU renderer; `tools/doccheck.sh` reports nothing.

**Milestone 4, the zip (KR58), first part: built Nov 28, 2026.** The process's tree, decided
Nov 28 after the milestone stopped on it: the regular functions are free functions any
thread calls, and the mounts were one queue's, main-thread only and unlocked. One queue's
mounts are now the process's tree, under a lock. As above, and:

- **`io_tree_attach(queue)`** (`korvid/platform/io.h`): the platform module attaches its
  queue; a test or a tool attaches its own, and `IoQueue::free` detaches it. With none
  attached, every path is the OS's, so a tool without an engine is as it was.
- **The regular functions read the tree** for an absolute path under `/assets` or `/user`:
  `io_read_file`, `io_stat_file`, `io_list_dir`, `io_list_files_stat`, `io_list_files`,
  `io_read_each`, `io_is_file`, `io_is_dir`, `io_copy_file`'s source, and the queue's
  `read_file` and `stat_file` (a tree stat goes to the sync path or the workers, never to the
  ring). A listing is every mount's part of the directory, the newest first, each name once
  whatever its case, sorted; the callbacks run outside the lock.
- **Read-only:** `io_write_file`, `IoFileWriter::open`, `io_make_dirs`, `io_remove`,
  `io_remove_tree`, `io_rename`, `io_copy_file`'s target and the queue's `write_file` fail
  `EROFS` under the tree.
- **The lock.** Mount, unmount and every lookup, the queue's own included, hold it while the
  queue is attached: a case-insensitive lookup fills a directory mount's name cache, so a
  lookup also changes the table. A regular function opens an archive again by its path for
  each read, so nothing it uses is closed under it.
- **Found on the way:** `unmount` closed a pack's file at once, while a queued read could
  still borrow it, and that read would then fail or, with the number reused, read another
  file. An unmounted pack's file is now kept (`IoQueue::retired_fds`) until no queued or
  in-flight read borrows it.
- **Ranges.** A range of a directory mount's file is the OS's ranged read. A range of a stored
  entry is a range of the archive in place, without the CRC, which is the whole entry's. A
  deflated entry is inflated whole, checked, then cut.
- **The caps at mount:** `IoMountCaps::entries` (65,535) and `total_bytes` (1 GiB claimed in
  all), refused at mount with `EFBIG`; `mount(src, at, flags, caps)`.
- **Names and times** (pack): a name without the UTF-8 flag that is not UTF-8 is read as CP437;
  `PackEntry::mtime_ns` is the extended timestamp's, else the DOS time read as local time; the
  first eight unsafe names are kept on the table and logged by the mount.
- **Not yet, the second part:** the watch (`IoMountWatch`); a fuzz loop over a mount's bytes;
  `list_now` naming a pack's directory once per entry under it (the CLI's merge hides it).
- **Not met:** KR58 asks that a deflated entry be inflated on the queue's workers, never on the
  thread that pumps. It is inflated where `read_asset`'s always was: the sync backend's
  `deliver`, on the pumping thread. Moving every pack read's inflate to the workers is its own
  change.
- **Checked:** `platform_tests` (2,312). `io tree`: a skin as a directory and as a zip, the
  zip with no directory entries, given the same listing, the same walk, the same stats and
  bytes; a name found whatever its case; a CP437 name; an extended timestamp; three names that
  climb out, unlisted and unread; an encrypted entry listed and refused; every write refused;
  the queue's ranges of a stored entry, a deflated one and a directory's file, and its stats; a
  pack unmounted under a queued read, which completes; a thread reading 17,190 times while
  this one mounted and unmounted 300 times, none wrong. `io tree, hostile archives`: past the
  entries cap, a bomb by its total, a truncated central directory, a bad CRC. Every suite on
  linux-debug, linux-dev, linux-ship, and linux-debug under `--sanitize address,undefined`;
  platform under `--sanitize thread`; `tools/doccheck.sh` reports nothing.

**Milestone 4, the zip (KR58), second part: built Nov 28, 2026.** With it the milestone is
done, but for the inflate on the workers (above, not met). As above, and:

- **`IoMountWatch`**: a pack's file is looked at by the pump every quarter second (its time
  and size), not through an `FsWatcher` on its directory, which is a recursive watch and might
  be a user's whole downloads directory. Replaced, the mount reads the new central directory
  and takes it under the tree's lock, the old file kept for reads that borrow it; gone, or no
  longer a usable zip, it is unmounted with a log line. Either is one `IoMountChange`
  (`IoQueue::mount_changes()`, until the next pump). A directory mount ignores the flag: an
  `FsWatcher` on the directory is the way to watch one, as `krome_dir` does.
- **`list_now`** names a directory that only entries' names have once, not once an entry under it.
- **The fuzz loop**, a heavy test: an archive's bytes mutated, mounted or refused with a reason,
  every file it lists read or refused.
- **Checked:** `platform_tests` (2,325: `io tree, a watched archive`: replaced under a queued
  read, which completes from the old file, then read new; made unusable, unmounted; `list_now`
  naming `sub/` once). Every suite on linux-debug, and linux-debug under `--sanitize
  address,undefined`; platform under `--sanitize thread`; the mount fuzz loop for a minute
  under the address and undefined sanitizers: 19,035 archives, 5,912 mounted and read, 13,123
  refused, all clean. `tools/doccheck.sh` reports nothing. Blackwing's corpus through the
  mount is the backlog's, from Blackwing's checkout.

**Milestone 6, popups (KR53): built Nov 28, 2026**, on Linux. As above, and:

- **`WindowDesc::parent`** makes a popup: placed at `(x, y)` of the parent in its window units
  (Krome's logical pixels), `SDL_CreatePopupWindow` with `SDL_WINDOW_POPUP_MENU` on SDL, a
  `WS_POPUP` owned by its parent on Win32. `HostWindow::parent()` and `popup()`;
  `HostWindow::position` gives a popup's place on the desktop (SDL gives it relative to the
  parent).
- **Kept on screen.** Wayland's compositor does it, through SDL's `xdg_positioner`. On X11 SDL
  left a 600-high menu cut by the display's bottom, so where a program places windows the
  module keeps the popup on its parent's display itself: flipped above its point where the
  bottom would be cut, slid in from a side. Win32 does the same against the monitor's work area.
- **Dismissal** is the popup's `CloseRequested`, once: when the compositor takes it away (SDL
  hides it on Wayland's `popup_done`), when a button goes down in another of the program's
  windows, or when the focus has left it and its own popups for three pumps in a row (a move
  into a submenu can come as a loss in one pump and a gain in the next). A popup closes with
  its parent, at any depth.
- **No `krome_popup`.** Krome opens no windows: the frame loop does. A menu is
  `frameloop_open_window` with `parent`, then `krome_open` of its screen in that window, and
  `krome_close` with `frameloop_close_window` at its `CloseRequested`; Krome's README says so.
- **Not checked:** a click outside the popup closing it, and submenus' focus, which want a
  person at the desktop (on Wayland, X11, Windows and macOS). The Win32 half is written, not
  built.
- **Checked:** `platform_hid_tests` (269: `popup windows`, with real windows: a popup and a
  submenu opened, at their parents' points on X11 exactly (5,286 = 5,266 + 20); a 600-high
  menu from near the display's bottom moved up to stay on it; a popup of a window not open
  refused; both closed with their parent), run under Wayland and under X11
  (`SDL_VIDEO_DRIVER=x11`). Every suite on linux-debug, linux-dev, linux-ship, and linux-debug
  under `--sanitize address,undefined`, where `popup windows` is skipped: the desktop's own
  libraries (libdecor's fontconfig) leak at exit. `tools/doccheck.sh` reports nothing.

**Milestone 7, Krome's three (KR52, KR55, KR56): built Nov 28, 2026.** As above, and:

- **KR52.** `KromeState::SelectedHover` and `SelectedPressed` (`selected-hover`,
  `selected-pressed`, or two words in `.kim`: `selected pressed { ... }`), laid over
  `selected`'s look when the node is selected and the pointer's state is the pair's, before
  `disabled`'s. kim, kimb and the build's lists of states take them.
- **KR55.** `frames=28,15` (kimb types `frames` as `Box4`, so one number or two): the region is
  one frame and each next is a pitch on. Without a region a frame is one pitch. A pitch under
  the frame's size, or a last frame past the file's end, is the region-outside case: drawn
  as nothing, said once.
- **KR56.** A part shows its behaviour's `pressed` while the behaviour is pressed, the pointer
  on the part or not (the draft said "unless the pointer is on the part itself", which a
  dragged thumb would have broken), and `hover` as it was. Std's slider: the knob is a part
  (`part=knob`), the row it runs in another (`part=run`); the value runs over the run less
  the knob's laid-out width (14 until laid out); the lead is set in pixels, so the knob's
  width is no longer the row's hard-coded padding; `fill` and `lead` are set only where they
  are there.
- **Checked:** `krome_tests` (854: `four looks, a pitch, parts' states`: a selected toggle's
  pressed, hovered and plain looks, and an unselected one's; 28 frames at 15 measured 68 x 13,
  frames 3 and 27 cut where they are, a strip past its file and a pitch under its frame
  refused; std's behaviour on a knob 30 wide, painted pressed while held and as it was after,
  the least at the knob's half-width and the most at the end with the lead the run less 30, no
  error for the track and fill it lacks), `kim_tests` (62). Every suite on linux-debug,
  linux-dev, linux-ship, and linux-debug under `--sanitize address,undefined`; render-gate on
  Vulkan and the CPU renderer; `tools/doccheck.sh` reports nothing. kromedemo's own slider
  pictures were not compared before and after.

**Milestone 8, a window's own scale (KR54) and full resolution (Decided 5): built Nov 28, 2026.**
As above, and:

- **`WindowDesc::scale`**, `HostWindow::scale()` and `set_scale(n)`, 1 to 8. `pixel_scale()` is
  `backend_scale()` (the display's: SDL's pixels per its window unit, Win32's DPI over 96)
  times the program's. Every conversion inside the backends between framebuffer pixels and
  the OS's units (the mouse, the mask, grips, bounds, the text area, positions, sizes) takes
  `backend_scale()`, so only what lays out in logical pixels (Krome, the examples, the CPU
  renderer's automatic scale) sees the program's. A popup's point is in its parent's units,
  the parent's scale included. Android and iOS take 1.
- **Krome** draws images and bitmap glyphs nearest in a window at a program's scale above 1.
  A look's `smooth`, to keep one linear there, is not added: nothing asks for it yet.
- **Full resolution on Linux**: `SDL_WINDOW_HIGH_PIXEL_DENSITY` everywhere SDL is the backend,
  but for a software window off Apple. Found by render-gate: with it, arcfire on the CPU
  renderer at this machine's Wayland scale of 2 presented a frame four times the size through
  SDL's texture and EGL, 53 ms a present, and missed its screenshot frame. The CPU renderer
  draws at half the pixels at 2 and above anyway, so the buffer at window size loses nothing
  seen. A refinement of Decided 5, kept at review (Nov 28).
- **Checked:** `platform_hid_tests` (`a window's own scale`, with a real window: 275 x 116 at 2
  is 550 x 232 at a display scale of 1 under X11, and was 1,100 x 464 at the Wayland scale of
  2 before software windows were exempted; `pixel_scale` the display's times 2; its logical
  size 275 x 116; a popup at (20, 30) of it 40, 60 of the OS's units on X11; set back to 1 while
  up), under Wayland and X11. Every suite on linux-debug, linux-dev, linux-ship, and
  linux-debug under `--sanitize address,undefined`; render-gate on Vulkan and the CPU
  renderer; `tools/doccheck.sh` reports nothing. Not checked: a mask's and Krome's hits at a
  program's scale in a real window (they go by `pixel_scale`, which the test checks).

**Found along the way, fixed apart** (1415697): testbed's four materials and stones's two
still named their textures from the asset root (`testbed/ball.png`), which slice 15's
`kvpaths migrate` missed, so testbed loaded none of its textures. A dry run of `migrate` over
the tree found no others: the rest it would change are already written the new way, and
`migrate` would wrongly rewrite them.

**On Windows, Dec 4, 2026.** The Win32 halves build (df9315eb). `platform_hid_tests`' real
windows run on Win32 and pass: a popup and its menu at their parents' points, the menu moved up
at the work area's bottom, a window's own scale on a display at 1.5. Under a loaded machine
(every suite at once) the scale check's "sized after 20 frames" missed twice in three runs, and
passed alone; it wants more frames. `platform_tests`' watched archive failed at first: the
rename onto the archive the mount holds open was refused (MoveFileExW). `os_rename` now renames
with POSIX semantics (a18253f7; `docs/design/windows-port-notes.md`, "Files", says what an outside
tool saving over the archive can and cannot do). **Not checked on Windows:** a click outside a
popup closing it, and submenus' focus, which want a person at the desktop.
