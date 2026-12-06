# krome

UI for tools and dialogs: screens laid out with rows, columns and stacks, styled per node
and per state, drawn on the renderer's UI primitive, written in markup (`.kim`, loaded as
`.kimb`) or Lua, wired up in a Lua state of Krome's own. To anyone outside it is Korvid UI.
The design is `docs/design/krome.md`; what is built and what is next is
`docs/PRDs/Krome-Master-PRD.md` and its slices (1: the kernel; 2: the markup; 3: text).

## How it works

**Three layers.** A kernel in C++ (four node types, layout, looks, paint, input), a
prelude in markup (the widgets, the styles, the themes: `krome/std`, this module's asset),
and content in markup. Nothing in the kernel knows a widget: a button is a definition.

**The tree** (`korvid/krome/tree.h`). A screen is a tree of five kernel types: `box`,
`text`, `image`, `hit`, `edit`. A node has flags (`fill`, `clip`, `scroll`, `disabled`,
`selected`, `hidden`, the alignments), properties set by name and refused with a reason,
a content string, an id, an event, a binding, and a look per state (`hover`, `pressed`,
`focused`, `disabled`, `selected`) over its base look. Text color, font and size inherit.

**Layout** is two passes: up for what each node wants, down for what it gets. Per axis a
size is `hug`, `fill` or a number, bounded by a range (`"120..400"`); fills share what is
left, minimums pinned before maximums; a bare `fill` fills along the parent's direction.
Rects are logical pixels; painting multiplies by the window's scale and rounds each edge.
Layout runs only when something marked the tree.

**Placed by edge** (slice 8, KR30). A child of a stack can tie its edges to its parent's
inside: `l=10` (10 from the left), `r=30`, `t`, `b`, each a distance, a fraction (`l=33.3%`)
or both (`l=100%-40`, 40 short of the right edge), `none` to untie. With both edges of an
axis tied it is as long as what lies between and its `w` or `h` is ignored; with one it
keeps its size and follows that edge; with neither its anchor places it. `x=` and `y=` are
an offset from wherever that put it, in logical pixels, for a thumb or a drawer: it moves
the node and everything under it. All six are layout's, can be bound (`x=@drawer`) and set
by a behaviour's `w:part`, and mean something only in a stack: anywhere else each is an
error naming the parent's direction. A tied axis adds nothing to what a hugging stack wants.

**Text wraps** (slice 3) at the width layout gives it: a hugging node is no wider than its
room unless it cannot be narrower (its `narrowest`: a wrapping text's longest word), and
when any text wrapped, heights are laid out again at the widths given and the tree placed
again. A tree with no wrapped text lays out as before. `nowrap` keeps a text on one line;
its `left`, `center` and `right` align its lines; `line-height` (times the size, inherited)
spaces them. Paragraphs are `typeset`'s (`modules/typeset`); glyphs are made at the exact
pixel size the window's scale gives, when first drawn, from a fallback font where the first
lacks one (`modules/asset`, "Fonts"). `subpixel` keeps a text's pens to a quarter pixel.

**`edit`** (slice 3) holds text a person types: one line, or many with `multiline`;
`readonly`; `placeholder="..."` while empty; `@name` binds its text both ways; `-> event` on
Enter (Ctrl+Enter in many lines), `change=` once a frame it changed in, `blur=` when it loses
the keyboard. A press gives it the keyboard (the `focused` look); a double press selects a
word, a triple a line, a drag a selection; a press elsewhere, Escape or closing its screen
takes it away. Keys move, select and erase by character or word (Ctrl, or Option on a Mac),
by line and page in many lines; Ctrl or Command with A, C, X, V, Z, Shift+Z and Y; the
clipboard is the system's (`platform_clipboard_*`). An input method's composition is drawn
underlined at the caret, and the input method told where it began. It clips its text and
scrolls to keep the caret in view; the caret blinks while the window has focus, waking an
on-demand window at each turn (`engine_want_frame_at`). The focus is found again by id when
its tree is built again. `cursor=` sets the pointer's shape (an edit's is the I-beam).

**A window with no frame** (slice 13, KR41). `grip=move` makes a node the part that moves
the window, and `grip=n`, `ne`, `e`, `se`, `s`, `sw`, `w` or `nw` an edge or a corner that
resizes it, by the OS's own move and resize (`KromeNode::grip`, a `KromeGrip`). After a
screen is painted, Krome gives its window the rects of every node with a grip, and over
them the rects of the nodes that take a press of their own (a close button inside a title
bar) and of open overlays, as the program's (`HostWindow::grips`), only when the list
changed. The size range on the lowest screen's root (`w=275..800 h=116..600`) becomes the
window's bounds (`HostWindow::bounds`), in pixels at the window's scale. A press on a grip
is the OS's: the node and its ancestors take none. Open the window with
`WindowDesc::borderless` or `transparent`, or the desktop's frame is there as well.

`grip=drag` (KR42) is the program's own move, for a window that snaps or that others follow.
A press on it is Krome's, and Krome sends `KromeDragged{screen, node, dx, dy, window, phase}`:
the pointer's travel on the desktop since the press (`MouseState::desktop_x`), which holds
while the window moves under it; phase 0 the press, 1 a move, 2 the release, and no click.
The program moves the window to where it was at the press plus the travel
(`HostWindow::move_to`), snapping as it likes. Where a program may not place a window
(`platform_can_place` false: Wayland), it is `grip=move`.

**More than one window** (slice 13, KR40). `krome_open(e, file, screen, layer, window)` opens a
screen in another window, by its id (`HostWindow::id`; the main one, 0, when left out),
which `frameloop_open_window` opened. Each window has its own view: its size and scale, the
lists it paints on its surface (`renderer_ui_set` with its id), its grips and bounds. A press,
a release, the wheel and the pointer's moves go to the screens of the window they are in
(`MouseButtonDown::window`, `MouseState::window`), in its pixels; an overlay is placed
inside its screen's window. The keyboard is one node across every window, the one last
pressed in any: when the OS gives another window the focus, the node in the window it left
is kept and let go of, and has the keyboard again when that window has the focus. A hidden
window's screens stay built, their models and scrolls with them. Inside, the module's view
fields are the current window's (`KromeModule::cur_window`; `krome_window_enter` swaps
them), so layout, paint and hit testing see one window at a time. `kromedemo --two` shows it.
A menu larger than its window is a screen in a popup (`WindowDesc::parent`, engine slice 16,
KR53): `frameloop_open_window` with the window as `parent` and the point in its logical
pixels as `x` and `y` (they are its window units), then `krome_open` of the menu's screen in
it; the popup's `CloseRequested` is when to `krome_close` it and `frameloop_close_window` it.
Krome has no call of its own for it: it does not open windows, the frame loop does.

**Documents.** A `.kimb` (`modules/kim` compiles it from `.kim`; goldberg does that as it
cooks) is read as a blob asset (`asset_load_blob`), or taken from what `krome_provide` gave,
and kept: `modules/kimb` reads it, with each node's line from the sidecar. A screen's names
resolve in its file, then each `use` in order (and theirs), then the kernel; `krome_open(e,
file, screen)` waits until the file, its preludes and its scripts are all in.

**Reload** (slice 6). When a document's blob reloads (`asset_reload`, which goldberg's
connection and the CLI's `reload` call), or `krome_provide` gives a path again, Krome takes
the new bytes:

- a `.kimb`'s new reading is checked on its own (`kimb_check`, in its scope as it is now);
  one that does not check is dropped and the screens keep what they had. One that checks
  is put in force, and every screen is checked against it and built again, its overlays
  too, as a theme switch builds them;
- a screen that does not check against it is **held**: it keeps the tree it had, on the old
  reading, which is kept alive for it (and freed once nothing built before it is left);
- a screen's script (a `script` line's, or a Lua screen's) runs again in a fresh
  environment over the same model: its handlers are replaced, the keys its `model` table
  adds that the running model lacks are added, and the rest keep their running values. A
  script that fails keeps the handlers the screen had;
- a prelude's script runs again, its behaviours replacing those of the same names, and
  every screen is built again over them;
- a screen that failed to open (a file not there) is tried again when a document lands.

What survives a rebuild is what survives a theme switch: the model, the focus and the
scrolls by id, the theme, the overlays (a dropdown's slot overlay closes). In dev and debug
builds a reload's mistake (the file, the line, the message) is drawn in a red strip across
the top of the window, an overlay the pointer goes through, until a good reload or
`krome_clear_errors`. Upvalues of a script's old run are not carried over.

**The one builder** (`src/build.cc`) takes a node of a document, a `.kimb`'s or a Lua
script's tables made into one, and builds the kernel's tree:

- **Styles** (`[button primary]`) merge left to right from the scope, a style's bases
  first; the node line goes over them. A style's state blocks are looks.
- **Tokens.** A word a theme defines is its value there (`bg=panel`): resolved when the
  tree is built, so `krome_theme` (or Lua's `theme("light")`) rebuilds every screen and
  its overlays from the kept documents, reading nothing again.
- **Definitions.** A word that is a `def` is its body, expanded where it is used: its
  parameters (strings in order, or by name) fill `{name}` in the body's texts; everything
  else on the use line (flags, properties, styles, the id, the event, the binding) goes onto
  the body's root over what the body says; the use's children go where the body's `slot`
  is. A mistake inside names the body's line and the use's.
- **`each item in list`** builds its block once for each element of a model list, and
  `{item.field}` reads it; **`if name`** builds its block when the value is truthy. Each
  sits after a hidden anchor; when the model key its path starts with changes, what follows
  the anchor is built again and nothing else.
- **`each row in rows height=24`** is virtualized: inside a scroll box only the rows in view
  and a screenful each side are built, with spacers the height of the rest (rows and the
  parent's gap); scrolling builds the newly visible and lets the gone go, as a region is
  built again. Every row is the height given. Outside a scroll box, or in an overlay, it
  builds every row.
- **`each row in rows height=24 count=@total from=@first -> view`** is sparse: it lays out
  and scrolls as if `count` rows were there, the model's `rows` holding only rows
  `[from, from + #rows)`. A row it builds that the model does not hold is the block's
  `placeholder { ... }` child, at the same height (one, taking only children; the check
  refuses it anywhere else). When the rows it builds change it says
  so once: `KromeView{screen, event, first, count, total}`, and the screen's
  `on.view(first, count, total)`; the owner puts those rows in the model (the list and
  `from`), a tick or two later as it likes. `count` and `from` are numbers or `@keys`; a
  change to either, or to the list, builds the rows in view again, once a frame and before
  layout, and leaves the scroll. A row whose value did not change (the same fields,
  whatever element of the list it now is) is not built again: its nodes are moved into
  place, and what reads the model through them reads its new element. A row with an
  `each` or an `if` inside is always built.
- **`if tab=rules`** is built while the model's value there is that (a tab's page).
- **In a definition's body**, `{@}` in a text is its use's binding as the model shows it,
  and `@@` as a property's value binds the property to it (`def progress { box w=@@ }`).
- **`@name`** binds a node's `selected` state to the model; a press flips the value before
  the event's handler runs. **`@name=value`** binds by equality (radio buttons, tabs): the
  node is selected while the model's text there is `value`, and a press writes `value`. Lua
  writes it in one string, `bind = "mode=fast"`.
- **A property bound to the model**: `w=@left`, `bg=@item.tint`, `opacity=@fade` (Lua
  writes `w = "@left"`). Set from the model when built and again when the key changes, with
  no rebuild. A number is a number, a boolean 0 or 1, a string read as markup's values are
  (`"40%"`, `"10..90"`, a color), a list of up to four numbers; a value the property does not
  take is its error. Tokens are not looked up in model values.
- **Percent sizes**: `w=40%`, `h=100%`, of the parent's inside. In a parent that hugs, a
  percentage hugs its content (the parent's size would depend on it).

**Lua.** Krome holds a Lua state of its own (the engine's allocator and math; no files).
A screen is a script returning its tree, or `{ root, model, on, uses }`; or a `.kimb`
screen whose `script` lines name Lua files returning `{ model, on }`, run in order in one
environment, their models merged and their handlers merged (an event handled twice is an
error naming both files). The helpers every script sees (`row`, `col`, `stack`, `box`,
`text`, `image`, `hit`, `spacer`) make nodes in the shape a `.kimb` holds: string keys are
properties, `true` is a flag, the array part is children and a content string, `id` and
`event` are what they say, `style = "a b"` its styles, and a state's name with a table
(or `looks = { hover = {...} }`) its look. `kim("file.kimb", "screen")` is a piece of markup
in a script's tree, built in that file's scope.

**A scroll from outside** (slice 9, KR44). `krome_scroll(e, screen, id, &v)` reads a scroll box's
offset, in logical pixels, and `krome_set_scroll(e, screen, id, v)` sets it, held to what there
is to see at the next layout: a session saves it at close and gives it back once the screen is
open again (`krome_ready`). `krome_scroll_to(e, screen, id)` moves the boxes a node is in so it
shows, as focus does (the row that is playing). A screen's Lua has the same as `scroll(id)`,
which returns x and y (nil for a node that does not scroll), and `scroll(id, x, y)`. Across a
rebuild or a reload the offset is kept by id, as before; across a close, it is the program's.

**Timers** (slice 8, KR35). `after(seconds, fn)` calls `fn()` once, that long from now;
`every(seconds, fn)` at that interval until `cancel(handle)`; each returns its handle, and
cancelling one that has gone does nothing. Every script and behaviour sees them (a
behaviour's timer is the screen's whose node it runs for). They run on the Frame cycle's
clock in `krome.pump`, before layout, and Krome asks the loop for a frame at the soonest due
(`engine_want_frame_at`): a 500 ms timer wakes an on-demand window twice a second and at no
other time. A hidden window runs no Frame cycle, and Krome asks nothing for a timer of a
screen in one: its timers wait, and one that came due while hidden fires once when the
window is seen, not once for each interval missed. A screen's timers go when it closes and
when its scripts run again (a reload). One that raises is cancelled, its error naming the
line it was set at. At most 256 a screen.

**The model** is a table the scripts see as `model`. Writing a key refills every text that
reads it (`"Saved {saves} times"`), sets every binding on it, and rebuilds every `each` and
`if` on it; a list changed in place says so with `changed("key")`. C++ writes scalars with
`krome_set` (a `KromeSet` event) and lists and tables with `krome_set_doc` (KBOR). Each is
applied by the pump in the next frame's Frame cycle and asks for that frame, so a window
that draws only when asked shows it, once. A string of any length arrives whole: past the
event's `KROME_SET_TEXT` bytes Krome keeps it beside the event (kind 3), still in order with
the other sets; a text that reads it shows all of it. A frame's `krome_set_doc` documents
are applied first, in their own order, then its `krome_set` values in theirs: a document and
a set of the same key in one frame leave the set's value, whichever was made first.

**Events.** A press goes to the nearest node with an event, a binding or a `hit`, captured
until the release; a release over it flips its binding, runs the screen's handler
(`on.save(id, value)`) and emits `KromeEvent{screen, node, event, value}`. A script emits
its own with `emit(name, value)`. Krome is cosmetic: none of it is hashed, and its events
are traced (`--trace-events`).

**Overlays.** `open_overlay(tree, { anchor = id, side = "below", modal = false, dim =
color })` opens a subtree over the screen (a table, or `kim(...)`), anchored to a node
(below, above, right, left, at the pointer), flipped and held inside the window. Input goes
top first. A light overlay closes on a press outside it, and the press goes no further; a
modal takes all input until `close_overlay()`; Escape closes the top one. A tooltip
(`tooltip="..."`, shown 0.6 s after the pointer rests on the node, in std's `tooltip` style)
is an overlay the pointer goes through, which neither Escape nor `close_overlay()` closes; it
goes when the pointer leaves or presses. The right button fires the nearest `context=event`
under it, to the handler as `(id, x, y)` (logical pixels) and in `KromeEvent`'s `x` and `y`. An overlay is a
tree of its own and inherits nothing from the screen under it.

**Behaviours.** A node names one (`behave=slider`), and the pointer and the keys go to it as
calls: `press(w, x, y, button)`, `drag(w, x, y)`, `release(w, x, y)`, `wheel(w, dy)` and
`key(w, name, mods)` (true when taken), `focus(w, on)`, `hover(w, on)`; x and y in the node's
own logical pixels, `name` a key's lowercased (`"left"`, `"enter"`, `"a"`), `mods` like
`"ctrl+shift"`. `w` is the instance: `id`, `rect`, `lo`/`hi` (a range written on the node or
its use, `slider @v 1..99`), `step`, `path` and `value` where it is bound, `focused`,
`state` (a table kept for the node while its id lasts), and `w:set(v)`, `w:emit(event,
value)`, `w:open(tree, opts)` (an overlay anchored to it). A prelude's `script` lines run
once per Lua state, in an environment of their own, before any screen that uses it is
built; what they return is a table of behaviours by name. C++ registers one with
`krome_behaviour(e, "name", KromeBehaviourDesc{...})`: the same calls on a `KromeWidget&`,
with a `state` blob of `state_size` bytes. A name registered both ways is an error at the
second. A behaviour's node takes its own presses: its release fires no event of its own.
Its parts (`part=thumb` under it) show its pointer state (engine slice 16, KR56): a part's
`pressed` look while the behaviour is pressed, whether or not the pointer is on the part (a
dragged thumb), its `hover` while it or the behaviour is hovered.
Two more calls draw and choose: `update(w)` when the node is built and whenever its bound
key changes, to draw its parts (`w:part(name, prop, value)` on a descendant marked
`part=name`, a boolean value setting or clearing a flag; it never writes the model); and
`pick(w, id, value)` when a node in an overlay it opened is fired (true: taken), with the
node's `@key=value` value, else its id, else its first text. `w:open_slot([style])` opens
the children its definition's use was given (a dropdown's options; a body whose root has a
behaviour needs no slot for them) below it, at least as wide; `w:close()` closes what it
opened; `w:focus_next(delta)` moves the focus through what is focusable there, and the keys
the focused node there does not take come to the behaviour; `w:focus([keyboard])` takes the
focus back. `w:set` writes tables too (a tree's open set).

What a behaviour is told of its own (slice 9, KR36a to KR36c): `w.params`, the parameters its
definition's use gave it, by the names the definition declares (`def pathslider p0 p1 p2`,
used as `pathslider p0="0,1"`), each the text given and "" for one left out;
`w:part_rect(name)`, a part's `{x, y, w, h}` as last laid out, in the window as `w.rect` is (nil
for no such part); and `w:prop(prop, value)`, the node's own property or flag, as `w:part` sets
a part's. `update(w)` also runs once after a screen's first layout, so one that places by
pixels is right from the first frame. C++ has `param(name)`, `part_rect(name, &r)` and `prop`.
std's `dial` with no `part=face` child turns its own frames (`image "knob.png" frames=32
behave=dial @v 0..100`).

**The keyboard.** Any focusable node can have the focus: an edit, a `hit`, anything with an
event, a binding or a behaviour, or `focusable`; never `nofocus`, nor what is disabled or
hidden. A press gives it; Tab and Shift+Tab move it in document order (`taborder=N` sorts
first, lower first), through the focus's screen (or the top one), a modal's only while one
is open; an edit with `tabs` keeps Tab. What has the focus takes its `focused` look: an edit
always, anything else only when Tab brought it (a pressed button grows no ring). Space and
Enter fire what has the focus, unless its behaviour takes the key; Page Up and Down, Home and
End move the scroll box it is in. A modal opening takes the focus from what is under it.
**Shortcuts**: `key="mod+s"` (`mod` is Command on a Mac, else Ctrl; `ctrl`, `shift`, `alt`,
`cmd`, then a key by its name) fires the node's event from anywhere in the top screen, a
modal's only while one is open, unless an edit has the keyboard and the key has no modifier
(it is typing). A disabled node's shortcut does nothing. An edit with `secret` is drawn as
bullets, never copied or cut, and a double press in it takes it all.

**The Frame cycle.** Krome's systems run in `Phase::Frame` (docs/design/cycles.md): once
before each frame drawn, never in a tick, so nothing Krome does is in a replay. Presses,
releases, the wheel and Escape arrive as events, so a click between two frames is kept.

**Drawing.** `krome.paint` lays out what changed and paints the screens of each
layer into one `UiList` (`korvid/render/ui.h`): a box per node with a background, border,
shadow or image, a glyph per character from the asset font at the size times the scale,
clips for `clip` and `scroll`. A scroll box draws its bars over its content while the
content is longer than it is (the look's `scrollbar-color`, `scrollbar-track`,
`scrollbar-size`; std's `scrollbar` style); a press on the thumb drags it, on the track
pages, and the box keeps the keyboard where it was. A layer whose screens did not change is not painted and
not handed over; a still screen costs nothing. A list is handed over in the Frame cycle of
the frame that draws it, so it asks for no frame of its own: what changed the screen asked
already (a set, an asset landed, input). A transition mid-way asks for the next frame.

## Using it

```
// assets/form.kim
use "krome/std"
script "mygame/form.lua"

screen form {
    col [page] pad=16 gap=8 {
        field "Name" "{name}"
        checkbox "Wrap" @wrap
        row gap=8 {
            button "Save" id=save -> save
            button "Quit" id=quit -> quit [danger]
        }
        each item in assets {
            text "{item.name}"
        }
        if dirty { badge "unsaved" }
    }
}
```

```lua
-- assets/form.lua
return {
  model = { name = "Rowan", wrap = true, dirty = false, assets = { { name = "a.png" } } },
  on = { save = function() model.dirty = false end, quit = function() emit("quit") end },
}
```

```cpp
Name form = krome_open(e, "mygame/form.kimb", "form");
krome_set(e, form, "name", "Ada");
krome_theme(e, "light");
for (const KromeEvent& ev : ctx.received<KromeEvent>()) if (ev.event == name_intern("quit").hash) ...
```

A screen can still be all Lua (`krome_open(e, "mygame/form.lua")`, slice 1's way).
`examples/kromedemo` is a whole screen both ways: `form.kim` and `form_lua.lua` draw the
same pixels; `--demo` clicks through it and checks the model.

## Quick reference

Header `korvid/krome/krome.h`:

| name | kind | what |
|---|---|---|
| `krome_open(e, file, screen, layer, window)` | function | the screen of a `.kimb`, named `"<file>#<screen>"`, in a window (the main one when left out) |
| `krome_open(e, script, layer, window)`, `krome_open_source(e, name, source, layer)` | functions | a screen from a script; its name |
| `krome_close`, `krome_ready`, `krome_tree`, `krome_find`, `krome_find_rect` | functions | the screen and its nodes |
| `krome_scroll(e, screen, id, &v)`, `krome_set_scroll(e, screen, id, v)`, `krome_scroll_to(e, screen, id)` | functions | a scroll box's offset read and set by id; the boxes a node is in moved so it shows (KR44) |
| `krome_set(e, screen, key, value)`, `krome_set_bool`, `krome_set_doc(e, screen, key, kbor, size)` | functions | a model value from C++, a string of any length; a list or table as KBOR |
| `krome_model_text(e, screen, key)`, `krome_model_text(e, screen, key, out, cap)` | functions | a model value as text shows it, whole at any length; a dotted path (`sel.key`) as a text reads one. The second copies into a buffer and returns the whole length (KR43) |
| `krome_press(e, screen, id)` | function | a node's binding and event, as a press would fire them |
| `krome_theme(e, name)`, `krome_current_theme(e, screen)` | functions | every screen in a theme; the one a screen is in |
| `krome_provide(e, path, data, size)` | function | a file's bytes from memory, in place of reading it; given again, a reload |
| `krome_provided(e, path, &size)` | function | what was given for a path, Krome's copy, or null: for a check made outside Krome that must see what it would load (`krome_dir`) |
| `krome_errors(e)`, `krome_clear_errors(e)` | functions | the latest mistakes, with files and lines |
| `krome_settled(e)` | function | nothing loading, fonts in, every change painted, no strip mid-play (but one that plays for ever) |
| `krome_viewport(e, w, h, scale)` | function | the view's size without a window |
| `krome_stats(e)` | function | layouts, paints, lists handed over, events, errors, regions and nodes rebuilt |
| `KromeEvent`, `KromeSet` | events | out and in |
| `KromeDragged` | event | out: a `grip=drag` node dragged, the pointer's travel on the desktop (slice 13, KR42) |
| `KromeView` | event | out: which rows a sparse each built (`first`, `count`, `total`) |
| `krome.pump`, `krome.input`, `krome.paint` (Frame) | systems | documents, scripts, rebuilds and model values; the pointer; layout and paint |
| `/krome` | CLI mount | `ls` screens and named nodes, `print` a tree or a node, `patch NODE PROPERTY VALUE...` |

Header `korvid/krome/tree.h` (slice 8's additions; the tree and layout are described above):

| name | kind | what |
|---|---|---|
| `KromeEdge`, `krome_parse_edge(text, out)` | struct, function | a stack child's edge: a fraction of the parent's inside and a distance; `"10"`, `"33.3%"`, `"100%-40"` |
| `KromeMaskMatch` | enum | what part of a shared mask a node is: `Color`, `Value`, `Index` |

In Lua: the helpers (and `edit`, with `bind = "key"`), `model`, `emit(name, value)`, `after(s, fn)`, `every(s, fn)`, `cancel(h)`, `scroll(id[, x, y])`,
`open_overlay(tree, opts)`, `close_overlay([id])`, `theme(name)`, `changed(key)`, `kim(file, screen)`.

Properties: layout `w`, `h` (a number, a percentage, `hug`, `fill`, a range), `pad`, `gap`,
`dir`, `anchor`, `l`, `t`, `r`, `b` (a stack child's edges), `x`, `y` (its offset), `scroll` (`x`, `y` or `xy`), `tooltip`, `context`, `behave`, `taborder`,
`key` (a shortcut), `step`, `range` (Lua's form of a node's `1..99`), `arrived` (an event), `marquee`, `marquee-step`, `marquee-mode`, `marquee-gap`, `marquee-pause`, `mask`, `mask-color`, `mask-value`, `mask-index`; an edit's `placeholder`,
`change`, `blur`; `cursor`; `grip` (`move`, an edge or corner by compass point, `none`); any of them `@key` (bound to the model); look `bg`, `bg2` (a gradient to it), `angle`, `radius` (one, two
or four), `border`, `border-color`, `shadow` (x y blur [spread]), `shadow-color`, `color`,
`opacity`, `font`, `size`, `line-height`, `image`, `region` (x, y, w, h), `fit` (`stretch`,
`natural`, `tile`, `slice`), `slice` (one border or four), `frames`, `frame`, `frame-at`,
`fps`, `loops`, `gain` (one or three), `hue` (degrees), `saturation`, `tint`, `caret-color`, `selection-color`,
`scrollbar-color`, `scrollbar-track`, `scrollbar-size`, `transition` (seconds: the node's
colors and opacity ease to what its look resolves to whenever that changes, by state,
selection, theme or a bound value, on the Frame cycle's clock, turning around from where they
are when interrupted; and its `w`, `h`, `x`, `y`, `l`, `t`, `r`, `b` ease likewise when a
binding or a behaviour's `w:part` changes them, laid out each frame while they move, never
when layout itself moves the node). `arrived=NAME` fires NAME once its sizes and offsets reach
where the latest change sent them (`on.NAME(id)`, and `KromeEvent`); at once, with no
transition.
**Text that scrolls** (slice 8, KR37). A one-line text (`nowrap`) wider than its rect moves
instead of being cut with `marquee=30` (logical pixels a second): looped, its start following
its end after `marquee-gap` (40), or `marquee-mode=bounce`, end to end; `marquee-step=8` moves
it that many pixels at a time; `marquee-pause=1.5` rests it at each end and before it starts.
It is clipped to its inside. A text that fits does not move and asks for nothing; one that
moves asks for its next frame when it will next be a whole pixel (or a step) further, so 30
pixels a second at scale 1 is 30 frames a second, and only while some of its rect, clipped by
its ancestors, can be seen in a window that is seen. Hidden, it starts again from its rest
when shown; its text changed, likewise. The flag `marquee-drag` lets the pointer drag it; it
moves on from where it was left when released. Anywhere but a one-line text, `marquee=` is an
error.

**Masks** (slice 8, KR33). A press, a hover and a tooltip go by a node's shape, not its
rect, two ways. The flag `mask-alpha` on an image node: a point is in it only where its
image's alpha there, through its region, frame and fit, is over a half, so a press on a round
button's clear corner falls to what is under it. A shared mask: `mask="skin/map.png"` on any
node stretches that image over its rect for the nodes inside, and each says which part is its
own, `mask-color=#ff0000` (its colour there, exactly), `mask-value=12` (its red channel, for a
mask that numbers its regions as greys) or `mask-index=12` (a palette PNG's or BMP's index, as XMPlay
draws its maps); such a node is hit where the mask matches, whatever its own rect, and needs
no size. Each mask is read as a blob and decoded by the image module into bytes Krome keeps,
one copy a path however many nodes name it (an image's own alpha alone, a byte a pixel, for
`mask-alpha`: the asset module keeps no pixels once a texture is up, so that is a second
decode). Asked for when its node is first painted; until it lands, a `mask-alpha` node is its
rect and a mask's share is nowhere. A share with no `mask=` above it, and `mask-alpha` on
what is not an image, are errors. Capture, the release and Tab follow the node as before;
the window's grips still see rects.

**A drag past the window's edge.** A press is heard to its release wherever the pointer goes.
One kind of window cannot give that: SDL's own frame on GNOME's Wayland cuts a drag that crosses
it, and the pointer has to be held inside instead. What was pressed decides whether it is (engine
slice 18, KR73): yes for what has a drag (a slider, a dial, a splitter, a table's column or any
behaviour with a `drag`, a scrollbar, a text's selection, `marquee-drag`, `grip=drag`), no for a
button, a `hit` or nothing. `hold` on a node says yes though it has none, `nohold` no though it
has. A drag cut there is a release just outside the window, so never a click. On every other
window and platform neither word does anything: the pointer goes free.

**Screens that share a window** (engine slice 18, KR69). A node is hit on its whole rect, and a
screen's root is the window, so the topmost screen takes every press. The flag `passthrough`
lets the pointer through a node wherever none of its children is hit: to what is behind it, and
through a root to the screens below. So two screens can each draw a part of one window and each
take the presses, hovers and wheel on its own. A modal overlay still hides what is under it, and
the topmost screen keeps the keyboard. With an event, a binding, a behaviour, a grip, `scroll`
or `marquee-drag`, or on a hit or an edit, it is an error: the node could never be pressed. A
plain root, without it, still takes a press on its background, as a screen over another should.

A share's computed look (`gain`, `hue`, `saturation`: `hover { gain=1.2 }` on a masked
button) applies only where the mask is its own: Krome uploads the mask once as the renderer's
texture, its bytes as they are (a palette's indexes in red), and the box carries its slot, its
rect and the key (`UiBox::mask`). The texel drawn elsewhere is as it was; while the mask is
not in, the look applies nowhere.

**Images and shapes.** `image="hero.png"` draws a texture. A path ending `.svg` (or
`.kshape`) draws a shape: the svg module's cook of it, rasterized by patherizer at the node's
pixel size (logical size times the scale), measured at its view box unless `w` or `h` says
otherwise. A one-colour shape (every paint `currentColor`, as std's icons are) is rasterized
once, white, and tinted by the node's `color` times its `tint`, so hover, themes and
transitions recolour it without drawing it again. A shape with colours of its own is
rasterized with `currentColor` as the node's `color`; while that colour eases, the two ends'
pictures cross-fade. Pictures are kept in 1024 x 1024 pages by shape, size and colour (a
shape past 512 pixels has its own texture, and those are kept to 64 MB; past 8 pages the one
used longest ago is cleared). A shape of more than 256 x 256 pixels is rasterized on a task
worker of the platform's I/O queue: its node draws nothing until it lands, or, when the same
shape is already drawn at another size or colour (a window being resized), that picture
stretched; `krome_stats` counts the jobs. A path bound to the model (`image=@n.arrow`) may be `""`: no image. An image that
fails to load draws nothing and does not hold a screen unsettled. An image's string is its
path: `image "skin/buttons.png"` is `image image="skin/buttons.png"`, read where it is written
(kim's README: `skin/buttons.png` beside the `.kim`). A document's name is its place in the tree
(`krome_open(e, "kromedemo/form.kimb", ...)` and a script a `.kimb` names absolute are one file).

**Pictures** (slice 7). `region=x,y,w,h`, in the file's pixels, draws that part of a texture:
a sheet's cell. It is a look's, so a state moves it (`hover { region=60,0,20,20 }`, written in
`.kim` among the node's children, or in a style), and a node with one measures as the
region, before its file is in. Every sample is held half a texel inside it, so linear
sampling never reads the cell beside it. A region past the file's edge is an error naming
both sizes, once, when the texture lands, and the image draws nothing. One texture serves
every node cut from it. Shapes take no region. The flag `pixel` samples a node's images,
and those of everything under it, nearest: a skin's pixels stay square at any scale. It is
the one flag that inherits; a skin sets it at its root.

`fit=` says how an image fills a rect that is not its size: `stretch` (the default) over
it; `natural` at its own size times the window's scale, placed by the node's alignment
(`center`, `bottom`, ...), clipped to the rect; `tile` repeated from the rect's top left, the
last row and column cut, as one box (the shader wraps the sample, so a large rect of a small
tile costs nothing more); `slice` stretched between fixed borders, `slice=8` or left, top,
right, bottom in the file's pixels (`slice=` alone slices): up to nine boxes, the corners at
their own size times the scale, none where a border is 0, all shrunk in proportion in a rect
smaller than they are. Each applies to the region. Stretched or tiled, the image is the
node's own box (its `bg`, if any, multiplies it, as before); natural and sliced, the box is
drawn under the pieces and each piece is the `tint`.

**Strips.** `frames=N` makes the image (or its region) N frames of one size, down it, or
across with the flag `across`; the node measures as one frame. `frames=28,15` puts them at a
pitch (engine slice 16, KR55): the region is one frame, and each next is 15 pixels on, so a
sheet with something between its frames (Winamp's `volume.bmp`) is drawn as it is; without a
region a frame is one pitch. A pitch under the frame's size, or a last frame past the file's
end, draws nothing, said once as a region outside its file is. `frame=3` picks one from 0,
`frame-at=0.5` one by a fraction (0 the first, 1 the last), both held inside the strip and
either bound (`frame-at=@level`: a knob of 64 states following the model, with no rebuild).
`fps=10` plays it from where it is on the Frame cycle's clock, `loops=2` times (0, the
default, for ever), resting on its last frame; a strip that comes to rest fires its node's
event once (`-> done`), after the paint. They are a look's, so `hover { fps=12 }` plays on
hover. A playing strip asks for a frame when its next one is due (`engine_want_frame_at`),
so a window paced on demand wakes for each frame and no more; one still or at rest costs
nothing. Its place is kept by node, as a transition's is: a play begins when it is first
painted so, or when what it plays changes (the image, the rate, the loops, its still
frame), and is forgotten when the node is not painted (hidden) or its tree is built again.
`krome_settled` waits for a strip that plays a number of times to rest.

**Bitmap fonts.** `font="skin/digits.kbf"` is a font that is a picture (the asset module's
`.kbf`: an image of cells of one size, a character each), measured and drawn by a text node
as any font is, `{name}` filled. Its size is the cell's height, so `size=26` draws a 13-pixel
cell twice its size; under `pixel` its glyphs are sampled nearest. A text's `color`
multiplies it: a white font takes the theme's colours, a coloured one is drawn under
`color=white`. A `.kim` may write one inline, `font digits { image="skin/digits.png"
cell=9,13 chars="0123456789:" missing=" " advance=8 }`, and a node names it `font=digits`
(a font of the scope wins over a path spelled the same; a theme's token is resolved first).
Without `missing` a character the font lacks draws nothing and takes no room.

**A look computed from the pixels.** `hue=30` turns an image's hue by degrees, `saturation=0.5`
sets its saturation (0 grey, 1 as drawn, above 1 more), and `gain=1.2` (or one a channel,
`gain=1.2,1.1,1.0`) multiplies each channel, held at 1: applied to the texel, in that order
and in linear light, before the tint. They are a look's, so `hover { gain=1.2 }` brightens a
button with no second image, `transition` eases them with the colours, and a theme's token
can be one (`theme ember { skin-hue=40 }`, `hue=skin-hue`), so `krome_theme` recolours every
image that names it. They apply to the node's whole rect (a mask is slice 8's).

**Icons** (`krome/icons/<name>.svg`): Material Symbols, Outlined, weight 400, 20 px (Apache
2.0, `icons/LICENSE`; the list and the pinned commit in `icons/README.md`): `check`,
`remove`, `expand_more`, `expand_less`, `chevron_left`, `chevron_right`, `arrow_drop_down`,
`arrow_right`, `close`, `add`, `search`, `menu`, `arrow_upward`, `arrow_downward`, `info`,
`warning`, `error`, `folder`, `draft`, `settings`, `refresh`. std draws the checkbox's check
and the dropdown's arrow with them; a tree's model names its arrows (kromedemo's gallery and
kromescreens do). They are drawn on a 20 px grid: 20 is their size, and smaller is scaled.

Flags: `fill`, `clip`, `scroll`, `disabled`, `selected`, `hidden`, the alignments,
`subpixel`, `nowrap`, `multiline`, `readonly`, `focusable`, `nofocus`, `secret`, `tabs`,
`pixel` (inherited), `across`, `marquee-drag`, `mask-alpha`, `passthrough`, `hold`, `nohold`. The
vocabulary is fixed (`modules/kimb`); `prop name type` in a prelude types a definition's
parameter.

**The dial** (slice 8, KR36). `dial @volume 0..100 { image "skin/knob.png" part=face frames=32 }`:
std's behaviour `dial` sets its face's `frame-at` from the value, and a press or a drag sets
the value by the pointer's angle about its middle, through 270 degrees from bottom left to
bottom right; the keys and the wheel are the slider's. The face is the use's child, so any
strip will do. A slider along a curve is not in std: `examples/kromedemo/assets/skinkit.lua`
has one, written in Lua.

**Names are not tokens.** A node's `part`, `behave`, `arrived`, `change`, `blur`, `context`,
`cursor`, `grip`, `key` and `marquee-mode` are taken as written, never as a theme's token:
std's theme has `thumb` and `knob`, which are good names for parts too.

**`krome/std`** (`assets/std.kim`): themes `dark` (first, so a screen starts in it) and
`light`; `row`, `col`, `stack`, `spacer`, `separator`, `label`, `heading`, `field`, `badge`,
`button` (and `[danger]`), `checkbox` (bind it: `checkbox "Wrap" @wrap`), `input` and
`textarea` (bind them: `textarea @notes placeholder="Notes"`), `password` (a `secret`
input), `menu-item`, `panel`; and slice 4's, their behaviours in `assets/std.lua` (std.kim's
`script` line):

| widget | written | does |
|---|---|---|
| `slider` | `slider @level 0..100 step=5` | press, drag, arrows, Page Up/Down, Home/End, wheel; update draws fill and knob, each only where its part is there. Its parts: `fill`, `run` (the row the knob runs in), `lead`, `knob`, whose laid-out width the value runs over less (engine slice 16, KR56) |
| `dial` | `dial @vol 0..100 { image "knob.png" part=face frames=32 }` | the face's frame follows the value; the pointer's angle sets it (slice 8); the slider's keys and wheel |
| `progress` | `progress @done` | a bar `done` wide (`"40%"`) |
| `radio` | `radio "Fast" @mode=fast` | `@key=value` |
| `dropdown`, `option` | `dropdown @kind { option "sound" id=sound ... }` | opens its options below it; the pointer, or the arrows and Enter, pick one (its id, else its label) |
| `tabs`, `tab` | `tabs { tab "Rules" @tab=rules ... }`, pages `if tab=rules { }` | `@key=value` |
| `tree`, `tree-row` | `tree { each n in nodes height=22 { hit [tree-row] -> toggle { box w=@n.indent image=@n.arrow ... } } }` | the screen's handler opens and closes, and names the arrow icon |
| `table`, `table-head`, `column`, `cell` | `column "Name" id=col_name @widths.name`, `cell w=@widths.name { ... }` | a press fires `sort` (the column's id), a drag of its edge sets its width |
| `splitter` | `row { scroll-view w=@split ... splitter @split ... }` | a drag (or the arrows) sets the first pane's width |
| `menu-bar`, `menu-title` | `menu-bar { menu-title "File" { menu-item "Open" id=open } }` | opens its items; an item's id is the event it fires |
| `context-menu` | a style: `open_overlay(kim(...), { side = "pointer" })` from a `context=` handler | |
| `dialog` | `dialog "Rename" { ... }`, opened modal | Cancel (Escape) fires `cancel`, OK (Enter) `ok` |
| `scroll-view` | `scroll-view { ... }` | the kernel's bars in std's look |

Focus rings (`focused { border-color=ring }`) show when Tab brought the focus. Styles `page`,
`menu`, `context-menu`, `panel`, `list`, `list-row`, `scrollbar`, `tooltip`. A game's own
`def` or `style` of the same name wins, and its `theme dark` overrides the tokens it names.

## Behaviour worth knowing

- **A grip is a rect.** A drag area shaped like a mask is its bounding rects; a grip
  inside a scroll box is clipped to it. Where the window takes no grips (Win32 until slice
  13's third milestone, a phone), a node with a grip still takes no press, and nothing moves.
- **A bare `fill` is along the parent's direction.** A row in a column fills its height
  with `fill`, its width only with `w=fill`.
- **One node to a line** in markup; `row { text "a" slot }` is a text with a flag `slot`.
- **A token wins over a literal spelled the same**, and a word that is neither is an
  error naming the theme.
- **Definitions are expanded at load**, every time a screen is built: a prelude swapped
  since the screen was cooked is the one used.
- **`scroll` alone scrolls along the box's direction**; `scroll=x`, `y` or `xy` say which. The
  wheel moves the nearest box under the pointer that goes its way (a row's takes it across),
  Shift+wheel and a horizontal wheel across. A stack does not scroll.
- **A list changed in place is not seen**: assign it again, or `changed("key")`.
- **Overlay texts are filled once**, when the overlay opens; the model does not refill them,
  and an each or if in one is built once.
- **A rebuilt region leaves dead nodes** in the tree's array; past as many as live ones,
  the tree is built whole again. Scroll offsets survive a rebuild by id.
- **`return col { ... }` is a tail call**, which Lua gives no line: such a node takes its
  first child's.
- **One node has the keyboard** across every screen: an edit, or anything focusable.
- **No shaping** beyond kerning, left to right only.
- **Screen scripts cannot `require`** another file; a `.kimb` screen takes several scripts.
- **A timer is for what is drawn.** It waits while its window is hidden, so a script that
  counts on one for anything else (a save every minute, a socket's keepalive) is wrong to:
  that is the program's, in its own system.

## Not in this module

The parser (`modules/kim`) and the document's meaning (`modules/kimb`), which this links;
paragraphs and the edit buffer (`modules/typeset`); fonts and their pages (`modules/asset`);
typed text, composition, the clipboard and the cursor (`modules/platform_hid`). The widget
set and focus order (slice 4), vector shapes (5). Noticing that a file changed is
goldberg's (slice 6): Krome reloads what the asset module rebinds.
A tool with a window is the frame loop with the tool's work in the Work cycle
(`kromedemo --work`).
