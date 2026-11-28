# Krome Slice 9 — Text whole, scrolls put back, behaviours told more, and skins from a directory

Nov 27, 2026 · @starekrow · built Nov 28 (see Status)

## Goal and exit criteria

Drafted from what Blackwing still asks of Krome
(`docs/PRDs/Korvid-Changes-For-Blackwing.md` in Blackwing's checkout): KR43, the Krome half
of KR44, KR36a to KR36c (opened by [slice 8](Krome-Slice-8-PRD.md)'s dial and path slider),
and KR38, which [slice 7](Krome-Slice-7-PRD.md) left in no slice. Each keeps Blackwing's ID.
The window half of KR44 is [engine slice 14](Engine-Slice-14-PRD.md)'s.

The first three are small: a value cut without a word, a place that cannot be read, and a
behaviour that cannot see what it was given. KR38 is most of the slice. It is the first time
Krome takes a screen that was not cooked, from a directory the program does not own.

Blackwing's slice 6 (the faces) works around KR36b today, and its session wants KR44's
scroll. Skin import, which wants KR38 and KR36a, is in no phase of Blackwing's plan yet.

It is done when:

- A value of four thousand bytes written to an edit is read back whole by
  `krome_model_text` (KR43).
- A program that saved a list's offset reopens its screen with the list where it was, and can
  scroll it to the row that is playing (KR44).
- kromedemo's path slider takes its three points from its use, its thumb's size from the
  part, and the dial draws its own node's frames (KR36a to KR36c).
- A skin directory dropped beside a running program opens; a path that climbs out of it is
  refused with its name; saving its `.kim` rebuilds the screen (KR38).

## What the code has

Checked Nov 27 on `main` (09a4d13).

| ID | Where | What is there now |
|---|---|---|
| KR43 | `krome_model_text` (`module.cc`, `internal.h`) | Copies into `KromeModule::text[512]`, cut without a word. `KromeWidget::text()` shares the buffer |
| KR43 | `krome_set` | Takes any length already: past 56 bytes the string is kept beside the event (kind 3). Only a `KromeSet` made by hand is held to 56. Blackwing's "also seen" is a documentation gap |
| KR43 | the model, edits | A Lua table: no limit. `TypesetEdit` has none. A bound property reads through 256 bytes (`build.cc`), `w:part`'s string value too (`lua.cc`) |
| KR44 | `KromeNode::scroll` (`tree.h`) | Kept across a rebuild by id (`build.cc`, `Kept`); moved by the wheel, the bar, keys and focus. No API reads or sets it, from C++ or Lua. Lost at `krome_close` |
| KR36a | `push_widget` (`lua.cc`) | A behaviour gets `id`, `rect`, `lo`, `hi`, `step`, `value`, `state`. A definition's parameters are substituted into text, images and ids at build and not kept on the node |
| KR36b | `w:part` | Sets a part's property; nothing reads a part's rect |
| KR36c | `krome_find_part` (`behave.cc`) | Starts at the node's first child: the node itself is out of reach |
| KR38 | `krome` | Reads `.kimb` only and does not link `kim`. `krome_provide(e, path, bytes)` supplies a document, a script or a mask by path, and giving it again is a reload |
| KR38 | `kim`, `kimb` | `kim_compile` and `kimb_read`, `kimb_scope`, `kimb_check` are library calls; `kimc` and goldberg use them |
| KR38 | `asset`, `platform` | Images and fonts are asset paths, through the I/O queue's mounts. `IoQueue::mount_dir` takes no prefix and nothing unmounts. `krome_provide` does not cover textures or fonts |

## Text whole (KR43)

- **`krome_model_text(e, screen, key, char* out, u32 cap)`**, returning the value's whole
  length as `format` does, so a caller with too small a buffer knows. The old form stays,
  documented as cut at 511 bytes, until its callers move; then it goes.
- **`KromeWidget::text`** the same.
- **The 256-byte buffers** on a bound property and `w:part`'s string become the value's own
  length.
- **`krome.h`** says beside `KromeSet` that a hand-made one holds 56 bytes and `krome_set`
  holds any length.

## A scroll put back (KR44)

- **`krome_scroll(e, screen, id, vec2* out)`** and **`krome_set_scroll(e, screen, id, vec2)`**,
  in logical pixels, beside `krome_find_rect`. A place set is clamped at the next layout, and
  set before the first layout is kept until it.
- **`krome_scroll_to(e, screen, id, child_id)`**: a child brought into view as focus does it.
- **Lua**: `scroll(id)` and `scroll(id, x, y)` in a screen's script.
- **Reopening**: `krome_open` takes nothing new. The program reads the offset before
  `krome_close` (or at save) and sets it after `krome_open`; the session is the program's.

## Behaviours told more (KR36a to KR36c)

- **KR36a, `w.params`.** The use's parameters, as the definition declares them with `prop`,
  kept on the node at build and given to a behaviour as a table (and to `KromeWidget` by name).
  `pathslider p0=0,1 p1=0.5,-0.2 p2=1,1` then needs no curve in its script.
- **KR36b, `w:part_rect(name)`**, the part's rect after layout, in the node's own place. A
  behaviour's `update` also runs once after the first layout, so it can place by pixels.
- **KR36c, `w:prop(name, value)`**: the node's own property, as `w:part` sets a part's. The
  dial draws its own frames, and its face is no longer a child.

## A skin from a directory (KR38)

A new module, **`krome_dir`**, depending on `krome`, `kim` and `asset`: a program that does not
open uncooked screens does not link the compiler.

1. **A mount with a prefix.** `IoQueue::mount_dir(dir, prefix)` and `unmount`, as packs already
   take a prefix. `krome_dir_open(e, dir, name)` mounts the directory at a prefix of its own
   (`skin/<name>/`), and every path the skin names (images, fonts, masks, scripts, `use`s of
   its own files) is read under it.
2. **Inside and nowhere else.** A path is resolved against the prefix and normalised before it
   is read; one that climbs out (`..`, an absolute path, a link out of the directory) is refused
   with its name and the file and line that named it. `krome/std` and the engine's own uses are
   the only paths outside.
3. **Compiled in process.** Each `.kim` is `kim_compile`d, `kimb_check`ed against its uses with
   the check's errors by file and line, and handed to `krome_provide`. A skin that fails to
   check does not open, and the program has the errors.
4. **Reload.** An `FsWatch` on the directory: a `.kim` saved is compiled and provided again,
   which `krome_reload` takes as it takes a cooked screen's; an image saved goes through
   `asset_reload`. Fonts do not reload, as now.
5. **Closing** unmounts and lets the skin's assets go.

## Out of scope

- **A skin's Lua reading files.** Its scripts run in the screen's state as any screen's do.
- **Fonts reloaded.** As for cooked screens.
- **Saving a scroll for the program.** The session is the program's.
- **The converter**: Blackwing's.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| KR43 | `krome_model_text` and `KromeWidget::text` into the caller's buffer with the whole length; the 256-byte buffers gone | P1 |
| KR44 | `krome_scroll`, `krome_set_scroll`, `krome_scroll_to`, and Lua's `scroll` | P1 |
| KR36a | `w.params` from a use's declared parameters | P1 |
| KR36b | `w:part_rect`; an `update` after the first layout | P1 |
| KR36c | `w:prop` on the node's own properties | P1 |
| KR38 | `mount_dir` with a prefix, and `unmount` | P1 |
| KR38 | `krome_dir`: open, check, refuse a path out, reload, close | P1 |
| W1 | Every cooked screen, test and demo as before | P0 |
| R14 | The module pages and quick references of `krome`, `platform` and `krome_dir` change with their headers; `tools/doccheck.sh` reports nothing new | P0 |

## Milestones

1. **Text whole** (KR43). `ui_dev`'s 511-byte refusal can go in Blackwing's tree after it.
2. **Scrolls** (KR44). C++ and Lua; a test that closes, reopens and puts a list back.
3. **Behaviours** (KR36a to KR36c). kromedemo's path slider and std's dial moved onto them.
4. **Mounts** (KR38). The prefix, `unmount`, and the refusal of a path out, in `platform`'s tests.
5. **`krome_dir`** (KR38). Open and check; then reload. `kromedemo --skin DIR` with a skin made
   of the gallery's pieces.

**Verification.** `kormake test` on linux-debug, linux-dev and linux-ship; `krome`, `kimb` and
`krome_dir` under `--sanitize address,undefined`; render-gate; kromedemo's hashes as recorded.

## For review

1. **A module of its own for KR38**, so the compiler is linked only where it is used, or the
   call in `krome` behind a flag.
2. **A prefix mount**, or a resolver in `asset` given per screen. The mount is less code and
   reaches the I/O queue's workers as every other path does.
3. **`w.params` only for declared parameters.** An undeclared one stays an error at the check,
   as now.
4. **The scroll by call, not bound to the model.** A binding (`scroll=y @offset`) would let the
   model hold it; it would also write the model at every wheel step. The call is enough for a
   session.

## Status

**Milestone 1, text whole (KR43): built Nov 27, 2026**, on the branch `krome-slice-9` (from
engine slice 14's `slice-14`). As above, and:

- **The old form is whole too.** `krome_model_text(e, screen, key)` reads into a buffer of the
  module's that grows to the value, rather than staying cut at 511 bytes until its callers
  move: none of the engine's callers had to change, and none can be given a cut value now.
  `krome_model_text(e, screen, key, out, cap)` copies into the caller's buffer and returns the
  whole length. Both take a key or a dotted path, one function under them
  (`krome_model_text_whole`).
- **`KromeWidget::text`**, a bound property's string (`krome_model_value`), `w:part`'s string and
  a choice's comparison (`krome_bound_selected`) are whole; none of their 256-byte buffers
  is left.
- **`krome.h`** says beside `KromeSet` that `krome_set` takes any length and a hand-made one 56
  bytes.
- **Checked:** `krome_tests` (794): four thousand bytes set and read back whole, and into a
  16-byte buffer that is told 4,000. `ui_dev`'s refusal of a path of 511 bytes can go in
  Blackwing's tree.

**Milestone 2, scrolls (KR44): built Nov 27, 2026.** As above, and:

- **`krome_scroll`, `krome_set_scroll`, `krome_scroll_to`** find the node on the screen or the
  topmost overlay that has it (`krome_find_any`, which `krome_find_rect` is beside). A place set
  is clamped below at 0 at once and above by the next layout; a node that does not scroll is
  refused. `krome_scroll_to(e, screen, id)` takes the node alone (not the draft's box and child):
  it moves every scroll box the node is in, as focus does (`krome_reveal`, focus's `reveal`).
- **Lua's `scroll`** is in a screen's environment and a global for behaviours, as the timers
  are, for the screen whose call is running.
- **Checked:** `krome_tests` (814; `scroll_test` new): a place set once the screen is built and
  kept by its layout, held to 900 of 50 rows of 20 in 100 and to 0, a row brought to the bottom
  (700), the same from Lua, and an offset put back after close and open.

**Milestone 3, behaviours told more (KR36a to KR36c): built Nov 27, 2026.** As above, and:

- **`w.params`**: a behaviour node built inside a definition's use keeps that use's frame
  (`KromeScreen::behave_frames`, cleared when the tree is built again, as the slots are), and
  `push_widget` gives its parameters as `w.params`; C++'s `KromeWidget::param(name)`. The
  check already takes a declared parameter by name, so nothing in `kimb` changed. An overlay's
  behaviours have none: an overlay is built from a table, with no use to give them.
- **`w:part_rect`** and `KromeWidget::part_rect`; **`w:prop`** and `KromeWidget::prop`, through
  `krome_set_prop`, which `krome_set_part` now calls with the part it found.
- **An update after the first layout**: a screen's behaviours each get one once its tree has
  places (`updated_laid`, set again when the tree is built again).
- **kromedemo's path slider** (`skinkit`) is `def pathslider p0 p1 p2`, its points the use's
  and its own when left out, its parts' sizes read from them once laid out. **std's dial**
  turns its own frames when it has no `face` part. The gallery's uses are as they were, and
  look the same.
- **Checked:** `krome_tests` (819): the path slider's thumb on a use's curve and on its own,
  and a faceless dial's own frame at the value; `kromedemo --demo` passes.

**Milestone 4, mounts (KR38): built Nov 27, 2026.** As above, and:

- **`IoQueue::mount_dir_at(dir, at)` and `unmount_dir(at)`**, rather than a prefix on
  `mount_dir`: a pack's prefix is the part of the archive mounted, and a directory's is where it
  is mounted, and one parameter meaning both ways round would be read wrong. `read_asset`
  serves a path under `at` from the directory, named without it, and nothing else from it.
- **Held inside**: the directory's real path is kept at the mount (`os_real_path`: `realpath`;
  Windows' `GetFinalPathNameByHandleW`, written), and a file found under it whose real path is
  not inside is refused, `EACCES`, named in the log. `..` and absolute paths were already
  refused for every mount by the path's normalising.
- **Checked:** `platform_tests` (1,555; `io mount at a prefix` new, under both backends): reads
  under the prefix, nothing outside it, `..` refused, a link out refused and one that stays in
  read, unmounting, and a mount with no prefix refused.

**Milestone 5, `krome_dir` (KR38): built Nov 28, 2026**, on the branch `slice-15`, after engine
slice 15 (one namespace for paths), whose milestones 3 and 4 it stands on: a skin mounted at a
place in the tree, its paths read where they are written. As above, and:

- **The place** is `/assets/skins/<name>`, or `at`, a place under `/assets` of the program's
  own, not the draft's `skin/<name>/` prefix: the mount is engine slice 15's `IoQueue::mount`
  with `IoMountHeld`, and the program opens a screen by its place,
  `krome_open(e, "/assets/skins/blue/main.kimb", "main")`. Two skins are open at once.
- **Inside and nowhere else** is the compiler's, not a resolver of Krome's: `kim_parse` and
  `kim_compile` take a `within` place, and a path a held document writes that resolves
  outside it (`path_within`, core, without regard to case), or that is made from a parameter
  (`"{icon}"`, which the build would read from `/assets`), is a mistake at its file and line.
  A link out is the held mount's refusal. A `use` names a module, so a skin may use
  `krome/std` or any prelude the program has; a binding is the program's model (the paths
  record's Decided 2).
- **The check** runs in `krome_dir_open`, before Krome sees anything: each `.kimb` against its
  uses, found among the skin's own, then what Krome was given (`krome_provided`, new), then
  the mounts. A mistake anywhere and nothing is given, the mount is taken away, and the
  program has each mistake with its file and line.
- **Saves**: an `FsWatch` on the directory, polled in the Input phase and stated to the
  platform by a watched waker, so an idle window takes a save at once. A `.kim` with mistakes
  is not given (`krome_dir_errors`), and Krome keeps what it had.
- **Not held**: a skin's Lua, which runs as any screen's script; `scripts = false` refuses a
  `script` line. **Not done**: a closed skin's assets let go (nothing in `asset` frees one),
  and a skin from an archive.
- **`kromedemo --skin DIR`**, and `examples/kromedemo/skin/`, a skin of the gallery's pieces
  (its frame, buttons, knob strip, the dial and the path slider), its pictures its own.
- **Checked:** `krome_dir_tests` (34: two skins at once, each read through its place; a
  save taken with the model kept; a save with a mistake kept back; a path out refused at its
  line and nothing left mounted; a check's mistake; a script refused; a name of two segments
  and a place under `/user` refused; closing), `kim_tests` (62: a held document's paths, one
  out, one through a sibling's name, one from a parameter), `core_tests` (`path_within`), and
  every suite on linux-debug, linux-dev and linux-ship; core, kim, krome and krome_dir under
  `--sanitize address,undefined`; `kromedemo --demo` passes; `kromedemo --skin` drawn on the
  CPU renderer. render-gate was not run: nothing that draws changed. `tools/doccheck.sh`
  reports nothing new.

