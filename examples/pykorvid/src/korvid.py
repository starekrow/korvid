"""korvid for Python: the engine's C ABI, bound from what the library says about itself.

Nothing below names an engine function's signature or a struct's layout. The library
lists its tables (kv_abi_list: every exported function, every record with its fields and
offsets, every named constant), and importing this module turns them into ctypes
bindings: `c.kv_sprite_init`, `c.kv_sprite`, `c.KV_PHASE_SIM`. The only layouts written
out here are the seven records the tables themselves are made of, which have to be read
before anything can be (docs/design/c-abi.md).

On top of the raw bindings is the part a game is written with: a Module that collects
events, ktables, systems and handlers from decorators and builds the engine's record of
them; a context for the code the engine calls; and run(), the frame loop.

    import korvid as kv
    game = kv.Module("hello")
    game.ktable(".blob", "Transform2, Sprite", capacity=1)

    @game.system(".steer", phase="sim", writes=".blob.Transform2")
    def steer(ctx):
        for row in ctx.rows(".blob"): ...

    kv.run(game, title="hello")

The library is the one named by KORVID_LIB, or lib<script>.so (on Windows <script>.dll)
beside the script that was run: a game is hello.py and libhello.so in one directory, which
is how kormake stages it.
"""
import ctypes
import os
import re
import sys
import traceback
import types

__all__ = ["c", "Module", "Engine", "Context", "run", "log", "handle_index",
           "Handle", "Bool", "U8", "U16", "U32", "U64", "I8", "I16", "I32", "I64", "F32", "F64"]


# ---- finding and loading the library --------------------------------------------------------

# What kormake names a shared library here: the toolchain's shared_file.
_NAMES = ["{}.dll", "lib{}.dll"] if sys.platform == "win32" else ["lib{}.so"]


def _matches(file, name):
    head, tail = name.split("{}")
    return file.startswith(head) and file.endswith(tail) and len(file) > len(head) + len(tail)


def _library_path():
    named = os.environ.get("KORVID_LIB")
    if named:
        return named
    here = os.path.dirname(os.path.abspath(__file__))
    main = getattr(sys.modules.get("__main__"), "__file__", None)
    if main:
        stem = os.path.splitext(os.path.basename(main))[0]
        for d in (os.path.dirname(os.path.abspath(main)), here):
            for name in _NAMES:
                path = os.path.join(d, name.format(stem))
                if os.path.isfile(path):
                    return path
    libs = [n for n in sorted(os.listdir(here)) if any(_matches(n, name) for name in _NAMES)]
    if len(libs) == 1:
        return os.path.join(here, libs[0])
    raise ImportError("korvid: no engine library: set KORVID_LIB, or put " + _NAMES[0].format("<script>") + " beside the script")


_lib = ctypes.CDLL(_library_path())


# ---- the tables, read ------------------------------------------------------------------------
# The seven records of korvid_abi/core/kv_api.h. Everything else comes from them.

class _Type(ctypes.Structure):
    pass


class _Sig(ctypes.Structure):
    _fields_ = [("ret", ctypes.POINTER(_Type)), ("args", ctypes.POINTER(ctypes.POINTER(_Type))), ("argc", ctypes.c_uint32)]


_Type._fields_ = [("kind", ctypes.c_uint8), ("count", ctypes.c_uint32), ("name", ctypes.c_char_p),
                  ("pointee", ctypes.POINTER(_Type)), ("sig", ctypes.POINTER(_Sig))]


class _Fn(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("sig", ctypes.POINTER(_Sig))]


class _Field(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("type", ctypes.POINTER(_Type)), ("offset", ctypes.c_uint32)]


class _Record(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("size", ctypes.c_uint32), ("align", ctypes.c_uint32),
                ("fields", ctypes.POINTER(_Field)), ("field_count", ctypes.c_uint32), ("of", ctypes.c_char_p)]


class _Const(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("value", ctypes.c_int64)]


class _Table(ctypes.Structure):
    _fields_ = [("module", ctypes.c_char_p), ("version", ctypes.c_uint32),
                ("fns", ctypes.POINTER(_Fn)), ("fn_count", ctypes.c_uint32),
                ("records", ctypes.POINTER(_Record)), ("record_count", ctypes.c_uint32),
                ("consts", ctypes.POINTER(_Const)), ("const_count", ctypes.c_uint32)]


# KV_ABI_*: the order of the enum in kv_api.h. This list and the seven records above are
# what is said twice, since a table cannot be read with what it describes; once the tables
# are read, _check holds both to what the library says of itself.
(_VOID, _BOOL, _CHAR, _I8, _I16, _I32, _I64, _U8, _U16, _U32, _U64, _F32, _F64,
 _POINTER, _ARRAY, _RECORD, _OPAQUE, _FUNCTION) = range(18)
_SCALARS = {_BOOL: ctypes.c_bool, _CHAR: ctypes.c_char, _I8: ctypes.c_int8, _I16: ctypes.c_int16,
            _I32: ctypes.c_int32, _I64: ctypes.c_int64, _U8: ctypes.c_uint8, _U16: ctypes.c_uint16,
            _U32: ctypes.c_uint32, _U64: ctypes.c_uint64, _F32: ctypes.c_float, _F64: ctypes.c_double}


def _tables():
    _lib.kv_abi_list.restype = ctypes.c_uint32
    _lib.kv_abi_list.argtypes = [ctypes.POINTER(ctypes.POINTER(_Table)), ctypes.c_uint32]
    n = _lib.kv_abi_list(None, 0)
    out = (ctypes.POINTER(_Table) * n)()
    _lib.kv_abi_list(out, n)
    return [t.contents for t in out]


c = types.SimpleNamespace()   # every function, record and constant of the library, by its C name
modules = []                  # the modules whose tables were read, in dependency order
_records = {}                 # name -> (class, _Record)
_engine_types = {}            # a component's or an event type's name -> its record's class
_callbacks = {}               # address of a kv_abi_sig -> CFUNCTYPE


def _layout(members, size):
    """A struct's members [(name, ctype, offset)] as what a ctypes.Structure takes. The
    members alone when C's own rules put them where the library says, which is nearly
    always; otherwise packed, with the padding spelled out as members."""
    plain = [(n, t) for n, t, _ in members]
    probe = type("probe", (ctypes.Structure,), {"_fields_": plain})
    if ctypes.sizeof(probe) == size and all(getattr(probe, n).offset == o for n, _, o in members):
        return {"_fields_": plain}
    fields, at = [], 0
    for n, t, o in sorted(members, key=lambda m: m[2]) + [(None, None, size)]:
        if o > at:
            fields.append(("_pad%d" % at, ctypes.c_uint8 * (o - at)))
        if n:
            fields.append((n, t))
            at = o + ctypes.sizeof(t)
    return {"_pack_": 1, "_layout_": "ms", "_fields_": fields}


def _finish(name):
    """A record's class with its fields set: the records it holds by value first."""
    cls, rec = _records[name]
    if hasattr(cls, "_fields_"):
        return cls
    members = [(f.name.decode(), _ctype(f.type.contents), f.offset) for f in (rec.fields[i] for i in range(rec.field_count))]
    for k, v in _layout(members, rec.size).items():
        setattr(cls, k, v)
    if ctypes.sizeof(cls) != rec.size:
        raise ImportError("korvid: %s is %d bytes here and %d in the library" % (name, ctypes.sizeof(cls), rec.size))
    return cls


def _ctype(t):
    """A kv_abi_type as the ctypes type that crosses the ABI the same way."""
    k = t.kind
    if k == _VOID:
        return None
    if k in _SCALARS:
        return _SCALARS[k]
    if k == _RECORD:
        return _finish(t.name.decode())
    if k == _ARRAY:
        return _ctype(t.pointee.contents) * t.count
    if k == _FUNCTION:
        key = ctypes.addressof(t.sig.contents)
        if key not in _callbacks:
            s = t.sig.contents
            _callbacks[key] = ctypes.CFUNCTYPE(_ctype(s.ret.contents), *[_ctype(s.args[i].contents) for i in range(s.argc)])
        return _callbacks[key]
    if k == _POINTER:
        p = t.pointee.contents
        if p.kind == _CHAR:
            return ctypes.c_char_p
        if p.kind in (_VOID, _OPAQUE):
            return ctypes.c_void_p
        if p.kind == _RECORD:
            # A record no table lists (kv_abi_table itself) is pointed at and no more.
            known = _records.get(p.name.decode())
            return ctypes.POINTER(known[0]) if known else ctypes.c_void_p
        return ctypes.POINTER(_ctype(p))
    raise ImportError("korvid: the library describes a type of kind %d, which this korvid.py does not know" % k)


def _is_string(t):
    return t.kind == _POINTER and t.pointee.contents.kind == _CHAR


def _bind(fn):
    """One exported function: its symbol with its types, and str where C has char*."""
    sig = fn.sig.contents
    name = fn.name.decode()
    raw = getattr(_lib, name)
    raw.restype = _ctype(sig.ret.contents)
    raw.argtypes = [_ctype(sig.args[i].contents) for i in range(sig.argc)]
    takes = [i for i in range(sig.argc) if _is_string(sig.args[i].contents)]
    gives = _is_string(sig.ret.contents)
    if not takes and not gives:
        return raw

    def call(*args):
        if takes:
            args = list(args)
            for i in takes:
                if i < len(args) and isinstance(args[i], str):
                    args[i] = args[i].encode()
        r = raw(*args)
        return r.decode() if gives and r is not None else r
    call.__name__ = name
    return call


def _check():
    """What this file assumed to read the tables, against the tables."""
    for mine, name in ((_Type, "kv_abi_type"), (_Sig, "kv_abi_sig"), (_Fn, "kv_abi_fn"), (_Field, "kv_abi_field"),
                       (_Record, "kv_abi_record"), (_Const, "kv_abi_const"), (_Table, "kv_abi_table")):
        theirs = _records[name][0]
        same = ctypes.sizeof(mine) == ctypes.sizeof(theirs) and all(
            getattr(mine, n).offset == getattr(theirs, n).offset for n, _ in mine._fields_)
        if not same:
            raise ImportError("korvid: %s is not laid out as this korvid.py reads it: the library is of another ABI" % name)
    kinds = ("VOID", "BOOL", "CHAR", "I8", "I16", "I32", "I64", "U8", "U16", "U32", "U64", "F32", "F64",
             "POINTER", "ARRAY", "RECORD", "OPAQUE", "FUNCTION")
    if any(getattr(c, "KV_ABI_" + k) != i for i, k in enumerate(kinds)):
        raise ImportError("korvid: the library numbers KV_ABI_* otherwise than this korvid.py does")


def _make(cls, init):
    """Record.make(...): the record as its _init function leaves it, then the fields named.
    A record whose defaults are not zeros has one (kv_sprite_init)."""
    def make(*args, **fields):
        r = cls()
        if init:
            init(r, *args)
        for k, v in fields.items():
            setattr(r, k, v.encode() if isinstance(v, str) else v)   # a const char* member takes bytes
        return r
    return staticmethod(make)


def _load():
    tables = _tables()
    for t in tables:
        modules.append(t.module.decode())
        for i in range(t.record_count):
            r = t.records[i]
            _records[r.name.decode()] = (type(r.name.decode(), (ctypes.Structure,), {}), r)
    for name, (cls, rec) in _records.items():
        setattr(c, name, _finish(name))
        if rec.of:
            _engine_types[rec.of.decode()] = cls
    for t in tables:
        for i in range(t.const_count):
            setattr(c, t.consts[i].name.decode(), t.consts[i].value)
        for i in range(t.fn_count):
            setattr(c, t.fns[i].name.decode(), _bind(t.fns[i]))
    for name, (cls, _) in _records.items():
        cls.make = _make(cls, getattr(c, name + "_init", None))
    _check()


_load()


# ---- small things ------------------------------------------------------------------------------

def log(text, tag="python", level="info"):
    c.kv_log(getattr(c, "KV_LOG_" + level.upper()), tag, str(text))


def handle_index(h):
    """The row a live entity's handle names in its ktable."""
    return c.kv_handle_index_of(h)


def _const(prefix, value):
    """"sim" as KV_PHASE_SIM: an enumerator by the end of its name."""
    return getattr(c, prefix + value.upper()) if isinstance(value, str) else value


def _snake(name):
    return re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", name).lower()


def _text(s):
    return s.encode() if isinstance(s, str) else s


# A field of an event or a component declared here: (KV_FIELD_*, the ctypes type).
Bool, U8, U16, U32, U64 = (("BOOL", ctypes.c_bool), ("U8", ctypes.c_uint8), ("U16", ctypes.c_uint16),
                           ("U32", ctypes.c_uint32), ("U64", ctypes.c_uint64))
I8, I16, I32, I64 = ("I8", ctypes.c_int8), ("I16", ctypes.c_int16), ("I32", ctypes.c_int32), ("I64", ctypes.c_int64)
F32, F64, Handle = ("F32", ctypes.c_float), ("F64", ctypes.c_double), ("HANDLE", ctypes.c_uint64)
_FIELD_TYPES = {getattr(c, "KV_FIELD_" + n): t for n, t in (Bool, U8, U16, U32, U64, I8, I16, I32, I64, F32, F64, Handle)}
_FIELD_TYPES[c.KV_FIELD_CHAR] = ctypes.c_char


def _struct_of(info):
    """The class for a component or an event type the engine holds. The record a C header
    gives it, when one does (Transform2 is kv_transform2, with a kv_point2 in it: the table
    says so); else one made from the engine's field table, which every type has whether or
    not it has a header."""
    name = info.name.decode()
    known = _engine_types.get(name)
    if known and ctypes.sizeof(known) == info.size:
        return known
    members = []
    for f in (info.fields[i] for i in range(info.field_count)):
        t = _FIELD_TYPES[f.type]
        members.append((f.name.decode(), t * f.count if f.count > 1 else t, f.offset))
    return type(name, (ctypes.Structure,), _layout(members, info.size))


# ---- the engine and the context --------------------------------------------------------------

class Engine:
    """A running engine, as startup and the handlers see it. Pass it wherever C takes a
    kv_engine*."""
    _by_address = {}

    def __init__(self, address):
        self._as_parameter_ = ctypes.c_void_p(address)
        self._ids = {}
        self._types = {}
        self._names = None

    @classmethod
    def at(cls, address):
        e = cls._by_address.get(address)
        if e is None:
            e = cls._by_address[address] = cls(address)
        return e

    def _id(self, kind, name):
        key = (kind, name)
        if key not in self._ids:
            i = getattr(c, "kv_engine_%s_id" % kind)(self, name)
            if not i:
                raise KeyError("korvid: no %s named '%s'" % (kind, name))
            self._ids[key] = i
        return self._ids[key]

    def component(self, name):
        """A component's class, by its name in the engine: engine.component("Transform2")."""
        return self._type("component", name)

    def event(self, name):
        return self._type("event", name)

    def _type(self, kind, name):
        key = (kind, name)
        if key not in self._types:
            info = c.kv_type_info()
            getattr(c, "kv_engine_%s_info" % kind)(self, self._id(kind, name), info)
            self._types[key] = _struct_of(info)
        return self._types[key]

    def _component_of(self, value):
        """The id of the component a value is: by its class."""
        if self._names is None:
            self._names = {}
            for i in range(1, c.kv_engine_component_count(self) + 1):
                info = c.kv_type_info()
                if c.kv_engine_component_info(self, i, info):
                    self._names[_struct_of(info)] = i
        return self._names[type(value)]

    def spawn(self, ktable, *values):
        """A new entity of a ktable ("hello.blob"), each value one of its components."""
        vals = (c.kv_component_value * len(values))()
        for v, slot in zip(values, vals):
            slot.component = self._component_of(v)
            slot.data = ctypes.addressof(v)
            slot.size = ctypes.sizeof(v)
        return c.kv_entity_spawn(self, self._id("ktable", ktable), vals, len(values))

    def quit(self):
        c.kv_engine_request_quit(self)


class Context:
    """What a system or a handler is called with: its tick, and the data it declared. Pass
    it wherever C takes a kv_tick_context*. It is good for the call it came with."""

    def __init__(self, address, module):
        self._as_parameter_ = ctypes.c_void_p(address)
        self._module = module
        self.engine = Engine.at(c.kv_ctx_engine(self))

    dt = property(lambda self: c.kv_ctx_dt(self))
    tick = property(lambda self: c.kv_ctx_tick(self))

    def _ktable(self, name):
        ids = self.engine._ids
        key = ("ctx-ktable", self._module.name, name)
        if key not in ids:
            ids[key] = c.kv_ctx_ktable_id(self, name)
        return ids[key]

    def column(self, ktable, component, write=False):
        """One component's rows in one ktable, in place: column(".blob", "Transform2", write=True)[row]
        is the engine's memory, as the component's class. Dead rows are in it: see rows()."""
        cls = self.engine.component(component)
        rows = c.kv_rows()
        if not c.kv_ctx_column(self, self._ktable(ktable), self.engine._id("component", component), ctypes.sizeof(cls), write, rows):
            raise LookupError("korvid: %s.%s is not this unit's to %s" % (ktable, component, "write" if write else "read"))
        if rows.stride != ctypes.sizeof(cls):
            raise LookupError("korvid: %s.%s has rows %d bytes apart" % (ktable, component, rows.stride))
        return (cls * rows.rows).from_address(rows.data)

    def rows(self, ktable):
        """The rows of a ktable that hold a living entity."""
        kt = self._ktable(ktable)
        n = c.kv_ctx_rows(self, kt)
        alive = (ctypes.c_uint8 * n)()
        c.kv_ctx_alive(self, kt, alive, n)
        return [i for i in range(n) if alive[i]]

    def handles(self, ktable):
        """Each row's handle; 0 where nothing lives."""
        kt = self._ktable(ktable)
        n = c.kv_ctx_rows(self, kt)
        out = (ctypes.c_uint64 * n)()
        c.kv_ctx_handles(self, kt, out, n)
        return out

    def emit(self, event):
        return c.kv_ctx_emit(self, self._event_id(event), ctypes.addressof(event), ctypes.sizeof(event))

    def schedule_in(self, event, ticks):
        """The event, delivered `ticks` from now. Returns a ticket for cancel."""
        return c.kv_ctx_schedule_in(self, self._event_id(event), ctypes.addressof(event), ctypes.sizeof(event), ticks)

    def cancel(self, ticket):
        return c.kv_ctx_cancel(self, ticket)

    def _event_id(self, event):
        return self.engine._id("event", getattr(type(event), "_kv_event_", None) or type(event).__name__)


# ---- a module --------------------------------------------------------------------------------

class Module:
    """A module's tables, collected: what kv_module_desc holds, said with decorators."""

    def __init__(self, name, arena_reserve=0):
        self.name = name
        self.arena_reserve = arena_reserve
        self._events, self._ktables, self._systems, self._handlers = [], [], [], []
        self._startup = self._shutdown = None
        self._keep = []       # the callbacks, which the engine calls for as long as it runs (kv_module_build copies the rest)
        self.error = None     # the first exception a callback raised
        self._event_types = {}

    # -- declaring --
    def event(self, name, **fields):
        """An event type: game.event("Pulsed", blob=kv.Handle). Returns its class."""
        cls = type(name, (ctypes.Structure,), {"_fields_": [(n, t[1]) for n, t in fields.items()], "_kv_event_": name})
        table = (c.kv_field_desc * max(len(fields), 1))()
        for slot, (n, t) in zip(table, fields.items()):
            slot.name, slot.type, slot.count, slot.offset = n.encode(), getattr(c, "KV_FIELD_" + t[0]), 1, getattr(cls, n).offset
        self._keep.append(table)
        self._events.append(c.kv_event_desc(name=name.encode(), size=ctypes.sizeof(cls), align=ctypes.alignment(cls),
                                            fields=table if fields else None, field_count=len(fields)))
        self._event_types[name] = cls
        return cls

    def ktable(self, name, components, capacity, **more):
        self._ktables.append(c.kv_ktable_desc(name=name.encode(), components=components.encode(), capacity=capacity, **more))

    def system(self, name, phase, **sets):
        """A system: reads, writes, appends, emits, after and before are the engine's sets,
        as strings. It runs on the main thread, where the interpreter is."""
        def add(fn):
            d = c.kv_system_desc(name=name.encode(), phase=_const("KV_PHASE_", phase), state=c.KV_STATE_NONE, main_thread=True,
                                 **{k: _text(v) for k, v in sets.items()})
            d.fn = self._callback(type(d.fn), lambda ctx, user: fn(Context(ctx, self)), ctx_at=0)
            self._systems.append(d)
            return fn
        return add

    def handler(self, event, phase, name=None, **sets):
        """A handler of an event type, this module's (the class event() returned) or any
        module's by name ("KeyDown"). It is called with the context and the events."""
        ev = event if isinstance(event, str) else event._kv_event_

        def add(fn):
            d = c.kv_handler_desc(name=(name or ".on_" + _snake(ev)).encode(), event=ev.encode(), phase=_const("KV_PHASE_", phase),
                                  **{k: _text(v) for k, v in sets.items()})

            def call(ctx, events, count, user):
                cx = Context(ctx, self)
                cls = self._event_types.get(ev) or cx.engine.event(ev)
                fn(cx, (cls * count).from_address(events) if count else ())
            d.fn = self._callback(type(d.fn), call, ctx_at=0)
            self._handlers.append(d)
            return fn
        return add

    def startup(self, fn):
        """Called once with the Engine, when every module before this one is up."""
        self._startup = fn
        return fn

    def shutdown(self, fn):
        self._shutdown = fn
        return fn

    # -- building --
    def _callback(self, ctype, fn, ctx_at=None, engine_at=None, failed=None):
        """A Python function as a C callback. An exception cannot cross C: the first one is
        kept for run() to raise, and the engine is asked to quit."""
        def guarded(*args):
            try:
                r = fn(*args)
                return True if failed is not None and r is None else r
            except BaseException as e:   # KeyboardInterrupt lands here too, in whichever callback is running
                if self.error is None:
                    self.error = e
                    log("".join(traceback.format_exception(e)).rstrip(), tag=self.name, level="error")
                engine = c.kv_ctx_engine(args[ctx_at]) if ctx_at is not None else args[engine_at]
                c.kv_engine_request_quit(engine)
                return failed
        cb = ctype(guarded)
        self._keep.append(cb)
        return cb

    def _array(self, cls, items):
        arr = (cls * max(len(items), 1))(*items)
        self._keep.append(arr)
        return arr, len(items)

    def build(self):
        """The engine's record of the module (a kv_module*), for kv_frameloop_main or
        kv_engine_create."""
        d = c.kv_module_desc(struct_size=ctypes.sizeof(c.kv_module_desc), name=self.name.encode(), arena_reserve=self.arena_reserve)
        d.events, d.event_count = self._array(c.kv_event_desc, self._events)
        d.ktables, d.ktable_count = self._array(c.kv_ktable_desc, self._ktables)
        d.systems, d.system_count = self._array(c.kv_system_desc, self._systems)
        d.handlers, d.handler_count = self._array(c.kv_handler_desc, self._handlers)
        def started(e, me, user):
            # A new engine, perhaps where an old one was: what was remembered of that one goes.
            Engine._by_address.pop(e, None)
            return self._startup(Engine.at(e)) if self._startup else True
        d.startup = self._callback(type(d.startup), started, engine_at=0, failed=False)
        if self._shutdown:
            d.shutdown = self._callback(type(d.shutdown), lambda e, me, user: self._shutdown(Engine.at(e)), engine_at=0)
        self._keep.append(d)
        return c.kv_module_build(d)


def run(*game, argv=None, **config):
    """The window and the loop over the library's modules and then these: kv_frameloop_main.
    `config` is kv_frameloop_config's fields (title, width, height, ...). Returns the exit
    code; an exception one of the game's functions raised is raised again here."""
    cfg = c.kv_frameloop_config.make(**{k: _text(v) for k, v in config.items()})
    args = [a.encode() for a in (sys.argv if argv is None else argv)]
    cargs = (ctypes.c_char_p * (len(args) + 1))(*args)
    built = (ctypes.c_void_p * len(game))(*[m.build() for m in game])
    if not all(built):
        raise RuntimeError("korvid: a module could not be built (the log says which)")
    code = c.kv_frameloop_main(len(args), cargs, cfg, built, len(game))
    for m in game:
        if m.error is not None:
            raise m.error
    return code
