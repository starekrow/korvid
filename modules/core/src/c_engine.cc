// Korvid core: kv_api.h and kv_engine.h. The engine and the tick context from C, and
// core's table of its own ABI. SKETCH (docs/design/c-abi.md).
//
// Every function here is a few lines over the C++ call it stands for, and checks only what
// C can get wrong that C++ could not: a size where C++ had a type.
#include "korvid/core/abi_table.h"
#include "korvid/core/log.h"
#include <string.h>

namespace kv {

namespace {

// A component's value for a spawn, as its ktable's column: null, logged, when it does not fit.
Column* ce_value_column(KTable& t, const kv_component_value& v, const char* who) {
    Column* c = t.column(v.component);
    if (!c) { KV_ERROR("abi", "%s: ktable '%s' has no component %u", who, t.name, v.component); return nullptr; }
    if (!v.data || v.size != c->desc->size) {
        KV_ERROR("abi", "%s: %u bytes given for '%s', which is %u", who, v.size, c->desc->name, c->desc->size);
        return nullptr;
    }
    return c;
}

const EventTypeDesc* ce_event(const Engine& e, u32 id) { return id && id < e.event_types.len ? e.event_types[id] : nullptr; }

// The event type's record when `size` is its size: null, logged, otherwise.
const EventTypeDesc* ce_event_sized(const Engine& e, u32 id, u32 size, const char* who) {
    const EventTypeDesc* d = ce_event(e, id);
    if (!d) { KV_ERROR("abi", "%s: no event type %u", who, id); return nullptr; }
    if (d->size != size) { KV_ERROR("abi", "%s: %u bytes given for '%s', which is %u", who, size, d->name, d->size); return nullptr; }
    return d;
}

} // namespace

extern "C" {

KV_API uint32_t kv_abi_version(void) { return KV_ABI_VERSION; }

KV_API void kv_log(uint8_t level, const char* tag, const char* text) {
    log_write(level <= KV_LOG_OFF ? (LogLevel)level : LogLevel::Info, tag ? tag : "", "%s", text ? text : "");
}

// ---- running an engine ---------------------------------------------------------------------

KV_API kv_engine* kv_engine_create(const kv_module* const* modules, uint32_t count, const kv_engine_config* config) {
    kv_engine_config cfg = {};
    if (config) memcpy(&cfg, config, config->struct_size && config->struct_size < sizeof cfg ? config->struct_size : sizeof cfg);
    Engine* e = (Engine*)mem_alloc_aligned(sizeof(Engine), alignof(Engine));
    if (!e) return nullptr;
    memset((void*)e, 0, sizeof(Engine));
    *e = Engine{};
    e->threads = cfg.threads;
    EngineConfig ec;
    ec.seed = cfg.seed;
    if (!engine_init(*e, Span<const ModuleDesc* const>((const ModuleDesc* const*)modules, count), ec)) {
        mem_free(e);
        return nullptr;
    }
    return (kv_engine*)e;
}

KV_API void kv_engine_destroy(kv_engine* engine) {
    if (!engine) return;
    engine_shutdown(abi_engine(engine));
    mem_free(engine);
}

KV_API uint32_t kv_engine_frame(kv_engine* engine, double frame_dt) { return engine_frame(abi_engine(engine), frame_dt); }
KV_API void     kv_engine_request_quit(kv_engine* engine) { engine_request_quit(abi_engine(engine)); }
KV_API bool     kv_engine_quit_requested(const kv_engine* engine) { return abi_engine(engine).quit_requested; }
KV_API uint64_t kv_engine_tick(const kv_engine* engine) { return abi_engine(engine).clock.tick_count; }
KV_API uint64_t kv_engine_hash_state(const kv_engine* engine) { return engine_hash_state(abi_engine(engine)); }

// ---- what it knows, by name ----------------------------------------------------------------

KV_API uint32_t kv_engine_ktable_id(const kv_engine* engine, const char* name) { return engine_ktable_id(abi_engine(engine), name); }
KV_API uint32_t kv_engine_component_id(const kv_engine* engine, const char* name) { return engine_component_id(abi_engine(engine), name); }
KV_API uint32_t kv_engine_event_id(const kv_engine* engine, const char* name) { return engine_event_type_id(abi_engine(engine), name); }
KV_API uint32_t kv_engine_component_count(const kv_engine* engine) { return abi_engine(engine).components.len; }

KV_API bool kv_engine_component_info(const kv_engine* engine, uint32_t component_id, kv_type_info* out) {
    const Engine& e = abi_engine(engine);
    if (!component_id || component_id > e.components.len) return false;
    const ComponentDesc& c = *e.components[component_id - 1].desc;
    *out = kv_type_info{c.name, c.size, c.align, (const kv_field_desc*)(const void*)c.fields.data, c.fields.len, c.flags};
    return true;
}

KV_API bool kv_engine_event_info(const kv_engine* engine, uint32_t event_id, kv_type_info* out) {
    const EventTypeDesc* d = ce_event(abi_engine(engine), event_id);
    if (!d) return false;
    *out = kv_type_info{d->name, d->size, d->align, (const kv_field_desc*)(const void*)d->fields.data, d->fields.len, d->flags};
    return true;
}

// ---- handles ------------------------------------------------------------------------------------

KV_API uint32_t kv_handle_index_of(kv_handle handle) { return kv_handle_index(handle); }
KV_API uint32_t kv_handle_gen_of(kv_handle handle) { return kv_handle_gen(handle); }
KV_API uint16_t kv_handle_kind_of(kv_handle handle) { return kv_handle_kind(handle); }

// ---- entities, outside the schedule ----------------------------------------------------------

KV_API kv_handle kv_entity_spawn(kv_engine* engine, uint32_t ktable_id, const kv_component_value* values, uint32_t count) {
    KTable* t = engine_ktable(abi_engine(engine), ktable_id);
    if (!t) { KV_ERROR("abi", "kv_entity_spawn: no ktable %u", ktable_id); return 0; }
    for (u32 i = 0; i < count; ++i)
        if (!ce_value_column(*t, values[i], "kv_entity_spawn")) return 0;
    Handle h = t->spawn();
    if (h.is_null()) return 0;
    for (u32 i = 0; i < count; ++i) {
        Column* c = t->column(values[i].component);
        memcpy(c->data + (usize)h.index() * c->stride, values[i].data, values[i].size);
        if (c->prev) memcpy(c->prev + (usize)h.index() * c->stride, values[i].data, values[i].size); // no history to interpolate from
    }
    return h.bits;
}

KV_API bool kv_entity_destroy(kv_engine* engine, kv_handle entity) {
    KTable* t = engine_ktable_of(abi_engine(engine), Handle{entity});
    return t && t->destroy(Handle{entity});
}

KV_API bool kv_entity_alive(kv_engine* engine, kv_handle entity) {
    KTable* t = engine_ktable_of(abi_engine(engine), Handle{entity});
    return t && t->valid(Handle{entity});
}

KV_API void* kv_entity_get(kv_engine* engine, kv_handle entity, uint32_t component_id) {
    Handle h{entity};
    KTable* t = engine_ktable_of(abi_engine(engine), h);
    Column* c = t && t->valid(h) ? t->column(component_id) : nullptr;
    return c ? c->data + (usize)h.index() * c->stride : nullptr;
}

// ---- the tick context --------------------------------------------------------------------------

KV_API kv_engine* kv_ctx_engine(kv_tick_context* ctx) { return (kv_engine*)abi_ctx(ctx).engine; }
KV_API double     kv_ctx_dt(const kv_tick_context* ctx) { return abi_ctx(ctx).dt; }
KV_API uint64_t   kv_ctx_tick(const kv_tick_context* ctx) { return abi_ctx(ctx).tick; }
KV_API bool       kv_ctx_paused(const kv_tick_context* ctx) { return abi_ctx(ctx).paused; }

KV_API void* kv_ctx_state(kv_tick_context* ctx) {
    TickContext& c = abi_ctx(ctx);
    return ctx_state_allowed(c, true) ? c.state : nullptr;
}

KV_API const void* kv_ctx_state_const(kv_tick_context* ctx) {
    TickContext& c = abi_ctx(ctx);
    return ctx_state_allowed(c, false) ? c.state : nullptr;
}

KV_API uint32_t kv_ctx_resource_id(kv_tick_context* ctx, const char* name) { return abi_ctx(ctx).resource_id(name); }
KV_API uint32_t kv_ctx_ktable_id(kv_tick_context* ctx, const char* name) { return abi_ctx(ctx).ktable_id(name); }

KV_API bool kv_ctx_column(kv_tick_context* ctx, uint32_t ktable_id, uint32_t component_id, uint32_t size, bool write, kv_rows* out) {
    TickContext& c = abi_ctx(ctx);
    *out = kv_rows{};
    KTable* t = engine_ktable_now(*c.engine, ktable_id);
    Column* col = t ? t->column(component_id) : nullptr;
    if (!col) { KV_ERROR("abi", "kv_ctx_column: ktable %u has no component %u", ktable_id, component_id); return false; }
    if (size && size != col->desc->size) {
        KV_ERROR("abi", "kv_ctx_column: '%s' read as %u bytes a row, which is %u", col->resource_name, size, col->desc->size);
        return false;
    }
    // By the column's resource, so the unit's sets gate it and an early read gets its snapshot.
    u32 rows = 0;
    col = ctx_column(c, col->resource, col->desc->type, write, &rows);
    if (!col) return false;
    *out = kv_rows{col->data, col->prev, rows, col->stride};
    return true;
}

KV_API uint32_t kv_ctx_alive(kv_tick_context* ctx, uint32_t ktable_id, uint8_t* out, uint32_t cap) {
    KTable* t = ctx_rows(abi_ctx(ctx), ktable_id);
    if (!t) return 0;
    u32 rows = t->rows();
    for (u32 i = 0; i < rows && i < cap; ++i) out[i] = t->is_alive(i) ? 1 : 0;
    return rows;
}

KV_API uint32_t kv_ctx_handles(kv_tick_context* ctx, uint32_t ktable_id, kv_handle* out, uint32_t cap) {
    KTable* t = ctx_rows(abi_ctx(ctx), ktable_id);
    if (!t) return 0;
    u32 rows = t->rows();
    for (u32 i = 0; i < rows && i < cap; ++i) out[i] = t->is_alive(i) ? t->handle_at(i).bits : 0;
    return rows;
}

KV_API uint32_t kv_ctx_rows(kv_tick_context* ctx, uint32_t ktable_id) {
    KTable* t = ctx_rows(abi_ctx(ctx), ktable_id);
    return t ? t->rows() : 0;
}

KV_API uint32_t kv_ctx_live(kv_tick_context* ctx, uint32_t ktable_id) {
    KTable* t = ctx_rows(abi_ctx(ctx), ktable_id);
    return t ? t->live() : 0;
}

KV_API uint32_t kv_ctx_view(kv_tick_context* ctx, const uint32_t* components, uint32_t count, uint32_t* out, uint32_t cap) {
    TickContext& c = abi_ctx(ctx);
    u32 found = 0;
    for (u32 i = 0, n = ctx_ktable_count(c); i < n; ++i) {
        KTable* t = ctx_ktable_at(c, i);
        bool all = t != nullptr;
        for (u32 k = 0; all && k < count; ++k) all = t->has(components[k]);
        if (!all) continue;
        if (found < cap) out[found] = t->index + 1;
        ++found;
    }
    return found;
}

KV_API void* kv_ctx_resource(kv_tick_context* ctx, uint32_t resource_id, bool write) {
    return ctx_resource(abi_ctx(ctx), resource_id, type_key<AbiState>(), write);
}

KV_API bool kv_ctx_emit(kv_tick_context* ctx, uint32_t event_id, const void* event, uint32_t size) {
    TickContext& c = abi_ctx(ctx);
    if (!ce_event_sized(*c.engine, event_id, size, "kv_ctx_emit")) return false;
    if (!c.writer) return engine_emit(*c.engine, event_id, event);
    ctx_emit_check(c, event_id);
    c.writer->emit_bytes(event_id, size, event);
    return true;
}

KV_API const void* kv_ctx_received(kv_tick_context* ctx, uint32_t event_id, uint32_t* count) {
    *count = 0;
    return ctx_received(abi_ctx(ctx), event_id, count);
}

KV_API uint32_t kv_ctx_schedule_in(kv_tick_context* ctx, uint32_t event_id, const void* event, uint32_t size, uint64_t ticks) {
    TickContext& c = abi_ctx(ctx);
    if (!ce_event_sized(*c.engine, event_id, size, "kv_ctx_schedule_in")) return 0;
    return ctx_schedule(c, event_id, size, event, c.tick + ticks);
}

KV_API bool kv_ctx_cancel(kv_tick_context* ctx, uint32_t ticket) { return ctx_cancel(abi_ctx(ctx), ticket); }

KV_API uint32_t kv_ctx_spawn_later(kv_tick_context* ctx, uint32_t ktable_id, const kv_component_value* values, uint32_t count) {
    TickContext& c = abi_ctx(ctx);
    KTable* t = engine_ktable_now(*c.engine, ktable_id);
    if (!t) { KV_ERROR("abi", "kv_ctx_spawn_later: no ktable %u", ktable_id); return 0; }
    for (u32 i = 0; i < count; ++i)
        if (!ce_value_column(*t, values[i], "kv_ctx_spawn_later")) return 0;
    u32 ticket = ctx_spawn_begin(c, c.commands, ktable_id, count, true);
    if (ticket)
        for (u32 i = 0; i < count; ++i) ctx_spawn_component(c.commands, values[i].component, values[i].data, values[i].size);
    return ticket;
}

KV_API void kv_ctx_destroy(kv_tick_context* ctx, kv_handle entity) {
    TickContext& c = abi_ctx(ctx);
    ctx_destroy(c, c.commands, Handle{entity});
}

} // extern "C"

// ---- core's ABI, described -------------------------------------------------------------------

namespace {

#define KV_OUT_   .dir = KV_ABI_DIR_OUT
#define KV_NULL_  .flags = KV_ABI_FLAG_NULLABLE
#define KV_KEPT_  .flags = KV_ABI_FLAG_KEPT
#define KV_BYTES_ .flags = KV_ABI_FLAG_BYTES
#define KV_BITS_  .flags = KV_ABI_FLAG_BITS

constexpr kv_abi_field k_ce_field_desc[]     = {KV_ABI_FIELDS(kv_field_desc, name, (type, .of = "KV_FIELD"), count, offset)};
constexpr kv_abi_field k_ce_component_desc[] = {KV_ABI_FIELDS(kv_component_desc, name, size, align, (fields, .len = "field_count"), field_count,
                                                             (flags, KV_BITS_, .of = "KV_COMP"))};
constexpr kv_abi_field k_ce_event_desc[]     = {KV_ABI_FIELDS(kv_event_desc, name, size, align, (fields, .len = "field_count"), field_count,
                                                             (flags, KV_BITS_, .of = "KV_EVENT"), (defaults, KV_BYTES_, .len = "size"))};
constexpr kv_abi_field k_ce_ktable_desc[]    = {KV_ABI_FIELDS(kv_ktable_desc, name, components, capacity, attachable, cosmetic, still, props,
                                                             (early_reads, .of = "KV_EARLY_READS"))};
constexpr kv_abi_field k_ce_resource_desc[]  = {KV_ABI_FIELDS(kv_resource_desc, name, (fields, .len = "field_count"), field_count, cosmetic)};
// A function and its `user` are what kv_module_build does not copy: the caller keeps them.
constexpr kv_abi_field k_ce_system_desc[]    = {KV_ABI_FIELDS(kv_system_desc, name, (phase, .of = "KV_PHASE"), (fn, KV_KEPT_), (user, KV_KEPT_),
                                                             reads, writes, appends, emits, after, before,
                                                             (state, .of = "KV_STATE"), (runs, .of = "KV_RUN"), main_thread)};
constexpr kv_abi_field k_ce_handler_desc[]   = {KV_ABI_FIELDS(kv_handler_desc, name, event, (phase, .of = "KV_PHASE"), (fn, KV_KEPT_), (user, KV_KEPT_),
                                                             reads, writes, appends, emits, after, before, any_thread)};
constexpr kv_abi_field k_ce_module_desc[]    = {KV_ABI_FIELDS(kv_module_desc, struct_size, name, (events, .len = "event_count"), event_count,
                                                             (components, .len = "component_count"), component_count,
                                                             (ktables, .len = "ktable_count"), ktable_count, (resources, .len = "resource_count"), resource_count,
                                                             (systems, .len = "system_count"), system_count, (handlers, .len = "handler_count"), handler_count,
                                                             (startup, KV_KEPT_), (shutdown, KV_KEPT_), (user, KV_KEPT_), arena_reserve)};
constexpr kv_abi_field k_ce_engine_config[]  = {KV_ABI_FIELDS(kv_engine_config, struct_size, threads, seed)};
// flags: KV_COMP_* or KV_EVENT_*, by which call filled it in, so no one group to name.
constexpr kv_abi_field k_ce_type_info[]      = {KV_ABI_FIELDS(kv_type_info, name, size, align, (fields, .len = "field_count"), field_count, flags)};
constexpr kv_abi_field k_ce_component_value[] = {KV_ABI_FIELDS(kv_component_value, component, (data, KV_BYTES_, .len = "size"), size)};
constexpr kv_abi_field k_ce_rows[]           = {KV_ABI_FIELDS(kv_rows, data, prev, rows, stride)}; // rows `stride` apart: no array of a type

// The tables' own records. A function's params are counted by its sig's argc, which is
// no sibling, so they have no `len`.
constexpr kv_abi_field k_ce_abi_type[]   = {KV_ABI_FIELDS(kv_abi_type, (kind, .of = "KV_ABI"), count, name, pointee, sig)};
constexpr kv_abi_field k_ce_abi_sig[]    = {KV_ABI_FIELDS(kv_abi_sig, ret, (args, .len = "argc"), argc)};
constexpr kv_abi_field k_ce_abi_param[]  = {KV_ABI_FIELDS(kv_abi_param, name, (dir, .of = "KV_ABI_DIR"), (flags, KV_BITS_, .of = "KV_ABI_FLAG"), len, of)};
constexpr kv_abi_field k_ce_abi_fn[]     = {KV_ABI_FIELDS(kv_abi_fn, name, sig, params, ret)};
constexpr kv_abi_field k_ce_abi_field[]  = {KV_ABI_FIELDS(kv_abi_field, name, type, offset, (flags, KV_BITS_, .of = "KV_ABI_FLAG"), len, of)};
constexpr kv_abi_field k_ce_abi_record[] = {KV_ABI_FIELDS(kv_abi_record, name, size, align, (fields, .len = "field_count"), field_count, of)};
constexpr kv_abi_field k_ce_abi_const[]  = {KV_ABI_FIELDS(kv_abi_const, name, value, group)};
constexpr kv_abi_field k_ce_abi_table[]  = {KV_ABI_FIELDS(kv_abi_table, module, version, (fns, .len = "fn_count"), fn_count,
                                                         (records, .len = "record_count"), record_count, (consts, .len = "const_count"), const_count)};

constinit const kv_abi_record k_ce_records[] = {
    KV_ABI_RECORD(kv_abi_type, k_ce_abi_type),     KV_ABI_RECORD(kv_abi_sig, k_ce_abi_sig),
    KV_ABI_RECORD(kv_abi_param, k_ce_abi_param),   KV_ABI_RECORD(kv_abi_fn, k_ce_abi_fn),
    KV_ABI_RECORD(kv_abi_field, k_ce_abi_field),   KV_ABI_RECORD(kv_abi_record, k_ce_abi_record),
    KV_ABI_RECORD(kv_abi_const, k_ce_abi_const),   KV_ABI_RECORD(kv_abi_table, k_ce_abi_table),
    KV_ABI_RECORD(kv_field_desc, k_ce_field_desc),         KV_ABI_RECORD(kv_component_desc, k_ce_component_desc),
    KV_ABI_RECORD(kv_event_desc, k_ce_event_desc),         KV_ABI_RECORD(kv_ktable_desc, k_ce_ktable_desc),
    KV_ABI_RECORD(kv_resource_desc, k_ce_resource_desc),   KV_ABI_RECORD(kv_system_desc, k_ce_system_desc),
    KV_ABI_RECORD(kv_handler_desc, k_ce_handler_desc),     KV_ABI_RECORD(kv_module_desc, k_ce_module_desc),
    KV_ABI_RECORD(kv_engine_config, k_ce_engine_config),   KV_ABI_RECORD(kv_type_info, k_ce_type_info),
    KV_ABI_RECORD(kv_component_value, k_ce_component_value), KV_ABI_RECORD(kv_rows, k_ce_rows),
};

// Every function's parameters by name, and what their types leave unsaid.
KV_ABI_PARAMS(kv_abi_version);
KV_ABI_PARAMS(kv_abi_core);
KV_ABI_PARAMS(kv_abi_dump, (tables, .len = "count"), count, (out, KV_OUT_, .flags = KV_ABI_FLAG_TOTAL, .len = "cap"), cap);
KV_ABI_PARAMS(kv_log, (level, .of = "KV_LOG"), tag, text);
KV_ABI_PARAMS_RET(kv_module_build, (KV_NULL_), desc);
KV_ABI_PARAMS(kv_module_free, module);
KV_ABI_PARAMS(kv_module_name, module);
KV_ABI_PARAMS(kv_module_set_state, self, (state, .flags = KV_ABI_FLAG_NULLABLE | KV_ABI_FLAG_KEPT));
KV_ABI_PARAMS_RET(kv_module_state, (KV_NULL_), self);
KV_ABI_PARAMS_RET(kv_module_arena_alloc, (KV_NULL_), self, size, align);
KV_ABI_PARAMS(kv_module_publish, engine, self, name, (data, .flags = KV_ABI_FLAG_KEPT | KV_ABI_FLAG_BYTES, .len = "size"), size);
KV_ABI_PARAMS_RET(kv_engine_create, (KV_NULL_), (modules, .len = "count"), count, (config, KV_NULL_));
KV_ABI_PARAMS(kv_engine_destroy, (engine, KV_NULL_));
KV_ABI_PARAMS(kv_engine_frame, engine, frame_dt);
KV_ABI_PARAMS(kv_engine_request_quit, engine);
KV_ABI_PARAMS(kv_engine_quit_requested, engine);
KV_ABI_PARAMS(kv_engine_tick, engine);
KV_ABI_PARAMS(kv_engine_hash_state, engine);
KV_ABI_PARAMS(kv_engine_ktable_id, engine, name);
KV_ABI_PARAMS(kv_engine_component_id, engine, name);
KV_ABI_PARAMS(kv_engine_event_id, engine, name);
KV_ABI_PARAMS(kv_engine_component_info, engine, component_id, (out, KV_OUT_));
KV_ABI_PARAMS(kv_engine_event_info, engine, event_id, (out, KV_OUT_));
KV_ABI_PARAMS(kv_engine_component_count, engine);
KV_ABI_PARAMS(kv_handle_index_of, handle);
KV_ABI_PARAMS(kv_handle_gen_of, handle);
KV_ABI_PARAMS(kv_handle_kind_of, handle);
KV_ABI_PARAMS(kv_entity_spawn, engine, ktable_id, (values, .len = "count"), count);
KV_ABI_PARAMS(kv_entity_destroy, engine, entity);
KV_ABI_PARAMS(kv_entity_alive, engine, entity);
KV_ABI_PARAMS_RET(kv_entity_get, (KV_NULL_), engine, entity, component_id);
KV_ABI_PARAMS(kv_ctx_engine, ctx);
KV_ABI_PARAMS(kv_ctx_dt, ctx);
KV_ABI_PARAMS(kv_ctx_tick, ctx);
KV_ABI_PARAMS(kv_ctx_paused, ctx);
KV_ABI_PARAMS_RET(kv_ctx_state, (KV_NULL_), ctx);
KV_ABI_PARAMS_RET(kv_ctx_state_const, (KV_NULL_), ctx);
KV_ABI_PARAMS(kv_ctx_resource_id, ctx, name);
KV_ABI_PARAMS(kv_ctx_ktable_id, ctx, name);
KV_ABI_PARAMS(kv_ctx_column, ctx, ktable_id, component_id, size, write, (out, KV_OUT_));
KV_ABI_PARAMS(kv_ctx_alive, ctx, ktable_id, (out, KV_OUT_, .flags = KV_ABI_FLAG_TOTAL, .len = "cap"), cap);
KV_ABI_PARAMS(kv_ctx_handles, ctx, ktable_id, (out, KV_OUT_, .flags = KV_ABI_FLAG_TOTAL, .len = "cap"), cap);
KV_ABI_PARAMS(kv_ctx_rows, ctx, ktable_id);
KV_ABI_PARAMS(kv_ctx_live, ctx, ktable_id);
KV_ABI_PARAMS(kv_ctx_view, ctx, (components, .len = "count"), count, (out, KV_OUT_, .flags = KV_ABI_FLAG_TOTAL, .len = "cap"), cap);
KV_ABI_PARAMS_RET(kv_ctx_resource, (KV_NULL_), ctx, resource_id, write);
KV_ABI_PARAMS(kv_ctx_emit, ctx, event_id, (event, KV_BYTES_, .len = "size"), size);
KV_ABI_PARAMS_RET(kv_ctx_received, (.flags = KV_ABI_FLAG_NULLABLE, .len = "count"), ctx, event_id, (count, KV_OUT_));
KV_ABI_PARAMS(kv_ctx_schedule_in, ctx, event_id, (event, KV_BYTES_, .len = "size"), size, ticks);
KV_ABI_PARAMS(kv_ctx_cancel, ctx, ticket);
KV_ABI_PARAMS(kv_ctx_spawn_later, ctx, ktable_id, (values, .len = "count"), count);
KV_ABI_PARAMS(kv_ctx_destroy, ctx, entity);

constinit const kv_abi_fn k_ce_fns[] = {
    KV_ABI_FN(kv_abi_version), KV_ABI_FN(kv_abi_core), KV_ABI_FN(kv_abi_dump), KV_ABI_FN(kv_log),
    KV_ABI_FN(kv_module_build), KV_ABI_FN(kv_module_free), KV_ABI_FN(kv_module_name),
    KV_ABI_FN(kv_module_set_state), KV_ABI_FN(kv_module_state), KV_ABI_FN(kv_module_arena_alloc), KV_ABI_FN(kv_module_publish),
    KV_ABI_FN(kv_engine_create), KV_ABI_FN(kv_engine_destroy), KV_ABI_FN(kv_engine_frame),
    KV_ABI_FN(kv_engine_request_quit), KV_ABI_FN(kv_engine_quit_requested), KV_ABI_FN(kv_engine_tick), KV_ABI_FN(kv_engine_hash_state),
    KV_ABI_FN(kv_engine_ktable_id), KV_ABI_FN(kv_engine_component_id), KV_ABI_FN(kv_engine_event_id),
    KV_ABI_FN(kv_engine_component_info), KV_ABI_FN(kv_engine_event_info), KV_ABI_FN(kv_engine_component_count),
    KV_ABI_FN(kv_handle_index_of), KV_ABI_FN(kv_handle_gen_of), KV_ABI_FN(kv_handle_kind_of),
    KV_ABI_FN(kv_entity_spawn), KV_ABI_FN(kv_entity_destroy), KV_ABI_FN(kv_entity_alive), KV_ABI_FN(kv_entity_get),
    KV_ABI_FN(kv_ctx_engine), KV_ABI_FN(kv_ctx_dt), KV_ABI_FN(kv_ctx_tick), KV_ABI_FN(kv_ctx_paused), KV_ABI_FN(kv_ctx_state), KV_ABI_FN(kv_ctx_state_const),
    KV_ABI_FN(kv_ctx_resource_id), KV_ABI_FN(kv_ctx_ktable_id), KV_ABI_FN(kv_ctx_column), KV_ABI_FN(kv_ctx_alive),
    KV_ABI_FN(kv_ctx_handles), KV_ABI_FN(kv_ctx_rows), KV_ABI_FN(kv_ctx_live), KV_ABI_FN(kv_ctx_view), KV_ABI_FN(kv_ctx_resource),
    KV_ABI_FN(kv_ctx_emit), KV_ABI_FN(kv_ctx_received), KV_ABI_FN(kv_ctx_schedule_in), KV_ABI_FN(kv_ctx_cancel),
    KV_ABI_FN(kv_ctx_spawn_later), KV_ABI_FN(kv_ctx_destroy),
};

constinit const kv_abi_const k_ce_consts[] = {
    KV_ABI_CONST(KV_ABI_VERSION),
    KV_ABI_ENUM(KV_ABI, KV_ABI_VOID, KV_ABI_BOOL, KV_ABI_CHAR, KV_ABI_I8, KV_ABI_I16, KV_ABI_I32, KV_ABI_I64,
                KV_ABI_U8, KV_ABI_U16, KV_ABI_U32, KV_ABI_U64, KV_ABI_F32, KV_ABI_F64,
                KV_ABI_POINTER, KV_ABI_ARRAY, KV_ABI_RECORD, KV_ABI_OPAQUE, KV_ABI_FUNCTION),
    KV_ABI_ENUM(KV_ABI_DIR, KV_ABI_DIR_IN, KV_ABI_DIR_OUT, KV_ABI_DIR_INOUT),
    KV_ABI_ENUM(KV_ABI_FLAG, KV_ABI_FLAG_NULLABLE, KV_ABI_FLAG_KEPT, KV_ABI_FLAG_BITS, KV_ABI_FLAG_BYTES, KV_ABI_FLAG_TOTAL, KV_ABI_FLAG_INIT),
    KV_ABI_CONST(KV_HANDLE_KIND_BITS), KV_ABI_CONST(KV_HANDLE_GEN_BITS), KV_ABI_CONST(KV_HANDLE_INDEX_BITS),
    KV_ABI_ENUM(KV_LOG, KV_LOG_TRACE, KV_LOG_DEBUG, KV_LOG_INFO, KV_LOG_WARN, KV_LOG_ERROR, KV_LOG_OFF),
    KV_ABI_ENUM(KV_FIELD, KV_FIELD_BOOL, KV_FIELD_U8, KV_FIELD_U16, KV_FIELD_U32, KV_FIELD_U64,
                KV_FIELD_I8, KV_FIELD_I16, KV_FIELD_I32, KV_FIELD_I64, KV_FIELD_F32, KV_FIELD_F64, KV_FIELD_HANDLE, KV_FIELD_CHAR),
    KV_ABI_ENUM(KV_COMP, KV_COMP_COSMETIC, KV_COMP_PREV),
    KV_ABI_ENUM(KV_EVENT, KV_EVENT_NEXT_TICK, KV_EVENT_STALE_OK),
    KV_ABI_ENUM(KV_PHASE, KV_PHASE_INPUT, KV_PHASE_PRE_SIM, KV_PHASE_SIM, KV_PHASE_POST_SIM, KV_PHASE_FRAME, KV_PHASE_WORK),
    KV_ABI_ENUM(KV_STATE, KV_STATE_WRITE, KV_STATE_READ, KV_STATE_NONE),
    KV_ABI_ENUM(KV_RUN, KV_RUN_UNPAUSED, KV_RUN_ALWAYS),
    KV_ABI_ENUM(KV_EARLY_READS, KV_EARLY_READS_ORDER, KV_EARLY_READS_SNAPSHOT),
};

#undef KV_OUT_
#undef KV_NULL_
#undef KV_KEPT_
#undef KV_BYTES_
#undef KV_BITS_

constinit const kv_abi_table k_ce_table = {
    "core", KV_ABI_VERSION,
    k_ce_fns, KV_COUNTOF(k_ce_fns), k_ce_records, KV_COUNTOF(k_ce_records), k_ce_consts, KV_COUNTOF(k_ce_consts),
};

} // namespace

extern "C" KV_API const kv_abi_table* kv_abi_core(void) { return &k_ce_table; }

} // namespace kv
