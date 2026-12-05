# Engine Slice 18 — Drags, and the windows of one program

Nov 30, 2026 · @starekrow · reviewed Nov 30 (see Decided)

## Goal and exit criteria

Drafted from what building Blackwing's slice 6 found after slice 17
(`docs/PRDs/More-Korvid-Changes-for-Blackwing.md` in Blackwing's checkout, at 761a114): KR68 to
KR74. Each keeps Blackwing's ID. None blocks a Blackwing milestone; KR68 and KR72 have no
workaround there. KR73 and KR74 are P1: a drag that stops at a window's edge on Wayland, and
one dropped on X11. The rest are P2.

Blackwing took its Wayland overlay out on Nov 29, the window most of KR69 and KR73 were first
met in. Both still stand: its group window is three parts in one window, and its playlist's
corner, dragged, grows the window the drag is in.

It is done when:

- Under GNOME's Wayland session, a window whose input region is a small rect, pressed there
  and dragged, hears the pointer across the display and past it, to the release; and a press
  confines the pointer only where a drag would be cut, and only if what was pressed has one
  (KR73, Decided 5). KDE is wanted too, where one is to hand.
- With two windows under X11 and XInput2 on, a press on the one without the focus, dragged far
  outside it, is heard until its release (KR74).
- A window bounded to its size at scale 2, given `set_scale(1)`, is half the size and stays it,
  under Wayland and X11 (KR71).
- Two screens in one window, each drawing a part away from the other's, each take their own
  presses and drags (KR69).
- `platform_user_dir(e, UserDir::Data, "", "blackwing")` is `~/.local/share/blackwing/` (KR70).
- Three windows kept above stay over another program's window that is clicked, under X11; the
  call says false under Wayland (KR68).
- A program that raises its other windows as one gets the focus has them all over another
  program's window, under X11, and the focus stays where the click put it (KR72).

Win32 halves of these are written, not built, as in slices 16 and 17.

## What the code has

Read Nov 30 on `main` (9186242; `origin/main` is one macOS test commit on). "SDL" is 3.4.2, what
the Linux machine has. Its Wayland, mouse and video sources were read whole where cited. Its
X11 sources were read in part: what is said of them is marked where it was not read in full.

| ID | Where | What is there now |
|---|---|---|
| KR73 | platform_hid `HostWindow::capture_mouse` (`host_window_sdl3.cc`, 673); Krome `view.cc` (1975) | Krome captures at every press. `SDL_CaptureMouse` is unsupported on Wayland, so the backend calls `SDL_SetWindowMouseGrab`, which confines. SDL marks a window captured itself while a button is down there (`pointer_handle_button_common`), and so passes motion outside it on |
| KR74 | the same | `SDL_CaptureMouse` on X11 grabs only without XInput2, or when the window is mouse-grabbed (`X11_CaptureMouse`, read whole). A focus gained calls `SDL_UpdateWindowGrab` (`SDL_OnWindowFocusGained`), which hands the backend "not grabbed". That this is the `XUngrabPointer` Blackwing traced is likely, not read |
| KR71 | platform_hid `set_scale` (`host_window_sdl3.cc` 696, `host_window_win32.cc` 971) | Gives the kept bounds back unchanged, in the old scale's pixels, before it resizes: the shrink is held to the old least. `host_window.h` says "bounds given again" |
| KR69 | Krome `hit_node`, `hit` (`view.cc` 1081, 1274) | A node not under a mask is its whole rect. A root is the window, so the top screen's root answers every point and no screen under it is asked |
| KR70 | platform `os_user_dir` (`linux`, `apple`, `android`, `win32`) | `<base>/<org>/<app>/` always: an empty org gives `//`. A null org or app means `korvid` (`module.cc`, 303 and 320) |
| KR68 | platform_hid | Nothing. `SDL_SetWindowAlwaysOnTop` returns true whatever the backend: on Wayland it was tried, true with the flag not set |
| KR72 | platform_hid | Nothing. `SDL_RaiseWindow` returns true whatever the backend, activates by default, and on Wayland asks for activation (`Wayland_RaiseWindow`) |

## The fixes

### A press confines the pointer on Wayland (KR73)

- **The old reason is looked at first.** The confinement came with `dfcd383` (Nov 15): a drag
  past the edge got a button-up at the window's width, then a leave. The package log says the
  same SDL 3.4.2 was installed then, and its source says a press marks the window captured.
  Blackwing traced motion 1,127 units outside, the button held, with the grab let go. The two
  do not agree, and what differed is not known. SDL's own button-up at a compositor's leave
  (`pointer_handle_leave`) is the first suspect.
- So, with `KV_TRACE_MOUSE=1` under GNOME, no grab taken: a drag begun on a framed window, a
  frameless one, one with grips, and one with an input region; out of each edge, over another
  window of the program's, over another program's, and onto another display.
- **Then the grab goes.** `capture_mouse` on Wayland takes nothing and returns true: the
  compositor's implicit grab is the capture. `host_window.h` and the note above the function
  say so. Nothing else confines the pointer in its place.
- **If some case still cuts the drag,** it is written down with its `WAYLAND_DEBUG` log and
  fixed in that case alone; a press does not go back to confining.
- **SDL before 3.4** is not known to mark the window. `module.lua` asks only for 3.2, so the
  3.2 source is read. If it does not mark it, the confinement stays there, by
  `SDL_GetVersion`, not by a higher floor.
- **Not added:** a confinement a game can ask for. No one has.

### A drag dropped on X11 (KR74)

- **A grab of the engine's own.** On X11, `capture_mouse(true)` also takes an active grab on
  the press's window, with no confining window, through Xlib and Xi opened by name as Xlib and
  Xext are now. With XInput2 it is `XIGrabDevice` on the client pointer, with button and
  motion events: under a core grab the server would send core events, which SDL is not reading
  then. Without XInput2, SDL's own `XGrabPointer` is left to do it.
- **Taken again when it may be lost.** While the capture is wanted, the pump takes it again
  after any focus change, enter or leave it translated. Not every pump: each is a round trip.
- **Let go** at the release, by `capture_mouse(false)`, the window closing or hiding, or the
  module going down. Never left behind: a grab leaked takes the desktop's mouse.
- **The window that took the press lets go.** `platform_capture_mouse(e, false)` goes to the
  window the pointer is over at the release, which may be another. The module keeps the
  window that captured and lets go of that one. The
  Wayland confinement could be left on the same way.
- **A spike first.** Two windows, the engine's grab, XInput2 on: whether SDL's motion and
  release come through the grab as before, and whether its XUngrabPointer takes it.
  `input.raw.clear()` at a focus loss empties the buttons of **every** window; whether a loss
  heard after the press ends a drag is checked in the same run, and if so the loss of one
  window to another of the program's keeps the mouse buttons.
- **If the spike fails, XInput2 stays on** (Decided 1). Next tried: while the capture is wanted
  and the pointer is outside, the pump asks the server where it is and which buttons are down
  (`XIQueryPointer`), and makes the motion and the release from that. It needs no grab, so
  nothing can take it away; whether Xwayland's answer is current over another program's
  Wayland window is checked first. If neither holds, KR74 stays open with what was found, and
  Blackwing keeps its own setting. The engine never sets `SDL_VIDEO_X11_XINPUT2`.
- **SDL is told.** A report is drafted for the author to file, with the trace.

### Bounds across a change of scale (KR71)

- **The unit stays framebuffer pixels**, which Krome passes. The window keeps what was given
  and the program's scale it was given at; what is held now is given × scale ÷ that scale,
  computed from what was given each time, so 2, 3, 1 does not drift. A 0 stays no bound. A
  change of the **display's** scale is as it is now.
- **`set_scale` in three steps.** Before the resize, bounds that hold neither size back: the
  lesser least, the greater most (no bound where either is none). Then the resize. Then the
  exact bounds, at the pump that hears the new size, not right after: under GNOME's Wayland a
  bound given just after a shrink brings back the size from before it. A step that changes
  nothing is not sent: a shrink with a least alone is one call.
- **If the new size is never heard** (a compositor that gives another, or none), the exact
  bounds go after half a second, as a maximize declined is told.
- **Krome gives its own again** (`view.cc`, 1614) when it lays out at the new scale. Bounds
  that come to the same SDL window units as the ones held are kept but not sent.
- Win32 has the same order; its bounds are read at `WM_GETMINMAXINFO`, so both steps post.

### A screen pressed only where it draws (KR69)

- **A flag, `passthrough`, on any node**: where none of its children is hit, the pointer goes
  through it, to what is behind it. On a root, to the screens under. Presses, hover, tooltips,
  the cursor and the wheel are all `hit`'s, so all follow.
- `hit_node` returns nothing for such a node once its children have been asked. A modal
  overlay still hides what is under it, passthrough root or not.
- **Roots keep their press without it.** A press on a screen's empty background takes the focus
  from an edit and must not fall through to a screen behind a full-window one.
- An event, a binding, a behaviour, a grip or `scroll` on a `passthrough` node, and the flag on
  a hit or an edit, are errors at build: it could never be pressed, and a scrollbar is found
  from the node the pointer hit (`bar_press`).
- **The keyboard is not changed**: `krome_top_screen` still has it, and which of
  two such screens should is left to the program.
- A bit in `KromeNode::flags` (21 is free), the word in `KromeTree::flag`, in kimb's list
  (`kimb.cc`, 290) and in the README's.

### Folders with no organisation (KR70)

- **An empty `org` names `<base>/<app>/`** on every platform, and Windows' cache
  `<base>/<app>/cache/`. One helper joins the two, used by the four `os_user_dir`s.
- **A null `org` is still `korvid`**, where Blackwing asked for "empty or null": null already
  has a meaning, and changing it would move a program's saves.
- Blackwing's folders do not move: `<base>//blackwing/` is the same directory.
- `paths.h` says both, and that an app is not empty.

### A window kept above (KR68)

- **`bool HostWindow::keep_above(bool on)`, `bool kept_above() const`, and
  `WindowDesc::above`.** Above other programs' ordinary windows while on, kept across hide,
  show and a resize.
- **False where it cannot**, and the engine asks the platform, not SDL's return: false on
  Wayland, a phone and a popup; on X11 where the window manager's `_NET_SUPPORTED` does not list
  `_NET_WM_STATE_ABOVE`, or there is none. So a program can grey its item:
  `keep_above(false)` says whether it may.
- SDL's `SDL_SetWindowAlwaysOnTop` on X11 and macOS; `HWND_TOPMOST` on Win32 (its other
  `SetWindowPos` calls keep the order already).
- A popup of a window kept above opens above it.

### A window raised (KR72)

- **`bool HostWindow::raise()`**: over the program's other windows and other programs', without
  taking the focus. False on Wayland (SDL would ask for activation there, so it is not called),
  a phone, a popup, and a hidden or minimized window.
- SDL's `SDL_RaiseWindow` with `SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED` at 0 for the call and put
  back: on X11 that is the raise alone (read in summary). Win32: `SetWindowPos` to `HWND_TOP`
  with `SWP_NOACTIVATE`. macOS is checked when it is next built.
- **Looked at first, under GNOME's Xwayland:** whether mutter raises a window that did not get
  the click. A window manager may refuse; true means asked, not done, and the header says so.
- **No loop:** a raise changes no focus. The README's snippet raises the others at
  `FocusChanged`, then the one that has it, so the order stays the click's.

## Out of scope

- **KR57**, still: damage on a present (slice 16's Decided 7). With the overlay gone its one
  user is too.
- **Confining the pointer for a game**, and relative mouse motion.
- **Raising or keeping above on Wayland**, by layer-shell or any other extension.
- **Focus between screens of one window** (KR69): only the pointer.
- **Slice 17's desk checks.** KR66 and KR67 are still to be checked at a GNOME desktop; they
  are done in the same sitting, and recorded in slice 17's Status.

## Requirements

| ID | Requirement | Priority |
|---|---|---|
| KR73 | No press confines the pointer on Wayland; a drag is heard outside the window to its release; the Nov 15 case found or shown gone | P1 |
| KR74 | A drag on X11 held whatever the focus does, XInput2 on; the capture let go by the window that took it, and never leaked | P1 |
| KR71 | `set_scale` scales the bounds it keeps, before the resize and after; Krome's giving them again moves nothing | P2 |
| KR69 | `passthrough` on any node, a root's reaching the screens under it; an error with an event or `scroll` | P2 |
| KR70 | An empty `org` names `<base>/<app>/` on every platform; null as it was | P2 |
| KR68 | `keep_above`, `kept_above`, `WindowDesc::above`; false where the platform will not | P2 |
| KR72 | `raise()`, the focus left where it is; false where the platform will not | P2 |
| W1 | Every game's demo hashes and render-gate's pictures as they were | P0 |
| R14 | Module pages and quick references change with their headers; `tools/doccheck.sh` reports nothing new | P0 |

## Milestones

1. **Folders** (KR70): platform. `user_dir_test` gets the empty and the null org, each kind of
   folder, with the XDG variables and without.
2. **Screens** (KR69): krome, kimb. `placed_test` gets two screens in one window, each pressed,
   dragged, hovered and wheeled; a press through both; a modal over a passthrough root; the
   error; and the flag through kimb.
3. **Bounds** (KR71): platform_hid. `window_parts_test` gets the arithmetic (2 to 1, 1 to 2,
   2, 3, 1, a least alone, a most alone, none), and real windows under Wayland and X11.
4. **Above and raised** (KR68, KR72): platform_hid. Real windows: the returns on each driver,
   the X11 state read back, the focus unchanged by a raise.
5. **Wayland's drag** (KR73): traced, then fixed.
6. **X11's drag** (KR74): the spike, then the grab, or the query. Last, since it is the one that
   may not work as drafted. A test that the grab is gone after the release, a close and a quit
   mid-drag.

**Verification.** `kormake test` on linux-debug, linux-dev and linux-ship after every
milestone; platform, platform_hid and krome under `--sanitize address,undefined`. Render-gate
after milestone 2. `window --snap` by hand on X11 after milestone 6. A person at a GNOME
desktop, Wayland and X11, for KR68 and KR72 to KR74, KR66 and KR67 with them. Blackwing then
takes out its `capture_mouse(false)`, its XInput2 setting and `pl_rescale`, one at a time, from
its own checkout. Win32 halves written, not built.

## Decided

Nov 30, 2026, at review.

1. **KR74 keeps XInput2.** The engine does not turn it off, as a fix or as a fallback: touch and
   a smooth wheel on X11 are not given up for a drag.
2. **KR69 is kept**, with the overlay gone: it is small, and Krome has no other way to share a
   window.
3. **KR70's null is still `korvid`.** Only an empty `org` drops the folder.
4. **KR71 works from what was given.** The unit stays framebuffer pixels.
5. **What was pressed decides whether the pointer is held** (Nov 30, after KR73 was built). In a
   window with SDL's own frame on GNOME's Wayland, where alone there is no other way, a press
   holds the pointer for what has a drag, or says `hold`; not for a button, or `nohold`. Not
   "framed windows always", and not "never".

## Status

Built Nov 30 on Linux, on the branch `slice-18` (from `main`, 9186242). The Win32 and
macOS halves are written, not built or run.

**Folders (KR70).** As above; the helper is a separator (`os_org_sep`), not a join.
`platform_tests` 2,330: each kind of folder with the XDG variables, the data one without, a
null org.

**Screens (KR69).** As above. `scroll`, `marquee-drag` and a grip with `passthrough` are errors
too. `krome_tests` 889 (with KR73's): two screens pressed, dragged across each other, hovered
and wheeled, a press on neither, a modal over a passthrough root, the errors. `kimb` has the
word.

**Bounds (KR71).** As above. SDL is also sent only a bound that changed, and the most first
where a least would pass it, which SDL refuses. `platform_hid_tests` through 2, 1, 2, 3 and 1, a
least alone and held to one size, under Wayland and X11 at a display scale of 1, each given
again as Krome does; with the old `set_scale` put back the same test fails on both.

**Above and raised (KR68, KR72).** As above. X11's manager drops the state as a window is
hidden, so `show(true)` gives it again. Under GNOME's Xwayland `_NET_WM_STATE_ABOVE` was read
back, kept through a hide and a show, and a window kept above stayed over a sibling raised.
Raises put the window over its sibling 4 of 4 times, the focus unmoved, while the program had
it. On a rootful Xwayland with no manager, `keep_above` is false. **Not checked:** over another
program's window; and a raise asked while the program has not the focus.

**Wayland's drag (KR73): as asked, but for a window with SDL's own frame.** Traced in a headless
GNOME Shell 50 of its own, its pointer driven through Mutter's RemoteDesktop:

- **The Nov 15 case is found.** A window SDL frames (libdecor, on GNOME) has its frame in
  surfaces of its own; mutter moves the pointer onto them mid-press (`wl_pointer.leave`, then
  `enter` on the decoration's), and SDL takes the leave as every button let go. A frameless
  window has no such surfaces, which is Blackwing's. So both accounts were right.
- **A framed window confines for a press that drags** (Decided 5). Krome asks after it knows
  what was pressed (`press_holds`): a behaviour with a `drag`, a scrollbar, an edit, a draggable
  marquee, `grip=drag`, or the flag `hold`; `nohold` says no. `platform_capture_mouse` and
  `HostWindow::capture_mouse` take it as `hold`, which every other window and platform ignores.
- **A cut drag is not a click.** Without the hold, SDL's made-up release comes with the leave: it
  is told by the two events' times (2 to 81 microseconds apart; a real release with the pointer
  thrown out at once is 630 or more, in some 110 tries) and placed one unit past the nearest
  edge. Scripted: the release at (401, 91) of a 400-wide window; 120 real clicks with the pointer
  thrown out at once, none misread (with a first limit of a millisecond, 9 of about 230 were).
- Frameless, transparent, and with an input region of 100 x 60: pressed and dragged to three of
  the display's corners and edges and released 430 units outside, all motion heard, button held.
- SDL 3.2.0's source marks the window captured as 3.4.2's does, so there is no version check.
- **Not checked:** KDE, a second display, a framed window where the compositor draws the frame
  (it confines, as before), popups.
- **Found, not fixed:** on Wayland, a shape given right after `open`, before the first pump, left
  the whole window taking the pointer; the same shape given 60 frames later held.

**X11's drag (KR74): the engine's own grab holds, XInput2 on.** In the same shell's Xwayland,
two windows, ten drags of 75 motions, eight changing the focus: before, 23 or 24 heard and three
leaves in each of the eight, and the release another window's in all ten; after, 75 of 75 in
every one, no leaves, each release its own window's, and the same with XInput2 off (SDL's own
grab). The wheel, by the notch and smooth, hovering and mid-drag, as before. The grab is let go
at a pump with no button held, whoever asked: checked by the window closed and hidden mid-drag,
`capture_mouse(false)` never called, and a quit mid-drag, another program's window pressed
after each. One window's focus loss no longer empties the buttons of a press in another. Below
SDL 3.4, which was not looked at, nothing is changed. **Not checked:** a person's hand, and a
drag over another program's Wayland window. The report to SDL is drafted, not filed
(`docs/design/sdl-x11-focus-ungrab.md`).

**Checked:** the 35 suites on linux-debug, linux-dev and linux-ship; platform, platform_hid,
krome and kimb under `--sanitize address,undefined` (which skips the tests that open windows);
render-gate on Vulkan, and on the CPU renderer, whose first run missed its screenshot (188
frames drawn of the 300 it waits for, on a busy machine) and whose next two passed, as did
`main`'s. KR66 and KR67 are still to be checked by hand, and Blackwing has yet to take its
workarounds out.

**On Windows, Dec 4, 2026.** The Win32 halves build (df9315eb), and `platform_hid_tests` passes
on Win32 with real windows: what `keep_above`, `kept_above` and `raise` return (a window kept
above, one opened above, a hidden one refused), and the bounds held through scales 1, 2 and 3
(KR71). The stacking itself is read back on X11 alone (`x11_order`): on Windows the order is not
checked. KR73 and KR74 are Wayland's and X11's. **Not checked on Windows:** the order of windows
kept above and raised, windows kept above staying over another program's window
that is clicked, the program's windows raised as one gets the focus, and a drag between them,
which want a person at the desktop.
