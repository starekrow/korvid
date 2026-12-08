"""korvid for Python: the engine's C ABI, bound from what the library says about itself.

Nothing below names an engine function's signature or a struct's layout. The library
lists its tables (kv_abi_list: every exported function, every record with its fields and
offsets, every named constant), and importing this module turns them into ctypes
bindings: `c.kv_sprite_init`, `c.kv_sprite`, `c.KV_PHASE_SIM`. The only layouts written
out here are the eight records the tables themselves are made of, which have to be read
before anything can be (docs/design/c-abi.md).

The tables also say what C's types do not (kv_abi_param), and a function is bound by it:
its parameters have their names, a list goes where C takes a pointer and a count, what C
writes through a pointer comes back as the result, and an enumerator can be named by the
end of its name. Each function's __doc__ is how it is called here and in C:

    c.kv_ctx_alive(ctx, ktable_id)            # C: (ctx, ktable_id, out, cap) -> uint32
    c.kv_action_axis(actions, id)             # a kv_vec2
    c.kv_input_actions(engine, [move, pulse]) # the count is the list's
    c.kv_log("info", "tag", "text")           # or c.KV_LOG_INFO

Every argument given, in C's order, is the C call as it stands.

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

__all__ = ["c", "Module", "Engine", "Context", "run", "log", "handle_index", "abi_json",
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
# The eight records of korvid_abi/core/kv_api.h. Everything else comes from them.

class _Type(ctypes.Structure):
    pass


class _Sig(ctypes.Structure):
    _fields_ = [("ret", ctypes.POINTER(_Type)), ("args", ctypes.POINTER(ctypes.POINTER(_Type))), ("argc", ctypes.c_uint32)]


_Type._fields_ = [("kind", ctypes.c_uint8), ("count", ctypes.c_uint32), ("name", ctypes.c_char_p),
                  ("pointee", ctypes.POINTER(_Type)), ("sig", ctypes.POINTER(_Sig))]


class _Param(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("dir", ctypes.c_uint8), ("flags", ctypes.c_uint8),
                ("len", ctypes.c_char_p), ("of", ctypes.c_char_p)]


class _Fn(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("sig", ctypes.POINTER(_Sig)),
                ("params", ctypes.POINTER(_Param)), ("ret", ctypes.POINTER(_Param))]


class _Field(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("type", ctypes.POINTER(_Type)), ("offset", ctypes.c_uint32),
                ("flags", ctypes.c_uint8), ("len", ctypes.c_char_p), ("of", ctypes.c_char_p)]


class _Record(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("size", ctypes.c_uint32), ("align", ctypes.c_uint32),
                ("fields", ctypes.POINTER(_Field)), ("field_count", ctypes.c_uint32), ("of", ctypes.c_char_p)]


class _Const(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("value", ctypes.c_int64), ("group", ctypes.c_char_p)]


class _Table(ctypes.Structure):
    _fields_ = [("module", ctypes.c_char_p), ("version", ctypes.c_uint32),
                ("fns", ctypes.POINTER(_Fn)), ("fn_count", ctypes.c_uint32),
                ("records", ctypes.POINTER(_Record)), ("record_count", ctypes.c_uint32),
                ("consts", ctypes.POINTER(_Const)), ("const_count", ctypes.c_uint32)]


# KV_ABI_*: the order of the enum in kv_api.h. This list and the eight records above are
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
_groups = {}                  # an enumeration ("KV_PHASE") -> {"sim": 2, ...}
_inits = {}                   # a record's name -> the function that gives it its defaults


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


def _pointee(t):
    """What a pointer points at, as a ctypes type, when it is something C can lay out."""
    if t.kind != _POINTER or _is_string(t) or t.pointee.contents.kind in (_VOID, _OPAQUE):
        return None
    return _ctype(t.pointee.contents)


def _text(s):
    return s.encode() if isinstance(s, str) else s


def _enum(group, value, bits=False):
    """"sim" as KV_PHASE_SIM: an enumerator by what follows its group's name. With `bits`,
    several: "cosmetic|prev", or a list of them."""
    if isinstance(value, int):
        return value
    names = _groups.get(group)
    if names is None:
        raise ImportError("korvid: the library names an enumeration %s and lists no constant of it" % group)
    if bits:
        parts = [p.strip() for p in value.split("|")] if isinstance(value, str) else list(value)
        n = 0
        for part in parts:
            n |= _enum(group, part)
        return n
    try:
        return names[value.lower()]
    except KeyError:
        raise ValueError("korvid: %s has no '%s' (it has %s)" % (group, value, ", ".join(names))) from None


def _array(elem, items):
    """A list as the C array a pointer and a count take. An array of pointers has a null
    after its last, as argv does."""
    items = [_text(i) if elem is ctypes.c_char_p else getattr(i, "_as_parameter_", i) for i in items]
    return (elem * (len(items) + (1 if elem in (ctypes.c_char_p, ctypes.c_void_p) else 0)))(*items)


def _counted(value, elem):
    """What goes where C takes a pointer to several, how many there are, and what to keep."""
    if value is None:
        return None, 0
    if isinstance(value, ctypes.Array):
        return value, len(value)
    if isinstance(value, (list, tuple)):
        arr = _array(elem, value) if value else None
        return arr, len(value)
    raise TypeError("korvid: a list or a ctypes array goes here, not %s" % type(value).__name__)


def _sized(value):
    """What goes where C takes a pointer to one thing and its size in bytes."""
    if value is None:
        return None, 0
    if isinstance(value, (bytes, bytearray)):
        return bytes(value), len(value)
    return ctypes.byref(value), ctypes.sizeof(value)


class _Arg:
    """One parameter as its type and its notes describe it."""

    def __init__(self, t, note):
        self.name = note.name.decode() if note.name else None
        self.out = note.dir == c.KV_ABI_DIR_OUT
        self.flags = note.flags
        self.len = note.len.decode() if note.len else None
        self.of = note.of.decode() if note.of else None
        self.string = _is_string(t) and not self.out   # a char* the function fills is a buffer of bytes
        self.pointee = ctypes.c_char if _is_string(t) and self.out else _pointee(t)

    def has(self, flag):
        return bool(self.flags & flag)

    def given(self, v):
        """A value on its way in: text as bytes, an enumerator by name."""
        if self.string:
            return _text(v)
        if self.of and not isinstance(v, int):
            return _enum(self.of, v, self.has(c.KV_ABI_FLAG_BITS))
        return v


def _bind(fn):
    """One exported function, called as its notes allow: the arguments C needs and Python
    can work out for itself are left out, and what C writes through a pointer comes back."""
    sig = fn.sig.contents
    name = fn.name.decode()
    raw = getattr(_lib, name)
    raw.restype = _ctype(sig.ret.contents)
    raw.argtypes = [_ctype(sig.args[i].contents) for i in range(sig.argc)]
    args = [_Arg(sig.args[i].contents, fn.params[i]) for i in range(sig.argc)]
    ret = _Arg(sig.ret.contents, fn.ret.contents)
    at = {a.name: i for i, a in enumerate(args)}

    # What the caller leaves out: a count the list it counts has, a size the thing it
    # measures has, and what the function only writes.
    counts, made, total = {}, [], None
    for i, a in enumerate(args):
        if a.out and a.has(c.KV_ABI_FLAG_TOTAL):
            total = i
            counts[at[a.len]] = i
            made.append(i)
        elif a.out and not a.len:
            made.append(i)
            if a.has(c.KV_ABI_FLAG_INIT):
                _inits.setdefault(sig.args[i].contents.pointee.contents.name.decode(), name)
        elif a.len and not a.out:
            counts[at[a.len]] = i
    asked = [i for i in range(len(args)) if i not in counts and i not in made]
    drops = total is not None or (made and raw.restype is ctypes.c_bool)   # the count that filled the array; whether there is anything to hand back
    c_form = "%s(%s)" % (name, ", ".join(a.name for a in args))
    py_form = "%s(%s)" % (name, ", ".join(args[i].name for i in asked))

    def whole(given):
        r = raw(*[a.given(v) for a, v in zip(args, given)])
        return r.decode() if ret.string and r is not None else r

    def call(*given, **named):
        if len(given) == len(args) and not named:
            return whole(given)
        if len(given) > len(asked):
            raise TypeError("korvid: %s, or as C has it %s" % (py_form, c_form))
        full, keep = [None] * len(args), []
        for i, v in zip(asked, given):
            full[i] = v
        for k, v in named.items():
            if k not in at or at[k] not in asked[len(given):]:
                raise TypeError("korvid: %s takes no '%s' here: %s" % (name, k, py_form))
            full[at[k]] = v
        missing = [args[i].name for i in asked[len(given):] if args[i].name not in named]
        if missing:
            raise TypeError("korvid: %s lacks %s: %s" % (name, ", ".join(missing), py_form))
        for i in asked:
            full[i] = args[i].given(full[i])
        for n, i in counts.items():
            if i == total:
                continue
            full[i], full[n] = _sized(full[i]) if args[i].has(c.KV_ABI_FLAG_BYTES) else _counted(full[i], args[i].pointee)
            keep.append(full[i])
        outs = []
        for i in made:
            if i == total:
                cap = at[args[i].len]
                full[i], full[cap] = None, 0
                n = raw(*full)                       # asked how many
                outs.append((args[i].pointee * n)())
                full[i], full[cap] = outs[-1], n
            else:
                outs.append(args[i].pointee())
                full[i] = ctypes.byref(outs[-1])
        r = raw(*full)
        if drops and total is None and not r:
            return None
        results = [] if drops or raw.restype is None else [r.decode() if ret.string and r is not None else r]
        results += [o.value.decode() if getattr(o, "_type_", None) is ctypes.c_char else
                    o.value if isinstance(o, ctypes._SimpleCData) else o for o in outs]
        return results[0] if len(results) == 1 else tuple(results) if results else None

    call.__name__ = name
    call.__doc__ = py_form if py_form == c_form else "%s    C: %s" % (py_form, c_form)
    return call


def _check():
    """What this file assumed to read the tables, against the tables."""
    for mine, name in ((_Type, "kv_abi_type"), (_Sig, "kv_abi_sig"), (_Param, "kv_abi_param"), (_Fn, "kv_abi_fn"), (_Field, "kv_abi_field"),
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
    # Every enumeration a note names has constants.
    for cls, rec in _records.values():
        for group in (n[2] for n in cls._kv_notes_.values() if n[2]):
            if group not in _groups:
                raise ImportError("korvid: %s names an enumeration %s that no table lists" % (rec.name.decode(), group))


def _make(cls):
    """Record.make(...): the record as its defaults leave it, then the fields named. A
    record whose defaults are not zeros has a function that sets them (kv_sprite_init: the
    table says which), and make's positional arguments are that function's. A field takes
    what its notes allow: text for a const char*, "sim" for an enumerator, a list for a
    pointer that another field counts, and for a pointer another field sizes, the thing."""
    def make(*args, **fields):
        init = _inits.get(cls.__name__)
        r = getattr(c, init)(*args) if init else cls(*args)
        r._kv_keep = keep = []   # what the record points at, alive as long as this object is
        for k, v in fields.items():
            flags, counter, group, pointee = cls._kv_notes_.get(k, (0, None, None, None))
            if counter:
                v, n = _sized(v) if flags & c.KV_ABI_FLAG_BYTES else _counted(v, pointee)
                setattr(r, counter, n)
                keep.append(v)
                if flags & c.KV_ABI_FLAG_BYTES and v is not None:
                    v = ctypes.cast(v, ctypes.c_void_p)
            elif group:
                v = _enum(group, v, bool(flags & c.KV_ABI_FLAG_BITS))
            else:
                v = _text(v)
            keep.append(v)
            setattr(r, k, v)
        return r
    return staticmethod(make)


def _load():
    tables = _tables()
    for t in tables:
        modules.append(t.module.decode())
        for i in range(t.record_count):
            r = t.records[i]
            _records[r.name.decode()] = (type(r.name.decode(), (ctypes.Structure,), {}), r)
        for i in range(t.const_count):
            k = t.consts[i]
            setattr(c, k.name.decode(), k.value)
            if k.group:
                _groups.setdefault(k.group.decode(), {})[k.name.decode()[len(k.group) + 1:].lower()] = k.value
    for name, (cls, rec) in _records.items():
        setattr(c, name, _finish(name))
        if rec.of:
            _engine_types[rec.of.decode()] = cls
        cls._kv_notes_ = {}
        for f in (rec.fields[i] for i in range(rec.field_count)):
            t = f.type.contents
            pointee = _pointee(t)
            cls._kv_notes_[f.name.decode()] = (f.flags, f.len.decode() if f.len else None, f.of.decode() if f.of else None, pointee)
    for t in tables:
        for i in range(t.fn_count):
            setattr(c, t.fns[i].name.decode(), _bind(t.fns[i]))
    for name, (cls, _) in _records.items():
        cls.make = _make(cls)
    _check()


_load()


# ---- small things ------------------------------------------------------------------------------

def log(text, tag="python", level="info"):
    c.kv_log(level, tag, str(text))


def abi_json():
    """The library's tables as JSON text (kv_abi_dump): what a generator of bindings for a
    language that cannot load the library reads. From a shell, with the library beside
    this file or named by KORVID_LIB:  python3 korvid.py --abi-json [FILE]"""
    listed = _tables()
    return c.kv_abi_dump((ctypes.POINTER(c.kv_abi_table) * len(listed))(
        *[ctypes.cast(ctypes.pointer(t), ctypes.POINTER(c.kv_abi_table)) for t in listed]))


def handle_index(h):
    """The row a live entity's handle names in its ktable."""
    return c.kv_handle_index_of(h)


def _snake(name):
    return re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", name).lower()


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
            self._types[key] = _struct_of(getattr(c, "kv_engine_%s_info" % kind)(self, self._id(kind, name)))
        return self._types[key]

    def _component_of(self, value):
        """The id of the component a value is: by its class."""
        if self._names is None:
            self._names = {}
            for i in range(1, c.kv_engine_component_count(self) + 1):
                info = c.kv_engine_component_info(self, i)
                if info:
                    self._names[_struct_of(info)] = i
        return self._names[type(value)]

    def spawn(self, ktable, *values):
        """A new entity of a ktable ("hello.blob"), each value one of its components."""
        return c.kv_entity_spawn(self, self._id("ktable", ktable),
                                 [c.kv_component_value.make(component=self._component_of(v), data=v) for v in values])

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
        rows = c.kv_ctx_column(self, self._ktable(ktable), self.engine._id("component", component), ctypes.sizeof(cls), write)
        if rows is None:
            raise LookupError("korvid: %s.%s is not this unit's to %s" % (ktable, component, "write" if write else "read"))
        if rows.stride != ctypes.sizeof(cls):
            raise LookupError("korvid: %s.%s has rows %d bytes apart" % (ktable, component, rows.stride))
        return (cls * rows.rows).from_address(rows.data)

    def rows(self, ktable):
        """The rows of a ktable that hold a living entity."""
        return [i for i, alive in enumerate(c.kv_ctx_alive(self, self._ktable(ktable))) if alive]

    def handles(self, ktable):
        """Each row's handle; 0 where nothing lives."""
        return c.kv_ctx_handles(self, self._ktable(ktable))

    def emit(self, event):
        return c.kv_ctx_emit(self, self._event_id(event), event)

    def schedule_in(self, event, ticks):
        """The event, delivered `ticks` from now. Returns a ticket for cancel."""
        return c.kv_ctx_schedule_in(self, self._event_id(event), event, ticks)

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
        self._keep = []       # the callbacks, which the engine calls for as long as it runs: the members the
                              # tables mark KV_ABI_FLAG_KEPT (kv_module_build copies the rest)
        self.error = None     # the first exception a callback raised
        self._event_types = {}

    # -- declaring --
    def event(self, name, **fields):
        """An event type: game.event("Pulsed", blob=kv.Handle). Returns its class."""
        cls = type(name, (ctypes.Structure,), {"_fields_": [(n, t[1]) for n, t in fields.items()], "_kv_event_": name})
        table = [c.kv_field_desc.make(name=n, type=t[0], count=1, offset=getattr(cls, n).offset) for n, t in fields.items()]
        self._events.append(c.kv_event_desc.make(name=name, size=ctypes.sizeof(cls), align=ctypes.alignment(cls), fields=table))
        self._event_types[name] = cls
        return cls

    def ktable(self, name, components, capacity, **more):
        self._ktables.append(c.kv_ktable_desc.make(name=name, components=components, capacity=capacity, **more))

    def system(self, name, phase, **sets):
        """A system: reads, writes, appends, emits, after and before are the engine's sets,
        as strings. It runs on the main thread, where the interpreter is."""
        def add(fn):
            d = c.kv_system_desc.make(name=name, phase=phase, state="none", main_thread=True, **sets)
            d.fn = self._callback(type(d.fn), lambda ctx, user: fn(Context(ctx, self)), ctx_at=0)
            self._systems.append(d)
            return fn
        return add

    def handler(self, event, phase, name=None, **sets):
        """A handler of an event type, this module's (the class event() returned) or any
        module's by name ("KeyDown"). It is called with the context and the events."""
        ev = event if isinstance(event, str) else event._kv_event_

        def add(fn):
            d = c.kv_handler_desc.make(name=name or ".on_" + _snake(ev), event=ev, phase=phase, **sets)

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

    def build(self):
        """The engine's record of the module (a kv_module*), for kv_frameloop_main or
        kv_engine_create."""
        d = c.kv_module_desc.make(struct_size=ctypes.sizeof(c.kv_module_desc), name=self.name, arena_reserve=self.arena_reserve,
                                  events=self._events, ktables=self._ktables, systems=self._systems, handlers=self._handlers)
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
    built = [m.build() for m in game]
    if not all(built):
        raise RuntimeError("korvid: a module could not be built (the log says which)")
    code = c.kv_frameloop_main(sys.argv if argv is None else argv, c.kv_frameloop_config.make(**config), built)
    for m in game:
        if m.error is not None:
            raise m.error
    return code


if __name__ == "__main__":
    if len(sys.argv) in (2, 3) and sys.argv[1] == "--abi-json":
        if len(sys.argv) == 3:
            with open(sys.argv[2], "w", encoding="utf-8", newline="\n") as f:
                f.write(abi_json())
        else:
            sys.stdout.write(abi_json())
    else:
        sys.exit("usage: python3 korvid.py --abi-json [FILE]")
