/* Korvid core: a module declared from C. SKETCH (docs/design/c-abi.md).
 *
 * The same record a C++ module writes as a ModuleDesc (korvid/core/module.h), in C: tables
 * of components, ktables, event types, resources, systems and handlers, with a startup and
 * a shutdown. kv_module_build checks nothing itself; it copies the record, strings and
 * field tables included, into the form engine_init reads, so the caller's tables may be
 * temporaries (a Python binding's are). What it returns goes in the list an engine is
 * made from (kv_engine_create), after every module it depends on, and is freed with
 * kv_module_free once that engine is gone.
 *
 *   static void steer(kv_tick_context* ctx, void* user) { ... }
 *   static const kv_ktable_desc k_ktables[] = {{.name = ".blob", .components = "Transform2, Sprite", .capacity = 1}};
 *   static const kv_system_desc k_systems[] = {
 *       {.name = ".steer", .phase = KV_PHASE_SIM, .fn = steer, .reads = "input.actions, .blob.@alive", .writes = ".blob.Transform2"},
 *   };
 *   static const kv_module_desc k_hello = {
 *       .struct_size = sizeof(kv_module_desc), .name = "hello",
 *       .ktables = k_ktables, .ktable_count = 1, .systems = k_systems, .system_count = 1,
 *   };
 *   const kv_module* hello = kv_module_build(&k_hello);
 *
 * Names, sets and the rules engine_init holds a module to are the C++ side's, unchanged:
 * docs/concepts/modules.md. What differs is only what C has no way to say. A function
 * takes a `user` pointer, handed back on every call (a closure, for a language that has
 * them). A handler names its event type as a string. Ids are looked up by name once the
 * engine is up (kv_engine.h) instead of landing in slots. Module state is one pointer
 * with no type the engine can check.
 *
 * Not in the sketch: parts, triggers, CLI commands and mounts, append resources.
 */
#pragma once
#include "korvid_abi/core/kv_api.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- field tables --------------------------------------------------------------------- */

/* A field's scalar type: kv::FieldType, value for value. */
enum {
    KV_FIELD_BOOL, KV_FIELD_U8, KV_FIELD_U16, KV_FIELD_U32, KV_FIELD_U64,
    KV_FIELD_I8, KV_FIELD_I16, KV_FIELD_I32, KV_FIELD_I64,
    KV_FIELD_F32, KV_FIELD_F64,
    KV_FIELD_HANDLE, /* a kv_handle */
    KV_FIELD_CHAR,   /* count bytes of NUL-terminated UTF-8 */
};

/* One member of a component, an event or a resource: `count` scalars of `type` at
 * `offset`. kv::FieldDesc, byte for byte, so the engine's own tables are read as these. */
typedef struct kv_field_desc {
    const char* name;
    uint8_t     type;   /* KV_FIELD_* */
    uint16_t    count;  /* 1 for a float, 2 for a kv_vec2, N for a char[N] */
    uint16_t    offset; /* bytes from the start of the struct */
} kv_field_desc;

/* One row of a C struct's field table: KV_FIELD_OF(Velocity, spin, KV_FIELD_F32, 1). */
#define KV_FIELD_OF(T, member, type, count) {#member, (type), (count), (uint16_t)offsetof(T, member)}

/* ---- the tables ------------------------------------------------------------------------ */

enum { KV_COMP_COSMETIC = 1, KV_COMP_PREV = 2 };    /* kv::ComponentFlags */
enum { KV_EVENT_NEXT_TICK = 1, KV_EVENT_STALE_OK = 2 }; /* kv::EventFlags */
enum { KV_PHASE_INPUT, KV_PHASE_PRE_SIM, KV_PHASE_SIM, KV_PHASE_POST_SIM, KV_PHASE_FRAME, KV_PHASE_WORK }; /* kv::Phase */
enum { KV_STATE_WRITE, KV_STATE_READ, KV_STATE_NONE }; /* kv::StateUse */
enum { KV_RUN_UNPAUSED, KV_RUN_ALWAYS };            /* kv::RunWhen */
enum { KV_EARLY_READS_ORDER, KV_EARLY_READS_SNAPSHOT }; /* kv::EarlyReads */

/* A component: a plain struct and its field table. Its name is global, as in C++. */
typedef struct kv_component_desc {
    const char*          name;
    uint32_t             size, align;
    const kv_field_desc* fields;
    uint32_t             field_count;
    uint32_t             flags; /* KV_COMP_* */
} kv_component_desc;

/* An event type. With fields, events naming dead entities are dropped before delivery. */
typedef struct kv_event_desc {
    const char*          name;
    uint32_t             size, align;
    const kv_field_desc* fields;      /* may be null */
    uint32_t             field_count;
    uint32_t             flags;       /* KV_EVENT_* */
    const void*          defaults;    /* `size` bytes: the event with nothing set; null: zeros */
} kv_event_desc;

/* A ktable: kv::KTableDesc. */
typedef struct kv_ktable_desc {
    const char* name;        /* ".blob": the module's own */
    const char* components;  /* "Transform2, Sprite": names, from any module */
    uint32_t    capacity;
    const char* attachable;  /* may be null */
    bool        cosmetic, still, props;
    uint8_t     early_reads; /* KV_EARLY_READS_* */
} kv_ktable_desc;

/* A published resource: kv::ResourceDesc, without `apply`. */
typedef struct kv_resource_desc {
    const char*          name;
    const kv_field_desc* fields; /* set: sim state, hashed; the object is plain data of the table's size */
    uint32_t             field_count;
    bool                 cosmetic;
} kv_resource_desc;

/* A system's function. `ctx` is for this call only. */
typedef void (*kv_system_fn)(kv_tick_context* ctx, void* user);
/* A handler's: `count` events of its type, `events` their packed bytes. */
typedef void (*kv_handler_fn)(kv_tick_context* ctx, const void* events, uint32_t count, void* user);

/* A system: kv::SystemDesc, and a `user` pointer for its function. */
typedef struct kv_system_desc {
    const char*  name;
    uint8_t      phase; /* KV_PHASE_*; required */
    kv_system_fn fn;
    void*        user;
    const char*  reads, *writes, *appends, *emits, *after, *before;
    uint8_t      state; /* KV_STATE_* */
    uint8_t      runs;  /* KV_RUN_* */
    bool         main_thread;
} kv_system_desc;

/* A handler: kv::HandlerDesc, its event type by name. */
typedef struct kv_handler_desc {
    const char*   name;
    const char*   event; /* "KeyDown": any module's event type */
    uint8_t       phase;
    kv_handler_fn fn;
    void*         user;
    const char*   reads, *writes, *appends, *emits, *after, *before;
    bool          any_thread;
} kv_handler_desc;

/* False fails the engine's start. */
typedef bool (*kv_startup_fn)(kv_engine* engine, kv_module_instance* self, void* user);
typedef void (*kv_shutdown_fn)(kv_engine* engine, kv_module_instance* self, void* user);

/* Everything a module brings: kv::ModuleDesc. Zero what it lacks. */
typedef struct kv_module_desc {
    uint32_t                 struct_size; /* sizeof(kv_module_desc) as the caller knows it: fields past it read as zero */
    const char*              name;
    const kv_event_desc*     events;
    uint32_t                 event_count;
    const kv_component_desc* components;
    uint32_t                 component_count;
    const kv_ktable_desc*    ktables;
    uint32_t                 ktable_count;
    const kv_resource_desc*  resources;
    uint32_t                 resource_count;
    const kv_system_desc*    systems;
    uint32_t                 system_count;
    const kv_handler_desc*   handlers;
    uint32_t                 handler_count;
    kv_startup_fn            startup;
    kv_shutdown_fn           shutdown;
    void*                    user;          /* handed to startup and shutdown */
    uint64_t                 arena_reserve; /* bytes of address space for the module's arena; 0: none */
} kv_module_desc;

/* ---- building one ---------------------------------------------------------------------- */

/* The module's record as the engine reads it, copied from `desc`. Before the engine that
 * uses it is made. Null, logged, for no name or no memory; everything else that can be
 * wrong with a module is found by the engine's start, which names it. */
KV_API const kv_module* kv_module_build(const kv_module_desc* desc);
/* Frees one kv_module_build made. After every engine that had it is destroyed. */
KV_API void             kv_module_free(const kv_module* module);
/* A module's name: a built one's, or a C++ module's. */
KV_API const char*      kv_module_name(const kv_module* module);

/* ---- in startup and shutdown ------------------------------------------------------------ */

/* The module's state: one pointer the engine keeps and hands every system and handler of
 * the module (kv_ctx_state). Usually memory from the module's arena. */
KV_API void  kv_module_set_state(kv_module_instance* self, void* state);
KV_API void* kv_module_state(kv_module_instance* self);
/* Zeroed memory from the module's arena, which lives until the module stops. Null if the
 * module reserved none or it is full. */
KV_API void* kv_module_arena_alloc(kv_module_instance* self, uint64_t size, uint32_t align);
/* Points one of the module's declared resources at `size` bytes of plain data: what
 * kv_ctx_resource then hands out. In startup. False, logged, for a name the module did
 * not declare or a size its field table does not fit. */
KV_API bool  kv_module_publish(kv_engine* engine, kv_module_instance* self, const char* name, void* data, uint64_t size);

#ifdef __cplusplus
}
#endif
