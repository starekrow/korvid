// Korvid platform_hid: kv_input.h. SKETCH (docs/design/c-abi.md).
#include "korvid_abi/platform_hid/kv_input.h"
#include "korvid/math/abi.h"
#include "korvid/platform_hid/actions.h"
#include "korvid/platform_hid/events.h"
#include "korvid/platform_hid/input.h"

KV_ABI_TYPE_OPAQUE(kv_actions);
KV_ABI_TYPE_RECORD(kv_action_desc);
KV_ABI_TYPE_RECORD(kv_key_down);
KV_ABI_TYPE_RECORD(kv_key_up);

namespace kv {

namespace {

static_assert((u32)ActionKind::Axis2 == KV_ACTION_AXIS2 && KV_ACTION_NONE == KV_NO_ACTION);
static_assert(sizeof(kv_key_down) == sizeof(KeyDown) && offsetof(kv_key_down, key) == offsetof(KeyDown, key) &&
              offsetof(kv_key_down, device) == offsetof(KeyDown, device) && offsetof(kv_key_down, repeat) == offsetof(KeyDown, repeat));
static_assert(sizeof(kv_key_up) == sizeof(KeyUp) && offsetof(kv_key_up, device) == offsetof(KeyUp, device));

const InputActions& ci_actions(const kv_actions* a) { return *(const InputActions*)a; }

} // namespace

extern "C" {

KV_API bool kv_input_actions(kv_engine* engine, const kv_action_desc* actions, uint32_t count) {
    InputActionDesc descs[KV_ACTIONS];
    if (count > KV_ACTIONS) { KV_ERROR("abi", "kv_input_actions: %u actions, and there is room for %u", count, KV_ACTIONS); return false; }
    for (u32 i = 0; i < count; ++i)
        descs[i] = InputActionDesc{actions[i].name, actions[i].kind == KV_ACTION_AXIS2 ? ActionKind::Axis2 : ActionKind::Button, actions[i].bindings};
    return input_actions(abi_engine(engine), Span<const InputActionDesc>(descs, count));
}

KV_API const kv_actions* kv_input_actions_get(kv_engine* engine) { return (const kv_actions*)input_actions_get(abi_engine(engine)); }
KV_API const kv_actions* kv_input_ctx_actions(kv_tick_context* ctx) { return (const kv_actions*)abi_ctx(ctx).resource<const InputActions>("input.actions"); }

KV_API uint32_t kv_action_find(const kv_actions* actions, const char* name) { return actions && name ? ci_actions(actions).find(name) : KV_ACTION_NONE; }
KV_API bool     kv_action_down(const kv_actions* actions, uint32_t id) { return actions && action_down(ci_actions(actions), id); }
KV_API bool     kv_action_pressed(const kv_actions* actions, uint32_t id) { return actions && action_pressed(ci_actions(actions), id); }
KV_API bool     kv_action_released(const kv_actions* actions, uint32_t id) { return actions && action_released(ci_actions(actions), id); }
KV_API void     kv_action_axis(const kv_actions* actions, uint32_t id, kv_vec2* out) {
    vec2 v = actions ? action_axis(ci_actions(actions), id) : vec2{0, 0};
    *out = kv_vec2{v.x, v.y};
}

KV_API const char* kv_key_name(uint16_t key) { return key_name((Key)key); }

} // extern "C"

namespace {

constexpr kv_abi_field k_ci_action_desc[] = {KV_ABI_FIELDS(kv_action_desc, name, (kind, .of = "KV_ACTION"), bindings)};
constexpr kv_abi_field k_ci_key_down[]    = {KV_ABI_FIELDS(kv_key_down, key, device, repeat)};
constexpr kv_abi_field k_ci_key_up[]      = {KV_ABI_FIELDS(kv_key_up, key, device)};
constinit const kv_abi_record k_ci_records[] = {
    KV_ABI_RECORD(kv_action_desc, k_ci_action_desc), KV_ABI_RECORD_OF(kv_key_down, k_ci_key_down, KeyDown), KV_ABI_RECORD_OF(kv_key_up, k_ci_key_up, KeyUp),
};
KV_ABI_PARAMS(kv_input_actions, engine, (actions, .len = "count"), count);
KV_ABI_PARAMS_RET(kv_input_actions_get, (.flags = KV_ABI_FLAG_NULLABLE), engine);
KV_ABI_PARAMS_RET(kv_input_ctx_actions, (.flags = KV_ABI_FLAG_NULLABLE), ctx);
KV_ABI_PARAMS(kv_action_find, actions, name);
KV_ABI_PARAMS(kv_action_down, actions, id);
KV_ABI_PARAMS(kv_action_pressed, actions, id);
KV_ABI_PARAMS(kv_action_released, actions, id);
KV_ABI_PARAMS(kv_action_axis, actions, id, (out, .dir = KV_ABI_DIR_OUT));
KV_ABI_PARAMS(kv_key_name, key);
KV_ABI_PARAMS(kv_abi_platform_hid);
constinit const kv_abi_fn k_ci_fns[] = {
    KV_ABI_FN(kv_input_actions), KV_ABI_FN(kv_input_actions_get), KV_ABI_FN(kv_input_ctx_actions), KV_ABI_FN(kv_action_find),
    KV_ABI_FN(kv_action_down), KV_ABI_FN(kv_action_pressed), KV_ABI_FN(kv_action_released), KV_ABI_FN(kv_action_axis),
    KV_ABI_FN(kv_key_name), KV_ABI_FN(kv_abi_platform_hid),
};
constinit const kv_abi_const k_ci_consts[] = {KV_ABI_ENUM(KV_ACTION, KV_ACTION_BUTTON, KV_ACTION_AXIS2), KV_ABI_CONST(KV_NO_ACTION)};
constinit const kv_abi_table k_ci_table = {
    "platform_hid", KV_ABI_VERSION,
    k_ci_fns, KV_COUNTOF(k_ci_fns), k_ci_records, KV_COUNTOF(k_ci_records), k_ci_consts, KV_COUNTOF(k_ci_consts),
};

} // namespace

extern "C" KV_API const kv_abi_table* kv_abi_platform_hid(void) { return &k_ci_table; }

} // namespace kv
