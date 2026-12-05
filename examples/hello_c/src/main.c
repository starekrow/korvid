/* hello_c: examples/hello in C, against the C ABI alone (docs/design/c-abi.md). One
 * sprite, the blob, in a ktable of its own. The arrow keys steer it (the "move" action,
 * read by the system steer); Space pulses it: steer emits Pulsed, a handler makes the blob
 * large and orange and schedules Calm 20 ticks out, and Calm's handler puts it back. Every
 * key that goes down is logged.
 *
 * What differs from the C++ is what docs/design/c-abi.md says C can't express: the module
 * is a record built in main, ids are looked up by name in startup and kept in the
 * module's state, and a column is an address and a stride.
 */
#include "korvid_abi/asset_render/kv_material.h"
#include "korvid_abi/core/kv_engine.h"
#include "korvid_abi/frameloop/kv_frameloop.h"
#include "korvid_abi/platform_hid/kv_input.h"
#include "korvid_abi/sprite/kv_sprite.h"
#include <stdio.h>

/* ---- what happens to the blob ---------------------------------------------------------- */
typedef struct Pulsed { kv_handle blob; } Pulsed;
typedef struct Calm   { kv_handle blob; } Calm;

static const kv_field_desc k_pulsed_fields[] = {KV_FIELD_OF(Pulsed, blob, KV_FIELD_HANDLE, 1)};
static const kv_field_desc k_calm_fields[]   = {KV_FIELD_OF(Calm, blob, KV_FIELD_HANDLE, 1)};
static const kv_event_desc k_events[] = {
    {.name = "Pulsed", .size = sizeof(Pulsed), .align = _Alignof(Pulsed), .fields = k_pulsed_fields, .field_count = 1},
    {.name = "Calm",   .size = sizeof(Calm),   .align = _Alignof(Calm),   .fields = k_calm_fields,   .field_count = 1},
};

/* ---- what the blob is --------------------------------------------------------------------- */
static const kv_ktable_desc k_ktables[] = {
    {.name = ".blob", .components = "Transform2, Sprite", .capacity = 1},
};

/* ---- what the player can do ------------------------------------------------------------- */
static const kv_action_desc k_actions[] = {
    {"move",  KV_ACTION_AXIS2,  "keys Up Down Left Right, keys W S A D, stick left, dpad"},
    {"pulse", KV_ACTION_BUTTON, "key Space, pad South"},
};

#define SPEED       360.0f /* world units (pixels) a second */
#define SIZE        128.0f /* the blob at rest: the 64-pixel ball, twice */
#define PULSE_SIZE  192.0f /* and pulsing */
#define PULSE_TICKS 20     /* a third of a second at 60 Hz */
#define HALF_W      480.0f /* the field: the window's size at the start */
#define HALF_H      270.0f
static const kv_color k_rest  = {0.35f, 0.75f, 1.0f, 1.0f};
static const kv_color k_pulse = {1.0f, 0.55f, 0.15f, 1.0f};

/* The module's state: the ids startup looked up. */
typedef struct Hello {
    uint32_t blob;                /* the ktable */
    uint32_t transform2, sprite;  /* the components */
    uint32_t pulsed, calm;        /* the event types */
    uint32_t move, pulse;         /* the actions */
} Hello;

static void info(const char* fmt, unsigned long long tick, const char* what) {
    char text[128];
    snprintf(text, sizeof text, fmt, tick, what);
    kv_log(KV_LOG_INFO, "hello_c", text);
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---- systems ------------------------------------------------------------------------------ */

/* Phase Sim: the blob goes where "move" points, and stays in the field. Space emits Pulsed. */
static void steer(kv_tick_context* ctx, void* user) {
    const Hello* g = kv_ctx_state_const(ctx);
    const kv_actions* a = kv_input_ctx_actions(ctx);
    kv_rows t;
    uint8_t alive[1];
    kv_handle blob[1];
    kv_vec2 dir;
    float dt = (float)kv_ctx_dt(ctx);
    (void)user;
    if (!g || !a || !kv_ctx_column(ctx, g->blob, g->transform2, sizeof(kv_transform2), true, &t)) return;
    kv_action_axis(a, g->move, &dir);
    uint32_t rows = kv_ctx_alive(ctx, g->blob, alive, 1);
    kv_ctx_handles(ctx, g->blob, blob, 1);
    for (uint32_t i = 0; i < rows && i < 1; ++i) {
        if (!alive[i]) continue;
        kv_transform2* p = (kv_transform2*)((char*)t.data + (size_t)i * t.stride);
        p->position.x = clampf(p->position.x + dir.x * SPEED * dt, -HALF_W, HALF_W);
        p->position.y = clampf(p->position.y + dir.y * SPEED * dt, -HALF_H, HALF_H);
        if (kv_action_pressed(a, g->pulse)) {
            Pulsed e = {blob[i]};
            kv_ctx_emit(ctx, g->pulsed, &e, sizeof e);
        }
    }
}

/* ---- handlers ----------------------------------------------------------------------------- */

/* One blob's look, set from a handler that writes ".blob.Sprite". A handle from a delivered
 * event is live, so its index is a valid row. */
static void set_look(kv_tick_context* ctx, const Hello* g, kv_handle blob, kv_color tint, float size) {
    kv_rows s;
    if (!kv_ctx_column(ctx, g->blob, g->sprite, sizeof(kv_sprite), true, &s)) return;
    kv_sprite* look = (kv_sprite*)((char*)s.data + (size_t)kv_handle_index(blob) * s.stride);
    look->tint = tint;
    look->size.x = look->size.y = size;
}

/* Phase Sim, after steer: large and orange now, back to rest in PULSE_TICKS. */
static void on_pulsed(kv_tick_context* ctx, const void* events, uint32_t count, void* user) {
    const Hello* g = kv_ctx_state(ctx);
    const Pulsed* pulses = events;
    (void)user;
    for (uint32_t i = 0; i < count; ++i) {
        Calm c = {pulses[i].blob};
        set_look(ctx, g, pulses[i].blob, k_pulse, PULSE_SIZE);
        kv_ctx_schedule_in(ctx, g->calm, &c, sizeof c, PULSE_TICKS);
        info("tick %llu: %s", kv_ctx_tick(ctx), "pulse");
    }
}

/* Phase Input, at the start of the tick the timer is due. */
static void on_calm(kv_tick_context* ctx, const void* events, uint32_t count, void* user) {
    const Hello* g = kv_ctx_state(ctx);
    const Calm* calms = events;
    (void)user;
    for (uint32_t i = 0; i < count; ++i) {
        set_look(ctx, g, calms[i].blob, k_rest, SIZE);
        info("tick %llu: %s", kv_ctx_tick(ctx), "calm");
    }
}

/* Phase Input: every key that went down, as the window delivered it. */
static void on_key(kv_tick_context* ctx, const void* events, uint32_t count, void* user) {
    const kv_key_down* keys = events;
    (void)user;
    for (uint32_t i = 0; i < count; ++i)
        if (!keys[i].repeat) info("tick %llu: key %s", kv_ctx_tick(ctx), kv_key_name(keys[i].key));
}

/* Phase Sim: the window closed, Escape, or --run-seconds ran out. Nothing to save: quit. */
static void on_exit(kv_tick_context* ctx, const void* events, uint32_t count, void* user) {
    const kv_exit_requested* exits = events;
    (void)count; (void)user;
    info("tick %llu: exit requested (%s)", kv_ctx_tick(ctx),
         exits[0].reason == KV_EXIT_ESCAPE ? "Escape" : exits[0].reason == KV_EXIT_WINDOW_CLOSED ? "window closed" : "timer");
    kv_engine_request_quit(kv_ctx_engine(ctx));
}

/* ---- startup and the tables ------------------------------------------------------------- */

static bool startup(kv_engine* engine, kv_module_instance* self, void* user) {
    Hello* g = kv_module_arena_alloc(self, sizeof(Hello), _Alignof(Hello));
    (void)user;
    if (!g || !kv_input_actions(engine, k_actions, 2)) return false;
    kv_module_set_state(self, g);
    g->blob       = kv_engine_ktable_id(engine, "hello_c.blob");
    g->transform2 = kv_engine_component_id(engine, "Transform2");
    g->sprite     = kv_engine_component_id(engine, "Sprite");
    g->pulsed     = kv_engine_event_id(engine, "Pulsed");
    g->calm       = kv_engine_event_id(engine, "Calm");
    g->move       = kv_action_find(kv_input_actions_get(engine), "move");
    g->pulse      = kv_action_find(kv_input_actions_get(engine), "pulse");

    kv_handle ball = kv_asset_load_material(engine, "hello_c/ball.material.json");
    kv_transform2 at;
    kv_sprite look;
    kv_transform2_init(&at, 0.0f, 0.0f);
    kv_sprite_init(&look);
    look.material = kv_asset_material(engine, ball);
    look.size.x = look.size.y = SIZE;
    look.tint = k_rest;
    look.layer = 1;
    const kv_component_value values[] = {
        {g->transform2, &at, sizeof at},
        {g->sprite, &look, sizeof look},
    };
    kv_handle blob = kv_entity_spawn(engine, g->blob, values, 2);
    kv_log(KV_LOG_INFO, "hello_c", "the blob is up");
    return blob != 0;
}

static const kv_system_desc k_systems[] = {
    {.name = ".steer", .phase = KV_PHASE_SIM, .fn = steer, .reads = "input.actions, .blob.@alive",
     .writes = ".blob.Transform2", .emits = "Pulsed", .state = KV_STATE_READ},
};
static const kv_handler_desc k_handlers[] = {
    {.name = ".on_pulsed", .event = "Pulsed", .phase = KV_PHASE_SIM, .fn = on_pulsed, .writes = ".blob.Sprite"},
    {.name = ".on_calm", .event = "Calm", .phase = KV_PHASE_INPUT, .fn = on_calm, .writes = ".blob.Sprite"},
    {.name = ".on_key", .event = "KeyDown", .phase = KV_PHASE_INPUT, .fn = on_key},
    {.name = ".on_exit", .event = "ExitRequested", .phase = KV_PHASE_SIM, .fn = on_exit},
};

static const kv_module_desc k_hello = {
    .struct_size = sizeof(kv_module_desc),
    .name = "hello_c",
    .events = k_events,     .event_count = 2,
    .ktables = k_ktables,   .ktable_count = 1,
    .systems = k_systems,   .system_count = 1,
    .handlers = k_handlers, .handler_count = 4,
    .startup = startup,
    .arena_reserve = 64 * 1024,
};

int main(int argc, char** argv) {
    kv_frameloop_config config;
    kv_frameloop_config_init(&config);
    config.title  = "hello, korvid (C)";
    config.width  = 960;
    config.height = 540;
    const kv_module* game = kv_module_build(&k_hello);
    if (!game) return 1;
    return kv_frameloop_main(argc, argv, &config, &game, 1);
}
