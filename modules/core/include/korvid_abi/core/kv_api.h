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
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "korvid_abi/core/kv_handle.h"

/* Bumped when a function's signature or a record's layout changes; adding a function,
 * a constant, or a field at the end of a record that carries its own size does not. */
#define KV_ABI_VERSION 1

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
/* One exported function: the symbol to look up, and how to call it. */
typedef struct kv_abi_fn {
    const char*       name;
    const kv_abi_sig* sig;
} kv_abi_fn;
/* One member of a record. */
typedef struct kv_abi_field {
    const char*        name;
    const kv_abi_type* type;
    uint32_t           offset; /* bytes from the start of the record */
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

/* ---- the log ------------------------------------------------------------------------- */

enum { KV_LOG_TRACE, KV_LOG_DEBUG, KV_LOG_INFO, KV_LOG_WARN, KV_LOG_ERROR, KV_LOG_OFF };

/* One line, as KV_INFO writes it: `tag` is who speaks, `text` is printed as it is (the
 * caller formats: no varargs cross the ABI). Any thread. */
KV_API void kv_log(uint8_t level, const char* tag, const char* text);

#ifdef __cplusplus
}
#endif
