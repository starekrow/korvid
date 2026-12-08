/* Korvid core: the C ABI's ground, and its description of itself. SKETCH: see
 * docs/design/c-abi.md, which has the rules these headers are written to and what is
 * still open.
 *
 * Every header named kv_*.h is C: C11, fixed-width integers, plain structs, opaque
 * pointers, functions with C linkage. Together they are the engine's C ABI: what a
 * program in C, or in any language that can call C, builds a game on. The C++ headers
 * beside them stay the engine's own interface; a kv_*.h function is a thin call into it.
 *
 * The ABI describes itself (docs/principles.md, 2: declarative stomps immediate). Each
 * module that has C headers also has one kv_abi_table: every function with its signature,
 * every record with its fields, every constant with its value. A binding for another
 * language is written once, against the tables, and reads them when it loads the
 * library: nothing is generated per header and nothing is typed twice. The tables are
 * made by the compiler from the declarations themselves (korvid/core/abi_table.h), so a
 * row can't disagree with the function it describes.
 *
 * What a C type does not say, the table's notes do (kv_abi_param, and the same three
 * members of kv_abi_field): a parameter's name, which way a pointer's data goes, which
 * sibling counts what it points at, which constants an integer holds one of, and whether
 * the engine keeps the pointer. A binding passes a list where C takes a pointer and a
 * count, returns what C writes through a pointer, and takes "sim" for KV_PHASE_SIM, with
 * no line of its own about any one function.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "korvid_abi/core/kv_handle.h"

/* Bumped when a function's signature or a record's layout changes; adding a function,
 * a constant, or a field at the end of a record that carries its own size does not. */
#define KV_ABI_VERSION 2 /* 2: notes (kv_abi_param; kv_abi_fn, kv_abi_field and kv_abi_const grew) */

/* Marks what a shared library built from the engine exports. */
#if defined(_WIN32)
#  if defined(KV_ABI_BUILD)
#    define KV_API __declspec(dllexport)
#  elif defined(KV_ABI_SHARED)
#    define KV_API __declspec(dllimport)
#  else
#    define KV_API
#  endif
#else
#  define KV_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* The engine's own records, seen from C as pointers only. */
typedef struct kv_engine          kv_engine;          /* kv::Engine */
typedef struct kv_tick_context    kv_tick_context;    /* kv::TickContext: valid for the call it was passed to */
typedef struct kv_module          kv_module;          /* kv::ModuleDesc: a module's record */
typedef struct kv_module_instance kv_module_instance; /* kv::ModuleInstance: a started module, in its startup and shutdown */

/* KV_ABI_VERSION as the library was built: a binding compares it with the one it knows. */
KV_API uint32_t kv_abi_version(void);

/* ---- the ABI, described ------------------------------------------------------------- */

enum {
    KV_ABI_VOID, KV_ABI_BOOL, KV_ABI_CHAR, /* char: a byte of UTF-8; a pointer to it is a NUL-terminated string */
    KV_ABI_I8, KV_ABI_I16, KV_ABI_I32, KV_ABI_I64,
    KV_ABI_U8, KV_ABI_U16, KV_ABI_U32, KV_ABI_U64,
    KV_ABI_F32, KV_ABI_F64,
    KV_ABI_POINTER,  /* to `pointee` */
    KV_ABI_ARRAY,    /* `count` of `pointee`, in a record */
    KV_ABI_RECORD,   /* a struct with a kv_abi_record of this name */
    KV_ABI_OPAQUE,   /* a struct C never sees inside: only pointers to it */
    KV_ABI_FUNCTION, /* a pointer to a function of `sig`: a callback */
};

typedef struct kv_abi_type kv_abi_type;
/* A function's shape: what it returns and takes. */
typedef struct kv_abi_sig {
    const kv_abi_type*        ret;
    const kv_abi_type* const* args;
    uint32_t                  argc;
} kv_abi_sig;
/* One C type. */
struct kv_abi_type {
    uint8_t            kind;    /* KV_ABI_* */
    uint32_t           count;   /* Array: elements */
    const char*        name;    /* a scalar's C name; a record's or an opaque struct's tag */
    const kv_abi_type* pointee; /* Pointer, Array */
    const kv_abi_sig*  sig;     /* Function */
};

/* Which way a pointer's data goes. Out: the function writes it and reads nothing that was
 * there, so a binding can make the thing pointed at and hand it back as a result. */
enum { KV_ABI_DIR_IN, KV_ABI_DIR_OUT, KV_ABI_DIR_INOUT };
/* What else is true of a parameter, a return value or a member. */
enum {
    KV_ABI_FLAG_NULLABLE = 1,  /* a pointer: null is taken (a parameter) or may come back (a return). One
                                * without it is never null. Not said of members: a record's zeros are its defaults */
    KV_ABI_FLAG_KEPT     = 2,  /* a pointer the engine goes on using after the call (for a member: after the
                                * call the record was passed to): the caller keeps what it points at alive.
                                * Without it the engine has copied what it needs by the time the call returns */
    KV_ABI_FLAG_BITS     = 4,  /* with `of`: any of the group's constants, or'd together, or none */
    KV_ABI_FLAG_BYTES    = 8,  /* with `len`: the sibling holds the size in bytes of the one thing pointed at,
                                * not a count of elements */
    KV_ABI_FLAG_TOTAL    = 16, /* an Out array with `len`: the function returns how many there are in all,
                                * whatever the capacity was, and takes null with a capacity of 0 to be asked */
    KV_ABI_FLAG_INIT     = 32, /* an Out record: the function is how that record gets its defaults */
};
/* What a parameter's, a return value's or a member's type leaves unsaid. All zero says:
 * taken as it is, and if a pointer, to one thing, never null, read during the call only. */
typedef struct kv_abi_param {
    const char* name;  /* as the header spells it; null for a return value */
    uint8_t     dir;   /* KV_ABI_DIR_*: for a pointer */
    uint8_t     flags; /* KV_ABI_FLAG_* */
    const char* len;   /* a pointer to several: the name of the parameter that counts them (their
                        * capacity, for an Out array). For a return value, the Out parameter that does */
    const char* of;    /* an integer that holds one of a group of constants: the group ("KV_PHASE") */
} kv_abi_param;
/* One exported function: the symbol to look up, and how to call it. */
typedef struct kv_abi_fn {
    const char*         name;
    const kv_abi_sig*   sig;
    const kv_abi_param* params; /* sig->argc of them, in order */
    const kv_abi_param* ret;    /* the return value's */
} kv_abi_fn;
/* One member of a record. `flags`, `len` and `of` are kv_abi_param's, `len` naming another
 * member. */
typedef struct kv_abi_field {
    const char*        name;
    const kv_abi_type* type;
    uint32_t           offset; /* bytes from the start of the record */
    uint8_t            flags;
    const char*        len;
    const char*        of;
} kv_abi_field;
/* One struct that crosses the ABI by value or by pointer. */
typedef struct kv_abi_record {
    const char*         name;
    uint32_t            size, align;
    const kv_abi_field* fields;
    uint32_t            field_count;
    const char*         of; /* the component or event type this struct is, by its name in the
                             * engine ("Transform2" for kv_transform2); null for any other record */
} kv_abi_record;
/* One named integer: an enumerator, a limit. */
typedef struct kv_abi_const {
    const char* name;
    int64_t     value;
    const char* group; /* the enumeration it is one of, which its name starts with ("KV_PHASE" for
                        * KV_PHASE_SIM): what a parameter's or a member's `of` names. Null for a
                        * constant that stands alone */
} kv_abi_const;
/* Everything one module's C headers declare. */
typedef struct kv_abi_table {
    const char*          module; /* "core", as in module.lua */
    uint32_t             version; /* KV_ABI_VERSION when it was built */
    const kv_abi_fn*     fns;
    uint32_t             fn_count;
    const kv_abi_record* records;
    uint32_t             record_count;
    const kv_abi_const*  consts;
    uint32_t             const_count;
} kv_abi_table;

/* The records above are in core's table like any other, and the KV_ABI_* kinds among its
 * constants: a binding has to know them before it can read a table, and can then check
 * what it knows against what the library says. */

/* core's own table. Every module with C headers has one, kv_abi_<module>; kormake will
 * list the ones a library links, as it lists modules (docs/design/c-abi.md). */
KV_API const kv_abi_table* kv_abi_core(void);

/* The tables as JSON text, for a tool that cannot load the library to read them: a
 * generator of bindings for a language that wants its types when it compiles (Zig, Rust).
 * Everything the tables hold and nothing else, with names where they have numbers: a
 * type's kind is "u32" or "pointer", a direction "out", the flags a list of "nullable",
 * "kept", "bits", "bytes", "total", "init".
 *
 *   {"abi": 2, "modules": [{"module": "core",
 *     "consts":  [{"name": "KV_PHASE_SIM", "value": 2, "group": "KV_PHASE"}],
 *     "records": [{"name": "kv_rows", "size": 24, "align": 8,
 *                  "fields": [{"name": "data", "type": {"kind": "pointer", "to": {"kind": "void"}}, "offset": 0}]}],
 *     "fns":     [{"name": "kv_ctx_alive", "ret": {"type": {"kind": "u32"}},
 *                  "params": [{"name": "out", "type": {"kind": "pointer", "to": {"kind": "u8"}},
 *                              "dir": "out", "flags": ["total"], "len": "cap"}]}]}]}
 *
 * A member that would be null, zero, "in" or an empty list is left out. A record has "of"
 * when it is a component or an event type; a type is {"kind", then "to" (pointer),
 * "count" and "to" (array), "name" (record, opaque) or "ret" and "args" (function)}.
 *
 * Writes at most `cap` bytes into `out`, the last a NUL, and returns how many the whole
 * text takes, its NUL included: ask with null and 0, then call again. Any thread. */
KV_API uint32_t kv_abi_dump(const kv_abi_table* const* tables, uint32_t count, char* out, uint32_t cap);

/* ---- the log ------------------------------------------------------------------------- */

enum { KV_LOG_TRACE, KV_LOG_DEBUG, KV_LOG_INFO, KV_LOG_WARN, KV_LOG_ERROR, KV_LOG_OFF };

/* One line, as KV_INFO writes it: `tag` is who speaks, `text` is printed as it is (the
 * caller formats: no varargs cross the ABI). Any thread. */
KV_API void kv_log(uint8_t level, const char* tag, const char* text);

#ifdef __cplusplus
}
#endif
