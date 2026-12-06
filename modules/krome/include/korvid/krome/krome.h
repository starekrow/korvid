// Korvid krome: screens as Lua scripts, a model, and named events (docs/PRDs/Krome-Slice-1-PRD.md,
// "Lua, the model and events"). Krome holds one Lua state of its own; nothing outside it
// touches its tables. What crosses in or out is an engine event: KromeEvent out, KromeSet in.
//
//   Name form = krome_open(e, "kromedemo/form.lua");   // read and run when the I/O lands
//   krome_set(e, form, "player", "Rowan");              // arrives as a KromeSet; {player} in text follows
//   // a system:   for (const KromeEvent& ev : ctx.received<KromeEvent>()) if (ev.event == name_intern("save").hash) ...
//
// A screen script runs in an environment of its own (its globals over the shared ones) and
// returns its tree, or a screen table: { root = tree, model = { initial values }, on = {
// event = function(id, value) ... end } }. The tree is built with the helpers every script
// sees (row, col, stack, box, text, image, hit, spacer), in the shape .kimb will decode to:
//
//   return { model = { name = "?" }, on = { save = function(id) model.saved = true end },
//            root = col { pad = 12, gap = 8, text "Name: {name}",
//                         hit { id = "save", event = "save", text "Save" } } }
//
// after(seconds, fn), every(seconds, fn) and cancel(handle) are timers on the Frame cycle's
// clock (Krome slice 8, KR35). They wait while their window is hidden, firing once when it is
// seen: they are for what is drawn (a blink, a marquee), never for work that must happen on
// time (a save, a keepalive), which is the program's own.
//
// Krome is cosmetic: none of its state is hashed, and its events are traced, not hashed.
#pragma once
#include "korvid/core/name.h"
#include "korvid/kimb/kimb.h"
#include "korvid/krome/module.h"
#include "korvid/krome/tree.h"

namespace kv {

struct Engine;


// Out: a node's event fired (a press, or the script's emit). Name hashes; node is the id, 0
// when the node has none or the script emitted it.
// x and y: where the pointer was, logical pixels in the window, for a right-button `context`
// event (0 for the rest).
struct KromeEvent { u64 screen; u64 node; u64 event; f64 value; f32 x = 0.0f, y = 0.0f; };

// Out: a `grip=drag` node pressed and dragged (slice 13, KR42): its screen and id, the window
// it is in, and the pointer's travel since the press in desktop pixels (HostWindow::position's
// units), which stays true while the program moves the window under the pointer. `phase`:
// 0 the press, 1 a move, 2 the release. The program moves the window to where it was at the
// press plus (dx, dy), snapping as it likes.
struct KromeDragged { u64 screen; u64 node; f32 dx, dy; u8 window; u8 phase; };

// Out: which rows a sparse each (`each row in rows height=24 count=@total from=@first ->
// view`) has built, when that changes: rows [first, first + count) of `total`, those in view
// and a screenful each side. The screen's owner puts those rows in the model (the list and
// `from`); until it does they are the block's placeholder. event: the name after `->`, a
// hash (0 when the each names none). A screen's Lua sees it as on.<event>(first, count, total).
struct KromeView { u64 screen; u64 event; u32 first; u32 count; u32 total; u32 pad; };

// In: a model value from outside. kind: 0 a number, 1 a boolean (number 0 or 1), 2 a string
// (text, up to KROME_SET_TEXT bytes, NUL-terminated if shorter), 3 a longer string: krome_set
// keeps it whole in Krome, `number` says which, and `text` holds its first bytes (for the
// trace and the CLI). A 3 is krome_set's alone: one made by hand finds nothing. So krome_set
// takes a string of any length; a KromeSet made by hand holds KROME_SET_TEXT bytes.
constexpr u32 KROME_SET_TEXT = 56;
struct KromeSet { u64 screen; u64 key; f64 number; u32 kind; u32 pad; char text[KROME_SET_TEXT]; };

constexpr i32 KROME_DEFAULT_LAYER = 100;

// Opens the script at an asset path as a screen named by that path, read through the I/O
// queue and run when it lands. Opening a name already open replaces it. `window` is the
// window it is in, its HostWindow::id (0, the main one, when left out; another is opened
// with frameloop_open_window): laid out at that window's size and scale, hit by the pointer
// in it, painted on its surface. The keyboard is one node across every window.
Name krome_open(Engine& e, const char* script, i32 layer = KROME_DEFAULT_LAYER, u32 window = 0);
// The screen named `screen` in a .kimb at an asset path (docs/PRDs/Krome-Slice-2-PRD.md):
// the file and the preludes it uses read through the I/O queue, its `script` lines read and
// run, its tree built once all are in. Its name is "<file>#<screen>".
Name krome_open(Engine& e, const char* file, const char* screen, i32 layer = KROME_DEFAULT_LAYER, u32 window = 0);
// Bytes for an asset path that Krome takes instead of reading it: a .kimb, a prelude, a
// script. Copied. For tests, and for a game that compiles its own markup (the kim module).
void krome_provide(Engine& e, const char* path, const void* data, usize size);
// What was given for a path (krome_provide's latest), Krome's copy: null when nothing was. For a
// check made outside Krome that must see the documents it would (krome_dir's).
const void* krome_provided(Engine& e, const char* path, usize* size);
// Every screen in this theme, from the next frame: its looks resolved again from the
// documents Krome keeps, nothing read again. Null: each screen's first theme.
void krome_theme(Engine& e, const char* theme);
// The theme a screen is in; null while it loads, or when its scope has none.
const char* krome_current_theme(Engine& e, Name screen);
// Nothing is loading, every font and image a screen asked for is in, every screen has been
// laid out and painted since it last changed, and every strip that plays a number of times
// has come to rest (one that plays for ever is not waited for): what a picture of it should
// wait for.
bool krome_settled(Engine& e);
// The mistakes found loading and building screens, with their files and lines (the latest
// KV_KIMB_MAX_ERRORS; all are counted in KromeStats::script_errors and logged).
const KimErrors* krome_errors(Engine& e);
void krome_clear_errors(Engine& e);
// The same from a source in memory (copied), under a name of the caller's.
Name krome_open_source(Engine& e, const char* name, const char* source, i32 layer = KROME_DEFAULT_LAYER);
void krome_close(Engine& e, Name screen);
// Its script has run and its tree is built (false while it loads, and when it failed).
bool krome_ready(Engine& e, Name screen);

// Model values from C++: each an event, applied by Krome's pump in the next frame's Frame
// cycle, in the order they were set; each asks for that frame (engine_want_frame). A string of any length: past KROME_SET_TEXT it is kept whole
// beside the event (kind 3), still in order with the other sets.
void krome_set(Engine& e, Name screen, const char* key, f64 value);
void krome_set(Engine& e, Name screen, const char* key, const char* value);
void krome_set_bool(Engine& e, Name screen, const char* key, bool value);
// A list or a table from C++: a KBOR document (JsonBuilder and kbor_write make one), set
// as the Lua value it decodes to by the pump. A frame's documents are applied in the order
// they were set, and all of them before that frame's krome_set calls, whenever those were
// made: a document and a set of the same key in one frame leave the set's value. An each
// over the key is built again.
void krome_set_doc(Engine& e, Name screen, const char* key, const void* kbor, usize size);

// Fires the node with this id as a press would: its Lua handler, then KromeEvent. False when
// there is no such screen or node, or it has no event. For tests, demos and the CLI.
bool krome_press(Engine& e, Name screen, const char* id);

// The screen's tree, for reading (layout, tests); null when it is not open.
const KromeTree* krome_tree(Engine& e, Name screen);
// A node by id; KROME_NONE when none.
u32 krome_find(const KromeTree& t, Name id);
// Where the node with this id is, in logical pixels, on the screen or the topmost of its
// overlays that has it. False when none does.
bool krome_find_rect(Engine& e, Name screen, const char* id, rect2* out);
// A scroll box's offset (KR44), in logical pixels, by its id, on the screen or the topmost of
// its overlays that has it: a session saves it at close and gives it back after open. A
// place set is held to what there is to see at the next layout; one set once the screen is
// built (krome_ready) and before its first layout waits for it. False when the id is no node
// yet, or a node that does not scroll.
bool krome_scroll(Engine& e, Name screen, const char* id, vec2* out);
bool krome_set_scroll(Engine& e, Name screen, const char* id, vec2 at);
// The scroll boxes the node with this id is in, moved so it shows, as focus moves them (the
// row that is playing). After a layout: before one, nothing has a place. False when none.
bool krome_scroll_to(Engine& e, Name screen, const char* id);

// A model value as text, as {key} shows it, whole whatever its length; "" when unset. `key`
// is a key or a dotted path ("sel.key"). Valid until the next call.
const char* krome_model_text(Engine& e, Name screen, const char* key);
// The same into the caller's buffer, cut to fit and NUL-ended; the whole length, as format
// returns it, so a caller whose buffer was too small knows (KR43).
u32         krome_model_text(Engine& e, Name screen, const char* key, char* out, u32 cap);

// The view's size when there is no window to ask (a test, a tool drawing off screen):
// physical pixels and the scale they are of logical ones. Once set, the window is not read.
void krome_viewport(Engine& e, f32 width, f32 height, f32 scale);

// ---- behaviours from C++ (docs/PRDs/Krome-Slice-4-PRD.md, "Behaviour, in Lua or in C++") ----
//
// A node names its behaviour (`behave=slider`); the pointer and the keys go to it as calls.
// Lua preludes return theirs from their scripts; a module registers one here. One name
// registered both ways is an error at the second. x and y are the node's own logical pixels.
//
//   KromeBehaviourDesc d;
//   d.press = [](KromeWidget& w, f32 x, f32, u32) { w.set(w.lo + (w.hi - w.lo) * x / w.rect.w); };
//   d.drag  = [](KromeWidget& w, f32 x, f32)      { w.set(w.lo + (w.hi - w.lo) * x / w.rect.w); };
//   krome_behaviour(e, "slider", d);

// The node a call is for: where it is, its range, its state, and its model value where it is bound.
struct KromeWidget {
    Engine* e = nullptr;
    Name    screen, id;      // the screen's name; the node's id (null when it has none)
    rect2   rect;            // logical pixels in the window
    f32     lo = 0.0f, hi = 0.0f, step = 0.0f; // its range (`1..99`; hi <= lo: none) and `step=`
    void*   state = nullptr; // the descriptor's state_size bytes, zero at first, kept while its id lasts
    bool    focused = false;
    u32     screen_id = 0, overlay = 0, node = 0; // where Krome finds it again

    f64         number() const;               // the bound value as a number (0 when it is not one)
    const char* text() const;                 // as text, as {key} shows it; valid until the next call
    void        set(f64 v);                   // the bound value written, and what reads it told
    void        set(const char* v);
    void        emit(const char* event, f64 value = 0.0); // as the screen's own event: its handler, then KromeEvent
    // A part under the node (`part=fill`) given a property, or a flag set or cleared.
    void        part(const char* part, const char* prop, f64 v);
    void        part(const char* part, const char* prop, const char* v);
    void        part_flag(const char* part, const char* flag, bool on);
    // The children its definition's use was given, opened as an overlay below it in a box of
    // `style`; their presses come to pick. close() closes what it opened.
    void        open_slot(const char* style = nullptr);
    void        close();
    void        focus_next(i32 delta); // the focus through what is focusable in what it opened
    // Its use's parameters, as its definition declares them (`def pathslider p0 p1 p2`), by
    // name: the text the use gave, null for one not declared (KR36a).
    const char* param(const char* name) const;
    // A part's rect, logical pixels in the window as `rect` is, as last laid out. False when
    // there is no such part (KR36b).
    bool        part_rect(const char* part, rect2* out) const;
    // The node's own property (KR36c), as part() sets a part's.
    void        prop(const char* prop, f64 v);
    void        prop(const char* prop, const char* v);
};

struct KromeBehaviourDesc {
    void (*press)(KromeWidget& w, f32 x, f32 y, u32 button) = nullptr; // button 1 the left
    void (*drag)(KromeWidget& w, f32 x, f32 y) = nullptr;   // the pointer moved while the press is held
    void (*release)(KromeWidget& w, f32 x, f32 y) = nullptr;
    bool (*wheel)(KromeWidget& w, f32 dy) = nullptr;        // true: taken (a scroll box under it does not move)
    bool (*key)(KromeWidget& w, const char* name, u32 mods) = nullptr; // while it has the focus; true: taken. name: "left", "enter", "a"; mods: KROME_MOD_
    void (*focus)(KromeWidget& w, bool on) = nullptr;
    void (*hover)(KromeWidget& w, bool on) = nullptr;
    void (*update)(KromeWidget& w) = nullptr;   // built, or its bound key changed: draw its parts (w.part); never set the model here
    bool (*pick)(KromeWidget& w, const char* id, const char* value) = nullptr; // a node in what it opened was fired; true: taken
    u32  state_size = 0;
};

// False (logged) when the name is taken already, here or by a prelude.
bool krome_behaviour(Engine& e, const char* name, const KromeBehaviourDesc& desc);

// What the view has done over the run: layouts, lists painted, lists handed to the renderer.
// shapes: rasterizations of shape images; shape_jobs: of those, the large ones sent to a task worker.
struct KromeStats { u64 layouts = 0, paints = 0, submits = 0, fired = 0, script_errors = 0, rebuilt_regions = 0, rebuilt_nodes = 0, shapes = 0, shape_jobs = 0; };
KromeStats krome_stats(Engine& e);

} // namespace kv
