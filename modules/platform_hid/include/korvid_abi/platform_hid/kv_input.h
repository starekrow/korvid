/* Korvid platform_hid: input actions and the key events, from C. SKETCH
 * (docs/design/c-abi.md).
 *
 * A game names what the player can do and binds each name to keys, pad buttons and sticks
 * as text; systems ask about actions, never devices (korvid/platform_hid/actions.h has the
 * binding language and the rules).
 *
 *   static const kv_action_desc k_actions[] = {
 *       {"move",  KV_ACTION_AXIS2,  "keys Up Down Left Right, stick left, dpad"},
 *       {"pulse", KV_ACTION_BUTTON, "key Space, pad South"},
 *   };
 *   kv_input_actions(engine, k_actions, 2);                       // in startup
 *
 *   const kv_actions* a = kv_input_ctx_actions(ctx);              // a unit that reads "input.actions"
 *   kv_vec2 dir;  kv_action_axis(a, kv_action_find(a, "move"), &dir);
 */
#pragma once
#include "korvid_abi/core/kv_api.h"
#include "korvid_abi/math/kv_math.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { KV_ACTION_BUTTON, KV_ACTION_AXIS2 }; /* kv::ActionKind */
/* What kv_action_find answers for a name that is not an action. Every query takes it and
 * answers false or zero. */
#define KV_NO_ACTION 0xFFFFFFFFu

/* One action: its name, its kind and its bindings ("key Space, pad South"). */
typedef struct kv_action_desc {
    const char* name;
    uint8_t     kind; /* KV_ACTION_* */
    const char* bindings;
} kv_action_desc;

/* The actions as of the tick's input sample: kv::InputActions. */
typedef struct kv_actions kv_actions;

/* Replaces the action set (parsed and copied). False, logged with the binding named, if
 * one does not parse; the set is then unchanged. In startup or outside the schedule. */
KV_API bool              kv_input_actions(kv_engine* engine, const kv_action_desc* actions, uint32_t count);
/* The actions, for code outside the schedule; null if the module is not started. */
KV_API const kv_actions* kv_input_actions_get(kv_engine* engine);
/* The actions inside a system or handler that declared "input.actions" in its reads.
 * Null, logged, when it did not. */
KV_API const kv_actions* kv_input_ctx_actions(kv_tick_context* ctx);

/* An action's id by name, or KV_NO_ACTION. Stable until the set is replaced. */
KV_API uint32_t kv_action_find(const kv_actions* actions, const char* name);
/* Down this tick; down now and not last tick; the reverse. */
KV_API bool     kv_action_down(const kv_actions* actions, uint32_t id);
KV_API bool     kv_action_pressed(const kv_actions* actions, uint32_t id);
KV_API bool     kv_action_released(const kv_actions* actions, uint32_t id);
/* An Axis2's direction into `out`: +x right, +y up, inside the unit circle. A button is
 * (1, 0) while down. */
KV_API void     kv_action_axis(const kv_actions* actions, uint32_t id, kv_vec2* out);

/* The event types "KeyDown" and "KeyUp" (korvid/platform_hid/events.h). */
typedef struct kv_key_down { uint16_t key; uint8_t device; bool repeat; } kv_key_down;
typedef struct kv_key_up   { uint16_t key; uint8_t device; } kv_key_up;
/* A key's name ("A", "Space", "Up"): the one the bindings use. */
KV_API const char* kv_key_name(uint16_t key);

/* platform_hid's table of the above (korvid_abi/core/kv_api.h). */
KV_API const kv_abi_table* kv_abi_platform_hid(void);

#ifdef __cplusplus
}
#endif
