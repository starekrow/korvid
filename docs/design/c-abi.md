# The C ABI

Dec 5, 2026. An exploration, on the branch `c_abi`: what a C interface to the engine looks
like, sketched far enough that `examples/hello_c` is the introduction's game written in
C against it alone, with what it asks of kormake and of a Python package built on it.
Little here is decided ([what is](#decided-after-the-first-read)). The sketch compiles,
has tests and runs; the parts marked *proposed* are not written.

**The goal.** A game can be written in Python against the engine with no glue of its own:
no extension module, no struct declared twice, no wrapper per engine function. Python is
the test because it is the furthest from C++ that people will ask for. What serves it
serves C, Zig, Rust, C# and Lua's FFI the same way.

**Principles.** This record leans on
[2. Declarative stomps immediate](../principles.md#2-declarative-stomps-immediate),
[6. Plain data at every boundary](../principles.md#6-plain-data-at-every-boundary),
[9. Minimize dependencies](../principles.md#9-minimize-dependencies-especially-from-outside)
and [10. Say it once](../principles.md#10-say-it-once). It puts
[1. Deterministic behavior](../principles.md#1-deterministic-behavior) and
[4. Every byte has an owner](../principles.md#4-every-byte-has-an-owner) under strain, and
says where ([what a foreign language costs](#what-a-foreign-language-costs)).

## What was sketched

| file | what |
|---|---|
| `modules/core/include/korvid_abi/core/kv_api.h` | the ground: opaque types, `KV_API`, the version, the log, and the tables the ABI describes itself with |
| `modules/core/include/korvid_abi/core/kv_module.h` | a module declared from C: `kv_module_desc` and its tables, `kv_module_build` |
| `modules/core/include/korvid_abi/core/kv_engine.h` | making and running an engine, lookups and field tables by name, entities, the tick context |
| `modules/core/include/korvid_abi/core/kv_handle.h` | the 64-bit handle, which the C++ `handle.h` includes from here |
| `modules/core/include/korvid/core/abi_table.h` | C++, for the `.cc` behind a C header: the casts, and the macros that make a module's table |
| `modules/core/src/c_module.cc`, `c_engine.cc` | the two headers' implementation, and core's table |
| `modules/math/include/korvid_abi/math/kv_math.h` | `kv_vec2`, `kv_point2`, `kv_rect2`, `kv_color` |
| `modules/sprite/include/korvid_abi/sprite/kv_sprite.h`, `src/c_sprite.cc` | the two components as C structs, the sprite world, the camera, layer scroll, sprite's table |
| `modules/platform_hid/include/korvid_abi/platform_hid/kv_input.h`, `src/c_input.cc` | action maps declared and read, keys by name |
| `modules/asset_render/include/korvid_abi/asset_render/kv_material.h`, `src/c_material.cc` | a material loaded by path, and the handle once it is in |
| `modules/frameloop/include/korvid_abi/frameloop/kv_frameloop.h`, `src/c_frameloop.cc` | `kv_frameloop_main`: the window, the loop and the linked modules, with C modules added |
| `modules/core/tests/c_abi_test.cc`, `modules/sprite/tests/c_sprite_test.cc`, `modules/platform_hid/tests/actions_test.cc` | a module built and run through the C calls alone; actions read through them |
| `examples/hello_c` | hello in C: one `main.c`, no C++ of its own |
| `examples/toolchain-hello_c` | the C that `main.c` is compiled as, for kormake ([below](#what-kormake-has-to-learn-proposed)) |
| `examples/hello_python`, `examples/pykorvid` | hello in Python, and the one-file wrapper it imports ([Python, tried](#python-tried)) |

A C header is `include/korvid_abi/<module>/kv_*.h` in its module, included as
`"korvid_abi/sprite/kv_sprite.h"`: a tree of its own that mirrors the C++ one.

`kormake test` passes in `linux-debug` and `linux-dev` for core (6718 checks), sprite
(90), math (131), platform_hid (341) and asset_render (677). `hello_c --run-ticks 60`
opens its window, loads its material, draws its sprite and exits 0 with nothing leaked.
A timed run presses no keys: steering and the pulse's scheduled event were not exercised
in the example itself, only their calls in the tests (`kv_ctx_schedule_in`, `kv_ctx_emit`
and cancel in core's, the action reads in platform_hid's). `main.c` compiles as
`-std=c11 -Wall -Wextra -Wpedantic -Wshadow -Werror`, the headers with it.
Nothing was built for Windows, macOS, iOS or Android then: `abi_table.h` leans on `__VA_OPT__`
recursion and on class template specializations in constant expressions, and cl has
disagreed with gcc about `constinit` before (`korvid/core/component.h`, `KV_FIELD`).
Windows came after, with no change to `abi_table.h` (see "On Windows" below).

The engine changed in three places. In `engine_init` (`modules/core/src/engine.cc`), a
handler whose event slot is empty and whose `event_name` is set has the type looked up by
name: a C handler has no `EventType<E>::id` to point at. `engine_init` also empties those
slots of every C module as it starts (`abi_modules_reset`), so an engine made any way,
frameloop's included, looks them up afresh. And frameloop gained `frameloop_add_modules`:
modules given at run time, initialized after the linked ones, with a release callback run
after `engine_shutdown`. `kv_frameloop_main` is that plus `frameloop_main`, and owns the
modules it is handed.

## The shape

**C headers sit beside the C++ ones, in the module they describe.** `kv_handle.h` already
does: a `kv_*.h` file in `include/korvid/<m>/` is C, and `src/c_*.cc` is its
implementation. A module's C side then has the module's dependencies and no others
(principle 9): a tool that links `image` and its C header gets no renderer. The
alternative, one `c_api` module over everything, would depend on every module and would
have to be split the moment anyone wanted half of it.

**The C side is thin and second.** The C++ headers stay the engine's interface and its
reference. A `kv_` function is a few lines over the C++ call it stands for, and its
comment says which. It adds no behaviour and no state, except what C cannot express
without it (below). When the two could drift, a `static_assert` holds them together: C's
enumerators against the `enum class` values, C's struct layouts against the C++ structs'.

**The dialect.** What a `kv_*.h` header may contain:

- C11, `<stdint.h>` and `<stdbool.h>` types only. No `int`, `long` or `size_t` in a
  signature or a record: their widths differ between the platforms the engine builds
  for. (`kv_handle.h` predates the rule and uses `size_t` and `int` in a few places.)
- Records are plain structs. Enumerations are anonymous `enum`s of constants, and a
  field or parameter that holds one is a `uint8_t` or `uint32_t`: a C `enum`'s size is
  the compiler's choice.
- The engine's own records (`Engine`, `TickContext`, `ModuleDesc`, `ModuleInstance`) are
  opaque: `kv_engine*`. Everything a C++ caller reads from their fields is a function.
- Records cross by pointer, never by value, in and out (`kv_sprite_init(&s)`, not
  `s = kv_sprite_default()`). Every FFI can pass a pointer; struct returns are where
  they differ.
- No varargs (`kv_log` takes the finished text) and no function that exists only as a
  macro or an inline.
- Every callback takes a `void* user`, handed back on each call.
- Strings are NUL-terminated UTF-8. One the engine keeps, it copies: a caller's string
  may be a temporary. One the engine returns belongs to the engine and lives as long as
  the comment says.
- A record that may grow starts with `uint32_t struct_size`. Fields past the caller's
  size read as zero, so an older caller keeps working.
- Failure is a return value (null, false, 0, a null handle), logged where it is found,
  as everywhere else (principle 5). There is no error code to fetch and no last-error
  string.

**The same bytes.** `kv_sprite` is `kv::Sprite` and `kv_field_desc` is `kv::FieldDesc`,
byte for byte, asserted in the `.cc`. A column handed to C is the engine's own rows, and
a field table handed to C is the engine's own table. Nothing is converted and nothing is
copied at the boundary (principle 6). The cost is that a C++ struct with a C twin can no
longer change shape freely: the assert fails and both change together.

## A module from C

A C module is the same record a C++ module writes, as C structs: `kv_module_desc` with
tables of `kv_component_desc`, `kv_ktable_desc`, `kv_event_desc`, `kv_resource_desc`,
`kv_system_desc` and `kv_handler_desc`. The names, the name language, the sets and every
rule `engine_init` holds a module to are unchanged; [Modules](../concepts/modules.md)
describes a C module as it stands.

`kv_module_build` copies the record into one arena as a real `ModuleDesc`, strings and
field tables included, and returns it as a `kv_module*`. The engine never learns the
module came from C: it goes in the module list beside the C++ ones
(`kv_engine_create(modules, count, config)`), and a C++ module's `ModuleDesc*` is a
`kv_module*` by a cast, which is how the sprite test starts `sprite_module`.

What differs from C++ is what C has no way to say:

| C++ | C | why |
|---|---|---|
| `constinit` tables | any memory; copied by `kv_module_build` | a binding builds its tables at run time and frees them |
| `void fn(TickContext&)` | `void fn(kv_tick_context*, void* user)` | a closure needs somewhere to live |
| `KV_ON(Event, fn)` | `.event = "Event"` | no type to take an id slot from |
| `u32* id` slots | `kv_engine_ktable_id(e, "hello.blob")` after init | a slot is a pointer the caller must keep alive |
| `set_state<T>`, `state_as<T>` | `kv_module_set_state(self, ptr)`, `kv_ctx_state(ctx)` | no type key; `StateUse` is still checked, read against write is not |
| `ctx.write<T>(column)` | `kv_ctx_column(ctx, ktable, component, sizeof(T), write, &rows)` | the type check becomes a size check |

The thunks: every C system runs through one C++ function and every C handler through
another. Each finds its C function and `user` from the unit that is running
(`ctx.system->desc`, by its index in the module's table), so `SystemDesc` and
`HandlerDesc` gain no field. The cost is one indirect call per unit per tick.

**Principle 2 holds, read with care.** "Nothing can be added at runtime" stays true: a C
module is built before `engine_init` and read once, like any other. What goes is the
compiler holding it: `constinit` can't reject a table Python made. The rule that stands
in for it is that `kv_module_build` is called before the engine exists, and the proof is
the same as for C++: an unknown name, a race or a cycle fails the engine's start and
names it. Rule 1 of `korvid/core/module.h` ("nothing runs before main") is untouched for
the engine's own modules.

**Principle 3 holds outright.** C reaches data through the context, and the context
checks every access against the unit's sets in dev builds, as it does for C++. The
test's handler reads `.mover.@alive` and writes `.score` because it declared both; leave
one out and the dev build stops and names it.

Not in the sketch: parts, triggers, CLI commands and mounts, append resources,
attachments, property bags, `parallel_for`, the module's random stream. None looks
harder than what is there. `parallel_for` is the exception worth a thought of its own:
a chunk function called from a worker thread is where a language with a global lock
stops being simple.

## Data, a column at a time

The C calls are shaped so that nothing is called once per entity. `kv_ctx_column` hands
back one component's rows in one ktable (`data`, `prev`, `rows`, `stride`), `kv_ctx_alive`
fills a byte per row, `kv_ctx_handles` the handles. A C loop walks them. A Python system
wraps them as an array over the engine's memory and does the tick in a few vector
operations.

This is the decision the Python goal turns on. A call through `ctypes` costs on the order of
a microsecond (the usual figure; not timed here). An interface of `kv_entity_get` and
`kv_entity_set` per entity per component would make a thousand sprites cost milliseconds
a tick before the game did anything. With columns, the count of FFI calls per tick is
the count of columns a system touches. **Not measured yet** (principle 8): the first
thing the Python package owes this record is a `--stress` run of rocks or arcfire in
Python against the C++ one, at 1,000 and 10,000 entities.

**Layouts come from the engine.** `kv_engine_component_info` and `kv_engine_event_info`
return the field table the engine already has for every component and event type: name,
scalar type, count, offset. A binding builds its struct or array type from that when it
asks for a column, so `Sprite` is declared once, in `korvid/sprite/sprite.h`, and Python
never types it out. A component a Python game declares itself goes the other way: the
binding writes the field table from the Python declaration.

**Resources.** A resource a C module published is plain data of a size, reached with
`kv_ctx_resource`. A C++ module's resource has a C++ type, which the engine checks by
its type key; C has none to offer, so the owning module gives it an accessor
(`kv_sprite_ctx_camera`). Where a resource has a field table (`ResourceDesc::fields`), a
generic by-field access could replace the accessor; that needs a small change in
`ctx_resource` and is not sketched.

## The ABI describes itself

*This is the part that removes the glue. It was the open question of the first draft and is
now settled: [the tables stay](#decided-after-the-first-read).*

Each module with C headers has one `kv_abi_table` (`kv_abi_core()`, `kv_abi_sprite()`):
every function with its signature, every record with its fields and offsets, every
constant with its value. A binding for a language is written once against the tables. It
loads the library, reads the tables, and from then on can call every function, lay out
every record and name every constant, for the engine's modules and for a game's own C
functions alike. Nothing is generated per header and nothing is parsed.

The tables are made by the compiler from the declarations (`korvid/core/abi_table.h`):

```cpp
constinit const kv_abi_field  k_rows[]    = {KV_ABI_FIELDS(kv_rows, data, prev, rows, stride)};
constinit const kv_abi_record k_records[] = {KV_ABI_RECORD(kv_rows, k_rows)};
constinit const kv_abi_fn     k_fns[]     = {KV_ABI_FN(kv_engine_frame), KV_ABI_FN(kv_ctx_column)};
constinit const kv_abi_const  k_consts[]  = {KV_ABI_CONST(KV_PHASE_SIM)};
```

`KV_ABI_FN(kv_ctx_column)` is the function's name and
`AbiFnSig<decltype(&kv_ctx_column)>`, a template that turns the function's own type into
a `kv_abi_sig`. A row can't state a signature the header doesn't have, because it states
none (principle 10). A parameter of a type the ABI doesn't allow (`int`, `size_t`, a C++
class) has no `AbiType` and fails to compile, so the table is also what enforces the
dialect. The tables are `constinit`: no registration, no static initializer (principle
2). What is still said twice is the list of names: a function left out of its table is
callable from C and invisible to a binding. `tools/doccheck.sh` already compares headers
with quick references by name and could compare them with tables the same way.

Alternatives, and why not:

- **Parse the headers at build time** (cffi's `cdef`, a libclang script, a parser of our
  own for the dialect). Works, and is what most engines do. It adds a parser or a
  dependency to the build of every binding, and a generated file per header per language
  to keep fresh. It stays available: the tables don't prevent it.
- **Write an interface description** (JSON, a Lua table) and generate the C header and
  the bindings from it. The header stops being the reference, against
  [DOCSTYLE.md](../../DOCSTYLE.md), and the description language becomes a second C.
- **A CPython extension module written by hand.** The fastest calls, and exactly the glue
  the goal rules out: one wrapper per function, per language.

What the tables cost: read-only data (a row per function, record and constant; its size
was not measured), and one `KV_ABI_FN` per function. What they didn't give at first: argument names and
anything else a C type leaves unsaid; [the notes](#the-notes) are those, at the price of
saying the names twice. They still don't give the comments, so a Python stub file for an
editor's completion still wants a tool that reads the headers. That tool is optional and
runs on the developer's machine, not in the path of running a game.

## The notes

Dec 7, 2026. A signature says `uint8_t*` and `uint32_t`. It does not say that the first
is a buffer the function fills, that the second is its capacity, or that the count comes
back as the return value. A binding that knows only types hands each function to the
game as C has it, and `hello_python.py` showed where that reads badly: a `kv_vec2` made
to be written into, an array type spelled out beside a literal `2`, `kind=c.KV_ACTION_AXIS2`.
GObject Introspection found the same and answered with annotations; these are that, in
the tables.

**What a note says** (`kv_abi_param`: one per parameter, one for the return value, and
the same members on `kv_abi_field`):

| member | says |
|---|---|
| `name` | the parameter's name, as the header spells it |
| `dir` | for a pointer: In, Out (written, and nothing there is read) or InOut |
| `len` | the sibling that counts what a pointer points at; with `BYTES`, that holds its size |
| `of` | the enumeration an integer holds one of (`"KV_PHASE"`); with `BITS`, any of them or'd |
| `NULLABLE` | null is taken, or may come back. Said of parameters and returns, not members |
| `KEPT` | the engine goes on using the pointer after the call: the caller keeps it alive |
| `TOTAL` | an Out array whose function returns how many there are, and takes null to be asked |
| `INIT` | an Out record: this function is how the record gets its defaults |

A constant has its `group`, so an enumeration is a set of rows and not a spelling:
`KV_ABI_ENUM(KV_PHASE, KV_PHASE_INPUT, ...)`, with each name held to start with the
group's.

**How they are written** (`korvid/core/abi_table.h`). A member or a parameter is its name,
or the name with its notes in parentheses:

```cpp
constexpr kv_abi_field k_ce_system_desc[] = {KV_ABI_FIELDS(kv_system_desc, name, (phase, .of = "KV_PHASE"),
                                                            (fn, .flags = KV_ABI_FLAG_KEPT), ...)};
KV_ABI_PARAMS(kv_ctx_alive, ctx, ktable_id, (out, .dir = KV_ABI_DIR_OUT, .flags = KV_ABI_FLAG_TOTAL, .len = "cap"), cap);
KV_ABI_PARAMS_RET(kv_ctx_received, (.flags = KV_ABI_FLAG_NULLABLE, .len = "count"), ctx, event_id, (count, .dir = KV_ABI_DIR_OUT));
```

`KV_ABI_FN(fn)` takes the notes by the function's name, so a function without a
`KV_ABI_PARAMS` does not compile. The compiler holds each note to the type it is on: one
name per parameter, `dir` on a pointer, `len` naming a sibling that is an integer, `of`
on an integer, `TOTAL` on an Out array of a function that returns one. A note that
cannot be true fails with the rule in the error, as the name of a function that is not
`constexpr` (`abi_error_len_is_for_a_pointer_and_names_a_sibling_that_is_an_integer`).
What no compiler can check is the names themselves against the header, and whether a
note that could be true is: a wrong `KEPT` compiles. The names are the one thing said
twice (principle 10); a tool that reads headers could compare them, as
`tools/doccheck.sh` compares quick references.

All 81 functions, the 32 records and every constant of the six modules have theirs.
`KEPT` turned out to mark exactly what `kv_module_build` does not copy (a system's `fn`
and `user`, the module's `startup`, `shutdown` and `user`) and two parameters
(`kv_module_set_state`'s state, `kv_module_publish`'s data), which is the answer to "a
call that keeps a caller's string would have to say so, and no table can" below: now one
can. `KV_ABI_VERSION` is 2: three records grew and one is new.

**What Python does with them** (`korvid.py`, `_bind` and `Record.make`, generically):

```python
c.kv_ctx_alive(ctx, ktable_id)             # C: (ctx, ktable_id, out, cap): asks, makes the array, returns it
c.kv_action_axis(actions, id)              # the kv_vec2 C writes into
c.kv_ctx_column(ctx, kt, comp, size, True) # the kv_rows, or None where C returns false
c.kv_ctx_emit(ctx, event_id, event)        # the size is the event's
c.kv_input_actions(engine, [move, pulse])  # the count is the list's
c.kv_action_desc.make(name="move", kind="axis2", bindings="...")
c.kv_module_desc.make(name="hello", systems=[...], handlers=[...])   # each count set from its list
```

A count or a size is left out where a list or a thing supplies it, an Out parameter is
made and returned, a bool beside an Out result becomes "the result, or None", an
enumerator is named by what follows its group, and `make` runs the record's `INIT`
function, found by the note and not by its spelling. Every argument given in C's order is
still the C call. A function's `__doc__` is both forms, and a wrong call says the form it
wanted. The hand-written layer lost its enumerator lookup, its array builder and every
`ctypes.addressof`; `hello_python.py` lost the two lines the notes were for.

**Not done.** A callback's parameters have no names or notes (a handler's `events` is
counted by its `count`): `kv_abi_sig` would need them. `kv_type_info.flags` is one of
two groups by which call filled it, and names neither. Nothing reads `NULLABLE` or `KEPT`
in `korvid.py` yet: the first would check an argument before C sees it, the second is
what `Module._keep` does by hand. cl has not compiled the new macros; they add one
preprocessor trick to what it already takes (an item in parentheses is told from a bare
name) and call `constexpr` functions in template arguments.

## The dump

Dec 7, 2026. The tables serve a language that loads the library and reads them. Zig and
Rust want their types when they compile, before any library is loaded, so they need a
generator, and a generator needs the tables as a file. `kv_abi_dump(tables, count, out,
cap)` (core, `src/c_abi_dump.cc`) writes them as JSON text into the caller's buffer and
returns the size the whole text takes: no file, no memory of the engine's, and the
82nd function in the tables it dumps. It is not the default way in, and reading the tables
stays that: the dump is what the tables say, with names where they have numbers (`"kind":
"pointer"`, `"dir": "out"`, `"flags": ["total"]`) and whatever is null, zero or "in" left
out. `kv_api.h` has the shape.

    python3 build/linux-debug/pic/bin/korvid.py --abi-json abi.json

is how one is made today (`kv.abi_json()`; the library beside the script, or
`KORVID_LIB`): 47 KB for hello_python's six modules. A C program would call
`kv_abi_dump` over `kv_abi_list` the same way.

Not built: a kormake rule that writes the file beside a shared library as it is linked
(the rule input `"c_abi"` proposed below wants exactly this), a host tool that needs no
Python, and any generator. The format has no schema or version of its own beyond
`"abi"`, which is `KV_ABI_VERSION`.

## The Python package (*proposed*, before it was tried)

What was then written, and what it changed in this plan, is in
[Python, tried](#python-tried).

Not in the engine: a project of its own beside it, `korvid-python`, with a `korvid.config`
pointing here like any game's. It holds two modules.

**`pykorvid`**, the shared library: `output = "shared"`, depending on the engine modules
a Python game may use. No source of its own beyond what kormake generates for it (the
module list and the list of ABI tables).

**`korvid`**, the Python package: pure Python, standard library only (`ctypes`), with
`numpy` used when it is installed. One loader, written once:

```python
# korvid/_abi.py, in outline
lib = ctypes.CDLL(path_from_kormake)
for table in tables(lib.kv_abi_list()):            # every module the library links
    for rec in table.records:  types[rec.name] = make_structure(rec)     # fields, offsets
    for c   in table.consts:   setattr(ns(table.module), c.name, c.value)
    for fn  in table.fns:
        f = getattr(lib, fn.name)
        f.restype, f.argtypes = ctype_of(fn.sig.ret), [ctype_of(a) for a in fn.sig.args]
        setattr(ns(table.module), fn.name, f)
```

Over it, the part people write games against, by hand and small: `Module`, the
decorators, a context with `column()` returning an array, event types as classes. The
game the introduction builds, as the target (`examples/hello/src/game.cc` is the C++):

```python
import korvid as kv
from korvid import asset, hid

game = kv.Module("hello")
blob = game.ktable(".blob", "Transform2, Sprite", capacity=1)
Pulsed = game.event("Pulsed", blob=kv.Handle)
Calm   = game.event("Calm", blob=kv.Handle)

SPEED, SIZE, PULSE = 360.0, 128.0, 192.0

@game.startup
def startup(engine):
    hid.input_actions(engine, move=("axis2", "keys Up Down Left Right, stick left"),
                              pulse=("button", "key Space, pad South"))
    ball = asset.load_material(engine, "hello/ball.material.json")
    blob.spawn(engine, Transform2=kv.at(0, 0), Sprite=dict(material=ball, size=(SIZE, SIZE), layer=1))

@game.system(phase=kv.SIM, reads="input.actions, .blob.@alive", writes=".blob.Transform2", emits="Pulsed")
def steer(ctx):
    t = ctx.column(blob, "Transform2", write=True)      # the engine's rows, not a copy
    live = ctx.alive(blob)
    t["position"][live] += hid.action_axis(ctx, "move") * (SPEED * ctx.dt)
    if hid.action_pressed(ctx, "pulse"):
        for h in ctx.handles(blob)[live]:
            ctx.emit(Pulsed(blob=h))

@game.handler(Pulsed, phase=kv.SIM, writes=".blob.Sprite")
def on_pulsed(ctx, pulses):
    s = ctx.column(blob, "Sprite", write=True)
    for p in pulses:
        s[kv.index(p.blob)]["size"] = (PULSE, PULSE)
        ctx.schedule_in(Calm(blob=p.blob), 20)

kv.run(game, title="hello, korvid", width=960, height=540)
```

Everything `hid`, `asset` and `kv.run` call needs a C header in its module
(`platform_hid`, `asset`, `asset_render`, `frameloop`). Those are the next headers, in
that order of need; the sketch stops at core and sprite.

**Who owns main.** Python does: the interpreter is the process, and the engine is a
library it loads. `frameloop_main` takes the generated `kv_module_list()`, so frameloop's
C header wants `kv_frameloop_main(argc, argv, config, extra_modules, count)`, which
appends the built modules to the linked ones, and a stepped form over `frameloop_step`
for a host that keeps its own loop (a notebook, a test).

## What a foreign language costs

**Threads.** The schedule runs units on the job pool. A CPython callback from a worker
thread must take the global lock, and two Python systems never run at once. The binding
declares every Python system `main_thread = true` and leaves handlers on the main thread
(their default), so Python is only ever entered from the thread that started the engine.
C++ systems keep running beside each other. A free-threaded Python could lift this
later; nothing in the ABI assumes the lock.

**Determinism (principle 1).** The engine's promise rests on no platform `libm` and no
unseeded randomness in the sim. Python has both in easy reach: `math.sin`, `random`,
`numpy`'s own transcendentals, set iteration order. The package has to offer the
engine's math (`kv.sin`, array forms over the math module) and the module's random
stream, and say plainly that a sim system using anything else has left `--hash` and
replays behind. The engine cannot check this from outside. The state hash will catch it
across platforms and will not catch it on one machine.

**Memory (principle 4).** What Python allocates is Python's, charged to no module and
bounded by no heap. What the engine allocates on a Python module's behalf still is: its
ktables, its arena, its record. The leak report then speaks for the engine side only.

**Errors (principle 5).** A Python exception can't unwind through C++ built with
`-fno-exceptions`. The binding catches at the callback's edge, logs the traceback through
`kv_log` at Error with the unit's name, and requests quit. A system that raised has left
its columns half written, so carrying on would be the silent failure the engine avoids.

**Speed.** Per tick, a Python system pays the interpreter for its own body and one FFI
call per column. Per entity it pays nothing if it stays in array operations, and
interpreter time if it loops. That is the bargain to explain to people and to measure.

## What kormake has to learn (*proposed*)

Three things, each useful without the others. The first step of the second is written.

**1. A shared library output.** `output = "shared"`: the module's closure linked as one
`.so`, `.dll` or `.dylib`, exporting what `KV_API` marks, with the generated
`modules.gen.cc` it already writes for an executable and one new generated file,
`abi.gen.cc`: `kv_abi_list()`, the tables of every module in the closure that has one. A
module says it has one with `c_abi = true` in its `module.lua`, as `engine_module = true`
says it has a `ModuleDesc`. Toolchains gain `shared_file`, `shared_ldflags` and position
independent code for objects that go into one. Android's `app_module` already links an
application as a shared library, so the link rule has a precedent.

**2. Language modules.** Today a toolchain module (`provides = "toolchain"`) knows C++,
and tool modules export rules over files (`exports = { rule ... }`, shaders through
slang). A language is the same idea one level up: a module with `provides = "language"`
that says which of a module's files are its sources and what happens to them.

```lua
-- modules/lang-python/module.lua, in the Python project
module "lang-python" {
  provides = "language",
  system   = "python3",                        -- found on PATH, as slang's slangc is
  exports  = {
    rule "py"      { inputs = "src/**.py", outputs = "%{tree}/py/%{module}/%{rel}", command = "copy" },
    rule "pystubs" { inputs = "c_abi", per = "exe", outputs = "%{tree}/py/korvid/_stubs.pyi",
                     command = "%{tool} %{dir}/stubs.py %{in} -o %{out}" },
  },
  run = "%{tool} -m %{module}",                -- what `kormake run` starts
}

-- a game written in Python
module "hello" {
  language = "python",
  output   = "app",                            -- nothing native to link: a tree and a launcher
  deps     = { "pykorvid", "korvid" },
  licenses = { "assets/CREDITS.md" },
}
```

What is new in that: `language` on a module, choosing whose rules read its `src/`;
`output = "app"`, a program that is an output tree and a command instead of a linked
executable; a rule input `"c_abi"`, the C headers of the closure, beside today's
`"assets"`; and `run` on the language module. Assets need nothing: goldberg cooks a
Python game's `assets/` into its output tree as it does a C++ game's, and `kormake
package` copies the tree. `kormake test` for such a module runs the language's own
runner over `tests/`.

**3. Mixed modules.** A game that is mostly Python with one hot system in C++ is a C++
module (`output = "lib"`, linked into the shared library, with a C header and a table)
and a Python module that depends on it. No new mechanism: the table is how Python finds
the C++ module's functions. This is the case the self-describing ABI pays for best.

**What is written of it.** `language` on a module, for C only
(`tools/kormake/scripts/emit.lua`, `language_cflags`). The platform toolchains' C flags
are for vendored libraries: `-w`, gnu11. A game's own C wants the opposite, and
`examples/toolchain-hello_c` is a module whose `language` table says so: the words to
take out of the toolchain's `cflags` and the words to add, with a section per platform
where the compiler differs. `hello_c` names it (`language = "toolchain.hello_c"`), and
its `main.c` compiles with warnings on and as errors. It is a module in `examples/`
because it is the example's choice of dialect, not the engine's; a game copies it or
writes its own. What it is not yet: `provides = "language"`, rules of its own, any
language but C, or a dependency (the name is looked up among the build's modules, and
the module itself puts nothing on the link line). The cl section was not run.

The open question for kormake is how far "language" goes. Python needs copy, an optional
stub rule and a launcher. A compiled language (Zig, Rust) needs its own compile and link
rules feeding the same closure, which is closer to a second toolchain than to a tool
rule. The proposal above is enough for interpreted languages and leaves that door alone.

## Python, tried

Dec 5, 2026. `examples/hello_python` is hello in Python, and `examples/pykorvid` the
wrapper it imports: one file, `korvid.py`, standard library only. They are examples here
while the shape is being found; the plan above still has them leave for a project of
their own.

    kormake build linux-debug hello_python
    python3 build/linux-debug/pic/bin/hello_python.py

**What runs.** The window, the material, the sprite and a clean exit, in `linux-debug`
and `linux-dev` (`--run-ticks`). No key was pressed, as for `hello_c`. The calls a timed
run does not reach were driven from a script over `kv_engine_create`: a system emitting
each tick, its handler, `schedule_in` landing on the tick asked for, `cancel`, and an
exception raised in a system. That script is not in the tree.

**The wrapper is two layers, and only one is written by hand.**

- *The bindings* are made at import from `kv_abi_list()`: 81 functions, 31 records and
  the constants of six modules, with nothing in `korvid.py` naming any of them. A new C
  header in the engine reaches Python with no change to the wrapper. What is written out
  is the seven records (eight, with [the notes](#the-notes)) the tables are made of and the order of `KV_ABI_*`, since a table
  cannot be read with what it describes. `c.kv_sprite_init`, `c.kv_sprite`,
  `c.KV_PHASE_SIM` are the C names, unchanged, so the C headers are the reference.
- *The game's side* is about 250 lines: `Module` with decorators, `Engine`, `Context`,
  `run`. It knows core's vocabulary (a module's tables, columns, events) and nothing of
  sprite, input or assets: `hello_python.py` calls those as `c.kv_action_axis` and
  `c.kv_asset_load_material`. That is the line worth holding. A hand-written layer per
  engine module is the glue this record set out to avoid; where a module's C functions
  read badly from Python, the fix belongs in the C header, where every language gets it.

**What made the hand-written layer small.**

- Names instead of ids. `ctx.column(".blob", "Transform2")` looks both up and keeps them
  per engine, so the game has no state record of ids, which is a third of `main.c`.
- Enumerators by the end of their names: `phase="sim"` is `KV_PHASE_SIM` from the table.
- `Record.make(...)` runs the record's `_init` function when the table has one, then
  sets the fields named: `c.kv_sprite.make(size=(128, 128), layer=1)`.
- A callback is a closure, so `user` goes unused and module state is Python's own.

**What the ABI changed, found by writing it.** Each of these was a workaround in the
wrapper first, then a change to the ABI, and the workaround is gone.

- *A component names its record.* `Transform2` was `kv_transform2` only by spelling, and
  the wrapper guessed it. `kv_abi_record` now has `of`, the engine's name for the type the
  struct is, set by `KV_ABI_RECORD_OF(kv_transform2, k_fields, Transform2)`: the name is
  the C++ type's, as a component's is, so it is said by naming that, and the macro holds
  the two to one size. The five so far: `Transform2`, `Sprite`, `KeyDown`, `KeyUp`,
  `ExitRequested`. A type with no header still gets a class from the engine's field
  table, where a `kv_point2` is two floats.
- *Inline functions do not exist to an FFI.* `kv_handle_index` is `static inline`. Core
  exports `kv_handle_index_of`, `kv_handle_gen_of` and `kv_handle_kind_of` beside it; C
  goes on using the inline ones. The rule for a header: what a binding needs is an
  exported function or a constant.
- *The tables describe themselves.* The seven `kv_abi_*` records are in core's table and
  the `KV_ABI_*` kinds among its constants. A binding must still know them to read a
  table, and `korvid.py` now checks what it assumed against what the library says, so a
  library of another layout fails the import with a reason instead of misreading.
- *A row count of its own.* `kv_ctx_rows`, where `kv_ctx_alive` and `kv_ctx_handles` were
  called once with no buffer to learn a size.

What stayed the wrapper's:

- *Strings.* `char*` in is `str` and `bytes` alike and out is `str`, done generically
  from the signature. A struct's `const char*` member takes `bytes`; `Record.make` encodes
  a `str` given by name. `kv_module_build` copies what it is given (its header says so),
  so the wrapper keeps only the callbacks alive. A call that keeps a caller's string
  would have to say so, and no table can.
- *Exceptions.* None may cross C. The wrapper catches in every callback, logs the
  traceback through `kv_log`, asks the engine to quit and raises it again from `run()`.
  A failed startup returns false.

**What it costs.** One Python system, one emit and one handler: about 5 microseconds a
frame in `linux-dev` and 7 in `linux-debug`, over 2000 frames, on this machine, with no
rows touched. That is the price of entering Python twice and nothing else; a loop over
rows in Python pays per row, and numpy over `column()` was not tried. Every Python
system is `main_thread`, and what the game keeps in Python (`actions` in hello) is
outside the state hash: [what a foreign language costs](#what-a-foreign-language-costs)
stands as written.

**What kormake learned for it.**

- `output = "shared"`: linked and staged as an executable is, by the toolchain's `shared`
  rule (Linux only so far: every archive whole, nothing undefined).
- *Its own objects.* Linux objects are built for executables and cannot go into a
  library (thread-local storage, for one). A shared library and its closure are
  instances of their own, compiled with `shared_cxxflags` (`-fPIC
  -fno-semantic-interposition`) under `pic/`. The executables' objects are untouched; the
  engine compiles twice in a tree that has both. Every symbol is exported, not only
  `KV_API`'s: visibility is not yet narrowed.
- `kv_abi_list()` is generated with the module list, from which modules have an
  `include/korvid_abi/` directory. No `c_abi = true` field was needed.
- `runtime` on a module: files copied beside the programs that link it. That is how
  `korvid.py` and `hello_python.py` get next to the library, and it stands in for the
  language rules proposed above. A `.py` is edited in `src/` and staged by a build.
- No `output = "app"`, no `language = "python"`: the game is a shared library with a
  script beside it, started with `python3`. `kormake run` starts it: the toolchain's
  `runners` (`{ py = { "python3" } }`) name the command for a module's own runtime file
  by its extension, in place of `run` on a language module.

**What the engine learned.** On Linux, when the engine is in a shared library the program
is the library: `libhello_python.so` finds `hello_python.assets` and `shaders/` beside
itself, not beside `python3` (`modules/platform/src/linux/paths_linux.cc`). Other
platforms still look beside the executable.

**On Windows** (Dec 5, the Windows catch-up). `hello_c` runs on D3D12, and `hello_python`
under the Store's `python` (3.15.2), both by `kormake run`, in windows-debug,
dev and ship. What it took:

- **A DLL.** The toolchain's `shared` rule links `/DLL`, `shared_file = "%s.dll"` (no
  `lib`, as Windows' DLLs have none; `korvid.py` tries `name.dll`, then `libname.dll`).
  cl's code is position independent already, so `pic/` differs from the executable's
  objects only by `/DKV_ABI_BUILD`, which makes `KV_API` `__declspec(dllexport)`.
- **Every archive whole, by name.** Nothing in the link calls the ABI's functions, so
  the linker drops their objects; `ld`'s `--whole-archive` has a twin in
  `/WHOLEARCHIVE:lib`, one for each archive (kormake's `shared_whole_archive` toolchain
  field, as `$whole`). Bare `/WHOLEARCHIVE` takes the system's import libraries whole as
  well, and they collide (`LNK2005 __NULL_IMPORT_DESCRIPTOR`).
- **`KV_API` on the definitions too.** The headers declare the functions `KV_API` at
  global scope; the `.cc` files define them inside `namespace kv { extern "C" { ... } }`.
  gcc carries the declaration's visibility to the definition, and MSVC does not carry
  `dllexport` across that: the first DLL exported `kv_abi_list` alone. Every definition
  in the `c_*.cc` files says `KV_API` itself (82 exports in hello_python's DLL).
- **The program is the DLL**, as on Linux (`paths_win32.cc`: `GetModuleHandleExW` of the
  engine's own code, then its file): `hello_python.dll` finds `hello_python.assets`
  beside itself, not beside `python.exe`.
- **`runners = { py = { "python" } }`**: Windows has no `python3`, and the Store's
  `python` alias only offers to install Python where none is.

**Open, from this.**

- Whether a game is the library (as here: one engine per game, holding what its
  `module.lua` depends on) or loads one shared `pykorvid` library, as first proposed.
  Per game was simpler: its deps say what is linked and its assets cook as any program's.
- Staging by copy means an edit needs a build before it runs. A link, or running from
  `src/` with the library named by `KORVID_LIB`, would not.
- Packaging (`kormake package`) and tests for a shared module were not looked at.

## Decided after the first read

Dec 5, 2026, from the author's notes on the sketch.

**The tables stay.** Two reasons beyond the ones above. A tool that reads them is a small
kormake module like any other (a binding generator, a stub writer, a checker that compares
tables with headers), and those are cheap to write here. And doing anything with the
description is optional: a C program includes the headers and never looks at a table, so
the tables cost a language that doesn't want them nothing but their bytes.

**`kv_ctx_state_const` goes in** (done). `kv_ctx_state` becomes the write (refused for a unit
with `KV_STATE_READ`), and `kv_ctx_state_const` the read, returning `const void*`. C then
says which it means, as `state_as<const T>()` does, and the scheduler's check means as
much from C as from C++. A binding picks by the unit's declared `state`.

**Whether foreign code may be entered off the main thread is declared, not assumed.**
The schedule is one case (above: a Python system is `main_thread`). I/O is the other.
The platform's queue runs tasks on its own workers and finishes work onto completion
lists (`korvid/platform/io.h`), and anything of the game's that the engine calls from
there, or from a waker, is called on a thread the language may not survive being entered
on. So the game, or more likely the language wrapper on its behalf, says once whether it
is thread-capable: whether its callbacks may run on any thread, or must be brought to
the main thread and run at the pump. Where it lives is open: a flag on `kv_module_desc`
is the obvious place for a module's own callbacks, and a wrapper that speaks for every
module it builds would rather say it once for the process (`kv_engine_config`, or a call
before the engine starts). The engine's default must be the safe one: not capable, until
told otherwise. This wants deciding with the C headers for `platform`, where the first
such callback appears. *(The reading of "I/O completions" here is the sketch author's;
correct it if the case meant is narrower.)*

**The C headers move to `include/korvid_abi/<module>/kv_*.h`** (done). More places to
look, and `sprite.h` and its C twin stop being neighbours; but the layout is the one
`korvid/<m>/` already has, so it is less surprising and no harder to search than the C++
headers are. A header there is C by where it is, the ABI can be copied out whole, and a
tool finds it with one glob. `kv_handle.h` moved too, and the C++ `handle.h` includes it
from there. Nothing changed in kormake: a module's whole `include/` is on the path.

## Open

- **The table's templates on other compilers.** Only gcc has compiled `abi_table.h`.
- **Where the tables stop.** Doc comments are not in them, nor a callback's parameter
  names ([the notes](#the-notes) have the rest).
- **Stability.** `KV_ABI_VERSION` is one number for everything. Whether the ABI is
  promised across engine versions, or only within one build of engine and package, is a
  decision. The sketch assumes one build: the package ships its library.
- **Who owns a built module.** `kv_frameloop_main` takes the modules and frees them
  after shutdown; `kv_engine_create` leaves them the caller's. Two rules for one object.
- **hello_c's reach.** It needed action maps, one material call and the frame loop.
  `asset` has no C header of its own (the material call covers the one load), and audio,
  text, tilemaps and the rest have none.
- **Typed resources from C.** By field table, or an accessor per module as sketched.
- **The quick references.** The new headers are not in core's or sprite's README yet;
  `tools/doccheck.sh --module core` lists the ones it sees. Deliberate while this is a sketch.
- **Other platforms.** Windows is built (above); a static engine inside a host on iOS,
  where a Python game is not a goal anyway; macOS's `.dylib` is not tried.

## Next

1. Read `examples/hello_c/src/main.c` beside `examples/hello`: what is awkward there is
   what the ABI should fix before it grows.
2. `KV_ABI_VERSION` is 2 since the notes, and was 1 through `kv_abi_record` growing:
   decide what the number promises before anything outside this tree reads a table.
3. Decide where thread capability is declared, with the C header for `platform`.
4. Python beyond hello: a component declared in Python, a stepped loop for a notebook or
   a test, numpy over a column, and a stress run with real rows.
