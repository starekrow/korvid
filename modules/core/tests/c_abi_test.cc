// The C ABI sketch (docs/design/c-abi.md): a module declared through kv_module.h, with a
// system that walks columns, an event of its own and a handler on it, a handler on one of
// the engine's event types by name, state, a published resource and a deferred spawn; run
// by an engine made through kv_engine.h, twice over; and core's table of its own ABI.
// Written as C would write it: nothing here but the kv_ headers and the test's own.
#include "korvid_abi/core/kv_engine.h"
#include "korvid/core/test.h"
#include <string.h>

namespace {

struct CaPos  { float x, y; };
struct CaVel  { float x, y; };
struct CaBump { kv_handle who; uint32_t n; };
struct CaScore { uint32_t bumps; };
struct CaState { uint32_t moves, bumps, spawned; uint32_t mover, pos, vel, bump; CaScore score; };

CaState* g_ca_state = nullptr; // the running module's, for the test to read

const kv_field_desc k_ca_pos[]   = {KV_FIELD_OF(CaPos, x, KV_FIELD_F32, 1), KV_FIELD_OF(CaPos, y, KV_FIELD_F32, 1)};
const kv_field_desc k_ca_vel[]   = {KV_FIELD_OF(CaVel, x, KV_FIELD_F32, 1), KV_FIELD_OF(CaVel, y, KV_FIELD_F32, 1)};
const kv_field_desc k_ca_bump[]  = {KV_FIELD_OF(CaBump, who, KV_FIELD_HANDLE, 1), KV_FIELD_OF(CaBump, n, KV_FIELD_U32, 1)};
const kv_field_desc k_ca_score[] = {KV_FIELD_OF(CaScore, bumps, KV_FIELD_U32, 1)};

bool ca_startup(kv_engine* engine, kv_module_instance* self, void* user) {
    CaState* s = (CaState*)kv_module_arena_alloc(self, sizeof(CaState), alignof(CaState));
    if (!s || user != (void*)&k_ca_pos) return false;
    kv_module_set_state(self, s);
    g_ca_state = s;
    s->mover = kv_engine_ktable_id(engine, "cgame.mover");
    s->pos   = kv_engine_component_id(engine, "CaPos");
    s->vel   = kv_engine_component_id(engine, "CaVel");
    s->bump  = kv_engine_event_id(engine, "CaBump");
    return kv_module_publish(engine, self, ".score", &s->score, sizeof s->score);
}

// Sim: every mover goes where its velocity points and says so; the first tick asks for one more.
void ca_move(kv_tick_context* ctx, void* user) {
    CaState* s = (CaState*)kv_ctx_state(ctx);
    kv_rows pos, vel;
    uint8_t alive[16];
    kv_handle who[16];
    if (!kv_ctx_column(ctx, s->mover, s->pos, sizeof(CaPos), true, &pos) || !kv_ctx_column(ctx, s->mover, s->vel, sizeof(CaVel), false, &vel)) return;
    uint32_t rows = kv_ctx_alive(ctx, s->mover, alive, 16);
    kv_ctx_handles(ctx, s->mover, who, 16);
    if (kv_ctx_rows(ctx, s->mover) != rows) return; // the count alone: nothing moves if it disagrees
    for (uint32_t i = 0; i < rows; ++i) {
        if (!alive[i]) continue;
        CaPos* p = (CaPos*)((char*)pos.data + i * pos.stride);
        const CaVel* v = (const CaVel*)((char*)vel.data + i * vel.stride);
        p->x += v->x * (float)kv_ctx_dt(ctx);
        p->y += v->y * (float)kv_ctx_dt(ctx);
        CaBump b = {who[i], i};
        kv_ctx_emit(ctx, s->bump, &b, sizeof b);
        ++s->moves;
    }
    if (kv_ctx_tick(ctx) == *(uint64_t*)user) {
        CaVel still = {0, 0};
        kv_component_value v = {s->vel, &still, sizeof still};
        kv_ctx_spawn_later(ctx, s->mover, &v, 1);
    }
}

void ca_on_bump(kv_tick_context* ctx, const void* events, uint32_t count, void*) {
    CaState* s = (CaState*)kv_ctx_state(ctx);
    const CaBump* b = (const CaBump*)events;
    CaScore* score = (CaScore*)kv_ctx_resource(ctx, kv_ctx_resource_id(ctx, ".score"), true);
    for (uint32_t i = 0; i < count; ++i)
        if (kv_entity_alive(kv_ctx_engine(ctx), b[i].who)) { ++s->bumps; if (score) ++score->bumps; }
}

// The engine's own event type, which only a name can reach from C.
// It says so a tick later, through the timers.
void ca_on_spawned(kv_tick_context* ctx, const void* events, uint32_t count, void*) {
    struct Spawned { uint32_t ticket, ktable; kv_handle entity; };
    CaState* s = (CaState*)kv_ctx_state(ctx);
    s->spawned += count;
    CaBump late = {((const Spawned*)events)[0].entity, 99};
    uint32_t ticket = kv_ctx_schedule_in(ctx, s->bump, &late, sizeof late, 1);
    uint32_t gone   = kv_ctx_schedule_in(ctx, s->bump, &late, sizeof late, 1);
    if (!ticket || !kv_ctx_cancel(ctx, gone) || kv_ctx_schedule_in(ctx, s->bump, &late, 3, 1)) s->spawned = 1000; // the second withdrawn; a wrong size refused
}

// A unit that only reads the state says so, and gets it const.
void ca_peek(kv_tick_context* ctx, void* user) {
    const CaState* s = (const CaState*)kv_ctx_state_const(ctx);
    if (s) *(uint32_t*)user = s->moves;
}

} // namespace

void test_c_abi(kv::TestCtx& c) {
    c.begin("c_abi");
    KV_CHECK(c, kv_abi_version() == KV_ABI_VERSION);

    static uint64_t first_tick = 0;
    const kv_component_desc components[] = {
        {"CaPos", sizeof(CaPos), alignof(CaPos), k_ca_pos, 2, 0},
        {"CaVel", sizeof(CaVel), alignof(CaVel), k_ca_vel, 2, 0},
    };
    const kv_event_desc events[] = {{"CaBump", sizeof(CaBump), alignof(CaBump), k_ca_bump, 2, 0, nullptr}};
    kv_ktable_desc ktables[1] = {};
    ktables[0].name = ".mover"; ktables[0].components = "CaPos, CaVel"; ktables[0].capacity = 16;
    const kv_resource_desc resources[] = {{".score", k_ca_score, 1, false}};
    static uint32_t peeked = 0;
    kv_system_desc systems[2] = {};
    systems[1].name = ".peek"; systems[1].phase = KV_PHASE_POST_SIM; systems[1].fn = ca_peek; systems[1].user = &peeked; systems[1].state = KV_STATE_READ;
    systems[0].name = ".move"; systems[0].phase = KV_PHASE_SIM; systems[0].fn = ca_move; systems[0].user = &first_tick;
    systems[0].reads = ".mover.CaVel, .mover.@alive"; systems[0].writes = ".mover.CaPos"; systems[0].emits = "CaBump";
    kv_handler_desc handlers[2] = {};
    handlers[0].name = ".on_bump"; handlers[0].event = "CaBump"; handlers[0].phase = KV_PHASE_POST_SIM; handlers[0].fn = ca_on_bump;
    handlers[0].writes = ".score"; handlers[0].reads = ".mover.@alive";
    handlers[1].name = ".on_spawned"; handlers[1].event = "Spawned"; handlers[1].phase = KV_PHASE_POST_SIM; handlers[1].fn = ca_on_spawned;
    handlers[1].emits = "CaBump";
    kv_module_desc desc = {};
    desc.struct_size = sizeof desc;
    desc.name = "cgame";
    desc.events = events;         desc.event_count = 1;
    desc.components = components; desc.component_count = 2;
    desc.ktables = ktables;       desc.ktable_count = 1;
    desc.resources = resources;   desc.resource_count = 1;
    desc.systems = systems;       desc.system_count = 2;
    desc.handlers = handlers;     desc.handler_count = 2;
    desc.startup = ca_startup;
    desc.user = (void*)&k_ca_pos;
    desc.arena_reserve = 64 * 1024;

    const kv_module* module = kv_module_build(&desc);
    KV_CHECK(c, module && !strcmp(kv_module_name(module), "cgame"));
    // The caller's tables may go: the record is a copy.
    memset(&desc, 0, sizeof desc); memset(systems, 0, sizeof systems); memset(handlers, 0, sizeof handlers); memset(ktables, 0, sizeof ktables);

    kv_engine_config config = {};
    config.struct_size = sizeof config;
    config.threads = 1;
    uint64_t hashes[2] = {};
    for (int run = 0; run < 2 && module; ++run) { // twice: the handlers' slots are found again
        kv_engine* e = kv_engine_create(&module, 1, &config);
        KV_CHECK(c, e != nullptr);
        if (!e) break;
        uint32_t mover = kv_engine_ktable_id(e, "cgame.mover"), pos = kv_engine_component_id(e, "CaPos"), vel = kv_engine_component_id(e, "CaVel");
        KV_CHECK(c, mover && pos && vel && kv_engine_event_id(e, "CaBump") && !kv_engine_ktable_id(e, "cgame.nothing"));

        // What a binding reads a struct's layout from.
        kv_type_info info;
        KV_CHECK(c, kv_engine_component_info(e, vel, &info) && !strcmp(info.name, "CaVel") && info.size == sizeof(CaVel) && info.field_count == 2 &&
                    !strcmp(info.fields[1].name, "y") && info.fields[1].type == KV_FIELD_F32 && info.fields[1].offset == offsetof(CaVel, y));
        KV_CHECK(c, kv_engine_event_info(e, kv_engine_event_id(e, "Spawned"), &info) && info.field_count == 3);
        KV_CHECK(c, !kv_engine_component_info(e, 0, &info) && !kv_engine_component_info(e, kv_engine_component_count(e) + 1, &info));

        CaPos at = {1, 2};
        CaVel go = {60, -120};
        const kv_component_value values[] = {{pos, &at, sizeof at}, {vel, &go, sizeof go}};
        kv_handle a = kv_entity_spawn(e, mover, values, 2);
        kv_handle b = kv_entity_spawn(e, mover, values, 1); // velocity zero
        KV_CHECK(c, a && b && kv_entity_alive(e, a) && kv_handle_kind(a) == kv_handle_kind(b));
        // The exported forms of the header's inline functions, for a language without them.
        KV_CHECK(c, kv_handle_index_of(b) == kv_handle_index(b) && kv_handle_gen_of(b) == kv_handle_gen(b) && kv_handle_kind_of(b) == kv_handle_kind(b));
        const kv_component_value wrong = {pos, &at, 3};
        KV_CHECK(c, kv_entity_spawn(e, mover, &wrong, 1) == 0); // a size that is not the component's

        first_tick = kv_engine_tick(e);
        while (kv_engine_tick(e) < first_tick + 3) kv_engine_frame(e, 1.0 / 60.0);
        const CaPos* pa = (const CaPos*)kv_entity_get(e, a, pos);
        const CaPos* pb = (const CaPos*)kv_entity_get(e, b, pos);
        KV_CHECK(c, pa && pa->x > 3.99f && pa->x < 4.01f && pa->y > -4.01f && pa->y < -3.99f);
        KV_CHECK(c, pb && pb->x == 1.0f && pb->y == 2.0f);
        // Two movers for three ticks and the one the first tick asked for, for two; each said so once a tick,
        // and the spawn's handler once more, a tick late.
        KV_CHECK(c, g_ca_state->moves == 8 && g_ca_state->bumps == 9 && g_ca_state->score.bumps == 9 && g_ca_state->spawned == 1);
        KV_CHECK(c, peeked == 8);
        hashes[run] = kv_engine_hash_state(e);

        KV_CHECK(c, kv_entity_destroy(e, b) && !kv_entity_alive(e, b) && !kv_entity_get(e, b, pos) && !kv_entity_destroy(e, b));
        KV_CHECK(c, !kv_engine_quit_requested(e));
        kv_engine_request_quit(e);
        KV_CHECK(c, kv_engine_quit_requested(e));
        kv_engine_destroy(e);
    }
    KV_CHECK(c, hashes[0] != 0 && hashes[0] == hashes[1]);
    kv_module_free(module);

    // The table: every function with its signature, from the declarations.
    const kv_abi_table* t = kv_abi_core();
    KV_CHECK(c, t && !strcmp(t->module, "core") && t->version == KV_ABI_VERSION);
    const kv_abi_fn* column = nullptr;
    for (uint32_t i = 0; i < t->fn_count; ++i) if (!strcmp(t->fns[i].name, "kv_ctx_column")) column = &t->fns[i];
    KV_CHECK(c, column && column->sig->argc == 6 && column->sig->ret->kind == KV_ABI_BOOL);
    if (column) {
        const kv_abi_type* const* a = column->sig->args;
        KV_CHECK(c, a[0]->kind == KV_ABI_POINTER && a[0]->pointee->kind == KV_ABI_OPAQUE && !strcmp(a[0]->pointee->name, "kv_tick_context"));
        KV_CHECK(c, a[1]->kind == KV_ABI_U32 && a[4]->kind == KV_ABI_BOOL && a[5]->kind == KV_ABI_POINTER && !strcmp(a[5]->pointee->name, "kv_rows"));
    }
    const kv_abi_record* sys = nullptr;
    for (uint32_t i = 0; i < t->record_count; ++i) if (!strcmp(t->records[i].name, "kv_system_desc")) sys = &t->records[i];
    KV_CHECK(c, sys && sys->size == sizeof(kv_system_desc) && sys->field_count == 13 && !sys->of); // no engine type is a kv_system_desc
    // The tables describe their own records, and number the kinds they are read with.
    const kv_abi_record* self = nullptr;
    for (uint32_t i = 0; i < t->record_count; ++i) if (!strcmp(t->records[i].name, "kv_abi_record")) self = &t->records[i];
    KV_CHECK(c, self && self->size == sizeof(kv_abi_record) && self->field_count == 6 && !strcmp(self->fields[5].name, "of") &&
                self->fields[5].offset == offsetof(kv_abi_record, of));
    bool kinds = false;
    for (uint32_t i = 0; i < t->const_count; ++i) if (!strcmp(t->consts[i].name, "KV_ABI_FUNCTION")) kinds = t->consts[i].value == KV_ABI_FUNCTION;
    KV_CHECK(c, kinds);
    if (sys) {
        const kv_abi_field& fn = sys->fields[2];
        KV_CHECK(c, !strcmp(fn.name, "fn") && fn.offset == offsetof(kv_system_desc, fn) && fn.type->kind == KV_ABI_FUNCTION && fn.type->sig->argc == 2);
        KV_CHECK(c, sys->fields[4].type->kind == KV_ABI_POINTER && sys->fields[4].type->pointee->kind == KV_ABI_CHAR); // reads: a string
    }

    // The notes: what the types leave unsaid. A parameter has its name; an Out pointer says
    // so; a buffer names the parameter that is its capacity and says the count comes back.
    auto group_exists = [&](const char* g) {
        for (uint32_t i = 0; i < t->const_count; ++i) if (t->consts[i].group && !strcmp(t->consts[i].group, g)) return true;
        return false;
    };
    if (column) {
        const kv_abi_param* p = column->params;
        KV_CHECK(c, p && !strcmp(p[0].name, "ctx") && !strcmp(p[5].name, "out") && p[5].dir == KV_ABI_DIR_OUT && p[4].dir == KV_ABI_DIR_IN);
        KV_CHECK(c, column->ret == p + 6 && !column->ret->name && !column->ret->flags);
    }
    const kv_abi_fn* alive = nullptr, * received = nullptr, * emit = nullptr, * log_fn = nullptr;
    for (uint32_t i = 0; i < t->fn_count; ++i) {
        const kv_abi_fn& f = t->fns[i];
        if (!strcmp(f.name, "kv_ctx_alive")) alive = &f;
        if (!strcmp(f.name, "kv_ctx_received")) received = &f;
        if (!strcmp(f.name, "kv_ctx_emit")) emit = &f;
        if (!strcmp(f.name, "kv_log")) log_fn = &f;
        // Every function has its notes, a name for each parameter, and a group that exists.
        KV_CHECK(c, f.params && f.ret == f.params + f.sig->argc && !f.ret->name);
        for (uint32_t k = 0; k < f.sig->argc; ++k) KV_CHECK(c, f.params[k].name && (!f.params[k].of || group_exists(f.params[k].of)));
    }
    KV_CHECK(c, alive && alive->params[2].dir == KV_ABI_DIR_OUT && (alive->params[2].flags & KV_ABI_FLAG_TOTAL) && !strcmp(alive->params[2].len, "cap"));
    KV_CHECK(c, received && (received->ret->flags & KV_ABI_FLAG_NULLABLE) && !strcmp(received->ret->len, "count") && received->params[2].dir == KV_ABI_DIR_OUT);
    KV_CHECK(c, emit && (emit->params[2].flags & KV_ABI_FLAG_BYTES) && !strcmp(emit->params[2].len, "size"));
    KV_CHECK(c, log_fn && !strcmp(log_fn->params[0].of, "KV_LOG"));
    if (sys) {
        KV_CHECK(c, !strcmp(sys->fields[1].name, "phase") && !strcmp(sys->fields[1].of, "KV_PHASE") && !sys->fields[1].flags);
        KV_CHECK(c, (sys->fields[2].flags & KV_ABI_FLAG_KEPT) && (sys->fields[3].flags & KV_ABI_FLAG_KEPT) && !sys->fields[4].flags); // fn, user; reads is copied
    }
    for (uint32_t i = 0; i < t->record_count; ++i)
        for (uint32_t k = 0; k < t->records[i].field_count; ++k) {
            const kv_abi_field& f = t->records[i].fields[k];
            KV_CHECK(c, !f.of || group_exists(f.of));
        }
    const kv_abi_const* sim = nullptr, * version = nullptr;
    for (uint32_t i = 0; i < t->const_count; ++i) {
        if (!strcmp(t->consts[i].name, "KV_PHASE_SIM")) sim = &t->consts[i];
        if (!strcmp(t->consts[i].name, "KV_ABI_VERSION")) version = &t->consts[i];
    }
    KV_CHECK(c, sim && sim->value == KV_PHASE_SIM && !strcmp(sim->group, "KV_PHASE"));
    KV_CHECK(c, version && version->value == KV_ABI_VERSION && !version->group); // a constant that stands alone

    // The dump: the same table as JSON text, asked for and then filled, and whole when cut.
    uint32_t need = kv_abi_dump(&t, 1, nullptr, 0);
    KV_CHECK(c, need > 1000);
    static char text[256 * 1024];
    KV_CHECK(c, need <= sizeof text);
    if (need <= sizeof text) {
        KV_CHECK(c, kv_abi_dump(&t, 1, text, need) == need && strlen(text) == need - 1 && text[0] == '{' && text[need - 2] == '\n');
        KV_CHECK(c, strstr(text, "{\"abi\": 2, \"modules\": [") == text && strstr(text, "{\"module\": \"core\", \"consts\": ["));
        KV_CHECK(c, strstr(text, "{\"name\": \"KV_PHASE_SIM\", \"value\": 2, \"group\": \"KV_PHASE\"}"));
        KV_CHECK(c, strstr(text, "{\"name\": \"out\", \"type\": {\"kind\": \"pointer\", \"to\": {\"kind\": \"u8\"}}, "
                                 "\"dir\": \"out\", \"flags\": [\"total\"], \"len\": \"cap\"}"));
        KV_CHECK(c, strstr(text, "{\"name\": \"phase\", \"type\": {\"kind\": \"u8\"}, \"offset\": 8, \"of\": \"KV_PHASE\"}"));
        char cut[64];
        memset(cut, 'x', sizeof cut);
        KV_CHECK(c, kv_abi_dump(&t, 1, cut, 32) == need && strlen(cut) == 31 && !memcmp(cut, text, 31) && cut[32] == 'x');
    }
}
