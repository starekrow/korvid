/* Korvid core: the engine and the tick context, from C. SKETCH (docs/design/c-abi.md).
 *
 * Three groups. Making an engine and running it, for a program that drives the loop
 * itself (a game with a window lets the frameloop module do this). What an engine knows,
 * by name: ids, and the field tables of every component and event type, which is how a
 * binding learns a struct's layout without being told. And the tick context: everything a
 * system or handler does, checked against what it declared, as korvid/core/phase.h
 * describes it.
 *
 * Data is reached a column at a time. kv_ctx_column hands back the address of one
 * component's rows in one ktable, `stride` bytes apart, and kv_ctx_alive says which rows
 * hold a living entity: a C loop walks them, and a Python system wraps them in an array
 * without copying. Nothing here is called once per entity.
 */
#pragma once
#include "korvid_abi/core/kv_module.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- running an engine ----------------------------------------------------------------- */

/* What kv_engine_create takes besides the modules. Zero is every default. */
typedef struct kv_engine_config {
    uint32_t struct_size; /* sizeof(kv_engine_config) */
    uint32_t threads;     /* threads the schedule may use, the caller's included; 0: every core */
    uint64_t seed;        /* every module's random stream is seeded from this and its name */
} kv_engine_config;

/* An engine over `modules`, in startup order: each after everything it depends on. Null,
 * with the reason logged, when the engine's start refuses them. `config` may be null. */
KV_API kv_engine* kv_engine_create(const kv_module* const* modules, uint32_t count, const kv_engine_config* config);
/* Stops the modules in reverse and frees the engine. */
KV_API void       kv_engine_destroy(kv_engine* engine);
/* Advances the clock by `frame_dt` seconds and runs the ticks that are due. Returns how many ran. */
KV_API uint32_t   kv_engine_frame(kv_engine* engine, double frame_dt);
/* No more ticks; a loop reads kv_engine_quit_requested and leaves. */
KV_API void       kv_engine_request_quit(kv_engine* engine);
KV_API bool       kv_engine_quit_requested(const kv_engine* engine);
/* Sim ticks run so far. */
KV_API uint64_t   kv_engine_tick(const kv_engine* engine);
/* The hash of the whole sim state: equal for equal runs, on any platform. */
KV_API uint64_t   kv_engine_hash_state(const kv_engine* engine);

/* ---- what it knows, by name -------------------------------------------------------------- */

/* Ids by full name ("hello.blob", "Transform2", "KeyDown"); 0 for none. Stable while the
 * engine lives. For a column or another resource inside a system, use kv_ctx_resource_id. */
KV_API uint32_t kv_engine_ktable_id(const kv_engine* engine, const char* name);
KV_API uint32_t kv_engine_component_id(const kv_engine* engine, const char* name);
KV_API uint32_t kv_engine_event_id(const kv_engine* engine, const char* name);

/* A component or an event type as the engine holds it. The strings and the field table are
 * the engine's, valid while it lives. */
typedef struct kv_type_info {
    const char*          name;
    uint32_t             size, align;
    const kv_field_desc* fields;
    uint32_t             field_count;
    uint32_t             flags; /* KV_COMP_* or KV_EVENT_* */
} kv_type_info;
/* False for an unknown id. */
KV_API bool kv_engine_component_info(const kv_engine* engine, uint32_t component_id, kv_type_info* out);
KV_API bool kv_engine_event_info(const kv_engine* engine, uint32_t event_id, kv_type_info* out);
/* How many components there are; their ids are 1..count. */
KV_API uint32_t kv_engine_component_count(const kv_engine* engine);

/* ---- handles ------------------------------------------------------------------------------- */
/* The parts of a handle, for a language that cannot call kv_handle.h's inline functions
 * (kv_handle_index and the rest), which C should go on using. The row a live entity's
 * handle names in its ktable is its index. */
KV_API uint32_t kv_handle_index_of(kv_handle handle);
KV_API uint32_t kv_handle_gen_of(kv_handle handle);
KV_API uint16_t kv_handle_kind_of(kv_handle handle);

/* ---- entities, outside the schedule -------------------------------------------------------- */
/* For startup, shutdown and a loop between frames. A system goes through its context. */

/* One component's value for a spawn. */
typedef struct kv_component_value {
    uint32_t    component; /* its id */
    const void* data;
    uint32_t    size;      /* the component's size: checked */
} kv_component_value;

/* A new entity of a ktable, the components given set and the rest zero. A null handle if
 * the ktable is unknown or full (logged once), or a value is not the ktable's. */
KV_API kv_handle kv_entity_spawn(kv_engine* engine, uint32_t ktable_id, const kv_component_value* values, uint32_t count);
/* False if it was already dead. */
KV_API bool      kv_entity_destroy(kv_engine* engine, kv_handle entity);
KV_API bool      kv_entity_alive(kv_engine* engine, kv_handle entity);
/* One entity's component, to read or write in place; null for a dead entity or a
 * component its ktable lacks. Valid until the ktable next spawns. */
KV_API void*     kv_entity_get(kv_engine* engine, kv_handle entity, uint32_t component_id);

/* ---- the tick context ---------------------------------------------------------------------- */

KV_API kv_engine* kv_ctx_engine(kv_tick_context* ctx);
KV_API double     kv_ctx_dt(const kv_tick_context* ctx);     /* seconds: the tick's length in a tick */
KV_API uint64_t   kv_ctx_tick(const kv_tick_context* ctx);   /* the sim tick */
KV_API bool       kv_ctx_paused(const kv_tick_context* ctx);
/* The running module's state (kv_module_set_state): to write, for a unit whose `state` is
 * KV_STATE_WRITE, or to read, for one that is KV_STATE_READ or WRITE. Null, logged (dev
 * builds stop), for a unit that declared less. */
KV_API void*       kv_ctx_state(kv_tick_context* ctx);
KV_API const void* kv_ctx_state_const(kv_tick_context* ctx);

/* A resource's id for this context, by name in the name language (".blob.Transform2",
 * "sprite.camera"); 0, logged, for an unknown one. Look it up once and keep it. */
KV_API uint32_t kv_ctx_resource_id(kv_tick_context* ctx, const char* name);
KV_API uint32_t kv_ctx_ktable_id(kv_tick_context* ctx, const char* name);

/* One ktable's rows, as kv_ctx_column and kv_ctx_alive fill it in. */
typedef struct kv_rows {
    void*    data;   /* row i is at data + i * stride */
    void*    prev;   /* the previous tick's rows, for a component that keeps them; else null */
    uint32_t rows;   /* slots, dead ones included */
    uint32_t stride; /* bytes between rows */
} kv_rows;

/* One component's column in one ktable, to read or (`write`) to write, checked against the
 * unit's sets. False, logged, when it is not declared, the ktable lacks the component, or
 * `size` is not the component's (0: unchecked). */
KV_API bool     kv_ctx_column(kv_tick_context* ctx, uint32_t ktable_id, uint32_t component_id, uint32_t size, bool write, kv_rows* out);
/* Which rows of a ktable hold a living entity: out[i] is 1 or 0 for the first `cap` rows.
 * A read of the ktable's liveness. Returns the ktable's row count. */
KV_API uint32_t kv_ctx_alive(kv_tick_context* ctx, uint32_t ktable_id, uint8_t* out, uint32_t cap);
/* The same rows' handles: 0 where nothing lives. */
KV_API uint32_t kv_ctx_handles(kv_tick_context* ctx, uint32_t ktable_id, kv_handle* out, uint32_t cap);
/* How many rows a ktable has, dead ones included: what kv_ctx_alive and kv_ctx_handles
 * return, for sizing their buffers. */
KV_API uint32_t kv_ctx_rows(kv_tick_context* ctx, uint32_t ktable_id);
/* How many entities of a ktable are alive. */
KV_API uint32_t kv_ctx_live(kv_tick_context* ctx, uint32_t ktable_id);
/* Every ktable that has all of `components`: their ids into `out`, at most `cap`. Returns
 * how many there are. What ctx.view<...>() walks. */
KV_API uint32_t kv_ctx_view(kv_tick_context* ctx, const uint32_t* components, uint32_t count, uint32_t* out, uint32_t cap);
/* A resource published through kv_module_publish, to read or write. Null, logged, when it
 * is not declared or was published by a C++ module: those have accessors of their own
 * (kv_sprite_ctx_camera). */
KV_API void*    kv_ctx_resource(kv_tick_context* ctx, uint32_t resource_id, bool write);

/* Emits one event of a type the unit declared in `emits`; `size` is the type's, checked.
 * False for an unknown type or another size. */
KV_API bool        kv_ctx_emit(kv_tick_context* ctx, uint32_t event_id, const void* event, uint32_t size);
/* The unit's batch of a type it reads: `count` events, packed. A handler has its own
 * type's as its arguments. */
KV_API const void* kv_ctx_received(kv_tick_context* ctx, uint32_t event_id, uint32_t* count);
/* Emits the event at the start of the tick `ticks` from now. A ticket for kv_ctx_cancel; 0 on failure. */
KV_API uint32_t    kv_ctx_schedule_in(kv_tick_context* ctx, uint32_t event_id, const void* event, uint32_t size, uint64_t ticks);
KV_API bool        kv_ctx_cancel(kv_tick_context* ctx, uint32_t ticket);

/* Commands: applied at the end of the phase, in unit order, and need no declaration. A
 * spawn's handle arrives in a Spawned event with the ticket returned; 0 for an unknown
 * ktable. */
KV_API uint32_t kv_ctx_spawn_later(kv_tick_context* ctx, uint32_t ktable_id, const kv_component_value* values, uint32_t count);
KV_API void     kv_ctx_destroy(kv_tick_context* ctx, kv_handle entity);

#ifdef __cplusplus
}
#endif
