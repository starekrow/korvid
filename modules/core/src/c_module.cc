// Korvid core: kv_module.h. A module's record built from C's tables. SKETCH
// (docs/design/c-abi.md).
//
// kv_module_build copies everything the caller declared into one arena, as the ModuleDesc
// engine_init reads, so the engine never learns the module came from C. The record is the
// first member of a CModule, which keeps what a ModuleDesc has no room for: the C
// functions and their `user` pointers, by the same index as the system or handler. The
// engine calls one thunk for every C system and one for every C handler; each finds its
// row from the unit that is running.
#include "korvid/core/abi_table.h"
#include "korvid/core/log.h"
#include <string.h>

namespace kv {

namespace {

// C's field rows are the engine's, read in place.
static_assert(sizeof(kv_field_desc) == sizeof(FieldDesc) && alignof(kv_field_desc) == alignof(FieldDesc));
static_assert(offsetof(kv_field_desc, type) == offsetof(FieldDesc, type) && offsetof(kv_field_desc, count) == offsetof(FieldDesc, count) &&
              offsetof(kv_field_desc, offset) == offsetof(FieldDesc, offset));
// And its constants are the engine's enums.
static_assert((u32)FieldType::Char == KV_FIELD_CHAR && (u32)FieldType::Handle == KV_FIELD_HANDLE && (u32)FieldType::Count == KV_FIELD_CHAR + 1);
static_assert((u32)Phase::Input == KV_PHASE_INPUT && (u32)Phase::Sim == KV_PHASE_SIM && (u32)Phase::Work == KV_PHASE_WORK);
static_assert((u32)StateUse::None == KV_STATE_NONE && (u32)RunWhen::Always == KV_RUN_ALWAYS && (u32)EarlyReads::Snapshot == KV_EARLY_READS_SNAPSHOT);
static_assert((u32)CompCosmetic == KV_COMP_COSMETIC && (u32)CompPrev == KV_COMP_PREV && (u32)EvNextTick == KV_EVENT_NEXT_TICK && (u32)EvStaleOk == KV_EVENT_STALE_OK);

constexpr u32   k_cm_magic   = 0x4b56434du; // "KVCM"
constexpr usize k_cm_reserve = 1u << 20;    // address space for one module's record; pages commit as used

struct CSystem  { kv_system_fn fn; void* user; };
struct CHandler { kv_handler_fn fn; void* user; u32 event; }; // event: the id slot of a handler on another module's type

struct CModule {
    ModuleDesc     desc;  // first: a kv_module* is a ModuleDesc*
    u32            magic;
    Arena          arena; // holds this record and everything it points at
    kv_startup_fn  startup;
    kv_shutdown_fn shutdown;
    void*          user;
    CSystem*       systems;  // by index in desc.systems
    CHandler*      handlers; // by index in desc.handlers
    CModule*       next;     // every built module, for abi_modules_reset
};

constinit CModule* g_cm_built = nullptr;

const CModule& c_module(const ModuleDesc* d) {
    const CModule* m = (const CModule*)(const void*)d;
    KV_VERIFY(m->magic == k_cm_magic);
    return *m;
}

void cm_system_thunk(TickContext& ctx) {
    const CModule& m = c_module(ctx.system->module->desc);
    const CSystem& s = m.systems[ctx.system->desc - m.desc.systems.data];
    s.fn((kv_tick_context*)&ctx, s.user);
}

void cm_handler_thunk(TickContext& ctx, const void* events, u32 count) {
    const CModule& m = c_module(ctx.system->module->desc);
    const CHandler& h = m.handlers[ctx.system->handler - m.desc.handlers.data];
    h.fn((kv_tick_context*)&ctx, events, count, h.user);
}

bool cm_startup_thunk(Engine& e, ModuleInstance& self) {
    const CModule& m = c_module(self.desc);
    return !m.startup || m.startup((kv_engine*)&e, (kv_module_instance*)&self, m.user);
}

void cm_shutdown_thunk(Engine& e, ModuleInstance& self) {
    const CModule& m = c_module(self.desc);
    if (m.shutdown) m.shutdown((kv_engine*)&e, (kv_module_instance*)&self, m.user);
}

template <class T>
T* cm_push_n(Arena& ar, u32 n) {
    if (!n) return nullptr;
    T* p = arena_push_n<T>(ar, n);
    if (p) for (u32 i = 0; i < n; ++i) p[i] = T{};
    return p;
}

// Set when a copy below was refused, so kv_module_build fails the module rather than
// hand the engine a null name where one was given.
thread_local bool t_cm_refused = false;

const char* cm_dup(Arena& ar, const char* s) {
    if (!s) return nullptr;
    usize n = strlen(s) + 1;
    char* p = (char*)arena_alloc(ar, n, 1);
    if (p) memcpy(p, s, n);
    else   t_cm_refused = true;
    return p;
}

Span<const FieldDesc> cm_dup_fields(Arena& ar, const kv_field_desc* fields, u32 count) {
    if (!fields || !count) return {};
    FieldDesc* out = arena_push_n<FieldDesc>(ar, count);
    if (!out) { t_cm_refused = true; return {}; }
    memcpy((void*)out, fields, sizeof(FieldDesc) * count);
    for (u32 i = 0; i < count; ++i) out[i].name = cm_dup(ar, fields[i].name);
    return Span<const FieldDesc>(out, count);
}

} // namespace

void abi_modules_reset() {
    for (CModule* m = g_cm_built; m; m = m->next)
        for (u32 i = 0; i < m->desc.handlers.len; ++i) m->handlers[i].event = 0;
}

extern "C" {

KV_API const kv_module* kv_module_build(const kv_module_desc* given) {
    if (!given || !given->name || !given->name[0]) { KV_ERROR("abi", "kv_module_build: a module needs a name"); return nullptr; }
    kv_module_desc d = {};
    memcpy(&d, given, given->struct_size && given->struct_size < sizeof d ? given->struct_size : sizeof d);

    Arena ar;
    if (!arena_create(ar, k_cm_reserve, "c module", MemTag{})) return nullptr;
    CModule* m = arena_push<CModule>(ar);
    // One id slot for each component and event type, and one byte for each component: its
    // address is the component's type key.
    u32*            ids        = cm_push_n<u32>(ar, d.component_count + d.event_count);
    u8*             keys       = cm_push_n<u8>(ar, d.component_count);
    ComponentDesc*  components = cm_push_n<ComponentDesc>(ar, d.component_count);
    EventTypeDesc*  events     = cm_push_n<EventTypeDesc>(ar, d.event_count);
    KTableDesc*     ktables    = cm_push_n<KTableDesc>(ar, d.ktable_count);
    ResourceDesc*   resources  = cm_push_n<ResourceDesc>(ar, d.resource_count);
    SystemDesc*     systems    = cm_push_n<SystemDesc>(ar, d.system_count);
    HandlerDesc*    handlers   = cm_push_n<HandlerDesc>(ar, d.handler_count);
    CSystem*        csystems   = cm_push_n<CSystem>(ar, d.system_count);
    CHandler*       chandlers  = cm_push_n<CHandler>(ar, d.handler_count);
    bool ok = m && (ids || !(d.component_count + d.event_count)) && (keys || !d.component_count) && (components || !d.component_count) &&
              (events || !d.event_count) && (ktables || !d.ktable_count) && (resources || !d.resource_count) &&
              (systems || !d.system_count) && (handlers || !d.handler_count) && (csystems || !d.system_count) && (chandlers || !d.handler_count);
    if (!ok) { KV_ERROR("abi", "kv_module_build: no memory for module '%s'", given->name); arena_destroy(ar); return nullptr; }
    t_cm_refused = false;

    for (u32 i = 0; i < d.component_count; ++i) {
        const kv_component_desc& c = d.components[i];
        components[i] = ComponentDesc{cm_dup(ar, c.name), c.size, c.align, cm_dup_fields(ar, c.fields, c.field_count), (u8)c.flags, &ids[i], &keys[i]};
    }
    for (u32 i = 0; i < d.event_count; ++i) {
        const kv_event_desc& ev = d.events[i];
        void* defaults = ev.size ? arena_alloc(ar, ev.size, ev.align ? ev.align : 1) : nullptr;
        if (ev.size && !defaults) t_cm_refused = true;
        if (defaults) { if (ev.defaults) memcpy(defaults, ev.defaults, ev.size); else memset(defaults, 0, ev.size); }
        events[i] = EventTypeDesc{cm_dup(ar, ev.name), ev.size, ev.align, &ids[d.component_count + i], cm_dup_fields(ar, ev.fields, ev.field_count), (u8)ev.flags, defaults};
    }
    for (u32 i = 0; i < d.ktable_count; ++i) {
        const kv_ktable_desc& k = d.ktables[i];
        ktables[i].name        = cm_dup(ar, k.name);
        ktables[i].components  = cm_dup(ar, k.components);
        ktables[i].capacity    = k.capacity;
        ktables[i].cosmetic    = k.cosmetic;
        ktables[i].still       = k.still;
        ktables[i].attachable  = cm_dup(ar, k.attachable);
        ktables[i].props       = k.props;
        ktables[i].early_reads = k.early_reads == KV_EARLY_READS_SNAPSHOT ? EarlyReads::Snapshot : EarlyReads::Order;
    }
    for (u32 i = 0; i < d.resource_count; ++i) {
        const kv_resource_desc& r = d.resources[i];
        resources[i] = ResourceDesc{cm_dup(ar, r.name), nullptr, cm_dup_fields(ar, r.fields, r.field_count), r.cosmetic};
    }
    for (u32 i = 0; i < d.system_count; ++i) {
        const kv_system_desc& s = d.systems[i];
        SystemDesc& out = systems[i];
        out.name        = cm_dup(ar, s.name);
        out.phase       = s.phase <= KV_PHASE_WORK ? (Phase)s.phase : Phase::Count; // Count: the engine says it has none
        out.fn          = s.fn ? cm_system_thunk : nullptr;
        out.reads       = cm_dup(ar, s.reads);
        out.writes      = cm_dup(ar, s.writes);
        out.appends     = cm_dup(ar, s.appends);
        out.emits       = cm_dup(ar, s.emits);
        out.after       = cm_dup(ar, s.after);
        out.before      = cm_dup(ar, s.before);
        out.state       = s.state <= KV_STATE_NONE ? (StateUse)s.state : StateUse::Write;
        out.main_thread = s.main_thread;
        out.runs        = s.runs == KV_RUN_ALWAYS ? RunWhen::Always : RunWhen::Unpaused;
        csystems[i]     = CSystem{s.fn, s.user};
    }
    for (u32 i = 0; i < d.handler_count; ++i) {
        const kv_handler_desc& h = d.handlers[i];
        HandlerDesc& out = handlers[i];
        chandlers[i]   = CHandler{h.fn, h.user, 0};
        // The module's own event type shares that type's id slot; another module's gets a
        // slot here, which engine_init fills by name.
        out.event      = &chandlers[i].event;
        for (u32 j = 0; h.event && j < d.event_count; ++j)
            if (events[j].name && !strcmp(events[j].name, h.event)) out.event = events[j].id;
        out.name       = cm_dup(ar, h.name);
        out.event_name = cm_dup(ar, h.event);
        out.fn         = h.fn ? cm_handler_thunk : nullptr;
        out.phase      = h.phase <= KV_PHASE_WORK ? (Phase)h.phase : Phase::Count;
        out.reads      = cm_dup(ar, h.reads);
        out.writes     = cm_dup(ar, h.writes);
        out.appends    = cm_dup(ar, h.appends);
        out.emits      = cm_dup(ar, h.emits);
        out.after      = cm_dup(ar, h.after);
        out.before     = cm_dup(ar, h.before);
        out.any_thread = h.any_thread;
    }

    m->desc.name       = cm_dup(ar, d.name);
    if (t_cm_refused) { KV_ERROR("abi", "kv_module_build: no memory for module '%s'", given->name); arena_destroy(ar); return nullptr; }
    m->desc.events     = Span<const EventTypeDesc>(events, d.event_count);
    m->desc.components = Span<const ComponentDesc>(components, d.component_count);
    m->desc.ktables    = Span<const KTableDesc>(ktables, d.ktable_count);
    m->desc.resources  = Span<const ResourceDesc>(resources, d.resource_count);
    m->desc.systems    = Span<const SystemDesc>(systems, d.system_count);
    m->desc.handlers   = Span<const HandlerDesc>(handlers, d.handler_count);
    m->desc.startup    = cm_startup_thunk;
    m->desc.shutdown   = cm_shutdown_thunk;
    m->desc.memory     = ModuleMemoryDesc{(usize)d.arena_reserve};
    m->magic    = k_cm_magic;
    m->startup  = d.startup;
    m->shutdown = d.shutdown;
    m->user     = d.user;
    m->systems  = csystems;
    m->handlers = chandlers;
    m->arena    = ar;
    m->next     = g_cm_built;
    g_cm_built     = m;
    return abi_module(&m->desc);
}

KV_API void kv_module_free(const kv_module* module) {
    if (!module) return;
    CModule* m = (CModule*)(void*)module;
    if (m->magic != k_cm_magic) { KV_ERROR("abi", "kv_module_free: not a module kv_module_build made"); return; }
    for (CModule** p = &g_cm_built; *p; p = &(*p)->next)
        if (*p == m) { *p = m->next; break; }
    Arena ar = m->arena; // the record lives in its own arena: take it out first
    arena_destroy(ar);
}

KV_API const char* kv_module_name(const kv_module* module) { return module ? ((const ModuleDesc*)module)->name : ""; }

KV_API void  kv_module_set_state(kv_module_instance* self, void* state) { abi_instance(self).set_state((AbiState*)state); }
KV_API void* kv_module_state(kv_module_instance* self) { return abi_instance(self).state; }

KV_API void* kv_module_arena_alloc(kv_module_instance* self, uint64_t size, uint32_t align) {
    Arena& ar = abi_instance(self).arena;
    if (!ar.base) { KV_ERROR("abi", "kv_module_arena_alloc: module '%s' reserved no arena", abi_instance(self).desc->name); return nullptr; }
    void* p = arena_alloc(ar, (usize)size, align ? align : KV_MEM_DEFAULT_ALIGN);
    if (p) memset(p, 0, (usize)size);
    return p;
}

KV_API bool kv_module_publish(kv_engine* engine, kv_module_instance* self, const char* name, void* data, uint64_t size) {
    return engine_publish_sized(abi_engine(engine), abi_instance(self), name, data, type_key<AbiState>(), (usize)size, true);
}

} // extern "C"

} // namespace kv
